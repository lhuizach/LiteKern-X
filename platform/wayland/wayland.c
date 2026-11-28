/* LiteKern X on Debian — the shell as a Wayland compositor, as far as one
 * ordinary Linux app needs (docs/DEBIAN-PLAN.md, stage 2).
 *
 * wlroots 0.15 speaks the protocol; it doesn't get the screen or the input
 * devices. The shell keeps both: an app's picture is copied into its
 * LiteKern window (software only, wl_shm), and the window's events become
 * the app's keys and pointer.
 *
 * Each app has a connection of its own (a socket pair, WAYLAND_SOCKET): no
 * socket is left for other programs to join, and an app's surfaces go to
 * its window and no other. Not yet: popups and menus, subsurfaces, copy and
 * paste, the app's own pointer shapes, a second window. */
#include "platform/wayland/wayland.h"
#include "kernel/keymap.h"
#include "kernel/lockscreen.h"
#include "kernel/printk.h"
#include "kernel/screensaver.h"
#include "kernel/timing.h"

#include <drm_fourcc.h>             /* libdrm-dev, as wlroots' headers use it */
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <wayland-server-core.h>
#include <wayland-server-protocol.h>
#include <wlr/interfaces/wlr_input_device.h>
#include <wlr/interfaces/wlr_keyboard.h>
#include <wlr/render/pixman.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_surface.h>
#include <wlr/types/wlr_xdg_decoration_v1.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/log.h>
#include <xkbcommon/xkbcommon.h>

#define APPS        8
#define FRAME_MS    16          /* a new frame may be drawn this long after the last one */
#define CLOSE_MS    2000        /* told to close and still there: stopped (before a log-out gives up, 3 s) */
#define GONE_MS     2000        /* its connection gone and still there: stopped */
#define HELD        32
/* Linux's mouse buttons (linux/input-event-codes.h clashes with kernel/input.h). */
#define EV_BTN_LEFT   0x110
#define EV_BTN_RIGHT  0x111
#define EV_BTN_MIDDLE 0x112

struct wlapp {
    int used;
    pid_t pid;
    struct wm_window *win;
    struct wl_client *client;           /* NULL once the connection has gone */
    struct wlr_xdg_surface *xdg;        /* its window, once it has made one */
    int mapped, active, shown;
    uint32_t close_at, gone_at;         /* when to stop it by force (0: not asked) */
    uint8_t buttons;                    /* MOUSE_* it believes are held */
    uint32_t held[HELD];                /* evdev codes it believes are held */
    int nheld;
    struct wl_listener client_gone, commit, map, unmap, destroy;
};

static struct wlapp apps[APPS];

static struct wl_display *display;
static struct wlr_renderer *renderer;
static struct wlr_seat *seat;
static struct wlr_keyboard keyboard;
static struct wlr_input_device keyboard_device;
static struct wl_event_source *frame_timer;
static int frame_armed;
static struct wl_listener new_surface, new_decoration;

static uint32_t now_ms(void)
{
    return uptime_ms();
}

/* --- the screen the apps are told about ---------------------------------------------------------- */

static void output_release(struct wl_client *client, struct wl_resource *resource)
{
    (void)client;
    wl_resource_destroy(resource);
}

static const struct wl_output_interface output_impl = { output_release };

/* wlroots makes outputs only for a backend of its own, which we don't run:
 * this says what an app needs to know about the one screen. */
static void output_bind(struct wl_client *client, void *data, uint32_t version, uint32_t id)
{
    (void)data;
    struct wl_resource *r = wl_resource_create(client, &wl_output_interface, (int)version, id);
    if (!r) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(r, &output_impl, 0, 0);
    struct gfx_rect area = wm_area();
    wl_output_send_geometry(r, 0, 0, 0, 0, WL_OUTPUT_SUBPIXEL_UNKNOWN, "LiteKern X", "screen",
                            WL_OUTPUT_TRANSFORM_NORMAL);
    wl_output_send_mode(r, WL_OUTPUT_MODE_CURRENT | WL_OUTPUT_MODE_PREFERRED, area.x + area.w,
                        area.y + area.h, 60000);
    if (version >= WL_OUTPUT_SCALE_SINCE_VERSION)
        wl_output_send_scale(r, 1);
    if (version >= WL_OUTPUT_DONE_SINCE_VERSION)
        wl_output_send_done(r);
}

/* --- an app's picture ------------------------------------------------------------------------------ */

/* "Draw your next frame": a little after each one shown, so an app that
 * animates runs at about 60 a second, not as fast as it can. */
static int frame_due(void *data)
{
    (void)data;
    frame_armed = 0;
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    for (int i = 0; i < APPS; i++)
        if (apps[i].used && apps[i].xdg)
            wlr_surface_send_frame_done(apps[i].xdg->surface, &t);
    return 0;
}

static void arm_frame(void)
{
    if (!frame_armed) {
        frame_armed = 1;
        wl_event_source_timer_update(frame_timer, FRAME_MS);
    }
}

/* The surface's newest picture into the window's content. */
static void show(struct wlapp *a)
{
    struct wlr_surface *s = a->xdg->surface;
    struct wlr_buffer *source = s->buffer ? s->buffer->source : 0;
    void *data;
    uint32_t format;
    size_t stride;
    if (!source || !wlr_buffer_begin_data_ptr_access(source, WLR_BUFFER_DATA_PTR_ACCESS_READ,
                                                     &data, &format, &stride))
        return;
    if (format == DRM_FORMAT_ARGB8888 || format == DRM_FORMAT_XRGB8888) {
        struct gfx_surface *c = wm_content(a->win);
        struct wlr_box g;
        wlr_xdg_surface_get_geometry(a->xdg, &g);       /* past its own shadow, if any */
        int x0 = g.x > 0 ? g.x : 0, y0 = g.y > 0 ? g.y : 0;
        int w = source->width - x0, h = source->height - y0;
        w = w > c->w ? c->w : w < 0 ? 0 : w;
        h = h > c->h ? c->h : h < 0 ? 0 : h;
        for (int y = 0; y < c->h; y++) {
            uint32_t *to = c->px + (size_t)y * c->stride;
            int n = y < h ? w : 0;
            if (n)
                memcpy(to, (const uint8_t *)data + (size_t)(y + y0) * stride + (size_t)x0 * 4, (size_t)n * 4);
            if (n < c->w)
                memset(to + n, 0, (size_t)(c->w - n) * 4);
        }
        wm_damage(a->win, 0, 0, c->w, c->h);
        wm_present();
        if (!a->shown) {
            a->shown = 1;
            kprintf("wayland: first picture, %dx%d in a %dx%d window\n", source->width, source->height,
                    c->w, c->h);
        }
    } else {
        kdebugf("wayland: a picture in format 0x%x, not shown\n", format);
    }
    wlr_buffer_end_data_ptr_access(source);
}

static void on_commit(struct wl_listener *l, void *data)
{
    (void)data;
    struct wlapp *a = wl_container_of(l, a, commit);
    if (a->mapped && (a->xdg->surface->current.committed & WLR_SURFACE_STATE_BUFFER))
        show(a);
    arm_frame();
}

static void on_map(struct wl_listener *l, void *data)
{
    (void)data;
    struct wlapp *a = wl_container_of(l, a, map);
    a->mapped = 1;
    show(a);
    arm_frame();
}

static void on_unmap(struct wl_listener *l, void *data)
{
    (void)data;
    struct wlapp *a = wl_container_of(l, a, unmap);
    a->mapped = 0;
}

static void drop_surface(struct wlapp *a)
{
    if (!a->xdg)
        return;
    wl_list_remove(&a->commit.link);
    wl_list_remove(&a->map.link);
    wl_list_remove(&a->unmap.link);
    wl_list_remove(&a->destroy.link);
    a->xdg = 0;
    a->mapped = a->active = 0;
}

static void on_destroy(struct wl_listener *l, void *data)
{
    (void)data;
    struct wlapp *a = wl_container_of(l, a, destroy);
    drop_surface(a);
}

static struct wlapp *app_of(struct wl_client *client)
{
    for (int i = 0; i < APPS; i++)
        if (apps[i].used && apps[i].client == client)
            return &apps[i];
    return 0;
}

static void on_new_surface(struct wl_listener *l, void *data)
{
    (void)l;
    struct wlr_xdg_surface *x = data;
    if (x->role != WLR_XDG_SURFACE_ROLE_TOPLEVEL)
        return;                                 /* popups and menus: not yet */
    struct wlapp *a = app_of(wl_resource_get_client(x->resource));
    if (!a || a->xdg) {
        kprintf("wayland: a second window: not shown yet\n");
        return;
    }
    a->xdg = x;
    a->commit.notify = on_commit;
    wl_signal_add(&x->surface->events.commit, &a->commit);
    a->map.notify = on_map;
    wl_signal_add(&x->events.map, &a->map);
    a->unmap.notify = on_unmap;
    wl_signal_add(&x->events.unmap, &a->unmap);
    a->destroy.notify = on_destroy;
    wl_signal_add(&x->events.destroy, &a->destroy);
    /* Exactly the window's content, with no frame of its own. */
    struct gfx_surface *c = wm_content(a->win);
    wlr_xdg_toplevel_set_size(x, (uint32_t)c->w, (uint32_t)c->h);
    wlr_xdg_toplevel_set_maximized(x, true);
}

/* LiteKern X draws the frame: apps that can, leave theirs off. */
static void on_new_decoration(struct wl_listener *l, void *data)
{
    (void)l;
    wlr_xdg_toplevel_decoration_v1_set_mode(data, WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
}

/* --- input ----------------------------------------------------------------------------------------- */

static void keyboard_destroy(struct wlr_keyboard *k)
{
    (void)k;
}

static const struct wlr_keyboard_impl keyboard_impl = { .destroy = keyboard_destroy };

static void device_destroy(struct wlr_input_device *d)
{
    (void)d;
}

static const struct wlr_input_device_impl device_impl = { .destroy = device_destroy };

/* The shell's key codes back to Linux's (platform/devices.c, plat_evdev_key()). */
static uint32_t evdev_code(uint16_t key)
{
    if (!(key & KEY_EXTENDED))
        return key <= 88 ? key : 0;
    switch (key) {
    case KEY_EXTENDED | 0x1c: return 96;
    case KEY_RCTRL:           return 97;
    case KEY_EXTENDED | 0x35: return 98;
    case KEY_RALT:            return 100;
    case KEY_HOME:            return 102;
    case KEY_UP:              return 103;
    case KEY_PAGEUP:          return 104;
    case KEY_LEFT:            return 105;
    case KEY_RIGHT:           return 106;
    case KEY_END:             return 107;
    case KEY_DOWN:            return 108;
    case KEY_PAGEDOWN:        return 109;
    case KEY_INSERT:          return 110;
    case KEY_DELETE:          return 111;
    case KEY_LSUPER:          return 125;
    case KEY_RSUPER:          return 126;
    default:                  return 0;
    }
}

/* The keyboard's own idea of what's held (for Shift, Ctrl and the rest). */
static void keyboard_key(uint32_t code, int pressed)
{
    struct wlr_event_keyboard_key e = { .time_msec = now_ms(), .keycode = code, .update_state = true,
        .state = pressed ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED };
    wlr_keyboard_notify_key(&keyboard, &e);
}

static void send_key(struct wlapp *a, uint32_t code, int pressed)
{
    int at = 0;
    while (at < a->nheld && a->held[at] != code)
        at++;
    if (pressed) {
        if (at < a->nheld || a->nheld == HELD)
            return;                     /* auto-repeat: Wayland apps repeat for themselves */
        a->held[a->nheld++] = code;
    } else {
        if (at == a->nheld)
            return;                     /* never saw it go down */
        a->held[at] = a->held[--a->nheld];
    }
    keyboard_key(code, pressed);
    wlr_seat_keyboard_notify_key(seat, now_ms(), code,
                                 pressed ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED);
    wlr_seat_keyboard_notify_modifiers(seat, &keyboard.modifiers);
}

static void leave_pointer(struct wlapp *a)
{
    if (a->xdg && seat->pointer_state.focused_surface == a->xdg->surface) {
        wlr_seat_pointer_notify_clear_focus(seat);
        wlr_seat_pointer_notify_frame(seat);
    }
    a->buttons = 0;
}

/* The keyboard follows LiteKern's focus; never while the screen is locked
 * or saving. */
static void set_active(struct wlapp *a, int on)
{
    if (!a->xdg || a->active == on)
        return;
    a->active = on;
    wlr_xdg_toplevel_set_activated(a->xdg, on);
    if (on) {
        wlr_seat_keyboard_notify_enter(seat, a->xdg->surface, 0, 0, &keyboard.modifiers);
    } else {
        if (seat->keyboard_state.focused_surface == a->xdg->surface)
            wlr_seat_keyboard_notify_clear_focus(seat);
        while (a->nheld)
            keyboard_key(a->held[--a->nheld], 0);   /* its releases won't come to us */
    }
}

static void pointer_event(struct wlapp *a, const struct wm_event *ev)
{
    struct gfx_surface *c = wm_content(a->win);
    int outside = ev->x < 0 || ev->y < 0 || ev->x >= c->w || ev->y >= c->h;
    if (outside && !ev->buttons && !a->buttons) {
        leave_pointer(a);
        return;
    }
    struct wlr_box g;
    wlr_xdg_surface_get_geometry(a->xdg, &g);
    double x = ev->x + g.x, y = ev->y + g.y;
    if (seat->pointer_state.focused_surface != a->xdg->surface)
        wlr_seat_pointer_notify_enter(seat, a->xdg->surface, x, y);
    wlr_seat_pointer_notify_motion(seat, now_ms(), x, y);
    static const struct { uint8_t bit; uint32_t code; } b[] = {
        { MOUSE_LEFT, EV_BTN_LEFT }, { MOUSE_RIGHT, EV_BTN_RIGHT }, { MOUSE_MIDDLE, EV_BTN_MIDDLE } };
    for (int i = 0; i < 3; i++)
        if ((ev->buttons ^ a->buttons) & b[i].bit)
            wlr_seat_pointer_notify_button(seat, now_ms(), b[i].code,
                                           ev->buttons & b[i].bit ? WLR_BUTTON_PRESSED : WLR_BUTTON_RELEASED);
    a->buttons = ev->buttons;
    wlr_seat_pointer_notify_frame(seat);
    if (outside && !ev->buttons)
        leave_pointer(a);
}

static void close_app(struct wlapp *a)
{
    if (a->close_at)
        return;
    if (a->xdg)
        wlr_xdg_toplevel_send_close(a->xdg);
    else
        kill(a->pid, SIGTERM);          /* no window yet to ask */
    a->close_at = now_ms() + CLOSE_MS;
}

int wlapp_turn(struct wlapp *a)
{
    int blocked = lockscreen_active() || screensaver_active();
    int focused = !blocked && a->mapped && wm_focused() == a->win && !wm_is_minimised(a->win);
    if (blocked)
        leave_pointer(a);
    set_active(a, focused);
    struct wm_event ev;
    while (wm_poll_event(a->win, &ev)) {
        if (ev.type == WM_EVENT_CLOSE) {
            close_app(a);
        } else if (blocked || !a->mapped) {
            continue;                   /* nothing typed or clicked reaches it */
        } else if (ev.type == WM_EVENT_KEY && a->active) {
            uint32_t code = evdev_code(ev.key.key);
            if (code)
                send_key(a, code, ev.key.pressed);
        } else if (ev.type == WM_EVENT_POINTER) {
            pointer_event(a, &ev);
        } else if (ev.type == WM_EVENT_SCROLL && seat->pointer_state.focused_surface == a->xdg->surface) {
            wlr_seat_pointer_notify_axis(seat, now_ms(), WLR_AXIS_ORIENTATION_VERTICAL, 15.0 * ev.id,
                                         ev.id, WLR_AXIS_SOURCE_WHEEL);
            wlr_seat_pointer_notify_frame(seat);
        } else if (ev.type == WM_EVENT_RESIZE) {
            wlr_xdg_toplevel_set_size(a->xdg, (uint32_t)ev.x, (uint32_t)ev.y);
            show(a);                    /* the old picture, until the new one comes */
        }
    }
    wl_display_flush_clients(display);

    /* Gone? Looked at without waiting for it: platform/lkx.c does that. */
    siginfo_t info = { 0 };
    if (!waitid(P_PID, (id_t)a->pid, &info, WEXITED | WNOHANG | WNOWAIT) && info.si_pid == a->pid)
        return 1;
    uint32_t t = now_ms();
    if ((a->close_at && (int32_t)(t - a->close_at) >= 0) ||
        (a->gone_at && (int32_t)(t - a->gone_at) >= 0)) {
        kprintf("wayland: it didn't end: stopped\n");
        kill(a->pid, SIGKILL);
        a->close_at = a->gone_at = t + 100;
    }
    return 0;
}

int wlapp_due_ms(const struct wlapp *a)
{
    /* Ending: look often. Otherwise now and then, in case it exited without
     * its connection saying so. */
    return a->close_at || a->gone_at ? 20 : 500;
}

/* --- starting and ending --------------------------------------------------------------------------- */

static void wlroots_log(enum wlr_log_importance importance, const char *fmt, va_list args)
{
    char line[256];
    vsnprintf(line, sizeof(line), fmt, args);
    if (importance == WLR_ERROR)
        kprintf("wayland: wlroots: %s\n", line);
}

static int start_compositor(void)
{
    if (display)
        return 0;
    wlr_log_init(WLR_ERROR, wlroots_log);
    display = wl_display_create();
    if (!display)
        return -1;
    renderer = wlr_pixman_renderer_create();
    if (!renderer || !wlr_renderer_init_wl_shm(renderer, display) ||
        !wlr_compositor_create(display, renderer) || !wlr_data_device_manager_create(display))
        goto fail;
    struct wlr_xdg_shell *shell = wlr_xdg_shell_create(display);
    struct wlr_xdg_decoration_manager_v1 *decorations = wlr_xdg_decoration_manager_v1_create(display);
    seat = wlr_seat_create(display, "seat0");
    if (!shell || !decorations || !seat || !wl_global_create(display, &wl_output_interface, 3, 0, output_bind))
        goto fail;
    new_surface.notify = on_new_surface;
    wl_signal_add(&shell->events.new_surface, &new_surface);
    new_decoration.notify = on_new_decoration;
    wl_signal_add(&decorations->events.new_toplevel_decoration, &new_decoration);

    wlr_keyboard_init(&keyboard, &keyboard_impl);
    wlr_input_device_init(&keyboard_device, WLR_INPUT_DEVICE_KEYBOARD, &device_impl, "LiteKern X", 0, 0);
    keyboard_device.keyboard = &keyboard;
    struct xkb_context *ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    struct xkb_rule_names names = { .layout = strcmp(keymap_name(), "azerty") ? "us" : "fr" };
    struct xkb_keymap *map = ctx ? xkb_keymap_new_from_names(ctx, &names, XKB_KEYMAP_COMPILE_NO_FLAGS) : 0;
    if (!map || !wlr_keyboard_set_keymap(&keyboard, map))
        goto fail;
    xkb_keymap_unref(map);
    xkb_context_unref(ctx);
    wlr_keyboard_set_repeat_info(&keyboard, 25, 500);
    wlr_seat_set_keyboard(seat, &keyboard_device);
    wlr_seat_set_capabilities(seat, WL_SEAT_CAPABILITY_KEYBOARD | WL_SEAT_CAPABILITY_POINTER);

    frame_timer = wl_event_loop_add_timer(wl_display_get_event_loop(display), frame_due, 0);
    kprintf("wayland: ready (wlroots, drawn in software)\n");
    return 0;
fail:
    kprintf("wayland: couldn't start\n");
    wl_display_destroy(display);
    display = 0;
    return -1;
}

static void on_client_gone(struct wl_listener *l, void *data)
{
    (void)data;
    struct wlapp *a = wl_container_of(l, a, client_gone);
    a->client = 0;
    a->gone_at = now_ms() + GONE_MS;
}

/* In the new process: the app, as `as` and with nothing of the shell's. */
static void run(const char *program, int fd, const struct linuxuser *as)
{
    if (fd == 3)
        fcntl(fd, F_SETFD, 0);          /* dup2 onto itself wouldn't clear CLOEXEC */
    else
        dup2(fd, 3);
    /* The shell's own input and output may be root's console or its log. */
    int null = open("/dev/null", O_RDWR);
    if (null < 0)
        _exit(126);
    dup2(null, 0), dup2(null, 1), dup2(null, 2);
    /* Nothing else of the shell's: it holds the disk open (everyone's files
     * and password hashes) and the screen. */
    for (long n = 4, max = sysconf(_SC_OPEN_MAX); n < max; n++)
        close((int)n);
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, 0);
    for (int s = 1; s < 32; s++)
        signal(s, SIG_DFL);             /* ignored ones would stay ignored */
    if (linuxuser_become(as) || (chdir(as->home) && chdir("/")))
        _exit(126);
    /* An environment of its own: nothing the shell was started with. */
    clearenv();
    setenv("WAYLAND_SOCKET", "3", 1);
    setenv("HOME", as->home, 1);
    setenv("USER", as->account, 1);
    setenv("LOGNAME", as->account, 1);
    setenv("SHELL", "/bin/bash", 1);
    setenv("PATH", "/usr/local/bin:/usr/bin:/bin:/usr/local/games:/usr/games", 1);
    setenv("LANG", "C.UTF-8", 1);       /* a terminal needs UTF-8 */
    setenv("XDG_RUNTIME_DIR", as->runtime, 1);
    execl(program, program, (char *)0);
    _exit(127);
}

struct wlapp *wlapp_start(struct wm_window *w, const char *program, const struct linuxuser *as, int *pid)
{
    if (start_compositor())
        return 0;
    struct wlapp *a = 0;
    for (int i = 0; i < APPS && !a; i++)
        if (!apps[i].used)
            a = &apps[i];
    int sv[2];
    if (!a || socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv))
        return 0;
    memset(a, 0, sizeof(*a));
    a->win = w;
    a->client = wl_client_create(display, sv[0]);
    if (!a->client) {
        close(sv[0]), close(sv[1]);
        return 0;
    }
    a->client_gone.notify = on_client_gone;
    wl_client_add_destroy_listener(a->client, &a->client_gone);
    a->pid = fork();
    if (!a->pid)
        run(program, sv[1], as);
    close(sv[1]);
    if (a->pid < 0) {
        wl_client_destroy(a->client);
        return 0;
    }
    a->used = 1;
    wm_set_wants_releases(w);
    *pid = a->pid;
    return a;
}

void wlapp_free(struct wlapp *a)
{
    set_active(a, 0);
    leave_pointer(a);
    if (a->client)
        wl_client_destroy(a->client);   /* its surfaces go with it */
    drop_surface(a);
    a->used = 0;
}

void wlapp_dispatch(void)
{
    if (!display)
        return;
    wl_event_loop_dispatch(wl_display_get_event_loop(display), 0);
    wl_display_flush_clients(display);
}

int wlapp_fd(void)
{
    return display ? wl_event_loop_get_fd(wl_display_get_event_loop(display)) : -1;
}
