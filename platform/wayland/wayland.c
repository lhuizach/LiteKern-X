/* LiteKern X on Debian — the shell as a Wayland compositor, as far as
 * ordinary Linux apps need so far (docs/DEBIAN-PLAN.md, stages 2 and 3).
 *
 * wlroots 0.15 speaks the protocol; it doesn't get the screen or the input
 * devices. The shell keeps both: each of an app's windows (an xdg
 * "toplevel") is copied into a LiteKern window of its own (software only,
 * wl_shm), and that window's events become the app's keys and pointer.
 *
 * The app's main window is the one LiteKern X opened for it: platform/lkx.c
 * and the dock know the app by it. More windows (dialogs, a second document)
 * are opened and closed here. A window that belongs to another (a dialog)
 * stays in front of it, and they minimise together.
 *
 * Each app has a connection of its own (a socket pair, WAYLAND_SOCKET): no
 * socket is left for other programs to join, and an app's surfaces go to
 * its windows and no others. Menus and other popups are drawn by the shell
 * above everything (kernel/desktop.h). Apps can copy and paste between
 * themselves. X11 apps come through Xwayland (xwindows.inc). Not yet:
 * subsurfaces, drag and drop.
 *
 * wlroots' callbacks only note what happened. Windows are opened and closed
 * in the app's turn (closing one is animated, which mustn't happen inside
 * a callback). */
#include "platform/wayland/wayland.h"
#include "kernel/desktop.h"
#include "platform/desktopapps.h"
#include "kernel/keymap.h"
#include "kernel/lockscreen.h"
#include "kernel/printk.h"
#include "kernel/screen.h"
#include "kernel/screensaver.h"
#include "kernel/theme.h"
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
#include <wlr/types/wlr_primary_selection.h>
#include <wlr/types/wlr_primary_selection_v1.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_server_decoration.h>
#include <wlr/types/wlr_surface.h>
#include <wlr/types/wlr_xdg_decoration_v1.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/xwayland.h>
#include <wlr/util/edges.h>
#include <wlr/util/log.h>
#include <xkbcommon/xkbcommon.h>

#define APPS        8
#define TOPS        8           /* windows an app has made, shown or not */
#define EXTRA_MAX   4           /* of them, on screen besides the main one */
#define FRAME_MS    16          /* a new frame may be drawn this long after the last one */
#define CLOSE_MS    2000        /* no window to ask, told to end, still there: stopped */
#define GONE_MS     2000        /* its connection gone and still there: stopped */
#define HELD        32
#define TILED       (WLR_EDGE_TOP | WLR_EDGE_BOTTOM | WLR_EDGE_LEFT | WLR_EDGE_RIGHT)
/* Linux's mouse buttons (linux/input-event-codes.h clashes with kernel/input.h). */
#define EV_BTN_LEFT   0x110
#define EV_BTN_RIGHT  0x111
#define EV_BTN_MIDDLE 0x112

struct wlapp;

/* One of an app's windows. */
struct top {
    int used;
    struct wlapp *app;
    struct wlr_xdg_surface *xdg;        /* NULL once the app has destroyed it */
    struct wm_window *win;              /* where it's shown; NULL: nowhere yet */
    int mapped, active, shown, refused;
    int retitle, ask_maximise, ask_minimise, hung;
    int was_minimised, sent_maximised;
    int user_sized;                     /* resized here: its size no longer follows the app's */
    int seen_w, seen_h;                 /* the app's own size, last looked at */
    int set_w, set_h;                   /* the content's size when it followed that */
    int min_w, min_h;                   /* the app's smallest, last applied */
    uint8_t buttons;                    /* MOUSE_* it believes are held */
    struct wl_listener commit, map, unmap, destroy, title, maximise, minimise, ping;
};

struct wlapp {
    int used;
    pid_t pid;
    struct wm_window *win;              /* the main window */
    struct wl_client *client;           /* NULL once the connection has gone */
    struct top tops[TOPS];
    uint32_t close_at, gone_at;         /* when to stop it by force (0: not asked) */
    uint32_t held[HELD];                /* evdev codes it believes are held */
    int nheld;
    struct wl_listener client_gone;
    uint32_t started;                   /* when, for an X window with no other clue */
};

static struct wlapp apps[APPS];

/* A menu, tooltip or other popup. They're kept in the order made, so a menu's
 * submenu comes after it. One an app has asked a "grab" for (a menu, not a
 * tooltip) takes the mouse while it's open. */
struct pop {
    struct wlapp *app;
    struct wlr_xdg_surface *xdg;
    struct wm_window *root;             /* the window it hangs from */
    struct gfx_rect root_at;            /* where that window was: moved, they close */
    struct gfx_rect body;               /* on screen: the menu, without its shadow */
    struct gfx_rect all;                /* on screen: the whole picture */
    uint32_t *px;
    size_t room;                        /* pixels px has room for */
    int mapped, shown;
    struct wl_listener commit, map, unmap, destroy;
};
static struct pop *pops[SHELL_POPUPS];
static int npops;
static uint8_t seat_buttons;            /* MOUSE_* the seat has been told are held */
static int swallow;                     /* a click that closed a menu: until it's let go */

static struct wl_display *display;
static struct wlr_renderer *renderer;
static struct wlr_seat *seat;
static struct wlr_compositor *compositor;
static const char *app_display;         /* DISPLAY for the app being started */
/* X11 apps' parts (xwindows.inc, included below). */
static int main_held(struct wlapp *a);
static int xpopups(struct shell_popup *list, int n);
static void xframes(const struct timespec *t);
static int xpopup_pointer(int x, int y, uint8_t buttons, int notches);
static struct wlr_keyboard keyboard;
static struct wlr_input_device keyboard_device;
static struct wl_event_source *frame_timer;
static int frame_armed;
static struct wl_listener new_surface, new_decoration;
static struct wl_listener set_selection, set_primary;


static uint32_t now_ms(void)
{
    return uptime_ms();
}

static int blocked(void)
{
    return lockscreen_active() || screensaver_active();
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
        for (int k = 0; apps[i].used && k < TOPS; k++)
            if (apps[i].tops[k].used && apps[i].tops[k].xdg)
                wlr_surface_send_frame_done(apps[i].tops[k].xdg->surface, &t);
    for (int i = 0; i < npops; i++)
        wlr_surface_send_frame_done(pops[i]->xdg->surface, &t);
    xframes(&t);
    return 0;
}

static void arm_frame(void)
{
    if (!frame_armed) {
        frame_armed = 1;
        wl_event_source_timer_update(frame_timer, FRAME_MS);
    }
}

/* The surface's newest picture into its window's content. */
static void show(struct top *t)
{
    if (!t->xdg || !t->win)
        return;
    struct wlr_surface *s = t->xdg->surface;
    struct wlr_buffer *source = s->buffer ? s->buffer->source : 0;
    void *data;
    uint32_t format;
    size_t stride;
    if (!source || !wlr_buffer_begin_data_ptr_access(source, WLR_BUFFER_DATA_PTR_ACCESS_READ,
                                                     &data, &format, &stride))
        return;
    if (format == DRM_FORMAT_ARGB8888 || format == DRM_FORMAT_XRGB8888) {
        struct gfx_surface *c = wm_content(t->win);
        struct wlr_box g;
        wlr_xdg_surface_get_geometry(t->xdg, &g);       /* past its own shadow, if any */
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
        wm_content_ready(t->win);       /* "Starting" is over */
        wm_damage(t->win, 0, 0, c->w, c->h);
        wm_present();
        if (!t->shown) {
            t->shown = 1;
            kprintf("wayland: first picture, %dx%d in a %dx%d window\n", source->width, source->height,
                    c->w, c->h);
        }
    } else {
        kdebugf("wayland: a picture in format 0x%x, not shown\n", format);
    }
    wlr_buffer_end_data_ptr_access(source);
}

/* A picture's pixels as LiteKern X blends them. Wayland's colours come
 * multiplied by their alpha; ours don't. */
static void unmultiply(uint32_t *to, const uint32_t *from, int n, uint32_t format)
{
    for (int x = 0; x < n; x++) {
        uint32_t p = from[x], a = format == DRM_FORMAT_XRGB8888 ? 255 : p >> 24, out = a << 24;
        if (a == 255) {
            out |= p & 0xffffff;
        } else {
            for (int shift = 0; a && shift <= 16; shift += 8) {
                uint32_t v = (p >> shift & 0xff) * 255 / a;
                out |= (v > 255 ? 255 : v) << shift;
            }
        }
        to[x] = out;
    }
}

/* --- the app's windows --------------------------------------------------------------------------- */

/* --- copy and paste ----------------------------------------------------------------------------
 *
 * Between Linux apps: all are on this one seat, and wlroots passes what one
 * offers to whichever has the keyboard; the data goes from app to app through
 * a pipe. Two clipboards, as on any Linux desktop: what's copied, and what's
 * merely selected (pasted with the middle button). Only one user's apps run at
 * a time (platform/linuxuser.c), and both clipboards go with the app that
 * filled them. Nothing is taken while the screen is locked. LiteKern X's own
 * apps have no part in it. */

static void on_set_selection(struct wl_listener *l, void *data)
{
    (void)l;
    struct wlr_seat_request_set_selection_event *e = data;
    if (!blocked())
        wlr_seat_set_selection(seat, e->source, e->serial);
    else if (e->source)
        wlr_data_source_destroy(e->source);
}

static void on_set_primary(struct wl_listener *l, void *data)
{
    (void)l;
    struct wlr_seat_request_set_primary_selection_event *e = data;
    if (!blocked())
        wlr_seat_set_primary_selection(seat, e->source, e->serial);
    else if (e->source)
        wlr_primary_selection_source_destroy(e->source);
}

static void release_keys(struct wlapp *a);

/* The keyboard follows LiteKern's focus. */
static void set_active(struct top *t, int on)
{
    if (!t->xdg || t->active == on)
        return;
    t->active = on;
    wlr_xdg_toplevel_set_activated(t->xdg, on);
    if (on) {
        wlr_seat_keyboard_notify_enter(seat, t->xdg->surface, 0, 0, &keyboard.modifiers);
    } else {
        if (seat->keyboard_state.focused_surface == t->xdg->surface)
            wlr_seat_keyboard_notify_clear_focus(seat);
        release_keys(t->app);
    }
}

static void leave_pointer(struct top *t)
{
    if (t->xdg && seat->pointer_state.focused_surface == t->xdg->surface) {
        wlr_seat_pointer_notify_clear_focus(seat);
        wlr_seat_pointer_notify_frame(seat);
    }
    t->buttons = 0;
}

static void on_commit(struct wl_listener *l, void *data)
{
    (void)data;
    struct top *t = wl_container_of(l, t, commit);
    if (t->mapped && (t->xdg->surface->current.committed & WLR_SURFACE_STATE_BUFFER))
        show(t);
    arm_frame();
}

static void on_map(struct wl_listener *l, void *data)
{
    (void)data;
    struct top *t = wl_container_of(l, t, map);
    t->mapped = 1;
    t->retitle = 1;
    show(t);
    arm_frame();
}

static void on_unmap(struct wl_listener *l, void *data)
{
    (void)data;
    struct top *t = wl_container_of(l, t, unmap);
    t->mapped = 0;
    t->refused = 0;
}

static void drop_surface(struct top *t)
{
    if (!t->xdg)
        return;
    struct wl_listener *all[] = { &t->commit, &t->map, &t->unmap, &t->destroy, &t->title, &t->maximise,
                                  &t->minimise, &t->ping };
    for (unsigned i = 0; i < sizeof(all) / sizeof(all[0]); i++)
        wl_list_remove(&all[i]->link);
    t->xdg = 0;
    t->mapped = t->active = 0;
}

static void on_destroy(struct wl_listener *l, void *data)
{
    (void)data;
    struct top *t = wl_container_of(l, t, destroy);
    drop_surface(t);
}

static void on_title(struct wl_listener *l, void *data)
{
    (void)data;
    struct top *t = wl_container_of(l, t, title);
    t->retitle = 1;
}

static void on_maximise(struct wl_listener *l, void *data)
{
    (void)data;
    struct top *t = wl_container_of(l, t, maximise);
    t->ask_maximise = 1;
}

static void on_minimise(struct wl_listener *l, void *data)
{
    (void)data;
    struct top *t = wl_container_of(l, t, minimise);
    t->ask_minimise = 1;
}

/* Asked whether it's still there (with a request to close), and no answer. */
static void on_ping_timeout(struct wl_listener *l, void *data)
{
    (void)data;
    struct top *t = wl_container_of(l, t, ping);
    t->hung = 1;
}

static struct wlapp *app_of(struct wl_client *client)
{
    for (int i = 0; i < APPS; i++)
        if (apps[i].used && apps[i].client == client)
            return &apps[i];
    return 0;
}

static struct top *holder(struct wlapp *a, const struct wm_window *w)
{
    for (int i = 0; i < TOPS; i++)
        if (a->tops[i].used && a->tops[i].win == w)
            return &a->tops[i];
    return 0;
}

static struct top *top_of(struct wlapp *a, const struct wlr_xdg_surface *x)
{
    for (int i = 0; x && i < TOPS; i++)
        if (a->tops[i].used && a->tops[i].xdg == x)
            return &a->tops[i];
    return 0;
}

/* --- menus and other popups -------------------------------------------------------------------------- */

/* The ones with a picture to the shell, bottom first. */
static void publish(void)
{
    struct shell_popup list[SHELL_POPUPS];
    int n = 0;
    for (int i = 0; i < npops; i++)
        if (pops[i]->mapped && pops[i]->shown)
            list[n++] = (struct shell_popup){ pops[i]->all, pops[i]->px };
    n = xpopups(list, n);               /* X11 menus, on top */
    shell_popups_set(list, n);
    wm_present();
}

static struct pop *pop_of(const struct wlr_surface *s)
{
    for (int i = 0; s && i < npops; i++)
        if (pops[i]->xdg->surface == s)
            return pops[i];
    return 0;
}

/* Where a surface's window geometry starts on the screen. */
static int origin(struct wlapp *a, const struct wlr_surface *s, int *x, int *y, struct wm_window **root)
{
    struct pop *p = pop_of(s);
    if (p) {
        *x = p->body.x;
        *y = p->body.y;
        *root = p->root;
        return 1;
    }
    for (int i = 0; i < TOPS; i++) {
        struct top *t = &a->tops[i];
        if (t->used && t->xdg && t->win && t->xdg->surface == s) {
            struct gfx_rect c = wm_content_rect(t->win);
            *x = c.x;
            *y = c.y;
            *root = t->win;
            return 1;
        }
    }
    return 0;
}

/* Where it goes, and its picture. */
static void pop_show(struct pop *p)
{
    struct wlr_surface *s = p->xdg->surface;
    struct wlr_buffer *source = s->buffer ? s->buffer->source : 0;
    void *data;
    uint32_t format;
    size_t stride;
    int px, py;
    struct wm_window *root;
    if (!origin(p->app, p->xdg->popup->parent, &px, &py, &root) || !source ||
        !wlr_buffer_begin_data_ptr_access(source, WLR_BUFFER_DATA_PTR_ACCESS_READ, &data, &format, &stride))
        return;
    struct wlr_box g;
    wlr_xdg_surface_get_geometry(p->xdg, &g);
    p->body = (struct gfx_rect){ px + p->xdg->popup->geometry.x, py + p->xdg->popup->geometry.y,
                                 g.width, g.height };
    struct gfx_rect area = wm_area();
    /* No bigger than the screen, whatever the app made. */
    int w = source->width < area.x + area.w ? source->width : area.x + area.w;
    int h = source->height < area.y + area.h ? source->height : area.y + area.h;
    if ((format == DRM_FORMAT_ARGB8888 || format == DRM_FORMAT_XRGB8888) && w > 0 && h > 0) {
        if ((size_t)w * h > p->room) {
            /* The shell must let go of the old picture before it's freed. */
            p->shown = 0;
            publish();
            free(p->px);
            p->px = malloc((size_t)w * h * 4);
            p->room = p->px ? (size_t)w * h : 0;
        }
        if (p->px) {
            for (int y = 0; y < h; y++)
                unmultiply(p->px + (size_t)y * w, (const uint32_t *)((const uint8_t *)data + (size_t)y * stride),
                           w, format);
            p->all = (struct gfx_rect){ p->body.x - g.x, p->body.y - g.y, w, h };
            if (!p->shown)
                kprintf("wayland: a popup, %dx%d at %d,%d\n", p->body.w, p->body.h, p->body.x, p->body.y);
            p->shown = 1;
        }
    }
    wlr_buffer_end_data_ptr_access(source);
    publish();
}

static void on_pop_commit(struct wl_listener *l, void *data)
{
    (void)data;
    struct pop *p = wl_container_of(l, p, commit);
    if (p->mapped)
        pop_show(p);
    arm_frame();
}

static void on_pop_map(struct wl_listener *l, void *data)
{
    (void)data;
    struct pop *p = wl_container_of(l, p, map);
    p->mapped = 1;
    pop_show(p);
    arm_frame();
}

static void on_pop_unmap(struct wl_listener *l, void *data)
{
    (void)data;
    struct pop *p = wl_container_of(l, p, unmap);
    p->mapped = p->shown = 0;
    publish();
}

static void pop_forget(struct pop *p)
{
    struct wl_listener *all[] = { &p->commit, &p->map, &p->unmap, &p->destroy };
    for (unsigned i = 0; i < sizeof(all) / sizeof(all[0]); i++)
        wl_list_remove(&all[i]->link);
    int at = 0;
    while (at < npops && pops[at] != p)
        at++;
    if (at < npops) {
        memmove(&pops[at], &pops[at + 1], (size_t)(npops - at - 1) * sizeof(pops[0]));
        npops--;
    }
    publish();                          /* before its picture goes */
    free(p->px);
    free(p);
}

static void on_pop_destroy(struct wl_listener *l, void *data)
{
    (void)data;
    struct pop *p = wl_container_of(l, p, destroy);
    pop_forget(p);
}

static void new_popup(struct wlapp *a, struct wlr_xdg_surface *x)
{
    int px, py;
    struct wm_window *root;
    struct pop *p = npops < SHELL_POPUPS && x->popup->parent && origin(a, x->popup->parent, &px, &py, &root)
                        ? calloc(1, sizeof(*p)) : 0;
    if (!p) {
        kprintf("wayland: a popup that can't be shown\n");
        wlr_xdg_popup_destroy(x);
        return;
    }
    p->app = a;
    p->xdg = x;
    p->root = root;
    p->root_at = wm_content_rect(root);
    p->commit.notify = on_pop_commit;
    wl_signal_add(&x->surface->events.commit, &p->commit);
    p->map.notify = on_pop_map;
    wl_signal_add(&x->events.map, &p->map);
    p->unmap.notify = on_pop_unmap;
    wl_signal_add(&x->events.unmap, &p->unmap);
    p->destroy.notify = on_pop_destroy;
    wl_signal_add(&x->events.destroy, &p->destroy);
    pops[npops++] = p;
    /* Keep it on the screen: wlroots flips, slides or shrinks it, as the app
     * allows. The box is as its window sees the screen. */
    struct gfx_rect c = wm_content_rect(root), area = wm_area();
    struct wlr_box screen = { area.x - c.x, area.y - c.y, area.w, area.h };
    wlr_xdg_popup_unconstrain_from_box(x->popup, &screen);
}

/* Close `a`'s popups (NULL: everyone's), the newest first, as the protocol
 * wants. */
static void close_popups(const struct wlapp *a)
{
    for (;;) {
        int i = npops - 1;
        while (i >= 0 && a && pops[i]->app != a)
            i--;
        if (i < 0)
            return;
        struct pop *p = pops[i];
        struct wlr_xdg_surface *x = p->xdg;
        pop_forget(p);                  /* first: we're done with it, whatever the app does */
        wlr_xdg_popup_destroy(x);
    }
}

/* The newest menu that has the mouse. */
static struct pop *menu(void)
{
    for (int i = npops - 1; i >= 0; i--)
        if (pops[i]->mapped && pops[i]->xdg->popup->seat)
            return pops[i];
    return 0;
}

static void send_buttons(uint8_t now)
{
    static const struct { uint8_t bit; uint32_t code; } b[] = {
        { MOUSE_LEFT, EV_BTN_LEFT }, { MOUSE_RIGHT, EV_BTN_RIGHT }, { MOUSE_MIDDLE, EV_BTN_MIDDLE } };
    for (int i = 0; i < 3; i++)
        if ((now ^ seat_buttons) & b[i].bit)
            wlr_seat_pointer_notify_button(seat, now_ms(), b[i].code,
                                           now & b[i].bit ? WLR_BUTTON_PRESSED : WLR_BUTTON_RELEASED);
    seat_buttons = now;
}

static int within(struct gfx_rect r, int x, int y)
{
    return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
}

/* The mouse while a menu is open (kernel/desktop.h): to the menu under it, or
 * to the window it hangs from (to move along a menu bar). Anywhere else, a
 * click closes the menus and does nothing more. */
static int popup_pointer(int x, int y, uint8_t buttons, int notches)
{
    if (swallow) {
        swallow = buttons != 0;
        return 1;
    }
    if (xpopup_pointer(x, y, buttons, notches))
        return 1;
    struct pop *m = blocked() ? 0 : menu();
    if (!m)
        return 0;
    struct wlr_surface *to = 0;
    double sx = 0, sy = 0;
    for (int i = npops - 1; i >= 0 && !to; i--)
        if (pops[i]->app == m->app && pops[i]->shown && within(pops[i]->body, x, y)) {
            to = pops[i]->xdg->surface;
            sx = x - pops[i]->all.x;
            sy = y - pops[i]->all.y;
        }
    if (!to && within(wm_content_rect(m->root), x, y))
        for (int i = 0; i < TOPS && !to; i++) {
            struct top *t = &m->app->tops[i];
            if (t->used && t->xdg && t->win == m->root) {
                struct wlr_box g;
                wlr_xdg_surface_get_geometry(t->xdg, &g);
                struct gfx_rect c = wm_content_rect(t->win);
                to = t->xdg->surface;
                sx = x - c.x + g.x;
                sy = y - c.y + g.y;
            }
        }
    if (!to) {
        if (buttons & ~seat_buttons) {          /* a new press */
            close_popups(m->app);
            wlr_seat_pointer_notify_clear_focus(seat);
            seat_buttons = 0;
            swallow = 1;
        } else {
            send_buttons(buttons);              /* a release, still the app's */
            if (!buttons && seat->pointer_state.focused_surface) {
                wlr_seat_pointer_notify_clear_focus(seat);
            }
        }
    } else {
        if (seat->pointer_state.focused_surface != to) {
            wlr_seat_pointer_notify_enter(seat, to, sx, sy);
        }
        wlr_seat_pointer_notify_motion(seat, now_ms(), sx, sy);
        send_buttons(buttons);
        if (notches)
            wlr_seat_pointer_notify_axis(seat, now_ms(), WLR_AXIS_ORIENTATION_VERTICAL, 15.0 * notches,
                                         notches, WLR_AXIS_SOURCE_WHEEL);
    }
    wlr_seat_pointer_notify_frame(seat);
    wl_display_flush_clients(display);
    return 1;
}

static void on_new_surface(struct wl_listener *l, void *data)
{
    (void)l;
    struct wlr_xdg_surface *x = data;
    if (x->role == WLR_XDG_SURFACE_ROLE_POPUP) {
        struct wlapp *owner = app_of(wl_resource_get_client(x->resource));
        if (owner)
            new_popup(owner, x);
        return;
    }
    if (x->role != WLR_XDG_SURFACE_ROLE_TOPLEVEL)
        return;
    struct wlapp *a = app_of(wl_resource_get_client(x->resource));
    if (!a)
        return;
    struct top *t = 0;
    for (int i = 0; i < TOPS && !t; i++)
        if (!a->tops[i].used)
            t = &a->tops[i];
    if (!t) {
        kprintf("wayland: too many windows: one isn't shown\n");
        return;
    }
    memset(t, 0, sizeof(*t));
    t->used = 1;
    t->app = a;
    t->xdg = x;
    t->commit.notify = on_commit;
    wl_signal_add(&x->surface->events.commit, &t->commit);
    t->map.notify = on_map;
    wl_signal_add(&x->events.map, &t->map);
    t->unmap.notify = on_unmap;
    wl_signal_add(&x->events.unmap, &t->unmap);
    t->destroy.notify = on_destroy;
    wl_signal_add(&x->events.destroy, &t->destroy);
    t->ping.notify = on_ping_timeout;
    wl_signal_add(&x->events.ping_timeout, &t->ping);
    t->title.notify = on_title;
    wl_signal_add(&x->toplevel->events.set_title, &t->title);
    t->maximise.notify = on_maximise;
    wl_signal_add(&x->toplevel->events.request_maximize, &t->maximise);
    t->minimise.notify = on_minimise;
    wl_signal_add(&x->toplevel->events.request_minimize, &t->minimise);
    /* "Tiled" on every side: no shadow or round corners of its own. */
    wlr_xdg_toplevel_set_tiled(x, TILED);
    if (!main_held(a)) {           /* the main window: exactly its content */
        t->win = a->win;
        t->user_sized = 1;
        struct gfx_surface *c = wm_content(a->win);
        wlr_xdg_toplevel_set_size(x, (uint32_t)c->w, (uint32_t)c->h);
    }                                   /* others choose their own size */
}

/* LiteKern X draws the frame: apps that can, leave theirs off. */
static void on_new_decoration(struct wl_listener *l, void *data)
{
    (void)l;
    wlr_xdg_toplevel_decoration_v1_set_mode(data, WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
}

/* The app's title as LiteKern X's fonts can show it: plain ASCII. */
static void plain_title(char *out, size_t max, const char *in)
{
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && n + 1 < max; p++) {
        if (*p >= 0x80) {
            if ((*p & 0xc0) == 0x80)
                continue;               /* the rest of a character already marked */
            /* Dashes are common in titles ("name - App"). */
            out[n++] = p[0] == 0xe2 && p[1] == 0x80 && (p[2] == 0x93 || p[2] == 0x94) ? '-' : '?';
        } else if (*p >= ' ') {
            out[n++] = (char)*p;
        }
    }
    out[n] = 0;
}

static void app_size(struct top *t, int *w, int *h)
{
    struct wlr_box g;
    wlr_xdg_surface_get_geometry(t->xdg, &g);
    *w = g.width > 0 ? g.width : t->xdg->surface->current.width;
    *h = g.height > 0 ? g.height : t->xdg->surface->current.height;
}

/* What a LiteKern window adds around its content. */
static void frame_size(int *w, int *h)
{
    *w = 2;
    *h = theme_get()->headerbar_h + 2;
}

/* A LiteKern window for another of the app's windows, over the one it
 * belongs to. */
static void open_window(struct wlapp *a, struct top *t)
{
    int extra = 0;
    for (int i = 0; i < TOPS; i++)
        extra += a->tops[i].used && a->tops[i].win && a->tops[i].win != a->win;
    int cw, ch, fw, fh;
    app_size(t, &cw, &ch);
    frame_size(&fw, &fh);
    char title[WM_TITLE_MAX];
    plain_title(title, sizeof(title), t->xdg->toplevel->title ? t->xdg->toplevel->title : "");
    /* Dialogs can be much smaller than LiteKern X's own windows. */
    int min_w = cw + fw < 160 ? cw + fw : 160, min_h = ch + fh < 100 ? ch + fh : 100;
    struct wm_window *w = extra < EXTRA_MAX && cw > 0 && ch > 0
                              ? wm_create(title, cw + fw, ch + fh, min_w, min_h) : 0;
    if (!w) {
        kprintf("wayland: no room for another window\n");
        t->refused = 1;
        wlr_xdg_toplevel_send_close(t->xdg);
        return;
    }
    wm_set_owner(w, wm_owner(a->win));
    shell_window_focus_changed();       /* the dock and top bar: it's this app's */
    wm_set_wants_releases(w);
    t->win = w;
    t->retitle = 0;
    t->was_minimised = 0;
    struct top *parent = top_of(a, t->xdg->toplevel->parent);
    if (parent && parent->win) {
        struct gfx_rect p = wm_rect(parent->win), r = wm_rect(w);
        wm_move_resize(w, (struct gfx_rect){ p.x + (p.w - r.w) / 2, p.y + (p.h - r.h) / 2, r.w, r.h });
    }
    struct gfx_surface *c = wm_content(w);
    t->seen_w = cw;
    t->seen_h = ch;
    t->set_w = c->w;
    t->set_h = c->h;
    if (c->w != cw || c->h != ch)       /* it didn't fit as it is */
        wlr_xdg_toplevel_set_size(t->xdg, (uint32_t)c->w, (uint32_t)c->h);
    kprintf("wayland: another window, %dx%d%s: %s\n", c->w, c->h, parent ? ", over its parent" : "", title);
    show(t);
}

/* Until it's resized here, another window is the size the app makes it. */
static void follow_size(struct top *t)
{
    int cw, ch, fw, fh;
    app_size(t, &cw, &ch);
    if (t->user_sized || wm_is_maximised(t->win) || cw <= 0 || ch <= 0 ||
        (cw == t->seen_w && ch == t->seen_h))
        return;
    t->seen_w = cw;
    t->seen_h = ch;
    frame_size(&fw, &fh);
    struct gfx_rect r = wm_rect(t->win);
    struct gfx_rect to = { r.x + (r.w - cw - fw) / 2, r.y, cw + fw, ch + fh };
    struct gfx_surface *c = wm_content(t->win);
    if (to.w == r.w && to.h == r.h)
        return;
    wm_move_resize(t->win, to);
    t->set_w = c->w;
    t->set_h = c->h;
    show(t);
    wm_present();
}

/* The app's smallest size becomes its window's. */
static void apply_min(struct wlapp *a, struct top *t)
{
    int mw = (int)t->xdg->toplevel->current.min_width, mh = (int)t->xdg->toplevel->current.min_height;
    if (mw == t->min_w && mh == t->min_h)
        return;
    t->min_w = mw;
    t->min_h = mh;
    int fw, fh, least_w = t->win == a->win ? WM_MIN_W : 160, least_h = t->win == a->win ? WM_MIN_H : 100;
    frame_size(&fw, &fh);
    wm_set_min_size(t->win, mw + fw > least_w ? mw + fw : least_w, mh + fh > least_h ? mh + fh : least_h);
}

/* Open and close LiteKern windows to match the app's. */
static void sync_windows(struct wlapp *a)
{
    for (int i = 0; i < TOPS; i++) {
        struct top *t = &a->tops[i];
        if (!t->used)
            continue;
        if (!t->xdg) {                  /* destroyed */
            struct wm_window *w = t->win;
            if (w && w != a->win) {
                t->win = 0;
                desktop_window_gone(w, 0);
            } else if (w) {
                /* The main one, with the app carrying on: another of its
                 * windows becomes the main one. With none, it stays for
                 * what the app makes next (or until the app ends). */
                struct top *next = 0;
                for (int k = 0; k < TOPS && !next; k++)
                    if (a->tops[k].used && a->tops[k].mapped && a->tops[k].win && a->tops[k].win != w)
                        next = &a->tops[k];
                if (next) {
                    t->win = 0;
                    a->win = next->win;
                    desktop_window_gone(w, next->win);
                }
            }
            t->used = 0;
            continue;
        }
        if (!t->mapped) {
            if (t->win && t->win != a->win) {
                struct wm_window *w = t->win;
                t->win = 0;
                t->shown = 0;
                desktop_window_gone(w, 0);
            }
            continue;
        }
        if (!t->win) {
            if (!main_held(a)) {
                t->win = a->win;
                struct gfx_surface *c = wm_content(a->win);
                t->user_sized = 1;
                wlr_xdg_toplevel_set_size(t->xdg, (uint32_t)c->w, (uint32_t)c->h);
                show(t);
            } else if (!t->refused) {
                open_window(a, t);
            }
            if (!t->win)
                continue;
        }
        if (t->retitle) {
            t->retitle = 0;
            char title[WM_TITLE_MAX];
            plain_title(title, sizeof(title), t->xdg->toplevel->title ? t->xdg->toplevel->title : "");
            if (title[0] && strcmp(title, wm_title(t->win))) {
                wm_set_title(t->win, title);
                wm_present();
            }
        }
        apply_min(a, t);
        if (t->win != a->win)
            follow_size(t);
        /* What it asks for itself: never while the screen is locked. */
        if (t->ask_maximise) {
            t->ask_maximise = 0;
            int want = t->xdg->toplevel->requested.maximized;
            if (!blocked() && want != wm_is_maximised(t->win) && !wm_is_minimised(t->win))
                shell_window_maximise(t->win, want, wm_rect(t->win));
            struct gfx_surface *c = wm_content(t->win);     /* an answer either way */
            wlr_xdg_toplevel_set_size(t->xdg, (uint32_t)c->w, (uint32_t)c->h);
        }
        if (t->ask_minimise) {
            t->ask_minimise = 0;
            if (!blocked() && !wm_is_minimised(t->win))
                shell_window_minimise(t->win);
        }
        if (t->sent_maximised != wm_is_maximised(t->win)) {
            t->sent_maximised = wm_is_maximised(t->win);
            wlr_xdg_toplevel_set_maximized(t->xdg, t->sent_maximised);
        }
    }
}

/* A window and those it belongs to, or that belong to it, minimise and come
 * back together; and a dialog stays in front of its window. */
static void keep_families(struct wlapp *a)
{
    for (int i = 0; i < TOPS; i++) {
        struct top *t = &a->tops[i];
        if (!t->used || !t->xdg || !t->win || wm_is_minimised(t->win) == t->was_minimised)
            continue;
        int m = t->was_minimised = wm_is_minimised(t->win);
        for (int k = 0; k < TOPS; k++) {
            struct top *r = &a->tops[k];
            if (r == t || !r->used || !r->xdg || !r->win || wm_is_minimised(r->win) == m)
                continue;
            if (r->xdg->toplevel->parent == t->xdg || t->xdg->toplevel->parent == r->xdg) {
                wm_set_minimised(r->win, m);
                r->was_minimised = m;
                wm_present();
            }
        }
    }
    if (blocked() || wm_grabbed())
        return;
    struct top *front = wm_focused() ? holder(a, wm_focused()) : 0;
    if (!front || !front->xdg)
        return;
    for (int k = 0; k < TOPS; k++) {
        struct top *child = &a->tops[k];
        if (child->used && child->xdg && child->mapped && child->win && !wm_is_minimised(child->win) &&
            child->xdg->toplevel->parent == front->xdg) {
            wm_focus(child->win);
            wm_present();
            return;                     /* its own dialog, if any, next turn */
        }
    }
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

static void release_keys(struct wlapp *a)
{
    while (a->nheld)
        keyboard_key(a->held[--a->nheld], 0);   /* its releases won't come to it */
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

#include "platform/wayland/xwindows.inc"

static void pointer_event(struct top *t, const struct wm_event *ev)
{
    struct gfx_surface *c = wm_content(t->win);
    int outside = ev->x < 0 || ev->y < 0 || ev->x >= c->w || ev->y >= c->h;
    if (outside && !ev->buttons && !t->buttons) {
        leave_pointer(t);
        return;
    }
    struct wlr_box g;
    wlr_xdg_surface_get_geometry(t->xdg, &g);
    double x = ev->x + g.x, y = ev->y + g.y;
    if (seat->pointer_state.focused_surface != t->xdg->surface) {
        wlr_seat_pointer_notify_enter(seat, t->xdg->surface, x, y);
    }
    wlr_seat_pointer_notify_motion(seat, now_ms(), x, y);
    send_buttons(ev->buttons);
    t->buttons = ev->buttons;
    wlr_seat_pointer_notify_frame(seat);
    if (outside && !ev->buttons)
        leave_pointer(t);
}

/* A window's close button (or a log out). It's a request: an app with
 * something unsaved may ask first, and take as long as it's answered. One
 * that no longer answers at all is stopped (on_ping_timeout). */
static void close_asked(struct wlapp *a, struct top *t)
{
    if (t && t->xdg && t->mapped) {
        wlr_xdg_toplevel_send_close(t->xdg);
        wlr_xdg_surface_ping(t->xdg);
    } else if (!a->close_at) {
        kill(a->pid, SIGTERM);          /* no window yet to ask */
        a->close_at = now_ms() + CLOSE_MS;
    }
}

static void window_events(struct wlapp *a, struct wm_window *w)
{
    int locked = blocked();
    struct wm_event ev;
    while (wm_poll_event(w, &ev)) {
        struct xwin *xw = xholder(a, w);
        if (xw) {                       /* it shows an X11 window */
            xevent(a, xw, &ev);
            continue;
        }
        struct top *t = holder(a, w);
        if (ev.type == WM_EVENT_CLOSE) {
            close_asked(a, t);
        } else if (locked || !t || !t->xdg || !t->mapped) {
            continue;                   /* nothing typed or clicked reaches it */
        } else if (ev.type == WM_EVENT_KEY && t->active) {
            uint32_t code = evdev_code(ev.key.key);
            if (code)
                send_key(a, code, ev.key.pressed);
        } else if (ev.type == WM_EVENT_POINTER) {
            pointer_event(t, &ev);
        } else if (ev.type == WM_EVENT_SCROLL && seat->pointer_state.focused_surface == t->xdg->surface) {
            wlr_seat_pointer_notify_axis(seat, now_ms(), WLR_AXIS_ORIENTATION_VERTICAL, 15.0 * ev.id,
                                         ev.id, WLR_AXIS_SOURCE_WHEEL);
            wlr_seat_pointer_notify_frame(seat);
        } else if (ev.type == WM_EVENT_RESIZE) {
            if (ev.x != t->set_w || ev.y != t->set_h) {
                t->user_sized = 1;
                wlr_xdg_toplevel_set_size(t->xdg, (uint32_t)ev.x, (uint32_t)ev.y);
            }
            show(t);                    /* the old picture, until the new one comes */
        }
    }
}

int wlapp_turn(struct wlapp *a)
{
    sync_windows(a);
    keep_families(a);
    for (int i = 0; i < XWINS; i++)     /* X windows that couldn't be placed before */
        if (xwins[i].used && !xwins[i].app && xwins[i].x && xwins[i].mapped)
            xwins[i].app = xowner(&xwins[i]);
    xsync(a);
    int locked = blocked();
    if (locked) {
        close_popups(0);
        seat_buttons = 0;
        swallow = 0;
    }
    /* Popups close when their window moves, or is no longer the one in use. */
    for (int i = 0; i < npops; i++) {
        struct pop *p = pops[i];
        if (p->app != a)
            continue;
        int there = 0;
        for (int k = 0; k < TOPS && !there; k++)
            there = a->tops[k].used && a->tops[k].xdg && a->tops[k].mapped && a->tops[k].win == p->root;
        if (there) {
            struct gfx_rect c = wm_content_rect(p->root);
            there = wm_focused() == p->root && !wm_is_minimised(p->root) && c.x == p->root_at.x &&
                    c.y == p->root_at.y && c.w == p->root_at.w && c.h == p->root_at.h;
        }
        if (!there) {
            close_popups(a);
            break;
        }
    }
    /* Away from the one that has it first, then to the one that gets it. */
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < TOPS; i++) {
            struct top *t = &a->tops[i];
            if (!t->used || !t->xdg)
                continue;
            int focused = !locked && t->mapped && t->win && wm_focused() == t->win && !wm_is_minimised(t->win);
            if (locked)
                leave_pointer(t);
            if (focused == pass)
                set_active(t, focused);
            /* A menu took the keyboard and has closed: back to its window. */
            if (pass && t->active && !seat->keyboard_state.focused_surface)
                wlr_seat_keyboard_notify_enter(seat, t->xdg->surface, 0, 0, &keyboard.modifiers);
        }
    xfocus(a, 0);
    xfocus(a, 1);
    window_events(a, a->win);
    for (int i = 0; i < XWINS; i++)
        if (xwins[i].used && xwins[i].app == a && xwins[i].win && xwins[i].win != a->win)
            window_events(a, xwins[i].win);
    for (int i = 0; i < TOPS; i++) {
        struct top *t = &a->tops[i];
        if (t->used && t->win && t->win != a->win)
            window_events(a, t->win);
        if (t->used && t->hung) {
            t->hung = 0;
            kprintf("wayland: it stopped answering: stopped\n");
            kill(a->pid, SIGKILL);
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

struct wm_window *wlapp_window(const struct wlapp *a)
{
    return a->win;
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
        !(compositor = wlr_compositor_create(display, renderer)) || !wlr_data_device_manager_create(display))
        goto fail;
    struct wlr_xdg_shell *shell = wlr_xdg_shell_create(display);
    struct wlr_xdg_decoration_manager_v1 *decorations = wlr_xdg_decoration_manager_v1_create(display);
    /* GTK 3 only knows this older way of being told to leave its frame off. */
    struct wlr_server_decoration_manager *older = wlr_server_decoration_manager_create(display);
    seat = wlr_seat_create(display, "seat0");
    if (!shell || !decorations || !older || !seat ||
        !wl_global_create(display, &wl_output_interface, 3, 0, output_bind))
        goto fail;
    wlr_server_decoration_manager_set_default_mode(older, WLR_SERVER_DECORATION_MANAGER_MODE_SERVER);
    new_surface.notify = on_new_surface;
    wl_signal_add(&shell->events.new_surface, &new_surface);
    new_decoration.notify = on_new_decoration;
    wl_signal_add(&decorations->events.new_toplevel_decoration, &new_decoration);
    shell_popup_input(popup_pointer);
    if (!wlr_primary_selection_v1_device_manager_create(display))
        goto fail;
    set_selection.notify = on_set_selection;
    wl_signal_add(&seat->events.request_set_selection, &set_selection);
    set_primary.notify = on_set_primary;
    wl_signal_add(&seat->events.request_set_primary_selection, &set_primary);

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
static void run(const char *command, int fd, const struct linuxuser *as)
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
    setenv("GDK_BACKEND", "wayland,x11", 1);   /* X11 only if it can't do Wayland */
    if (app_display)
        setenv("DISPLAY", app_display, 1);
    setenv("NO_AT_BRIDGE", "1", 1);     /* no accessibility service to look for */
    /* The program and its options (no shell): each word ended by DESKTOPAPPS_END,
     * so that one may hold a space (platform/desktopapps.h), or else split at
     * spaces. */
    const char *between = strchr(command, DESKTOPAPPS_END) ? (const char[]){ DESKTOPAPPS_END, 0 } : " ";
    static char words[256];
    char *argv[16];
    int n = 0;
    snprintf(words, sizeof(words), "%s", command);
    for (char *s = strtok(words, between); s && n < 15; s = strtok(0, between))
        argv[n++] = s;
    argv[n] = 0;
    if (n)
        execv(argv[0], argv);
    _exit(127);
}

struct wlapp *wlapp_start(struct wm_window *w, const char *command, const struct linuxuser *as, int *pid)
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
    a->started = now_ms();
    app_display = x_display(as);
    a->pid = fork();
    if (!a->pid)
        run(command, sv[1], as);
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
    close_popups(a);
    xforget(a);
    for (int i = 0; i < TOPS; i++)
        if (a->tops[i].used) {
            set_active(&a->tops[i], 0);
            leave_pointer(&a->tops[i]);
        }
    if (a->client)
        wl_client_destroy(a->client);   /* its surfaces go with it */
    for (int i = 0; i < TOPS; i++) {
        struct top *t = &a->tops[i];
        if (!t->used)
            continue;
        drop_surface(t);
        struct wm_window *w = t->win;
        t->win = 0;
        t->used = 0;
        if (w && w != a->win)           /* the main one is lkx.c's to close */
            desktop_window_gone(w, 0);
    }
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
