/* LiteKern X on Debian — the install password lkx-root checks by itself
 * (docs/DEBIAN-PLAN.md, "Taking the shell off root"). An unprivileged shell
 * writes the disk LiteKern X's users are on, so lkx-root can't believe their
 * passwords: it keeps this record, which only root can read or change. */
#ifndef LKX_ROOTPASS_H
#define LKX_ROOTPASS_H

#define ROOTPASS_MIN 6                  /* characters, when it's chosen */

/* 1 if one has been chosen, 0 if not, -1 if the record can't be trusted: then
 * nothing may be installed, and no new one chosen. `dir` must be root's alone. */
int rootpass_state(const char *dir);
/* Chooses it, only if there's none yet. 0, or -1. */
int rootpass_set(const char *dir, const char *password);
/* 1 if `password` is it. */
int rootpass_check(const char *dir, const char *password);

#endif
