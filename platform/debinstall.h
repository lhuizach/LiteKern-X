/* LiteKern X on Debian — installing a .deb from the user's Linux files
 * (docs/DEBIAN-PLAN.md, stage 3, part 7; built with WAYLAND=1). Every rule is
 * enforced here, in the shell: Files only shows what it says and passes on
 * the password. */
#ifndef LKX_DEBINSTALL_H
#define LKX_DEBINSTALL_H

#include "kernel/kern86_abi.h"

/* SYS_DEB (kernel/sys_app.c): d->op says what; the state comes back in *d.
 * The password in it is wiped. 0, or a negative error with d->message. */
int debinstall_call(struct k86_deb *d);
/* The same, in lkx-root, for the user the shell names. */
int debinstall_serve(const char *name, int admin, struct k86_deb *d);

/* Call often: moves a check or an installation along. */
void debinstall_poll(void);

/* 1 while packages are being installed: the computer mustn't go off. */
int debinstall_installing(void);

#endif
