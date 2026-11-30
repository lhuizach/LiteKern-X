/* LiteKern X on Debian — the Linux account behind each LiteKern user (see
 * platform/linuxuser.h). */
#ifdef LKX_WAYLAND

#define _GNU_SOURCE                     /* setresuid, setgroups */
#include "platform/linuxuser.h"
#include "platform/rootlink.h"
#include "kernel/printk.h"

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define UID_FIRST 2000000000u
#define UID_COUNT 1000u                 /* more than a machine's users will ever be */
#define NAME_MAX_ 32                    /* longer than a LiteKern name (kernel/users.h) */

#define DIR_STATE    "/var/lib/lkx"
#define DIR_HOMES    DIR_STATE "/home"
#define FILE_IDS     DIR_STATE "/users"
#define DIR_RUNTIME  "/run/lkx"

struct id {
    uint32_t uid;
    char name[NAME_MAX_];               /* "": a removed user's, never given again */
};

static struct id ids[UID_COUNT];
static int nids;

/* --- the list ------------------------------------------------------------------------------------- */

/* 0 with the list read (empty if there's none yet), -1 if it can't be
 * trusted: better no app than a wrong account. */
static int load(void)
{
    nids = 0;
    FILE *f = fopen(FILE_IDS, "r");
    if (!f)
        return errno == ENOENT ? 0 : -1;
    char line[128];
    int bad = 0;
    while (!bad && fgets(line, sizeof(line), f)) {
        char *end;
        unsigned long uid = strtoul(line, &end, 10);
        line[strcspn(line, "\n")] = 0;
        bad = uid < UID_FIRST || uid >= UID_FIRST + UID_COUNT || *end != ' ' || strlen(end + 1) >= NAME_MAX_ ||
              nids == (int)UID_COUNT;
        if (!bad) {
            ids[nids].uid = (uint32_t)uid;
            strcpy(ids[nids++].name, end + 1);
        }
    }
    bad |= ferror(f);
    fclose(f);
    if (bad)
        kprintf("linux users: %s is damaged\n", FILE_IDS);
    return bad ? -1 : 0;
}

static int save(void)
{
    FILE *f = fopen(FILE_IDS ".new", "w");
    if (!f)
        return -1;
    for (int i = 0; i < nids; i++)
        fprintf(f, "%u %s\n", ids[i].uid, ids[i].name);
    int bad = fflush(f) || fsync(fileno(f));
    bad |= fclose(f) != 0;
    return bad || rename(FILE_IDS ".new", FILE_IDS) ? -1 : 0;
}

static struct id *find(const char *name)
{
    for (int i = 0; *name && i < nids; i++)
        if (!strcmp(ids[i].name, name))
            return &ids[i];
    return 0;
}

static void describe(uint32_t uid, struct linuxuser *u)
{
    u->uid = uid;
    snprintf(u->account, sizeof(u->account), "lkx%u", uid - UID_FIRST + 1);
    snprintf(u->home, sizeof(u->home), "%s/%s", DIR_HOMES, u->account);
    snprintf(u->runtime, sizeof(u->runtime), "%s/%s", DIR_RUNTIME, u->account);
}

/* --- Debian's tools ------------------------------------------------------------------------------- */

static int tool(char *const argv[])
{
    pid_t pid = fork();
    if (!pid) {
        int null = open("/dev/null", O_RDWR);
        dup2(null, 0), dup2(null, 1), dup2(null, 2);
        for (long n = 3, max = sysconf(_SC_OPEN_MAX); n < max; n++)
            close((int)n);
        char *env[] = { "PATH=/usr/sbin:/usr/bin:/sbin:/bin", "LANG=C", 0 };
        execve(argv[0], argv, env);
        _exit(127);
    }
    int status = 0;
    if (pid < 0 || waitpid(pid, &status, 0) != pid)
        return -1;
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    if (code)
        kprintf("linux users: %s failed (%d)\n", argv[0], code);
    return code ? -1 : 0;
}

/* A folder in one that only root can write to, so nobody can swap it for a
 * link under us. */
static int folder(const char *path, uint32_t owner, mode_t mode)
{
    if (mkdir(path, mode) && errno != EEXIST)
        return -1;
    struct stat st;
    if (lstat(path, &st) || !S_ISDIR(st.st_mode))
        return -1;
    return lchown(path, owner, owner) || chmod(path, mode) ? -1 : 0;
}

/* --- asked of lkx-root, by a shell that isn't root (platform/rootlink.h) -------------------------- */

static int asked(int op, const char *name, const char *text, int arg, struct linuxuser *out)
{
    struct rootlink_request q = { .op = op, .arg = arg };
    if (strlen(name) >= sizeof(q.name) || (text && strlen(text) >= sizeof(q.text)))
        return -1;
    strcpy(q.name, name);
    if (text)
        strcpy(q.text, text);
    struct rootlink_answer a;
    if (rootlink_ask(&q, 0, 0, &a, 0) || a.result)
        return -1;
    if (out)
        *out = a.user;
    return 0;
}

/* --- for the apps --------------------------------------------------------------------------------- */

int linuxuser_prepare(const char *name, struct linuxuser *out)
{
    if (rootlink_active())
        return asked(ROOT_PREPARE, name, 0, 0, out);
    if (geteuid()) {
        kprintf("linux users: the shell isn't root, so it can't switch to a user's account\n");
        return -1;
    }
    if (!*name || strlen(name) >= NAME_MAX_ || strchr(name, '\n'))
        return -1;
    if (folder(DIR_STATE, 0, 0755) || folder(DIR_HOMES, 0, 0755) || folder(DIR_RUNTIME, 0, 0755)) {
        kprintf("linux users: couldn't make the folders\n");
        return -1;
    }
    if (load())
        return -1;
    struct id *id = find(name);
    if (!id) {
        uint32_t uid = UID_FIRST;
        for (int i = 0; i < nids; i++)
            if (ids[i].uid >= uid)
                uid = ids[i].uid + 1;
        if (uid >= UID_FIRST + UID_COUNT || nids == (int)UID_COUNT)
            return -1;
        id = &ids[nids++];
        id->uid = uid;
        strcpy(id->name, name);
        /* Written down before the account exists: if the rest fails, the next
         * try finishes the job, and the ID is never someone else's. */
        if (save()) {
            kprintf("linux users: couldn't save %s\n", FILE_IDS);
            return -1;
        }
    }
    describe(id->uid, out);
    struct passwd *pw = getpwnam(out->account);
    if (!pw) {
        char number[16];
        snprintf(number, sizeof(number), "%u", out->uid);
        char *group[] = { "/usr/sbin/groupadd", "--gid", number, out->account, 0 };
        if (!getgrnam(out->account) && tool(group))
            return -1;
        /* No password is set, so it's locked: nobody logs in with it. */
        char *user[] = { "/usr/sbin/useradd", "--uid", number, "--gid", number, "--no-log-init",
                         "--create-home", "--home-dir", out->home, "--shell", "/bin/bash",
                         "--comment", "LiteKern X user", out->account, 0 };
        if (tool(user))
            return -1;
        pw = getpwnam(out->account);
        kprintf("linux users: made %s for %s\n", out->account, name);
    }
    if (!pw || pw->pw_uid != out->uid || pw->pw_gid != out->uid || strcmp(pw->pw_dir, out->home)) {
        kprintf("linux users: the account %s isn't as LiteKern X made it\n", out->account);
        return -1;
    }
    if (folder(out->home, out->uid, 0700) || folder(out->runtime, out->uid, 0700)) {
        kprintf("linux users: couldn't make %s's folders\n", out->account);
        return -1;
    }
    return 0;
}

static int drop(uint32_t uid)
{
    if (uid < UID_FIRST || uid >= UID_FIRST + UID_COUNT)
        return -1;
    if (setgroups(0, 0) || setresgid(uid, uid, uid) || setresuid(uid, uid, uid))
        return -1;
    /* Sure of it: not root, and no way back. */
    return getuid() == uid && geteuid() == uid && getgid() == uid && getegid() == uid && setuid(0) ? 0 : -1;
}

int linuxuser_become(const struct linuxuser *u)
{
    setsid();                           /* no console of the shell's to type into */
    if (drop(u->uid))
        return -1;
    umask(077);                         /* what it makes, even in /tmp, is private */
    return prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);      /* su and the like give nothing */
}

/* --- stopping ------------------------------------------------------------------------------------- */

/* From a process that has become the account, kill(-1) reaches all it runs,
 * background programs too, and nothing else. */
static void end_uid(uint32_t uid)
{
    pid_t pid = fork();
    if (!pid) {
        if (drop(uid))                  /* kill(-1) as root would stop the whole system */
            _exit(1);
        kill(-1, SIGKILL);              /* all but this one */
        _exit(0);
    }
    int status = 0;
    if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status))
        kprintf("linux users: couldn't stop the programs of user %u\n", uid);
}

void linuxuser_end(const char *name)
{
    if (rootlink_active()) {
        asked(ROOT_END, name, 0, 0, 0);
        return;
    }
    if (geteuid() || load())
        return;
    struct id *id = find(name);
    if (id)
        end_uid(id->uid);
}

void linuxuser_end_all(void)
{
    if (rootlink_active()) {
        asked(ROOT_END_ALL, "", 0, 0, 0);
        return;
    }
    if (geteuid() || load())
        return;
    for (int i = 0; i < nids; i++)
        end_uid(ids[i].uid);
}

/* --- LiteKern X's changes ------------------------------------------------------------------------- */

void linuxuser_renamed(const char *old_name, const char *new_name)
{
    if (rootlink_active()) {
        asked(ROOT_RENAMED, old_name, new_name, 0, 0);
        return;
    }
    if (geteuid() || load())
        return;
    struct id *id = find(old_name);
    if (!id || strlen(new_name) >= NAME_MAX_)
        return;
    struct id *left = find(new_name);   /* a stale line: not theirs to keep */
    if (left && left != id)
        left->name[0] = 0;
    strcpy(id->name, new_name);
    if (save())
        kprintf("linux users: couldn't save %s\n", FILE_IDS);
}

void linuxuser_removed(const char *name, int delete_files)
{
    if (rootlink_active()) {
        asked(ROOT_REMOVED, name, 0, delete_files, 0);
        return;
    }
    if (geteuid() || load())
        return;
    struct id *id = find(name);
    if (!id)
        return;
    struct linuxuser u;
    describe(id->uid, &u);
    end_uid(u.uid);
    id->name[0] = 0;
    if (save()) {
        kprintf("linux users: couldn't save %s\n", FILE_IDS);
        return;
    }
    if (!delete_files && lchown(u.home, 0, 0) && errno != ENOENT)
        kprintf("linux users: couldn't keep %s for root alone\n", u.home);
    if (getpwnam(u.account)) {
        char *remove_all[] = { "/usr/sbin/userdel", "--remove", u.account, 0 };
        char *keep_home[] = { "/usr/sbin/userdel", u.account, 0 };
        if (!tool(delete_files ? remove_all : keep_home))
            kprintf("linux users: removed %s%s\n", u.account, delete_files ? " and its folder" : "");
    }
}

#endif
