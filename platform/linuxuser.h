/* LiteKern X on Debian — the Linux account behind each LiteKern user
 * (docs/DEBIAN-PLAN.md, stage 3; built with WAYLAND=1). The shell runs as
 * root, but an ordinary Linux app must not: it runs as an account of its
 * LiteKern user's own, with a private home folder, so it can't change the
 * system, read the disk image (every user's files and password hashes) or
 * look into another user's folder.
 *
 * The accounts are "lkx1", "lkx2"..., with user IDs from 2000000000 (above
 * what Debian and systemd give out), password locked, homes in
 * /var/lib/lkx/home. Which LiteKern user has which is kept by Debian, in
 * /var/lib/lkx/users, a line "<uid> <name>" each. An ID is never used
 * twice: a removed user's line stays, without the name. */
#ifndef LKX_LINUXUSER_H
#define LKX_LINUXUSER_H

#include <stdint.h>

struct linuxuser {
    uint32_t uid;                       /* its group has the same number */
    char account[24];
    char home[64];
    char runtime[64];                   /* XDG_RUNTIME_DIR: only theirs */
};

/* The account of LiteKern user `name`, made if there's none yet, with its
 * folders. 0, or -1 with the reason in the log: then no app may start. */
int linuxuser_prepare(const char *name, struct linuxuser *out);

/* In a new process: become that account, for good. 0, or -1: then it must
 * exit without running anything. */
int linuxuser_become(const struct linuxuser *u);

/* Stop everything `name`'s account is running (they're logging out). */
void linuxuser_end(const char *name);
/* The same for every account: at boot, for what a crash left, and at exit. */
void linuxuser_end_all(void);

/* LiteKern X renamed or removed a user: the account follows. Without
 * delete_files its home stays, for root alone. */
void linuxuser_renamed(const char *old_name, const char *new_name);
void linuxuser_removed(const char *name, int delete_files);

#endif
