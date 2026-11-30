/* LiteKern X on Debian — turning a new process into a Linux app: used by the
 * shell when it is root, and by lkx-root (platform/root/). */
#ifndef LKX_APPLAUNCH_H
#define LKX_APPLAUNCH_H

#include "platform/linuxuser.h"

/* In a new process: becomes the account `as` and runs `command` (words ended by
 * DESKTOPAPPS_END, or split at spaces) with `wayland_fd` as its Wayland
 * connection and `display` (or NULL) as DISPLAY. Never returns. */
void applaunch_exec(const char *command, int wayland_fd, const struct linuxuser *as, const char *display);

#endif
