/* LiteKern X on Debian — see platform/applaunch.h. */
#ifdef LKX_WAYLAND

#define _GNU_SOURCE
#include "platform/applaunch.h"
#include "platform/desktopapps.h"

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void applaunch_exec(const char *command, int fd, const struct linuxuser *as, const char *display)
{
    if (fd == 3)
        fcntl(fd, F_SETFD, 0);          /* dup2 onto itself wouldn't clear CLOEXEC */
    else if (dup2(fd, 3) != 3)
        _exit(126);
    /* The caller's own input and output may be root's console or its log. */
    int null = open("/dev/null", O_RDWR);
    if (null < 0)
        _exit(126);
    dup2(null, 0), dup2(null, 1), dup2(null, 2);
    /* Nothing else stays open: the shell holds the disk (everyone's files and
     * password hashes) and the screen. */
    for (long n = 4, max = sysconf(_SC_OPEN_MAX); n < max; n++)
        close((int)n);
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, 0);
    for (int s = 1; s < 32; s++)
        signal(s, SIG_DFL);             /* ignored ones would stay ignored */
    if (linuxuser_become(as) || (chdir(as->home) && chdir("/")))
        _exit(126);
    /* An environment of its own: nothing the caller was started with. */
    clearenv();
    setenv("WAYLAND_SOCKET", "3", 1);
    setenv("HOME", as->home, 1);
    setenv("USER", as->account, 1);
    setenv("LOGNAME", as->account, 1);
    setenv("SHELL", "/bin/bash", 1);
    setenv("PATH", "/usr/local/bin:/usr/bin:/bin:/usr/local/games:/usr/games", 1);
    setenv("LANG", "C.UTF-8", 1);       /* a terminal needs UTF-8 */
    setenv("XDG_RUNTIME_DIR", as->runtime, 1);
    setenv("GDK_BACKEND", "wayland,x11", 1);   /* X11 only if it can't do Wayland */
    if (display && *display)
        setenv("DISPLAY", display, 1);
    setenv("NO_AT_BRIDGE", "1", 1);     /* no accessibility service to look for */
    /* The program and its options (no shell): each word ended by DESKTOPAPPS_END,
     * so that one may hold a space (platform/desktopapps.h), or else split at
     * spaces. */
    const char *between = strchr(command, DESKTOPAPPS_END) ? (const char[]){ DESKTOPAPPS_END, 0 } : " ";
    static char words[1024];
    char *argv[16];
    int n = 0;
    snprintf(words, sizeof(words), "%s", command);
    for (char *s = strtok(words, between); s && n < 15; s = strtok(0, between))
        argv[n++] = s;
    argv[n] = 0;
    if (n)
        execv(argv[0], argv);
    _exit(127);
}

#endif
