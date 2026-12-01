/* LiteKern X — kern86.h, the app side of KERN86 (Phase 2 §5).
 *
 * Include this in an app (apps/<name>/). Every call is a thin wrapper over
 * the kernel's `int 0x80` gate (numbers and structures: kernel/kern86_abi.h),
 * where v1's apps called kernel functions directly. Apps also get the
 * kernel's drawing and widget code (kernel/gfx.h, kernel/widget.h), built
 * into them: they draw into their canvas and show it with k86_present().
 *
 * An app's life: k86_window_open(), draw, k86_present(), then loop on
 * k86_wait_event() until K86_EVENT_CLOSE (returning from main, or
 * k86_exit(), ends it; so does the next k86_wait_event() after a close). */
#ifndef LKX_SDK_KERN86_H
#define LKX_SDK_KERN86_H

#include <stdint.h>
#include "kernel/kern86_abi.h"

#ifdef LKX_LINUX
/* On Linux (the port's phase L2) an app is a Linux process: its calls go to
 * lkx-shell over a socket (platform/libk86.c), not through int 0x80, which
 * on Linux is Linux's own system call gate. */
int k86_linux_call(uint32_t nr, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e);

static inline int k86_call(uint32_t nr, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    return k86_linux_call(nr, a, b, c, d, 0);
}

static inline int k86_call5(uint32_t nr, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e)
{
    return k86_linux_call(nr, a, b, c, d, e);
}
#else
static inline int k86_call(uint32_t nr, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    int ret;
    __asm__ volatile("int $0x80"
                     : "=a"(ret)
                     : "a"(nr), "b"(a), "c"(b), "d"(c), "S"(d)
                     : "memory");
    return ret;
}

static inline int k86_call5(uint32_t nr, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e)
{
    int ret;
    __asm__ volatile("int $0x80"
                     : "=a"(ret)
                     : "a"(nr), "b"(a), "c"(b), "d"(c), "S"(d), "D"(e)
                     : "memory");
    return ret;
}
#endif

static inline __attribute__((noreturn)) void k86_exit(int code)
{
    k86_call(SYS_EXIT, (uint32_t)code, 0, 0, 0);
    __builtin_unreachable();
}

/* Log a line ("user: <text>", in the Log app and on serial). */
int k86_log(const char *text);
/* printf-lite into the log: %s %d %u %x only. */
void k86_logf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static inline uint32_t k86_uptime_ms(void)
{
    return (uint32_t)k86_call(SYS_UPTIME_MS, 0, 0, 0, 0);
}

/* The window: its size and canvas. Also loads the font for kernel/gfx.h. */
int k86_window_open(struct k86_window *w);

static inline int k86_present(int x, int y, int w, int h)
{
    return k86_call(SYS_WINDOW_PRESENT, (uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h);
}

static inline int k86_header(const struct k86_header *h)
{
    return k86_call(SYS_WINDOW_HEADER, (uint32_t)h, 0, 0, 0);
}

/* Sleeps until an event comes. On K86_EVENT_THEME the app's copy of the
 * theme (kernel/theme.h's theme_get()) is already updated: just redraw. */
int k86_wait_event(struct k86_event *ev);

/* Appearance (the Settings app). */
static inline int k86_appearance(struct k86_appearance *out)
{
    return k86_call(SYS_APPEARANCE, (uint32_t)out, 0, 0, 0);
}

static inline int k86_appearance_set(int style, int accent, const char *wallpaper)
{
    return k86_call(SYS_APPEARANCE_SET, (uint32_t)style, (uint32_t)accent, (uint32_t)wallpaper, 0);
}

/* Seconds without input before the screen saver starts; 0 turns it off. */
static inline int k86_screensaver_set(int seconds)
{
    return k86_call(SYS_SCREENSAVER_SET, (uint32_t)seconds, 0, 0, 0);
}

/* Show the screen saver now (any input ends it). */
static inline int k86_screensaver_preview(void)
{
    return k86_call(SYS_SCREENSAVER_SET, 0, 1, 0, 0);
}

static inline int k86_wallpaper_thumb(const char *name, uint32_t *out, int w, int h)
{
    return k86_call(SYS_WALLPAPER_THUMB, (uint32_t)name, (uint32_t)out, (uint32_t)w, (uint32_t)h);
}

/* A K86_EVENT_TIMER every ms milliseconds (0: off). It's only checked when the
 * kernel gets a turn: at least once a second, at once while any app is busy. */
static inline int k86_timer_set(uint32_t ms)
{
    return k86_call(SYS_TIMER_SET, ms, 0, 0, 0);
}

/* The embedded controller's 256 bytes into buf. 0, or a negative errno. */
static inline int k86_ec_read(uint8_t *buf)
{
    return k86_call(SYS_EC_READ, (uint32_t)buf, 0, 0, 0);
}

/* The hardware probe: up to max report lines into out; returns how many
 * there are. flags: K86_PROBE_EC_RAM to read the EC's RAM too. Reads only. */
static inline int k86_hw_probe(struct k86_probe_item *out, int max, uint32_t flags)
{
    return k86_call(SYS_HW_PROBE, (uint32_t)out, (uint32_t)max, flags, 0);
}

/* Files. Paths start with '/', inside a volume (index from k86_volumes). */
static inline int k86_volumes(struct k86_volume *out, int max)
{
    return k86_call(SYS_FS_VOLUMES, (uint32_t)out, (uint32_t)max, 0, 0);
}

static inline int k86_list(int vol, const char *path, struct k86_dirent *out, int max)
{
    return k86_call(SYS_FS_LIST, (uint32_t)vol, (uint32_t)path, (uint32_t)out, (uint32_t)max);
}

static inline int k86_create(int vol, const char *dir, const char *name, int is_dir)
{
    return k86_call(SYS_FS_CREATE, (uint32_t)vol, (uint32_t)dir, (uint32_t)name, (uint32_t)is_dir);
}

static inline int k86_rename(int vol, const char *dir, const char *from, const char *to)
{
    return k86_call(SYS_FS_RENAME, (uint32_t)vol, (uint32_t)dir, (uint32_t)from, (uint32_t)to);
}

/* Read a file from its start into buf (at most len bytes); the bytes read. */
static inline int k86_read(int vol, const char *dir, const char *name, void *buf, uint32_t len)
{
    return k86_call5(SYS_FS_READ, (uint32_t)vol, (uint32_t)dir, (uint32_t)name, (uint32_t)buf, len);
}

/* Memory beyond the 1 MiB image, for big jobs: make the block at K86_HEAP
 * `bytes` long (up to K86_HEAP_MAX). Growing adds zeroed pages, shrinking
 * frees them; the app's own pointer is (void *)K86_HEAP. 0, or -ENOMEM. */
static inline int k86_memory(uint32_t bytes)
{
    return k86_call(SYS_MEMORY, bytes, 0, 0, 0);
}

/* Show a picture (0x00RRGGBB, w x h, rows `stride` pixels apart) as the
 * wallpaper, scaled to fill the screen: where is K86_WALLPAPER_DESKTOP,
 * K86_WALLPAPER_LOCK, or both. */
static inline int k86_wallpaper_image(const uint32_t *px, int w, int h, int stride, int where)
{
    return k86_call5(SYS_WALLPAPER_IMAGE, (uint32_t)px, (uint32_t)w, (uint32_t)h, (uint32_t)stride,
                     (uint32_t)where);
}

/* The logged-in user's home folder into path (K86_PATH_MAX): "/Users/Ann",
 * or "/" with no accounts. Returns its volume (for k86_list etc.), or a
 * negative errno. */
static inline int k86_home(char *path)
{
    return k86_call(SYS_HOME, (uint32_t)path, 0, 0, 0);
}

/* The users (kernel/users.h): list them; change them (checked and saved by the kernel). */
static inline int k86_users(struct k86_users *out)
{
    return k86_call(SYS_USERS, (uint32_t)out, 0, 0, 0);
}

static inline int k86_user_change(const struct k86_user_change *c)
{
    return k86_call(SYS_USER_CHANGE, (uint32_t)c, 0, 0, 0);
}

/* The lock screen: lock now; read or change its choices (saved). */
static inline int k86_lock(void)
{
    return k86_call(SYS_LOCK, 0, 0, 0, 0);
}

static inline int k86_lock_settings(struct k86_lock *l, int set)
{
    return k86_call(SYS_LOCK_SETTINGS, (uint32_t)l, (uint32_t)set, 0, 0);
}

/* Replace a file's contents with len bytes (creating it if needed). */
static inline int k86_write(int vol, const char *dir, const char *name, const void *buf, uint32_t len)
{
    return k86_call5(SYS_FS_WRITE, (uint32_t)vol, (uint32_t)dir, (uint32_t)name, (uint32_t)buf, len);
}

static inline int k86_delete(int vol, const char *dir, const char *name)
{
    return k86_call(SYS_FS_DELETE, (uint32_t)vol, (uint32_t)dir, (uint32_t)name, 0);
}

/* Networking (the Linux port; the kernel version has none: K86_NET_NONE, -ENODEV). */
static inline int k86_net_status(struct k86_net *out)
{
    return k86_call(SYS_NET_STATUS, (uint32_t)out, 0, 0, 0);
}

/* What the last Wi-Fi scan found (and a new one asked for): the count of all. */
static inline int k86_net_scan(struct k86_wifi *out, int max)
{
    return k86_call(SYS_NET_SCAN, (uint32_t)out, (uint32_t)max, 0, 0);
}

static inline int k86_net_join(const char *ssid, const char *password)
{
    return k86_call(SYS_NET_JOIN, (uint32_t)ssid, (uint32_t)password, 0, 0);
}

static inline int k86_net_forget(const char *ssid)
{
    return k86_call(SYS_NET_FORGET, (uint32_t)ssid, 0, 0, 0);
}

/* The machine (the Linux port; the kernel version: no battery, -1s, -ENODEV). */
static inline int k86_machine(struct k86_machine *out)
{
    return k86_call(SYS_MACHINE, (uint32_t)out, 0, 0, 0);
}

static inline int k86_brightness_set(int percent)
{
    return k86_call(SYS_BRIGHTNESS_SET, (uint32_t)percent, 0, 0, 0);
}

/* speed: 0-100, 50 the usual. */
static inline int k86_touchpad_set(int speed)
{
    return k86_call(SYS_TOUCHPAD_SET, (uint32_t)speed, 0, 0, 0);
}

/* The system's loader, for anything that makes someone wait: a spinner over the
 * window with `message`. k86_busy(0) takes it away. */
static inline int k86_busy(const char *message)
{
    return k86_call(SYS_BUSY, (uint32_t)message, 0, 0, 0);
}

/* Install a .deb (kernel/kern86_abi.h, SYS_DEB). */
static inline int k86_deb(struct k86_deb *d)
{
    return k86_call(SYS_DEB, (uint32_t)d, 0, 0, 0);
}

/* LiteConnekt, for its own app (kernel/kern86_abi.h, SYS_CONNEKT). */
static inline int k86_connekt(struct k86_connekt *c)
{
    return k86_call(SYS_CONNEKT, (uint32_t)c, 0, 0, 0);
}

/* zone: an index in kernel/timezones.h. */
static inline int k86_timezone_set(int zone)
{
    return k86_call(SYS_TIMEZONE_SET, (uint32_t)zone, 0, 0, 0);
}

#endif
