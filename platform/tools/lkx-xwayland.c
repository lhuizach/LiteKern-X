/* LiteKern X on Debian — what wlroots starts instead of Xwayland
 * (WLR_XWAYLAND; platform/wayland/xwindows.inc).
 *
 * The shell is root, and wlroots would start the X server as root too: a
 * large program that listens to every X app. So it starts this, which closes
 * all of the shell's that Xwayland isn't being handed (the disk image above
 * all), becomes the logged-in user's Linux account (LKX_X_UID), and only
 * then runs the real one. If anything is amiss, nothing is run. */
#define _GNU_SOURCE
#include "platform/rootlink.h"

#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <unistd.h>

#define UID_FIRST 2000000000u       /* platform/linuxuser.c's accounts */
#define UID_COUNT 1000u
#define KEPT 16

void kprintf(const char *fmt, ...)      /* rootlink.c's: this has nowhere to log */
{
    (void)fmt;
}

/* A shell that isn't root can't become the account: lkx-root runs this program
 * again, as root, with the same files at the same numbers. It answers once the
 * server is ready, and then wlroots' waiting process gets its signal. */
static int ask_root(unsigned long uid, int argc, char **argv, const int *keep, int nkeep)
{
    struct rootlink_request q = { .op = ROOT_XWAYLAND, .uid = (uint32_t)uid };
    int fds[ROOTLINK_FDS];
    for (int k = 0; k < nkeep; k++) {
        int seen = 0;
        for (int i = 0; i < q.nfds && !seen; i++)
            seen = q.nums[i] == keep[k];
        if (seen)
            continue;
        if (q.nfds == ROOTLINK_FDS - 1)
            return 126;
        fds[q.nfds] = keep[k];
        q.nums[q.nfds++] = keep[k];
    }
    size_t used = 0;
    for (int i = 0; i < argc; i++) {
        size_t n = strlen(argv[i]) + 1;
        if (used + n >= sizeof(q.text))
            return 126;
        memcpy(q.text + used, argv[i], n);
        used += n;
        q.nargs++;
    }
    struct rootlink_answer a;
    int answer;
    if (rootlink_ask(&q, fds, q.nfds, &a, &answer))
        return 126;                     /* it ended before it was ready */
    for (int k = 0; k < nkeep; k++)
        close(keep[k]);                 /* the server's alone now */
    if (a.result)
        return 126;
    kill(getppid(), SIGUSR1);
    return 0;
}

int main(int argc, char **argv)
{
    const char *id = getenv("LKX_X_UID"), *wayland = getenv("WAYLAND_SOCKET");
    unsigned long uid = id ? strtoul(id, 0, 10) : 0;
    if (argc < 1 || !wayland || uid < UID_FIRST || uid >= UID_FIRST + UID_COUNT)
        return 126;
    struct passwd *pw = getpwuid((uid_t)uid);
    if (!pw)
        return 126;

    /* The descriptors wlroots names for the server; no others stay. */
    int keep[KEPT], nkeep = 0;
    keep[nkeep++] = atoi(wayland);
    for (int i = 1; i + 1 < argc && nkeep < KEPT; i++)
        if (!strcmp(argv[i], "-listenfd") || !strcmp(argv[i], "-listen") || !strcmp(argv[i], "-wm") ||
            !strcmp(argv[i], "-displayfd") || !strcmp(argv[i], "-initfd"))
            if (argv[i + 1][0] >= '0' && argv[i + 1][0] <= '9')
                keep[nkeep++] = atoi(argv[i + 1]);
    if (geteuid() && rootlink_active())
        return ask_root(uid, argc, argv, keep, nkeep);
    long top = sysconf(_SC_OPEN_MAX);
    for (int fd = 3; fd < (top > 0 && top < 4096 ? top : 4096); fd++) {
        int wanted = 0;
        for (int k = 0; k < nkeep && !wanted; k++)
            wanted = keep[k] == fd;
        if (!wanted)
            close(fd);
    }
    int null = open("/dev/null", O_RDWR);
    if (null < 0 || dup2(null, 0) < 0 || dup2(null, 1) < 0 || dup2(null, 2) < 0)
        return 126;

    /* wlroots waits for SIGUSR1, which the server would send its parent when
     * ready. As this account it may not signal a root process, so it's asked
     * to write on a pipe instead (-displayfd). This stays as its parent until
     * that line comes, with nothing else open, and sends the signal itself. */
    int ready[2];
    if (pipe(ready))
        return 126;
    pid_t server = fork();
    if (server < 0)
        return 126;
    if (server) {
        close(ready[1]);
        for (int k = 0; k < nkeep; k++)
            close(keep[k]);
        char line;
        if (read(ready[0], &line, 1) != 1)
            return 126;                     /* it ended before it was ready */
        kill(getppid(), SIGUSR1);
        char rest[32];                      /* the rest of what it writes */
        while (read(ready[0], rest, sizeof(rest)) > 0)
            ;
        return 0;
    }
    close(ready[0]);
    signal(SIGUSR1, SIG_DFL);
    /* The same options, and where to say it's ready. */
    char *args[80], number[16];
    int n = 0;
    for (; n < argc && n < 76; n++)
        args[n] = argv[n];
    snprintf(number, sizeof(number), "%d", ready[1]);
    args[n++] = "-displayfd";
    args[n++] = number;
    args[n] = 0;

    gid_t gid = (gid_t)uid;
    if (setgroups(0, 0) || setresgid(gid, gid, gid) || setresuid((uid_t)uid, (uid_t)uid, (uid_t)uid) ||
        getuid() != uid || geteuid() != uid || getgid() != gid || !setuid(0) ||
        prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0))
        return 126;
    umask(077);

    char socket_[16], home[256], runtime[64];
    snprintf(socket_, sizeof(socket_), "%d", atoi(wayland));
    snprintf(home, sizeof(home), "%s", pw->pw_dir);
    snprintf(runtime, sizeof(runtime), "/run/lkx/%s", pw->pw_name);
    clearenv();
    setenv("WAYLAND_SOCKET", socket_, 1);
    setenv("HOME", home, 1);
    setenv("XDG_RUNTIME_DIR", runtime, 1);
    setenv("PATH", "/usr/bin:/bin", 1);
    if (chdir(home) && chdir("/"))
        return 126;
    execv("/usr/bin/Xwayland", args);
    return 127;
}
