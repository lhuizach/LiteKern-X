/* LiteKern X — the shell: what shows after boot (Phase 2; windows and the
 * new dock in Phase 3 §6).
 *
 *   - the top bar, always: Home (shows the desktop: minimises every window)
 *     and the focused app's name on the left, the day, date and time in the
 *     middle, a power menu (Restart; Shut Down, through ACPI: kernel/acpi.h) on
 *     the right
 *   - the wallpaper, with the apps' windows floating over it (kernel/wm.h)
 *   - the dock: the favourite apps (pinned), then a line and any other app
 *     that's open, then Show Apps (the app menu: a grid of every app). A dot
 *     under an app says it's open: grey when minimised, white when on screen,
 *     a long pill for the focused one. While a maximised window is in front
 *     the dock hides; pushing the pointer against the bottom edge brings it
 *     back until the pointer leaves it.
 *
 * Everything moves on springs, so it overshoots a little and settles: the
 * dock's icons sliding and popping in and out, its dots, the dock rising.
 * Windows grow out of the icon that opened them, shrink into the dock when
 * minimised and back out when restored, and fade away when closed.
 *
 * The shell is also the compositor: shell_damage() marks part of the screen
 * changed and shell_flush() redraws those parts from the bottom up
 * (wallpaper, windows, dock, top bar, menus) and shows them. */
#ifndef LKX_DESKTOP_H
#define LKX_DESKTOP_H

#include <stdint.h>
#include "kernel/gfx.h"
#include "kernel/input.h"

struct app;
struct wm_window;

/* After boot: the apps, the clock and the wallpaper, then the desktop. */
void desktop_start(void);

#ifdef LKX_CONNEKT
/* Open the app whose program is `program`, or bring it to the front: for a
 * question the user must answer (LiteConnekt: a file is offered). */
void desktop_show_app(const char *program);
#endif

/* 1 once desktop_start() has finished. */
int desktop_started(void);

/* Something else owns the whole screen (the screen saver, 1): the shell
 * stops drawing, keeping track of what changed. 0 hands the screen back:
 * everything is redrawn, the pointer included. */
void desktop_cover(int on);
/* Uncover, and compose the whole desktop into the screen's back buffer
 * without showing it (the lock screen's unlock animation reveals it). */
void desktop_render_quiet(void);
/* Log out: every window asked to close, its app given up to 3 s to end
 * (and save). Returns how many windows are still open. */
int desktop_log_out(void);

/* The theme or wallpaper changed: redraw everything. */
void desktop_refresh(void);

/* Pointer input, every packet: the shell's (top bar, menus, dock, app menu)
 * or passed on to the windows. */
void desktop_input_mouse(int x, int y, uint8_t buttons);
/* The wheel (kernel/input.h's mouse_event.wheel): to the window under the pointer. */
void desktop_input_scroll(int x, int y, int notches);

/* Keys the shell takes (Esc closes the power menu or the app menu). 1 if
 * taken. */
int desktop_input_key(const struct key_event *k);

/* Call often: the clock (once a second, rtc0's tick) and the dock's
 * animations. */
void desktop_tick(void);
/* 1 while something is animating: the input loop mustn't sleep. */
int desktop_busy(void);

/* Hand the kernel apps' window events (Log's) to them; a window no app owns
 * (the self-tests open one) has its events logged. */
void desktop_handle_events(void);

/* A ring 3 app ended (kernel/lkx.c): its window closes. */
void desktop_app_ended(const struct app *a, struct wm_window *w);

/* One window of a running app closed (a Linux app can have several). If it
 * was the one the dock opens and brings back, `next` takes that place. */
void desktop_window_gone(struct wm_window *w, struct wm_window *next);

#ifdef LKX_WAYLAND
/* Linux apps' menus and tooltips (platform/wayland/): pictures above
 * everything but the pointer, never over the lock screen. */
#define SHELL_POPUPS 8
struct shell_popup {
    struct gfx_rect r;              /* on the screen */
    const uint32_t *argb;           /* r.w x r.h, alpha not multiplied in */
};
/* The ones there are now, bottom first. The pictures must stay until the next
 * call. */
void shell_popups_set(const struct shell_popup *list, int n);

/* `input` gets each pointer packet (notches: the wheel) before the shell and
 * the windows do; 1 means it took it. Not while a window is being dragged or
 * pressed. */
void shell_popup_input(int (*input)(int x, int y, uint8_t buttons, int notches));
#endif

#endif
