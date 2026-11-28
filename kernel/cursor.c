#include "kernel/cursor.h"
#include "kernel/errno.h"
#include "kernel/screen.h"

static const struct cursor_shape *shape;
static int cx, cy;

static int same(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

const struct cursor_shape *cursor_find(const char *name)
{
    for (int i = 0; i < cursor_shape_count; i++)
        if (same(cursor_shapes[i].name, name))
            return &cursor_shapes[i];
    return 0;
}

static void place(void)
{
    /* The display's own cursor if it has one (kernel/screen.h), else drawn. */
    if (!screen_hardware_cursor(shape->px[0], shape->w, shape->h, shape->hot_x, shape->hot_y, cx, cy))
        return;
    screen_set_overlay(shape->px[0], shape->w, shape->h, cx - shape->hot_x, cy - shape->hot_y);
    screen_present();
}

void cursor_set_image(const uint32_t *argb, int w, int h, int hot_x, int hot_y)
{
    /* Two copies, taken in turn: the display knows a new picture by its new
     * address. */
    static uint32_t px[2][SCREEN_OVERLAY_MAX * SCREEN_OVERLAY_MAX];
    static const uint32_t *frames[2] = { px[0], px[1] };
    static struct cursor_shape own[2];
    static int turn;
    if (!shape)
        return;
    if (!argb) {
        const struct cursor_shape *arrow = cursor_find("arrow");
        if (!arrow || shape == arrow)
            return;
        shape = arrow;
    } else {
        if (w <= 0 || h <= 0 || w > SCREEN_OVERLAY_MAX || h > SCREEN_OVERLAY_MAX)
            return;
        turn ^= 1;
        for (int i = 0; i < w * h; i++)
            px[turn][i] = argb[i];
        own[turn] = (struct cursor_shape){ "app", w, h,
                                           hot_x < 0 ? 0 : hot_x >= w ? w - 1 : hot_x,
                                           hot_y < 0 ? 0 : hot_y >= h ? h - 1 : hot_y, 1, 0, &frames[turn] };
        shape = &own[turn];
    }
    place();
}

int cursor_init(void)
{
    if (!screen_ready() || !(shape = cursor_find("arrow")))
        return -ENODEV;
    struct gfx_surface *s = screen_surface();
    cx = s->w / 2;
    cy = s->h / 2;
    place();
    return 0;
}

void cursor_move_to(int x, int y)
{
    if (!shape)
        return;
    struct gfx_surface *s = screen_surface();
    x = x < 0 ? 0 : x >= s->w ? s->w - 1 : x;
    y = y < 0 ? 0 : y >= s->h ? s->h - 1 : y;
    if (x == cx && y == cy)
        return;
    cx = x;
    cy = y;
    place();
}

int cursor_x(void) { return cx; }
int cursor_y(void) { return cy; }

void cursor_refresh(void)
{
    if (shape)
        place();
}

int cursor_set_shape(const char *name)
{
    const struct cursor_shape *s = cursor_find(name);
    if (!s)
        return -ENODEV;
    if (shape && s != shape) {
        shape = s;
        place();
    }
    return 0;
}

void cursor_hide(void)
{
    shape = 0;                  /* no more moves either */
    screen_set_overlay(0, 0, 0, 0, 0);
}
