/* LiteKern X — the apps on the desktop (Phase 2).
 *
 * KERN86 apps from the ramdisk (kernel/lkx.h: ring 3 programs, described by
 * their kerns.json), then Log, which stays in the kernel: it shows the
 * kernel's own log. */
#ifndef LKX_APPS_H
#define LKX_APPS_H

#include "kernel/input.h"
#include "kernel/wm.h"

struct app {
    const char *name;       /* under its icon, and the window title */
    const char *icon;       /* an assets/icons.json name */
    void (*open)(struct wm_window *w);  /* after its window opened: draw the content */
    void (*event)(struct wm_window *w, const struct wm_event *ev);  /* NULL: only logged */
    void (*close)(struct wm_window *w); /* before the window closes; may be NULL */
    const char *lkx;        /* a ring 3 app: its program in the ramdisk (then the
                             * hooks above are unused) */
    int width, height;      /* its window when it opens (0: a default) */
    int min_width, min_height;  /* the smallest it may be made (0: kernel/wm.h's) */
    int pinned;             /* a favourite: always in the dock (kerns.json "pinned") */
};

#ifdef LKX_WAYLAND
#define APPS_MAX 32     /* Debian's installed apps too; four rows at 1024x600 */
#else
#define APPS_MAX 16
#endif
extern struct app builtin_apps[APPS_MAX];
extern int builtin_app_count;

/* Build the list: the ramdisk's apps, then Log. Once, at boot. */
void apps_init(void);
/* Add one (kernel/lkx.c). 0, or -ENOMEM when the list is full. */
int apps_add(const struct app *a);

/* PgUp/PgDn/Home/End scroll the log (on the EeePC: Fn + arrows). Nothing
 * typed is logged: the Log app shows the log to every user (on Linux the
 * journal keeps it too), and passwords are typed here. Only test builds
 * (-DLKX_LOG_KEYS; platform/Makefile KEYLOG=1) log each other key press, as
 * "kbd: key ...". */
void log_key(const struct key_event *ev);

/* The input loops' start-up line, which says so when key presses are logged. */
#ifdef LKX_LOG_KEYS
#define KBD_READY_LINE "kbd: ready; TEST BUILD: key presses are logged, passwords too " \
                       "(PgUp/PgDn/Home/End scroll the log)\n"
#else
#define KBD_READY_LINE "kbd: ready (PgUp/PgDn/Home/End scroll the log)\n"
#endif

#endif
