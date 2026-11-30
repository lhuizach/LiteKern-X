/* LiteKern X on Debian — the root program an unprivileged shell works through
 * (platform/rootlink.h; docs/DEBIAN-PLAN.md, "Taking the shell off root").
 *
 *   lkx-root [--console /dev/tty1] [--user NAME [--groups a,b]] -- /path/lkx-shell ARGS...
 *   lkx-root --text-console /dev/tty1      a console left in graphics mode: text again
 *
 * --console: the text console behind the desktop, which it stops from drawing
 * (the shell may not), and gives back when it ends.
 *
 * It starts the shell as NAME (without --user: as itself) with a socket, then
 * does only what a request on it asks, from a fixed list. The shell is not
 * trusted: every request is checked, accounts are only ever LiteKern X's own
 * ("lkx1"...), and what runs for a user runs as that account, never as root.
 * A taken-over shell can still act as any of those accounts.
 * It ends when the shell ends, with the same result. */
#define _GNU_SOURCE
#include "platform/applaunch.h"
#include "platform/debinstall.h"
#include "platform/linuxfiles.h"
#include "platform/platform.h"
#include "platform/rootlink.h"
#include "kernel/net.h"
#include "kernel/settings.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <linux/kd.h>
#include <poll.h>
#include <pthread.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CHILDREN    64
#define FILES_S     25                  /* longer than the shell waits for any file */
#define X_UID_FIRST 2000000000u         /* platform/linuxuser.c's accounts */
#define X_UID_COUNT 1000u
#define DIR_NET     "/var/lib/lkx-net"  /* root's alone: the saved Wi-Fi passwords */
#define MOVED       200                 /* above every number a file may be asked for at */

/* linuxuser.c's and linuxfiles.c's log lines: to the journal. */
void kprintf(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    fputs("lkx-root: ", stderr);
    vfprintf(stderr, fmt, args);
    va_end(args);
}

uint32_t uptime_ms(void)                /* the installer's clock */
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)((long long)t.tv_sec * 1000 + t.tv_nsec / 1000000);
}

/* What it started: an app (its end is told on `fd`) or a short helper. */
static struct { pid_t pid; int fd, app; } children[CHILDREN];
static pid_t shell;

static int free_child(void)
{
    for (int i = 0; i < CHILDREN; i++)
        if (!children[i].pid)
            return i;
    return -1;
}

static void tell(int fd, int result, const struct linuxuser *u)
{
    struct rootlink_answer a;
    memset(&a, 0, sizeof(a));
    a.result = result;
    if (u)
        a.user = *u;
    ssize_t n = send(fd, &a, sizeof(a), MSG_NOSIGNAL | MSG_DONTWAIT);
    (void)n;                            /* nobody listening: nothing to do */
}

/* In a new process: nothing of lkx-root's stays but 0, 1, 2 and `keep`. */
static void close_others(const int *keep, int nkeep)
{
    long top = sysconf(_SC_OPEN_MAX);
    for (int fd = 3; fd < (top > 0 && top < 4096 ? top : 4096); fd++) {
        int wanted = 0;
        for (int k = 0; k < nkeep && !wanted; k++)
            wanted = keep[k] == fd;
        if (!wanted)
            close(fd);
    }
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, 0);
}

/* Takes `answer` over if the app starts: it's where its end is told. */
static int spawn_app(const struct rootlink_request *q, int wayland, int answer)
{
    struct linuxuser as;
    int slot = free_child();
    const char *d = q->more;
    /* DISPLAY, if any, is ":" and a number. */
    if (*d && (*d != ':' || !d[1] || strspn(d + 1, "0123456789") != strlen(d + 1)))
        return -1;
    if (slot < 0 || !*q->text || linuxuser_prepare(q->name, &as))
        return -1;
    pid_t pid = fork();
    if (!pid) {
        close(answer);
        applaunch_exec(q->text, wayland, &as, d);
    }
    if (pid < 0)
        return -1;
    children[slot].pid = pid;
    children[slot].fd = answer;
    children[slot].app = 1;
    return pid;
}

static int serve_files(const struct rootlink_request *q, int out)
{
    struct linuxuser as;
    int slot = free_child();
    if (slot < 0 || (q->arg != ROOT_FILES_LIST && q->arg != ROOT_FILES_READ) || linuxuser_prepare(q->name, &as))
        return -1;
    pid_t pid = fork();
    if (!pid) {
        if (dup2(out, LINUXFILES_REPLY_FD) != LINUXFILES_REPLY_FD)
            _exit(1);
        int keep = LINUXFILES_REPLY_FD;
        close_others(&keep, 1);
        signal(SIGPIPE, SIG_DFL);
        signal(SIGALRM, SIG_DFL);
        alarm(FILES_S);                 /* a read that never returns */
        if (linuxuser_become(&as))
            _exit(1);
        linuxfiles_serve(q->arg == ROOT_FILES_LIST, as.home, q->text, q->more, q->len);
    }
    if (pid < 0)
        return -1;
    children[slot].pid = pid;
    children[slot].fd = -1;
    children[slot].app = 0;
    return 0;
}

/* The installer's copy of a user's file: read as them, as for Files. */
static const char *deb_user;

int linuxfiles_copy(const char *path, const char *name, int fd, uint32_t max)
{
    struct rootlink_request q = { .op = ROOT_FILES, .arg = ROOT_FILES_READ, .len = max + 1 };
    if (!deb_user || strlen(path) >= sizeof(q.text) || strlen(name) >= sizeof(q.more))
        return -EINVAL;
    snprintf(q.name, sizeof(q.name), "%s", deb_user);
    strcpy(q.text, path);
    strcpy(q.more, name);
    int ends[2];
    if (pipe2(ends, O_CLOEXEC))
        return -EIO;
    int err = serve_files(&q, ends[1]);
    close(ends[1]);
    int result = err ? -EACCES : linuxfiles_collect(ends[0], fd, max);
    close(ends[0]);
    return result;
}

/* The shell's SYS_DEB: the package request waits on the answer socket. */
static void serve_deb(const struct rootlink_request *q, int answer)
{
    static struct rootlink_deb_answer a;
    memset(&a, 0, sizeof(a));
    ssize_t n = recv(answer, &a.deb, sizeof(a.deb), MSG_DONTWAIT);
    if (n != (ssize_t)sizeof(a.deb)) {
        kprintf("a package request that can't be read\n");
    } else {
        deb_user = q->name;
        a.result = debinstall_serve(q->name, q->arg, &a.deb);
        deb_user = 0;
        ssize_t sent = send(answer, &a, sizeof(a), MSG_NOSIGNAL | MSG_DONTWAIT);
        (void)sent;
    }
    explicit_bzero(&a, sizeof(a));
}

/* platform/net.c keeps its saved networks through these two. LiteKern X's own
 * disk is the shell's, so here they're a file only root can read. */
static int net_path(const char *name, char *path, size_t max)
{
    struct stat st;
    if (strcmp(name, "wifi.txt") || (mkdir(DIR_NET, 0700) && errno != EEXIST) || lstat(DIR_NET, &st) ||
        !S_ISDIR(st.st_mode) || st.st_uid || chmod(DIR_NET, 0700))
        return -1;
    snprintf(path, max, "%s/%s", DIR_NET, name);
    return 0;
}

int settings_read_file(const char *name, void *buf, uint32_t max)
{
    char path[128];
    if (net_path(name, path, sizeof(path)))
        return -EIO;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return -errno;
    ssize_t n = read(fd, buf, max);
    close(fd);
    return n < 0 ? -EIO : (int)n;
}

int settings_write_file(const char *name, const void *data, uint32_t len)
{
    char path[128], fresh[136];
    if (net_path(name, path, sizeof(path)))
        return -EIO;
    snprintf(fresh, sizeof(fresh), "%s.new", path);
    unlink(fresh);
    int fd = open(fresh, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0)
        return -EIO;
    int bad = write(fd, data, len) != (ssize_t)len || fsync(fd);
    bad |= close(fd) != 0;
    return bad || rename(fresh, path) ? -EIO : (int)len;
}

/* The shell's network calls: the data waits on the answer socket. */
static void serve_net(int answer)
{
    static struct rootlink_net m;
    if (recv(answer, &m, sizeof(m), MSG_DONTWAIT) != (ssize_t)sizeof(m)) {
        kprintf("a network request that can't be read\n");
        return;
    }
    m.ssid[sizeof(m.ssid) - 1] = 0;
    m.password[sizeof(m.password) - 1] = 0;
    memset(&m.status, 0, sizeof(m.status));
    memset(m.found, 0, sizeof(m.found));
    switch (m.op) {
    case ROOT_NET_STATUS:
        net_status(&m.status);
        m.result = 0;
        break;
    case ROOT_NET_SCAN:
        m.result = net_scan(m.found, K86_WIFI_MAX);
        break;
    case ROOT_NET_JOIN:
        /* Both go into commands to wpa_supplicant: plain text only. */
        m.result = !m.ssid[0] || strpbrk(m.password, "\r\n") ? -EINVAL : net_join(m.ssid, m.password);
        break;
    case ROOT_NET_FORGET:
        m.result = net_forget(m.ssid);
        break;
    default:
        m.result = -EINVAL;
        break;
    }
    explicit_bzero(m.password, sizeof(m.password));
    ssize_t sent = send(answer, &m, sizeof(m), MSG_NOSIGNAL | MSG_DONTWAIT);
    (void)sent;
}

static int power(int restart)
{
    if (!getenv("LKX_SYSTEMD"))
        return -1;
    kprintf("%s, through systemd\n", restart ? "restarting" : "switching off");
    sync();
    pid_t pid = fork();
    if (!pid) {
        execl("/bin/systemctl", "systemctl", "--no-block", restart ? "reboot" : "poweroff", (char *)0);
        _exit(127);
    }
    int status = 0;
    return pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status) ? 0 : -1;
}

/* The first line of dir/name/file as a number, or -1. */
static long sys_number(const char *dir, const char *name, const char *file, char *text, size_t max)
{
    char path[600], line[32] = "";
    snprintf(path, sizeof(path), "%s/%s/%s", dir, name, file);
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    if (!fgets(line, sizeof(line), f))
        line[0] = 0;
    fclose(f);
    line[strcspn(line, "\n")] = 0;
    if (text)
        snprintf(text, max, "%s", line);
    return line[0] ? atol(line) : -1;
}

/* The backlight the shell shows (platform/machine.c picks by the same order),
 * where it's LiteKern X's to set. LKX_BACKLIGHT: the tests' own folder. */
static int brightness(int percent)
{
    static const char *const order[] = { "firmware", "platform", "raw" };
    const char *dir = getenv("LKX_BACKLIGHT");
    if (!dir && !getenv("LKX_OWN_BACKLIGHT") && !getenv("LKX_TARGET"))
        return -1;
    if (!dir || !*dir)
        dir = "/sys/class/backlight";
    percent = percent < 5 ? 5 : percent > 100 ? 100 : percent;
    for (int k = 0; k < 3; k++) {
        DIR *d = opendir(dir);
        struct dirent *e;
        while (d && (e = readdir(d))) {
            char type[32] = "";
            if (e->d_name[0] == '.')
                continue;
            sys_number(dir, e->d_name, "type", type, sizeof(type));
            long max = sys_number(dir, e->d_name, "max_brightness", 0, 0);
            if (strcmp(type, order[k]) || max <= 0)
                continue;
            long long v = ((long long)percent * max + 50) / 100;
            char path[600], text[32];
            snprintf(path, sizeof(path), "%s/%s/brightness", dir, e->d_name);
            int len = snprintf(text, sizeof(text), "%lld\n", v < 1 ? 1 : v);
            closedir(d);
            int fd = open(path, O_WRONLY | O_CLOEXEC);
            if (fd < 0)
                return -1;
            ssize_t n = write(fd, text, (size_t)len);
            close(fd);
            return n == len ? 0 : -1;
        }
        if (d)
            closedir(d);
    }
    return -1;
}

/* Runs LiteKern X's X server starter, as root, with the files at the numbers
 * the arguments name, in a process of its own that waits for the starter's
 * "ready" signal and tells the answer socket. */
static void xwayland_child(const struct rootlink_request *q, const int *fds, int answer, const char *starter)
{
    int keep[ROOTLINK_FDS], moved[ROOTLINK_FDS];
    int reply = fcntl(answer, F_DUPFD, MOVED);
    for (int i = 0; i < q->nfds; i++)
        moved[i] = fcntl(fds[i], F_DUPFD, MOVED);
    for (int i = 0; i < q->nfds; i++) {
        if (moved[i] < 0 || dup2(moved[i], q->nums[i]) != q->nums[i])
            _exit(126);
        keep[i] = q->nums[i];
    }
    keep[q->nfds] = reply;
    close_others(keep, q->nfds + 1);
    sigset_t wait_for;
    sigemptyset(&wait_for);
    sigaddset(&wait_for, SIGUSR1);
    sigaddset(&wait_for, SIGCHLD);
    sigprocmask(SIG_BLOCK, &wait_for, 0);

    pid_t server = fork();
    if (!server) {
        close(reply);
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, 0);
        static char words[sizeof(q->text)], uid[16], wayland[16];
        memcpy(words, q->text, sizeof(words));
        words[sizeof(words) - 1] = 0;
        char *argv[64];
        int n = 0;
        for (char *s = words; n < q->nargs && n < 63 && s < words + sizeof(words) - 1; s += strlen(s) + 1)
            argv[n++] = s;
        argv[n] = 0;
        snprintf(uid, sizeof(uid), "%u", q->uid);
        snprintf(wayland, sizeof(wayland), "%d", q->nums[0]);
        clearenv();
        setenv("LKX_X_UID", uid, 1);
        setenv("WAYLAND_SOCKET", wayland, 1);
        if (n)
            execv(starter, argv);       /* it drops to the account itself */
        _exit(127);
    }
    for (int i = 0; i < q->nfds; i++)
        close(q->nums[i]);              /* the server's alone now */
    int got = 0;
    if (server > 0 && !sigwait(&wait_for, &got) && got == SIGUSR1)
        tell(reply, 0, 0);
    close(reply);                       /* without an answer: it failed */
    if (server > 0)
        waitpid(server, 0, 0);
    _exit(0);
}

static int start_xwayland(const struct rootlink_request *q, const int *fds, int nfds, int answer, const char *starter)
{
    int slot = free_child();
    if (slot < 0 || q->nfds < 1 || q->nfds != nfds || q->nargs < 1 ||
        q->uid < X_UID_FIRST || q->uid >= X_UID_FIRST + X_UID_COUNT)
        return -1;
    for (int i = 0; i < q->nfds; i++) {
        if (q->nums[i] < 3 || q->nums[i] >= MOVED)
            return -1;
        for (int k = 0; k < i; k++)
            if (q->nums[k] == q->nums[i])
                return -1;
    }
    pid_t pid = fork();
    if (!pid)
        xwayland_child(q, fds, answer, starter);
    if (pid < 0)
        return -1;
    children[slot].pid = pid;
    children[slot].fd = -1;
    children[slot].app = 0;
    return 0;
}

/* One request off the channel. 0, or -1 once nothing more can come. */
static int serve(int channel, const char *starter)
{
    static struct rootlink_request q;
    union { char space[CMSG_SPACE(ROOTLINK_FDS * sizeof(int))]; struct cmsghdr align; } control;
    struct iovec iov = { &q, sizeof(q) };
    struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = control.space,
                        .msg_controllen = sizeof(control.space) };
    ssize_t n = recvmsg(channel, &m, MSG_CMSG_CLOEXEC | MSG_DONTWAIT);
    if (n < 0)
        return errno == EINTR || errno == EAGAIN ? 0 : -1;
    if (!n)
        return -1;
    int fds[ROOTLINK_FDS], nfds = 0;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c))
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS)
            for (size_t i = 0; i < (c->cmsg_len - CMSG_LEN(0)) / sizeof(int); i++) {
                int fd;
                memcpy(&fd, CMSG_DATA(c) + i * sizeof(int), sizeof(fd));
                if (nfds < ROOTLINK_FDS)
                    fds[nfds++] = fd;
                else
                    close(fd);
            }
    if (n != (ssize_t)sizeof(q) || (m.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) || !nfds) {
        kprintf("a request that can't be read\n");
        goto out;
    }
    q.name[sizeof(q.name) - 1] = 0;
    q.text[sizeof(q.text) - 1] = 0;
    q.more[sizeof(q.more) - 1] = 0;
    int answer = fds[0], result = -1;
    switch (q.op) {
    case ROOT_PREPARE: {
        struct linuxuser u;
        memset(&u, 0, sizeof(u));
        result = linuxuser_prepare(q.name, &u);
        tell(answer, result, result ? 0 : &u);
        break;
    }
    case ROOT_END:
        linuxuser_end(q.name);
        tell(answer, 0, 0);
        break;
    case ROOT_END_ALL:
        linuxuser_end_all();
        tell(answer, 0, 0);
        break;
    case ROOT_RENAMED:
        q.text[31] = 0;
        linuxuser_renamed(q.name, q.text);
        tell(answer, 0, 0);
        break;
    case ROOT_REMOVED:
        linuxuser_removed(q.name, q.arg != 0);
        tell(answer, 0, 0);
        break;
    case ROOT_SPAWN:
        result = nfds == 2 ? spawn_app(&q, fds[1], answer) : -1;
        tell(answer, result, 0);
        if (result > 0)
            fds[0] = -1;                /* kept, to tell its end */
        break;
    case ROOT_KILL:
        /* Only an app it started and hasn't collected: the number is still its. */
        for (int i = 0; i < CHILDREN; i++)
            if (children[i].app && children[i].pid && children[i].pid == q.pid &&
                (q.arg == SIGTERM || q.arg == SIGKILL))
                kill(children[i].pid, q.arg);
        break;
    case ROOT_FILES:
        result = nfds == 2 ? serve_files(&q, fds[1]) : -1;
        tell(answer, result, 0);
        break;
    case ROOT_DEB:
        serve_deb(&q, answer);
        break;
    case ROOT_INSTALLING:
        tell(answer, debinstall_installing(), 0);
        break;
    case ROOT_NET:
        serve_net(answer);
        break;
    case ROOT_POWER:
        tell(answer, power(q.arg == 1), 0);
        break;
    case ROOT_BRIGHTNESS:
        tell(answer, brightness(q.arg), 0);
        break;
    case ROOT_XWAYLAND:
        /* Its answer comes from the process it starts; if none does, closing
         * the socket says so. */
        if (start_xwayland(&q, fds + 1, nfds - 1, answer, starter))
            kprintf("refused to start an X server\n");
        break;
    default:
        kprintf("unknown request %d\n", q.op);
        break;
    }
out:
    for (int i = 0; i < nfds; i++)
        if (fds[i] >= 0)
            close(fds[i]);
    return 0;
}

/* Collects what has ended, each by its number: linuxuser.c waits for its own.
 * The shell's wait status once it ends, else -1. */
static int collect(void)
{
    for (int i = 0; i < CHILDREN; i++) {
        int status;
        if (children[i].pid && waitpid(children[i].pid, &status, WNOHANG) == children[i].pid) {
            if (children[i].app) {
                tell(children[i].fd, status, 0);
                close(children[i].fd);
            }
            memset(&children[i], 0, sizeof(children[i]));
        }
    }
    int status;
    return waitpid(shell, &status, WNOHANG) == shell ? status : -1;
}

/* In the shell's process: become `user`, with the extra groups. */
static int become_shell_user(const char *user, const char *extra)
{
    struct passwd *pw = getpwnam(user);
    if (!pw || !pw->pw_uid)
        return -1;
    gid_t groups[16];
    int n = 0;
    static char names[256];
    snprintf(names, sizeof(names), "%s", extra ? extra : "");
    for (char *s = strtok(names, ","); s && n < 16; s = strtok(0, ",")) {
        struct group *g = getgrnam(s);
        if (!g || !g->gr_gid)
            return -1;
        groups[n++] = g->gr_gid;
    }
    uid_t uid = pw->pw_uid;
    gid_t gid = pw->pw_gid;
    if (setgroups((size_t)n, groups) || setresgid(gid, gid, gid) || setresuid(uid, uid, uid))
        return -1;
    if (getuid() != uid || geteuid() != uid || !setuid(0))
        return -1;
    return prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
}

static void unblock_all(void)
{
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, 0);
}

/* KD_GRAPHICS or KD_TEXT. 0, or -1. */
static int console_mode(const char *path, int mode)
{
    int fd = open(path, O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    int err = ioctl(fd, KDSETMODE, mode);
    close(fd);
    return err ? -1 : 0;
}

int main(int argc, char **argv)
{
    const char *user = 0, *groups = 0, *console = 0;
    if (argc == 3 && !strcmp(argv[1], "--text-console"))
        return console_mode(argv[2], KD_TEXT) ? 1 : 0;
    int i = 1;
    for (; i + 1 < argc && strcmp(argv[i], "--"); i += 2) {
        if (!strcmp(argv[i], "--user"))
            user = argv[i + 1];
        else if (!strcmp(argv[i], "--console"))
            console = argv[i + 1];
        else if (!strcmp(argv[i], "--groups"))
            groups = argv[i + 1];
        else
            break;
    }
    if (i + 1 >= argc || strcmp(argv[i], "--") || geteuid()) {
        fprintf(stderr, "usage (as root): lkx-root [--console TTY] [--user NAME [--groups a,b]] -- lkx-shell ...\n");
        return 2;
    }
    char **command = argv + i + 1;

    /* The X server starter is the one beside this program. */
    static char starter[512];
    ssize_t len = readlink("/proc/self/exe", starter, sizeof(starter) - 16);
    char *slash = len > 0 ? (starter[len] = 0, strrchr(starter, '/')) : 0;
    if (!slash)
        return 1;
    strcpy(slash, "/lkx-xwayland");

    unsetenv(ROOTLINK_ENV);             /* this program asks nobody */
    /* It holds signals back to read them in its loop; what it starts mustn't
     * (udhcpc couldn't be stopped). */
    pthread_atfork(0, 0, unblock_all);
    int channel[2];
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGCHLD);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGINT);
    sigprocmask(SIG_BLOCK, &mask, 0);
    int signals = signalfd(-1, &mask, SFD_CLOEXEC | SFD_NONBLOCK);
    if (signals < 0 || socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, channel))
        return 1;
    if (console && console_mode(console, KD_GRAPHICS))
        kprintf("couldn't set %s to graphics\n", console);
    pid_t self = getpid();
    shell = fork();
    if (!shell) {
        close(channel[0]);
        close(signals);
        sigprocmask(SIG_UNBLOCK, &mask, 0);
        char number[16];
        int fd = channel[1];
        fcntl(fd, F_SETFD, 0);          /* the shell, and its X starter, keep it */
        snprintf(number, sizeof(number), "%d", fd);
        if (setenv(ROOTLINK_ENV, number, 1) || (user && become_shell_user(user, groups)))
            _exit(126);
        /* If this program dies, so does the shell: it would be left holding the
         * screen with nobody to ask. (Set after the change of user, which
         * clears it.) */
        if (prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() != self)
            _exit(126);
        execv(command[0], command);
        _exit(127);
    }
    close(channel[1]);
    if (shell < 0)
        return 1;
    kprintf("the shell runs as %s\n", user ? user : "root");
    net_init();                         /* only where the network is LiteKern X's (LKX_NETWORK) */

    int stopping = 0;                   /* asked to stop (systemd): not a failure */
    struct pollfd p[2] = { { signals, POLLIN, 0 }, { channel[0], POLLIN, 0 } };
    for (;;) {
        debinstall_poll();              /* the checking's next step, the installing's end */
        net_poll();
        if (poll(p, 2, debinstall_installing() ? 250 : 100) < 0 && errno != EINTR)
            break;
        struct signalfd_siginfo s;
        while (read(signals, &s, sizeof(s)) == (ssize_t)sizeof(s))
            if (s.ssi_signo == SIGTERM || s.ssi_signo == SIGINT) {
                stopping = 1;
                kill(shell, SIGTERM);
            }
        if (p[1].revents && serve(channel[0], starter))
            p[1].fd = -1;               /* the shell closed it: wait for its end */
        int status = collect();
        if (status >= 0) {
            /* An installation isn't cut off: it's waited for. */
            while (debinstall_installing()) {
                usleep(250000);
                debinstall_poll();
            }
            linuxuser_end_all();        /* nothing of a gone shell's carries on */
            if (console)
                console_mode(console, KD_TEXT);
            return stopping ? 0 : WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
        }
    }
    kill(shell, SIGKILL);
    return 1;
}
