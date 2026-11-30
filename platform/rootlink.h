/* LiteKern X on Debian — what the shell asks of lkx-root (platform/root/), the
 * small root program that does what an unprivileged shell can't
 * (docs/DEBIAN-PLAN.md, "Taking the shell off root"). Built with WAYLAND=1.
 *
 * lkx-root starts the shell holding one end of a socket, named by
 * LKX_ROOT_FD. Each request is one message on it, carrying a socket of its own
 * for the answers, and any other open files it needs: so the shell and what it
 * starts (lkx-xwayland) can ask at once without hearing each other's answers.
 * Without LKX_ROOT_FD the shell is root and does all this itself. */
#ifndef LKX_ROOTLINK_H
#define LKX_ROOTLINK_H

#include <signal.h>
#include <stdint.h>
#include <sys/types.h>

#include "kernel/kern86_abi.h"
#include "platform/linuxuser.h"

#define ROOTLINK_ENV    "LKX_ROOT_FD"
#define ROOTLINK_FDS    12              /* open files a message can carry, the answer socket included */

enum rootlink_op {
    ROOT_PREPARE = 1,   /* name: that user's account, made if needed */
    ROOT_END,           /* name: stop all their account runs */
    ROOT_END_ALL,
    ROOT_RENAMED,       /* name -> text */
    ROOT_REMOVED,       /* name; arg: delete the files too */
    ROOT_SPAWN,         /* name, text: the app's command, more: DISPLAY or ""; +1 file: its Wayland connection.
                         * Answered with its process ID, and later on the same socket with its wait status */
    ROOT_KILL,          /* pid, arg: SIGTERM or SIGKILL, to an app ROOT_SPAWN started (no answer) */
    ROOT_FILES,         /* name, arg: enum rootlink_files, text: folder, more: file, len; +1 file: where to write */
    ROOT_DEB,           /* name, arg: they're an admin. On the answer socket, before the request is
                         * sent: a struct k86_deb (platform/debinstall.h). Answered with a
                         * struct rootlink_deb_answer */
    ROOT_INSTALLING,    /* answered 1 while an installation runs */
    ROOT_XWAYLAND,      /* uid, text: the arguments, each ended by '\0', nargs of them;
                         * +nfds files, to be at the numbers in nums[]. nums[0]: the Wayland connection.
                         * Answered once when the server is ready */
};

enum rootlink_files { ROOT_FILES_LIST, ROOT_FILES_READ };

struct rootlink_request {
    int32_t op, arg, pid, nargs, nfds;
    uint32_t uid, len;
    int32_t nums[ROOTLINK_FDS - 1];
    char name[32];                      /* a LiteKern user's */
    char text[1024];
    char more[256];
};

struct rootlink_answer {
    int32_t result;                     /* 0, a process ID, a wait status; -1: refused or failed */
    struct linuxuser user;              /* ROOT_PREPARE */
};

struct rootlink_deb_answer {
    int32_t result;                     /* 0 or -errno */
    struct k86_deb deb;
};

/* The shell's side. */
int rootlink_active(void);              /* there is an lkx-root to ask */
/* Ask and wait for the answer: 0 with *a filled in, -1 if none came. `fds`:
 * the files to send along. If keep isn't NULL the answer socket stays open
 * and is returned in it. */
int rootlink_ask(const struct rootlink_request *q, const int *fds, int nfds, struct rootlink_answer *a, int *keep);

/* SYS_DEB, done by lkx-root: *d goes there and comes back. 0 or -errno. */
int rootlink_deb(const char *name, int admin, struct k86_deb *d);
int rootlink_installing(void);

/* A Linux app, started by lkx-root or (without one) by this process: these
 * work for both. */
int rootlink_spawn(const char *name, const char *command, const char *display, int wayland_fd);  /* its pid, or -1 */
void linuxapp_kill(pid_t pid, int sig);
int linuxapp_exited(pid_t pid);         /* 1 if it has, without taking its status */
pid_t linuxapp_wait(pid_t pid, int *status);    /* as waitpid(pid, status, 0) */
void rootlink_close_in_child(void);     /* a program of the shell's own mustn't keep the socket */

#endif
