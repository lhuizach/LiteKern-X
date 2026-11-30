/* LiteKern X on Debian — installing a .deb (see platform/debinstall.h).
 *
 * The shell is root, and the file is whatever a user (or one of their apps)
 * put in their home. So:
 *   - it's read as that user (platform/linuxfiles.c), into a folder only root
 *     can change: what's looked at is what gets installed
 *   - only the one who opened it, an admin with a password, can install it,
 *     and types the password each time; wrong ones bring a growing wait
 *   - nothing that would remove packages is installed
 *   - apt runs with no input, an environment of its own and none of the
 *     shell's open files
 * A package's setup scripts still run as root: installing one is trusting it
 * with everything, and the screen says so.
 *
 * With an unprivileged shell this runs in lkx-root (platform/rootlink.h). The
 * password is then lkx-root's own install password (platform/rootpass.h),
 * chosen the first time; who is asking, and whether they're an admin, is the
 * shell's word, so only the password counts. */
#ifdef LKX_WAYLAND

#define _GNU_SOURCE
#include "platform/debinstall.h"
#include "platform/linuxfiles.h"
#include "platform/rootlink.h"
#include "platform/rootpass.h"
#include "kernel/printk.h"
#include "kernel/timing.h"
#include "kernel/users.h"
#ifndef LKX_ROOT_PROGRAM
#include "kernel/lockscreen.h"
#include "kernel/storage.h"
#endif

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define DIR_WORK    "/var/lib/lkx-install"
#define THE_DEB     DIR_WORK "/package.deb"
#define THE_OUTPUT  DIR_WORK "/output"      /* of the command running or last run */
#define THE_STATUS  DIR_WORK "/status"      /* apt's own account of how far it is */
#define STATUS_FD   3                       /* the installation writes it there */
#define SIZE_MAX_   (200u * 1024 * 1024)
#define CHECK_MS    60000                   /* a step of the check longer than this is stuck */
#define ARCH        "i386"                  /* what this build is (stage 5: ask dpkg) */

enum step { STEP_NONE, STEP_FIELDS, STEP_SIMULATE, STEP_SIZES, STEP_INSTALL };

static struct k86_deb now;                  /* what's said about it; op and password unused */
static enum step step;
static pid_t running;
static uint32_t started;
static char owner[USER_NAME_MAX];           /* who opened it */
static int fails;
static uint32_t wait_until;

/* Who is asking. */
struct asker {
    char name[USER_NAME_MAX];
    int admin, has_password, locked;
};

/* Text from a package or from apt, as it can be shown: plain ASCII. */
static void plain(char *out, size_t max, const char *in)
{
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && *p != '\n' && n + 1 < max; p++)
        out[n++] = *p >= ' ' && *p < 0x7f ? (char)*p : '?';
    out[n] = 0;
}

static void say(const char *message)
{
    plain(now.message, sizeof(now.message), message);
}

static void failed(const char *message)
{
    say(message);
    now.state = K86_DEB_FAILED;
    step = STEP_NONE;
    unlink(THE_DEB);
    kprintf("install: %s: %s\n", now.package[0] ? now.package : "(a file)", now.message);
}

/* Why the command failed, in its own words: the last "E:" or dpkg line. */
static void failed_with_output(const char *what)
{
    char line[512], why[160] = "";
    FILE *f = fopen(THE_OUTPUT, "r");
    while (f && fgets(line, sizeof(line), f))
        if (!strncmp(line, "E: ", 3) || !strncmp(line, "dpkg: error", 11) || strstr(line, "Depends:")) {
            const char *s = line + (line[0] == 'E' ? 3 : 0);
            while (*s == ' ')
                s++;
            plain(why, sizeof(why), s);
            if (strstr(line, "Depends:"))
                break;                      /* the most useful one: what's missing */
        }
    if (f)
        fclose(f);
    char message[200];
    snprintf(message, sizeof(message), "%s%s%.150s", what, why[0] ? ": " : ".", why);
    failed(message);
}

/* How far the installation is, from the last line apt wrote to its status
 * file ("dlstatus:1:40.0:...", "pmstatus:name:45.4:..."), and how long it has
 * been going: the percentage can stand still for a long while. */
static void read_progress(char *out, size_t max)
{
    char tail[1024];
    const char *what = "Starting";
    int percent = -1;
    int fd = open(THE_STATUS, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd >= 0) {
        off_t end = lseek(fd, 0, SEEK_END);
        off_t from = end > (off_t)sizeof(tail) - 1 ? end - ((off_t)sizeof(tail) - 1) : 0;
        ssize_t n = pread(fd, tail, sizeof(tail) - 1, from);
        close(fd);
        tail[n > 0 ? n : 0] = 0;
        char *last = strrchr(tail, '\n');
        if (last)
            *last = 0;                      /* and what's after it: half a line */
        for (char *l = last ? tail : 0; l;) {
            char *next = strchr(l, '\n');
            int downloading = !strncmp(l, "dlstatus:", 9);
            if (downloading || !strncmp(l, "pmstatus:", 9)) {
                char *number = strchr(l + 9, ':');
                long value = number ? strtol(number + 1, 0, 10) : -1;
                if (value >= 0 && value <= 100) {
                    what = downloading ? "Downloading" : "Installing";
                    percent = (int)value;
                }
            }
            l = next ? next + 1 : 0;
        }
    }
    unsigned minutes = (uptime_ms() - started) / 60000;
    if (percent < 0)
        snprintf(out, max, "%s, %u min", what, minutes);
    else
        snprintf(out, max, "%s %d%%, %u min", what, percent, minutes);
}

/* Start argv with its output in THE_OUTPUT. 0, or -1. */
static int run(char *const argv[])
{
    int out = open(THE_OUTPUT, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (out < 0)
        return -1;
    int status = open(THE_STATUS, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND | O_CLOEXEC, 0600);
    if (status < 0) {
        close(out);
        return -1;
    }
    running = fork();
    if (!running) {
        int null = open("/dev/null", O_RDWR);
        if (null < 0 || dup2(null, 0) < 0 || dup2(out, 1) < 0 || dup2(out, 2) < 0)
            _exit(126);
        /* The status file at STATUS_FD, kept across execv (dup2 onto itself
         * wouldn't clear close-on-exec). */
        if (status == STATUS_FD ? fcntl(status, F_SETFD, 0) : dup2(status, STATUS_FD) < 0)
            _exit(126);
        long top = sysconf(_SC_OPEN_MAX);
        for (int fd = STATUS_FD + 1; fd < (top > 0 && top < 4096 ? top : 4096); fd++)
            close(fd);                      /* the disk image above all */
        setsid();
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, 0);
        for (int s = 1; s < 32; s++)
            signal(s, SIG_DFL);
        clearenv();
        setenv("PATH", "/usr/sbin:/usr/bin:/sbin:/bin", 1);
        setenv("LC_ALL", "C", 1);           /* its words are read here */
        setenv("DEBIAN_FRONTEND", "noninteractive", 1);
        setenv("HOME", "/root", 1);
        if (chdir(DIR_WORK))
            _exit(126);
        execv(argv[0], argv);
        _exit(127);
    }
    close(out);
    close(status);
    started = uptime_ms();
    return running < 0 ? -1 : 0;
}

static void start_step(enum step s)
{
    static char *fields[] = { "/usr/bin/dpkg-deb", "--field", THE_DEB, "Package", "Version",
                              "Architecture", "Installed-Size", "Description", 0 };
    static char *simulate[] = { "/usr/bin/apt-get", "--simulate", "--no-remove", "install", THE_DEB, 0 };
    static char *sizes[] = { "/usr/bin/apt-get", "--print-uris", "-qq", "--yes", "--no-remove",
                             "install", THE_DEB, 0 };
    static char *install[] = { "/usr/bin/apt-get", "--yes", "--quiet", "--no-remove", "-o",
                               "Dpkg::Options::=--force-confold", "-o", "DPkg::Lock::Timeout=0",
                               "-o", "APT::Status-Fd=3",       /* STATUS_FD */
                               "install", THE_DEB, 0 };
    step = s;
    if (run(s == STEP_FIELDS ? fields : s == STEP_SIMULATE ? simulate : s == STEP_SIZES ? sizes : install))
        failed("Couldn't start Debian's installer.");
}

static int read_fields(void)
{
    char line[1024];
    FILE *f = fopen(THE_OUTPUT, "r");
    while (f && fgets(line, sizeof(line), f)) {
        if (!strncmp(line, "Package: ", 9))
            plain(now.package, sizeof(now.package), line + 9);
        else if (!strncmp(line, "Version: ", 9))
            plain(now.version, sizeof(now.version), line + 9);
        else if (!strncmp(line, "Architecture: ", 14))
            plain(now.arch, sizeof(now.arch), line + 14);
        else if (!strncmp(line, "Installed-Size: ", 16))
            now.installed_kib = (uint32_t)strtoul(line + 16, 0, 10);
        else if (!strncmp(line, "Description: ", 13))
            plain(now.summary, sizeof(now.summary), line + 13);
    }
    if (f)
        fclose(f);
    return now.package[0] && now.version[0] && now.arch[0] &&
           strspn(now.package, "abcdefghijklmnopqrstuvwxyz0123456789+.-") == strlen(now.package);
}

/* What apt says it would do: "Inst name [old] (new ...)", "Remv name ...".
 * 0 if it would remove anything. */
static int read_simulation(void)
{
    now.others = 0;
    char line[1024];
    size_t used = 0;
    int fits = 1, found = 0;
    FILE *f = fopen(THE_OUTPUT, "r");
    while (f && fgets(line, sizeof(line), f)) {
        if (!strncmp(line, "Remv ", 5)) {
            fclose(f);
            return 0;
        }
        if (strncmp(line, "Inst ", 5))
            continue;
        char *name = line + 5, *end = name + strcspn(name, " \n");
        int upgrade = end[0] == ' ' && end[1] == '[';
        *end = 0;
        if (!strcmp(name, now.package)) {
            found = 1;
            now.replaces = upgrade;
            continue;
        }
        now.others++;
        char one[80];
        plain(one, sizeof(one) - 10, name);
        if (upgrade)
            strcat(one, " (newer)");
        size_t n = strlen(one);
        if (fits && used + n + 3 < sizeof(now.changes))
            used += (size_t)snprintf(now.changes + used, sizeof(now.changes) - used, "%s%s",
                                     used ? ", " : "", one);
        else
            fits = 0;                       /* the screen says how many more */
    }
    if (f)
        fclose(f);
    return found ? 1 : -1;                  /* -1: it would change nothing */
}

/* "'http://...' file.deb 12345 SHA256:..." for each download. */
static void read_sizes(void)
{
    char line[2048];
    unsigned long long total = 0;
    FILE *f = fopen(THE_OUTPUT, "r");
    while (f && fgets(line, sizeof(line), f)) {
        unsigned long long size;
        /* The file itself is listed too ("file:"): nothing to fetch. */
        if (line[0] == '\'' && strncmp(line + 1, "file:", 5) && sscanf(line, "%*s %*s %llu", &size) == 1)
            total += size;
    }
    if (f)
        fclose(f);
    now.download_kib = (uint32_t)((total + 1023) / 1024);
}

void debinstall_poll(void)
{
    if (step == STEP_NONE)                  /* always, in a shell lkx-root does it for */
        return;
    int status;
    pid_t got = waitpid(running, &status, WNOHANG);
    if (!got) {
        if (step != STEP_INSTALL && uptime_ms() - started > CHECK_MS) {
            kill(-running, SIGKILL);
            waitpid(running, &status, 0);
            failed("Checking it took too long.");
        }
        return;
    }
    int ok = got == running && WIFEXITED(status) && !WEXITSTATUS(status);
    switch (step) {
    case STEP_FIELDS:
        if (!ok || !read_fields()) {
            failed("This isn't a Debian package that can be read.");
        } else if (strcmp(now.arch, ARCH) && strcmp(now.arch, "all")) {
            char message[160];
            snprintf(message, sizeof(message), "It's made for %s. This computer needs %s (or all).",
                     now.arch, ARCH);
            failed(message);
        } else {
            start_step(STEP_SIMULATE);
        }
        break;
    case STEP_SIMULATE:
        if (!ok)
            failed_with_output("Debian can't install it");
        else {
            int would = read_simulation();
            if (!would)
                failed("Installing it would remove other packages, so it isn't allowed.");
            else if (would < 0)
                failed("It's installed already.");
            else
                start_step(STEP_SIZES);
        }
        break;
    case STEP_SIZES:
        if (!ok) {
            failed_with_output("Debian can't work out the downloads");
            break;
        }
        read_sizes();
        step = STEP_NONE;
        now.state = K86_DEB_READY;
        kprintf("install: %s %s ready: %d other package(s), %u KB to download\n", now.package,
                now.version, now.others, now.download_kib);
        break;
    case STEP_INSTALL:
        if (!ok) {
            failed_with_output("The installation failed");
            break;
        }
        step = STEP_NONE;
        now.state = K86_DEB_DONE;
        say("Installed. If it's an app that can run here, it's in the app menu.");
        unlink(THE_DEB);
        kprintf("install: %s %s installed\n", now.package, now.version);
        break;
    case STEP_NONE:
        break;
    }
}

int debinstall_installing(void)
{
#ifndef LKX_ROOT_PROGRAM
    if (rootlink_active())
        return rootlink_installing();
#endif
    return step == STEP_INSTALL;
}

/* Put away what was being looked at (never an installation under way). */
static void forget(void)
{
    if (step == STEP_INSTALL)
        return;
    if (step != STEP_NONE) {
        kill(-running, SIGKILL);
        waitpid(running, 0, 0);
        step = STEP_NONE;
    }
    unlink(THE_DEB);
    memset(&now, 0, sizeof(now));
    owner[0] = 0;
}

static int open_deb(const struct asker *who, const struct k86_deb *d)
{
    if (step == STEP_INSTALL)
        return -EBUSY;
    forget();
    char path[K86_PATH_MAX], name[K86_NAME_MAX];
    snprintf(path, sizeof(path), "%.*s", (int)sizeof(path) - 1, d->path);
    snprintf(name, sizeof(name), "%.*s", (int)sizeof(name) - 1, d->name);
    snprintf(owner, sizeof(owner), "%s", who->name);
    size_t n = strlen(name);
    if (n < 5 || strcasecmp(name + n - 4, ".deb")) {
        failed("Only a .deb file in your Linux files can be installed.");
        return -EINVAL;
    }
    struct stat st;
    if ((mkdir(DIR_WORK, 0700) && errno != EEXIST) || lstat(DIR_WORK, &st) || !S_ISDIR(st.st_mode) ||
        st.st_uid || chmod(DIR_WORK, 0700)) {
        failed("The installer's folder isn't safe to use.");
        return -EIO;
    }
    unlink(THE_DEB);
    int fd = open(THE_DEB, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    int err = fd < 0 ? -EIO : linuxfiles_copy(path, name, fd, SIZE_MAX_);
    if (fd >= 0 && close(fd) && !err)
        err = -EIO;
    if (err) {
        failed(err == -EFBIG ? "It's bigger than 200 MB." : "Couldn't read the file.");
        return err;
    }
    now.state = K86_DEB_CHECKING;
    start_step(STEP_FIELDS);
    return 0;
}

static int install(const struct asker *who, char *password)
{
    if (now.state != K86_DEB_READY || step != STEP_NONE)
        return -EINVAL;
    if (who->locked || !who->admin) {
        say("Only an admin can install apps.");
        return -EPERM;
    }
#ifdef LKX_ROOT_PROGRAM
    int chosen = rootpass_state(DIR_WORK);
    if (chosen < 0) {
        say("The install password's record is damaged: nothing can be installed.");
        return -EPERM;
    }
    if (!chosen && strlen(password) < ROOTPASS_MIN) {
        say("The install password needs at least 6 characters.");
        return -EACCES;
    }
#else
    if (!who->has_password) {
        say("Set a password for your account first (Settings, Users).");
        return -EPERM;
    }
#endif
    if ((int32_t)(wait_until - uptime_ms()) > 0) {
        say("Wait a moment before trying again.");
        return -EACCES;
    }
#ifdef LKX_ROOT_PROGRAM
    if (!chosen && rootpass_set(DIR_WORK, password)) {
        say("Couldn't save the install password.");
        return -EIO;
    }
    int right = rootpass_check(DIR_WORK, password);
#else
    int right = users_check(users_current(), password);
#endif
    if (!right) {
        /* As the lock screen: after a few, a wait that grows to 30 s. */
        fails++;
        uint32_t wait = fails < 3 ? 0 : 1000u << (fails - 2 > 5 ? 5 : fails - 2);
        wait_until = uptime_ms() + (wait > 30000 ? 30000 : wait);
        say(wait ? "Wrong password. Wait a moment, then try again." : "Wrong password.");
        kprintf("install: wrong password for %s (%d)\n", who->name, fails);
        return -EACCES;
    }
    fails = 0;
    say("");
    now.state = K86_DEB_INSTALLING;
    kprintf("install: %s: installing %s %s\n", who->name, now.package, now.version);
    start_step(STEP_INSTALL);
    return 0;
}

/* One request from `who`, who may be NULL (nobody logged in). */
static int handle(const struct asker *who, struct k86_deb *d)
{
    char password[sizeof(d->password) + 1];
    memcpy(password, d->password, sizeof(d->password));
    password[sizeof(d->password)] = 0;
    explicit_bzero(d->password, sizeof(d->password));
    debinstall_poll();
    int err = 0;
    if (!who) {
        err = -EPERM;
    } else {
        if (owner[0] && strcmp(owner, who->name))
            forget();                       /* someone else's: not theirs to see or install */
        if (owner[0] ? strcmp(owner, who->name) : step == STEP_INSTALL)
            err = -EBUSY;
        else if (d->op == K86_DEB_OPEN)
            err = open_deb(who, d);
        else if (d->op == K86_DEB_INSTALL)
            err = install(who, password);
        else if (d->op == K86_DEB_CLOSE)
            forget();
        else if (d->op != K86_DEB_STATUS)
            err = -EINVAL;
    }
    explicit_bzero(password, sizeof(password));
    /* Another user's installation still running says nothing about itself. */
    int theirs = who && owner[0] && !strcmp(owner, who->name);
    struct k86_deb out;
    memset(&out, 0, sizeof(out));
    if (theirs)
        out = now;
    if (theirs && step == STEP_INSTALL)
        read_progress(out.progress, sizeof(out.progress));
    out.admin = who && who->admin;
#ifdef LKX_ROOT_PROGRAM
    int chosen = rootpass_state(DIR_WORK);
    out.install_password = chosen ? K86_DEB_PASSWORD_SET : K86_DEB_PASSWORD_NEW;
    out.has_password = chosen >= 0;
#else
    out.has_password = who && who->has_password;
#endif
    if (err == -EBUSY)
        snprintf(out.message, sizeof(out.message), "Another installation is still running.");
    *d = out;
    return err;
}

#ifdef LKX_ROOT_PROGRAM

int debinstall_serve(const char *name, int admin, struct k86_deb *d)
{
    struct asker who = { .admin = admin != 0 };
    if (!*name || strlen(name) >= sizeof(who.name))
        return handle(0, d);
    strcpy(who.name, name);
    /* A name from the shell goes no further than this: kept as text. */
    d->path[sizeof(d->path) - 1] = 0;
    d->name[sizeof(d->name) - 1] = 0;
    return handle(&who, d);
}

#else

int debinstall_call(struct k86_deb *d)
{
    const struct user *user = users_get(users_current());
    struct asker who = { .locked = lockscreen_active() };
    if (user) {
        snprintf(who.name, sizeof(who.name), "%s", user->name);
        who.admin = user->admin;
        who.has_password = user->has_password;
    }
    /* Only from the Linux files: the disk after LiteKern X's own. */
    if (d->op == K86_DEB_OPEN && d->vol != storage_count())
        d->name[0] = 0;
    if (!rootlink_active())
        return handle(user ? &who : 0, d);
    int err = -EPERM;
    if (user && !(who.locked && d->op == K86_DEB_INSTALL))
        err = rootlink_deb(who.name, who.admin, d);
    explicit_bzero(d->password, sizeof(d->password));
    return err;
}

#endif /* LKX_ROOT_PROGRAM */

#endif
