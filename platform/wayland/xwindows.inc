/* LiteKern X on Debian — X11 apps, through Xwayland (docs/DEBIAN-PLAN.md,
 * stage 3, part 6). Part of wayland.c (included there): it works on the same
 * apps and windows.
 *
 * One Xwayland, started when an app first asks for it, and always as the
 * logged-in user's Linux account (platform/tools/lkx-xwayland.c). Its windows
 * get LiteKern windows like any other. X apps place themselves in the
 * screen's coordinates, so each window is told it sits exactly where its
 * content is shown; their menus and tooltips ("override redirect") are then
 * drawn where they ask, above everything, as other popups are. */

#define XWINS 24
#define XCLOSE_MS 10000         /* nothing drawn for this long after Close, and Close
                                 * pressed again: it's frozen, and stopped */

struct xwin {
    int used;
    struct wlr_xwayland_surface *x;     /* NULL once destroyed */
    struct wlapp *app;                  /* NULL: nobody's yet */
    struct wm_window *win;              /* managed windows only */
    struct wlr_surface *watched;        /* its surface, while mapped */
    int mapped, active, retitle, shown;
    struct gfx_rect told;               /* where X was last told it is */
    uint8_t buttons;
    uint32_t closed_at;
    uint32_t *px;                       /* a menu's picture, for the shell */
    size_t room;
    int pictured;
    struct gfx_rect at;
    struct wl_listener map, unmap, destroy, configure, title, commit, surface_gone;
};

static struct xwin xwins[XWINS];
static struct wlr_xwayland *xwayland;
static uint32_t xwayland_uid;
static struct wl_listener x_ready, x_new;

static struct xwin *xholder(const struct wlapp *a, const struct wm_window *w)
{
    for (int i = 0; w && i < XWINS; i++)
        if (xwins[i].used && xwins[i].app == a && xwins[i].win == w)
            return &xwins[i];
    return 0;
}

/* Is `a`'s main window showing something already? */
static int main_held(struct wlapp *a)
{
    return holder(a, a->win) || xholder(a, a->win);
}

/* The menus to the shell too, after the other popups (publish()). */
static int xpopups(struct shell_popup *list, int n)
{
    for (int i = 0; i < XWINS && n < SHELL_POPUPS && !blocked(); i++)
        if (xwins[i].used && xwins[i].mapped && xwins[i].pictured && xwins[i].app)
            list[n++] = (struct shell_popup){ xwins[i].at, xwins[i].px };
    return n;
}

/* A menu's picture, where it asks to be. */
static void xpopup_show(struct xwin *w)
{
    struct wlr_surface *s = w->watched;
    struct wlr_buffer *source = s && s->buffer ? s->buffer->source : 0;
    void *data;
    uint32_t format;
    size_t stride;
    if (!source || !wlr_buffer_begin_data_ptr_access(source, WLR_BUFFER_DATA_PTR_ACCESS_READ, &data,
                                                     &format, &stride))
        return;
    struct gfx_rect area = wm_area();
    int cw = source->width < area.x + area.w ? source->width : area.x + area.w;
    int ch = source->height < area.y + area.h ? source->height : area.y + area.h;
    if ((format == DRM_FORMAT_ARGB8888 || format == DRM_FORMAT_XRGB8888) && cw > 0 && ch > 0) {
        if ((size_t)cw * ch > w->room) {
            w->pictured = 0;
            publish();                  /* the shell lets go of the old one first */
            free(w->px);
            w->px = malloc((size_t)cw * ch * 4);
            w->room = w->px ? (size_t)cw * ch : 0;
        }
        if (w->px) {
            for (int y = 0; y < ch; y++)
                unmultiply(w->px + (size_t)y * cw, (const uint32_t *)((const uint8_t *)data + (size_t)y * stride),
                           cw, format);
            w->at = (struct gfx_rect){ w->x->x, w->x->y, cw, ch };
            w->pictured = 1;
        }
    }
    wlr_buffer_end_data_ptr_access(source);
    publish();
}

/* A managed window's picture into its LiteKern window. */
static void xshow(struct xwin *w)
{
    if (!w->win || !w->watched || !w->watched->buffer)
        return;
    struct wlr_buffer *source = w->watched->buffer->source;
    void *data;
    uint32_t format;
    size_t stride;
    if (!source || !wlr_buffer_begin_data_ptr_access(source, WLR_BUFFER_DATA_PTR_ACCESS_READ, &data,
                                                     &format, &stride))
        return;
    if (format == DRM_FORMAT_ARGB8888 || format == DRM_FORMAT_XRGB8888) {
        struct gfx_surface *c = wm_content(w->win);
        int cw = source->width > c->w ? c->w : source->width, ch = source->height > c->h ? c->h : source->height;
        for (int y = 0; y < c->h; y++) {
            uint32_t *to = c->px + (size_t)y * c->stride;
            int n = y < ch ? cw : 0;
            if (n)
                memcpy(to, (const uint8_t *)data + (size_t)y * stride, (size_t)n * 4);
            if (n < c->w)
                memset(to + n, 0, (size_t)(c->w - n) * 4);
        }
        wm_content_ready(w->win);
        wm_damage(w->win, 0, 0, c->w, c->h);
        wm_present();
        if (!w->shown) {
            w->shown = 1;
            kprintf("wayland: first picture (X11), %dx%d in a %dx%d window\n", source->width,
                    source->height, c->w, c->h);
        }
    }
    wlr_buffer_end_data_ptr_access(source);
}

static void xunwatch(struct xwin *w)
{
    if (!w->watched)
        return;
    wl_list_remove(&w->commit.link);
    wl_list_remove(&w->surface_gone.link);
    w->watched = 0;
}

/* It drew or opened something: it isn't frozen (it may be asking about
 * unsaved work), so none of its windows is waiting to be stopped. */
static void xanswered(const struct wlapp *a)
{
    for (int i = 0; a && i < XWINS; i++)
        if (xwins[i].used && xwins[i].app == a)
            xwins[i].closed_at = 0;
}

static void on_xcommit(struct wl_listener *l, void *data)
{
    (void)data;
    struct xwin *w = wl_container_of(l, w, commit);
    xanswered(w->app);
    if (w->mapped && w->x) {
        if (w->x->override_redirect)
            xpopup_show(w);
        else
            xshow(w);
    }
    arm_frame();
}

static void on_xsurface_gone(struct wl_listener *l, void *data)
{
    (void)data;
    struct xwin *w = wl_container_of(l, w, surface_gone);
    xunwatch(w);
}

/* Whose is it? The app whose session its process is in; failing a process ID
 * (old X apps give none), its parent's; failing that, the app started last
 * that shows nothing yet, or the one in front. */
static struct wlapp *xowner(const struct xwin *w)
{
    if (w->x->pid > 0) {
        pid_t session = getsid(w->x->pid);
        for (int i = 0; session > 0 && i < APPS; i++)
            if (apps[i].used && apps[i].pid == session)
                return &apps[i];
    }
    for (int i = 0; w->x->parent && i < XWINS; i++)
        if (xwins[i].used && xwins[i].x == w->x->parent && xwins[i].app)
            return xwins[i].app;
    struct wlapp *found = 0;
    for (int i = 0; !w->x->override_redirect && i < APPS; i++)
        if (apps[i].used && !main_held(&apps[i]) && (!found || apps[i].started > found->started))
            found = &apps[i];
    for (int i = 0; !found && i < APPS; i++)
        if (apps[i].used && wm_focused() && (holder(&apps[i], wm_focused()) || xholder(&apps[i], wm_focused())))
            found = &apps[i];
    return found;
}

static void on_xmap(struct wl_listener *l, void *data)
{
    (void)data;
    struct xwin *w = wl_container_of(l, w, map);
    if (!w->x->surface)
        return;
    xunwatch(w);
    w->watched = w->x->surface;
    w->commit.notify = on_xcommit;
    wl_signal_add(&w->watched->events.commit, &w->commit);
    w->surface_gone.notify = on_xsurface_gone;
    wl_signal_add(&w->watched->events.destroy, &w->surface_gone);
    w->mapped = 1;
    w->retitle = 1;
    if (!w->app)
        w->app = xowner(w);
    if (w->x->override_redirect)
        xpopup_show(w);
    arm_frame();
}

static void on_xunmap(struct wl_listener *l, void *data)
{
    (void)data;
    struct xwin *w = wl_container_of(l, w, unmap);
    xunwatch(w);
    w->mapped = w->pictured = 0;
    publish();
}

/* Gone for good, its LiteKern window (if any) already closed. */
static void xfree(struct xwin *w)
{
    w->pictured = 0;
    publish();
    free(w->px);
    memset(w, 0, sizeof(*w));
}

static void on_xdestroy(struct wl_listener *l, void *data)
{
    (void)data;
    struct xwin *w = wl_container_of(l, w, destroy);
    xunwatch(w);
    struct wl_listener *all[] = { &w->map, &w->unmap, &w->destroy, &w->configure, &w->title };
    for (unsigned i = 0; i < sizeof(all) / sizeof(all[0]); i++)
        wl_list_remove(&all[i]->link);
    w->x = 0;
    w->mapped = w->active = 0;
    if (!w->win)
        xfree(w);                       /* else xsync() closes the window first */
}

/* An X app asks to move or resize. A shown window stays where LiteKern has it;
 * one not shown yet, or a menu, goes where it asks. */
static void on_xconfigure(struct wl_listener *l, void *data)
{
    struct xwin *w = wl_container_of(l, w, configure);
    struct wlr_xwayland_surface_configure_event *e = data;
    if (w->win)
        wlr_xwayland_surface_configure(w->x, (int16_t)w->told.x, (int16_t)w->told.y, (uint16_t)w->told.w,
                                       (uint16_t)w->told.h);
    else
        wlr_xwayland_surface_configure(w->x, e->x, e->y, e->width, e->height);
}

static void on_xtitle(struct wl_listener *l, void *data)
{
    (void)data;
    struct xwin *w = wl_container_of(l, w, title);
    w->retitle = 1;
}

static void on_xnew(struct wl_listener *l, void *data)
{
    (void)l;
    struct wlr_xwayland_surface *x = data;
    struct xwin *w = 0;
    for (int i = 0; i < XWINS && !w; i++)
        if (!xwins[i].used)
            w = &xwins[i];
    if (!w) {
        kprintf("wayland: too many X11 windows: one isn't shown\n");
        return;
    }
    memset(w, 0, sizeof(*w));
    w->used = 1;
    w->x = x;
    w->map.notify = on_xmap;
    wl_signal_add(&x->events.map, &w->map);
    w->unmap.notify = on_xunmap;
    wl_signal_add(&x->events.unmap, &w->unmap);
    w->destroy.notify = on_xdestroy;
    wl_signal_add(&x->events.destroy, &w->destroy);
    w->configure.notify = on_xconfigure;
    wl_signal_add(&x->events.request_configure, &w->configure);
    w->title.notify = on_xtitle;
    wl_signal_add(&x->events.set_title, &w->title);
}

static void on_xready(struct wl_listener *l, void *data)
{
    (void)l, (void)data;
    wlr_xwayland_set_seat(xwayland, seat);
    kprintf("wayland: Xwayland ready\n");
}

/* Before an app of `as` starts: the display it may use for X11, or NULL. */
static const char *x_display(const struct linuxuser *as)
{
    if (xwayland && xwayland_uid != as->uid) {
        wlr_xwayland_destroy(xwayland);     /* the last user's: never shared */
        xwayland = 0;
    }
    if (!xwayland) {
        /* Only ever through our starter, which drops root. Without it, no X11:
         * wlroots would run the real one as the shell. */
        char self[400], starter[420], uid[16];
        ssize_t n = readlink("/proc/self/exe", self, sizeof(self) - 1);
        char *slash = n > 0 ? (self[n] = 0, strrchr(self, '/')) : 0;
        if (!slash)
            return 0;
        *slash = 0;
        snprintf(starter, sizeof(starter), "%s/lkx-xwayland", self);
        if (access(starter, X_OK) || access("/usr/bin/Xwayland", X_OK))
            return 0;
        snprintf(uid, sizeof(uid), "%u", as->uid);
        if (setenv("WLR_XWAYLAND", starter, 1) || setenv("LKX_X_UID", uid, 1))
            return 0;
        xwayland = wlr_xwayland_create(display, compositor, true);
        if (!xwayland) {
            kprintf("wayland: no X11: Xwayland couldn't be set up\n");
            return 0;
        }
        xwayland_uid = as->uid;
        x_ready.notify = on_xready;
        wl_signal_add(&xwayland->events.ready, &x_ready);
        x_new.notify = on_xnew;
        wl_signal_add(&xwayland->events.new_surface, &x_new);
    }
    return xwayland->display_name;
}

/* A LiteKern window for another of an app's X windows. */
static void xopen_window(struct wlapp *a, struct xwin *w)
{
    int extra = 0, fw, fh;
    for (int i = 0; i < XWINS; i++)
        extra += xwins[i].used && xwins[i].app == a && xwins[i].win && xwins[i].win != a->win;
    frame_size(&fw, &fh);
    char title[WM_TITLE_MAX];
    plain_title(title, sizeof(title), w->x->title ? w->x->title : "");
    int cw = w->x->width, ch = w->x->height;
    int min_w = cw + fw < 160 ? cw + fw : 160, min_h = ch + fh < 100 ? ch + fh : 100;
    struct wm_window *n = extra < EXTRA_MAX && cw > 0 && ch > 0
                              ? wm_create(title, cw + fw, ch + fh, min_w, min_h) : 0;
    if (!n) {
        kprintf("wayland: no room for another window\n");
        wlr_xwayland_surface_close(w->x);
        w->mapped = 0;
        return;
    }
    wm_set_owner(n, wm_owner(a->win));
    shell_window_focus_changed();
    wm_set_wants_releases(n);
    w->win = n;
}

/* Open and close LiteKern windows to match `a`'s X windows. */
static void xsync(struct wlapp *a)
{
    for (int i = 0; i < XWINS; i++) {
        struct xwin *w = &xwins[i];
        if (!w->used || w->app != a)
            continue;
        if (!w->x || !w->mapped || w->x->override_redirect) {
            struct wm_window *old = w->win;
            w->win = 0;
            w->shown = 0;
            if (old && old != a->win) {
                desktop_window_gone(old, 0);
            } else if (old) {           /* the main one: another takes its place */
                for (int k = 0; k < XWINS; k++)
                    if (xwins[k].used && xwins[k].app == a && xwins[k].mapped && xwins[k].win &&
                        xwins[k].win != old) {
                        a->win = xwins[k].win;
                        desktop_window_gone(old, a->win);
                        break;
                    }
            }
            if (!w->x)
                xfree(w);
            continue;
        }
        if (!w->win) {
            if (!main_held(a))
                w->win = a->win;
            else
                xopen_window(a, w);
            if (!w->win)
                continue;
            memset(&w->told, 0, sizeof(w->told));
            w->retitle = 1;
        }
        /* X is told it is where its content shows: menus then open in place. */
        struct gfx_rect c = wm_content_rect(w->win);
        if (!wm_is_minimised(w->win) &&
            (c.x != w->told.x || c.y != w->told.y || c.w != w->told.w || c.h != w->told.h)) {
            w->told = c;
            wlr_xwayland_surface_configure(w->x, (int16_t)c.x, (int16_t)c.y, (uint16_t)c.w, (uint16_t)c.h);
            xshow(w);
        }
        if (w->retitle) {
            w->retitle = 0;
            char title[WM_TITLE_MAX];
            plain_title(title, sizeof(title), w->x->title ? w->x->title : "");
            if (title[0] && strcmp(title, wm_title(w->win))) {
                wm_set_title(w->win, title);
                wm_present();
            }
        }
    }
}

/* The keyboard follows LiteKern's focus. `pass` 0 takes it away, 1 gives it. */
static void xfocus(struct wlapp *a, int pass)
{
    for (int i = 0; i < XWINS; i++) {
        struct xwin *w = &xwins[i];
        if (!w->used || w->app != a || !w->x)
            continue;
        int on = !blocked() && w->mapped && w->win && wm_focused() == w->win && !wm_is_minimised(w->win);
        if (blocked() && w->watched && seat->pointer_state.focused_surface == w->watched) {
            wlr_seat_pointer_notify_clear_focus(seat);
            w->buttons = 0;
        }
        if (on != pass || on == w->active)
            continue;
        w->active = on;
        wlr_xwayland_surface_activate(w->x, on);
        if (on && w->watched) {
            wlr_seat_keyboard_notify_enter(seat, w->watched, 0, 0, &keyboard.modifiers);
        } else if (!on) {
            if (w->watched && seat->keyboard_state.focused_surface == w->watched)
                wlr_seat_keyboard_notify_clear_focus(seat);
            release_keys(a);
        }
    }
}

static void xpointer(struct xwin *w, const struct wm_event *ev)
{
    struct gfx_surface *c = wm_content(w->win);
    int outside = ev->x < 0 || ev->y < 0 || ev->x >= c->w || ev->y >= c->h;
    int here = seat->pointer_state.focused_surface == w->watched;
    if (outside && !ev->buttons && !w->buttons) {
        if (here) {
            wlr_seat_pointer_notify_clear_focus(seat);
            wlr_seat_pointer_notify_frame(seat);
        }
        return;
    }
    if (!here)
        wlr_seat_pointer_notify_enter(seat, w->watched, ev->x, ev->y);
    wlr_seat_pointer_notify_motion(seat, now_ms(), ev->x, ev->y);
    send_buttons(ev->buttons);
    w->buttons = ev->buttons;
    wlr_seat_pointer_notify_frame(seat);
}

/* An event of a LiteKern window that shows an X window. */
static void xevent(struct wlapp *a, struct xwin *w, const struct wm_event *ev)
{
    if (ev->type == WM_EVENT_CLOSE) {
        /* Asked. Only one that has since done nothing at all is stopped. */
        if (w->closed_at && now_ms() - w->closed_at >= XCLOSE_MS) {
            kprintf("wayland: it didn't close: stopped\n");
            linuxapp_kill(a->pid, SIGKILL);
        } else if (w->x) {
            if (!w->closed_at)
                w->closed_at = now_ms();
            wlr_xwayland_surface_close(w->x);
        }
        return;
    }
    if (blocked() || !w->x || !w->mapped || !w->watched)
        return;
    if (ev->type == WM_EVENT_KEY && w->active) {
        uint32_t code = evdev_code(ev->key.key);
        if (code)
            send_key(a, code, ev->key.pressed);
    } else if (ev->type == WM_EVENT_POINTER) {
        xpointer(w, ev);
    } else if (ev->type == WM_EVENT_SCROLL && seat->pointer_state.focused_surface == w->watched) {
        wlr_seat_pointer_notify_axis(seat, now_ms(), WLR_AXIS_ORIENTATION_VERTICAL, 15.0 * ev->id, ev->id,
                                     WLR_AXIS_SOURCE_WHEEL);
        wlr_seat_pointer_notify_frame(seat);
    } else if (ev->type == WM_EVENT_RESIZE) {
        xshow(w);                       /* the new size is told in xsync() */
    }
}

/* The mouse over an X menu (which reaches past its window): 1 if it took it. */
static int xpopup_pointer(int x, int y, uint8_t buttons, int notches)
{
    for (int i = XWINS - 1; i >= 0 && !blocked(); i--) {
        struct xwin *w = &xwins[i];
        if (!w->used || !w->mapped || !w->pictured || !w->watched || !within(w->at, x, y))
            continue;
        if (seat->pointer_state.focused_surface != w->watched)
            wlr_seat_pointer_notify_enter(seat, w->watched, x - w->at.x, y - w->at.y);
        wlr_seat_pointer_notify_motion(seat, now_ms(), x - w->at.x, y - w->at.y);
        send_buttons(buttons);
        if (notches)
            wlr_seat_pointer_notify_axis(seat, now_ms(), WLR_AXIS_ORIENTATION_VERTICAL, 15.0 * notches,
                                         notches, WLR_AXIS_SOURCE_WHEEL);
        wlr_seat_pointer_notify_frame(seat);
        wl_display_flush_clients(display);
        return 1;
    }
    return 0;
}

/* `a` has ended: its X windows are nobody's. */
static void xforget(struct wlapp *a)
{
    for (int i = 0; i < XWINS; i++) {
        struct xwin *w = &xwins[i];
        if (!w->used || w->app != a)
            continue;
        struct wm_window *old = w->win;
        w->win = 0;
        w->active = w->pictured = 0;
        w->app = 0;
        publish();
        if (old && old != a->win)
            desktop_window_gone(old, 0);
        if (!w->x)
            xfree(w);
    }
}

static void xframes(const struct timespec *t)
{
    for (int i = 0; i < XWINS; i++)
        if (xwins[i].used && xwins[i].watched)
            wlr_surface_send_frame_done(xwins[i].watched, t);
}
