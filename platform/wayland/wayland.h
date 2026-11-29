/* LiteKern X on Debian — ordinary Linux (Wayland) apps in LiteKern windows
 * (docs/DEBIAN-PLAN.md, stage 2; built with WAYLAND=1). platform/lkx.c runs
 * them like its own apps: it starts one for a window, gives it turns, and
 * ends it as it ends the others. Only plain types here: wayland.c is built
 * with Debian's 32-bit time_t, the rest of the shell with 64 bits. */
#ifndef LKX_WAYLAND_H
#define LKX_WAYLAND_H

#include "kernel/wm.h"
#include "platform/linuxuser.h"

struct wlapp;

/* Start `command` (a program's full path, then any options, split at
 * spaces, or each word ended by 0x1f: platform/desktopapps.h) as an app
 * drawing into `w`, over a Wayland connection of its own, as the Linux
 * account `as` (never as the shell's
 * own). Its process ID in *pid; NULL if it couldn't. */
struct wlapp *wlapp_start(struct wm_window *w, const char *command, const struct linuxuser *as, int *pid);

/* Everyone's messages: taken and answered. */
void wlapp_dispatch(void);
/* Readable when wlapp_dispatch() has work (-1: no app yet). */
int wlapp_fd(void);

/* One app's turn: its window's events become its input. 1 once its process
 * has exited (not yet waited for): then wlapp_free(). */
int wlapp_turn(struct wlapp *a);
/* Its main window now. It starts as the one given to wlapp_start(); if the
 * app closes that one and keeps another, that other takes its place. */
struct wm_window *wlapp_window(const struct wlapp *a);
/* How long until it needs another turn, input aside (ms). */
int wlapp_due_ms(const struct wlapp *a);
void wlapp_free(struct wlapp *a);

#endif
