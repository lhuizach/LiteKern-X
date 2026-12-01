/* LiteConnekt — the shell's side (docs/LITECONNEKT-PLAN.md; built with
 * CONNEKT=1). The shell decides what's allowed and keeps who is paired, on
 * LiteKern X's disk (/LiteKern/connekt.txt). lkx-connektd, a program under
 * another account, does the networking and talks to the shell over a local
 * socket (connekt/local.h).
 *
 *   LKX_CONNEKT_SOCKET   where to listen for it. Without it LiteConnekt is
 *                        unavailable.
 *   LKX_CONNEKT_USER     the account lkx-connektd runs as: only it (or the
 *                        shell's own account) is answered
 *   LKX_CONNEKT_NAME     this computer's name to others ("LiteKern X") */
#ifndef LKX_CONNEKTHOST_H
#define LKX_CONNEKTHOST_H

#include "kernel/kern86_abi.h"

struct pollfd;

/* After settings_load(). */
void connekthost_init(void);
/* From the loop: hear lkx-connektd and tell it what has changed. */
void connekthost_poll(void);
/* Its sockets, to wake for (at most 2). Returns how many. */
int connekthost_fds(struct pollfd *out, int max);
/* SYS_CONNEKT; `caller`: the app asking (kernel/apps.h). 0 or a negative
 * errno. */
int connekthost_call(struct k86_connekt *c, const void *caller);

#endif
