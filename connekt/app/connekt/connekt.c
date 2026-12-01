/* LiteKern X — LiteConnekt, the app (docs/LITECONNEKT-PLAN.md): turn it on,
 * pair a device by comparing a code, and see what's connected. The shell
 * does the work and decides (SYS_CONNEKT); this only shows and asks.
 *
 * On the main screen, whatever is connected has a card of its own at the top;
 * the other paired devices are in a list under it. A click (or Up and Down)
 * chooses a card or a row, for Forget.
 *
 * A file another device offers takes over the window (the shell opens it):
 * Save or Decline. Save takes nothing for the first moment, so that a click
 * or key meant for something else can't say it. The main screen shows the
 * file on its way, or how the last one ended.
 *
 * Keys: Enter is the screen's main button, Escape goes back. On the code, Y
 * and N answer: Enter doesn't, so that it can't be said by accident. What
 * it shows is logged ("user: connekt: ...") for the tests, never the code's
 * answer or anything typed. */
#include "kernel/errno.h"
#include "kernel/gfx.h"
#include "kernel/input.h"
#include "kernel/string.h"
#include "kernel/text.h"
#include "kernel/theme.h"
#include "kernel/widget.h"
#include "sdk/kern86.h"

#define REFRESH_MS  500
#define GUARD_MS    1200        /* before Save counts */
#define CARDS       2           /* more than this connected at once: the rest join the list */
#define CARD_H      68
#define CARD_GAP    8
#define CARDS_Y     40
#define GREEN       0x2ec27eu   /* Adwaita's, for "connected" */

enum screen { S_UNAVAILABLE, S_OFF, S_HOME, S_PAIR, S_CODE, S_WAIT, S_RESULT, S_OFFER };

static struct k86_window win;
static struct gfx_surface canvas;
static struct k86_connekt now;          /* how things stand, as last drawn */
static int pairing;                     /* the pairing screens are up */
static enum screen screen, logged = (enum screen)-1;
static int logged_paired = -1;
static struct wg_list list;
static struct wg_button buttons[4];
static int nbuttons;
static struct wg_entry address;
static struct wg_dialog dialog;
static int asking_forget;
static uint8_t forget_id[K86_CONNEKT_ID];
static char dialog_body[160], note[96];
static char details[K86_CONNEKT_DEVICES][80];
/* The main screen: the paired devices in the order shown (indexes into
 * now.devices), the first `ncards` of them as cards. What's chosen is kept
 * by the device, not its place: places change as devices come and go. */
static int order[K86_CONNEKT_DEVICES], ncards;
static struct gfx_rect cards[CARDS], empty_card;
static int label_y;
static uint8_t chosen_id[K86_CONNEKT_ID];
static int has_chosen;
static char logged_cards[CARDS * 36];
static uint32_t offer_since, offer_serial, told_serial;
static int file_shown;                  /* the main screen has a line about a file */

static void copy(char *dst, const char *src, int size)
{
    int n = 0;
    for (; src[n] && n < size - 1; n++)
        dst[n] = src[n];
    dst[n] = '\0';
}

static void append(char *dst, const char *src, int size)
{
    int n = (int)strlen(dst);
    copy(dst + n, src, size - n);
}

static void append_number(char *dst, int v, int size)
{
    char digits[12];
    int n = 0;
    do
        digits[n++] = (char)('0' + v % 10);
    while ((v /= 10) && n < 11);
    char text[12];
    for (int i = 0; i < n; i++)
        text[i] = digits[n - 1 - i];
    text[n] = '\0';
    append(dst, text, size);
}

/* --- the devices ------------------------------------------------------------------------------- */

/* "Phone, battery 76%, charging, locked" */
static void about(char *s, int size, const struct k86_connekt_device *d)
{
    copy(s, d->phone ? "Phone" : "Computer", size);
    if (d->battery >= 0) {
        append(s, ", battery ", size);
        append_number(s, d->battery, size);
        append(s, "%", size);
        if (d->charging == K86_BATTERY_CHARGING)
            append(s, ", charging", size);
    }
    if (d->locked)
        append(s, ", locked", size);
    if (d->connected && d->unowned)
        append(s, ". Pair it again to send files", size);
    else if (d->connected && !d->mine)
        append(s, ". Paired by another user: no files", size);
}

/* A list's row i: on the main screen, the devices under the cards. */
static void device_row(void *ctx, int i, struct wg_row *out)
{
    (void)ctx;
    const struct k86_connekt_device *d = screen == S_PAIR ? &now.found[i] : &now.devices[order[ncards + i]];
    char *s = details[i];
    if (screen == S_PAIR) {
        copy(s, d->phone ? "Phone, " : "Computer, ", 80);
        append(s, d->address, 80);
    } else {
        copy(s, d->connected ? "Connected" : "Not connected", 80);
    }
    *out = (struct wg_row){ d->name, s, WG_ICON_NONE };
}

/* Connected ones first (phones before computers), then the rest. */
static void sort_devices(void)
{
    int n = 0;
    for (int pass = 0; pass < 3; pass++)
        for (int i = 0; i < now.ndevices; i++) {
            const struct k86_connekt_device *d = &now.devices[i];
            int group = !d->connected ? 2 : d->phone ? 0 : 1;
            if (group == pass)
                order[n++] = i;
        }
    ncards = 0;
    while (ncards < CARDS && ncards < now.ndevices && now.devices[order[ncards]].connected)
        ncards++;
}

/* The chosen device's place in `order`, or -1. */
static int chosen_place(void)
{
    for (int i = 0; has_chosen && i < now.ndevices; i++)
        if (!memcmp(now.devices[order[i]].id, chosen_id, sizeof(chosen_id)))
            return i;
    return -1;
}

static void choose(int place)
{
    has_chosen = place >= 0 && place < now.ndevices;
    if (has_chosen)
        memcpy(chosen_id, now.devices[order[place]].id, sizeof(chosen_id));
}

/* --- what to show ------------------------------------------------------------------------------ */

static enum screen which(void)
{
    if (!now.available)
        return S_UNAVAILABLE;
    if (!now.enabled)
        return S_OFF;
    if (now.file_state == K86_CONNEKT_FILE_ASKING)
        return S_OFFER;
    if (!pairing)
        return S_HOME;
    switch (now.pair_state) {
    case K86_CONNEKT_PAIR_CODE:    return S_CODE;
    case K86_CONNEKT_PAIR_WAITING: return S_WAIT;
    case K86_CONNEKT_PAIR_DONE:
    case K86_CONNEKT_PAIR_FAILED:  return S_RESULT;
    default:                       return S_PAIR;
    }
}

static void button(const char *label, enum wg_button_style style)
{
    buttons[nbuttons++] = (struct wg_button){ .label = label, .style = style };
}

static void layout(void)
{
    int w = canvas.w - 2 * 32, x = 32;
    if (w > 640)
        w = 640, x = (canvas.w - w) / 2;
    int bar_y = canvas.h - 34 - 20, bx = x;
    for (int i = 0; i < nbuttons; i++) {
        buttons[i].r = (struct gfx_rect){ bx, bar_y, wg_button_width(buttons[i].label), 34 };
        bx += buttons[i].r.w + 10;
    }
    int top = 112;
    if (screen == S_HOME) {
        int y = CARDS_Y;
        for (int i = 0; i < ncards; i++, y += CARD_H + CARD_GAP)
            cards[i] = (struct gfx_rect){ x, y, w, CARD_H };
        empty_card = (struct gfx_rect){ x, y, w, CARD_H };
        if (!ncards)
            y += CARD_H + CARD_GAP;
        label_y = y + 6;
        top = label_y + 22;
        int bottom = bar_y - (now.may_change && !file_shown ? 12 : 30);
        list.r = (struct gfx_rect){ x, top, w, bottom - top };
    } else if (screen == S_PAIR) {
        address.r = (struct gfx_rect){ x, bar_y - 34 - 16, 260, 34 };
        list.r = (struct gfx_rect){ x, top, w, address.r.y - 40 - top };
    } else {
        list.r = (struct gfx_rect){ x, top, w, bar_y - 40 - top };
    }
    if (asking_forget)
        wg_dialog_layout(&dialog, canvas.w, canvas.h);
}

/* The buttons and widgets of the screen now showing. */
static int file_moving(void)
{
    return now.file_state == K86_CONNEKT_FILE_WAITING || now.file_state == K86_CONNEKT_FILE_SENDING ||
           now.file_state == K86_CONNEKT_FILE_FINISHING || now.file_state == K86_CONNEKT_FILE_RECEIVING;
}

static void arrange(void)
{
    enum screen s = which();
    int same = s == screen && nbuttons && (s != S_HOME || nbuttons == 3 + file_moving()) &&
               (s != S_OFFER || now.file_serial == offer_serial);
    screen = s;
    file_shown = now.file_state != K86_CONNEKT_FILE_NONE;
    if (!same) {
        nbuttons = 0;
        list.selected = -1;
        list.top = 0;
        switch (screen) {
        case S_OFF:
            button("Turn On", WG_BUTTON_SUGGESTED);
            break;
        case S_HOME:
            button("Pair a Device", WG_BUTTON_SUGGESTED);
            button("Forget", WG_BUTTON_NORMAL);
            button("Turn Off", WG_BUTTON_NORMAL);
            if (file_moving())
                button("Cancel Transfer", WG_BUTTON_NORMAL);
            break;
        case S_OFFER:
            button("Save", WG_BUTTON_SUGGESTED);
            button("Decline", WG_BUTTON_NORMAL);
            offer_since = k86_uptime_ms();
            offer_serial = now.file_serial;
            k86_logf("connekt: offer %s from %s, %u bytes", now.file_name, now.file_device, now.file_size);
            break;
        case S_PAIR:
            button("Connect", WG_BUTTON_SUGGESTED);
            button("Cancel", WG_BUTTON_NORMAL);
            wg_entry_set(&address, "");
            address.focused = 1;
            break;
        case S_CODE:
            button("They Match", WG_BUTTON_SUGGESTED);
            button("They Don't Match", WG_BUTTON_NORMAL);
            break;
        case S_WAIT:
            button("Cancel", WG_BUTTON_NORMAL);
            break;
        case S_RESULT:
            button("Done", WG_BUTTON_SUGGESTED);
            if (now.pair_state == K86_CONNEKT_PAIR_FAILED)
                button("Try Again", WG_BUTTON_NORMAL);
            break;
        default:
            break;
        }
    }
    sort_devices();
    if (screen != S_HOME)
        has_chosen = 0;
    int place = screen == S_HOME ? chosen_place() : -1;
    if (screen == S_HOME && place < 0)
        has_chosen = 0;
    wg_list_set_count(&list, screen == S_HOME ? now.ndevices - ncards : screen == S_PAIR ? now.nfound : 0);
    if (screen == S_HOME) {
        wg_list_select(&list, place >= ncards ? place - ncards : -1);
        wg_button_set_disabled(&buttons[0], !now.may_change);
        wg_button_set_disabled(&buttons[1], !now.may_change || place < 0);
        wg_button_set_disabled(&buttons[2], !now.may_change);
    } else if (screen == S_OFF) {
        wg_button_set_disabled(&buttons[0], !now.may_change);
    }
    layout();
    if (screen != logged || now.ndevices != logged_paired) {
        static const char *const name[] = { "unavailable", "off", "home", "pair", "code", "waiting", "result",
                                             "offer" };
        k86_logf("connekt: screen %s, %d paired, may change %d", name[screen], now.ndevices, now.may_change);
        if (screen == S_RESULT)
            k86_logf("connekt: %s", now.pair_state == K86_CONNEKT_PAIR_DONE ? "paired" : now.pair_message);
        logged = screen;
        logged_paired = now.ndevices;
    }
    /* Which devices have cards, when that changes. */
    char names[sizeof(logged_cards)] = "";
    for (int i = 0; screen == S_HOME && i < ncards; i++) {
        if (i)
            append(names, ", ", sizeof(names));
        append(names, now.devices[order[i]].name, sizeof(names));
    }
    if ((now.file_state == K86_CONNEKT_FILE_DONE || now.file_state == K86_CONNEKT_FILE_FAILED) &&
        now.file_serial != told_serial) {
        told_serial = now.file_serial;
        k86_logf("connekt: file %s: %s", now.file_name, now.file_message);
    }
    if (screen == S_HOME && strcmp(names, logged_cards)) {
        k86_logf("connekt: cards: %s", names[0] ? names : "none");
        copy(logged_cards, names, sizeof(logged_cards));
    }
}

static void line(int y, const char *text, enum text_style style, uint32_t colour)
{
    text_draw_fit(&canvas, list.r.x, y, text, list.r.w, style, colour);
}

static void card_frame(struct gfx_rect r, uint32_t edge, int thick, uint32_t fill)
{
    gfx_fill_round_rect(&canvas, r.x, r.y, r.w, r.h, 12, edge);
    gfx_fill_round_rect(&canvas, r.x + thick, r.y + thick, r.w - 2 * thick, r.h - 2 * thick, 12 - thick, fill);
}

/* A connected device: green, on its own above everything else. */
static void draw_card(int i)
{
    const struct theme *t = theme_get();
    const struct k86_connekt_device *d = &now.devices[order[i]];
    struct gfx_rect r = cards[i];
    int selected = chosen_place() == i;
    card_frame(r, selected ? t->accent_bg : GREEN, selected ? 3 : 2, gfx_mix(GREEN, t->view_bg, 38));
    gfx_fill_circle(&canvas, r.x + 28, r.y + r.h / 2, 9, GREEN);
    int badge = text_width("Connected", TEXT_BOLD), tx = r.x + 52, room = r.w - 52 - badge - 36;
    text_draw_fit(&canvas, tx, r.y + 11, d->name, room, TEXT_HEADING, t->fg);
    char s[80];
    about(s, sizeof(s), d);
    text_draw_fit(&canvas, tx, r.y + 40, s, room, TEXT_BODY, t->fg);
    text_draw(&canvas, r.x + r.w - badge - 20, r.y + (r.h - text_height(TEXT_BOLD)) / 2, "Connected",
              TEXT_BOLD, t->light ? 0x1b7f4cu : GREEN);
}

static void size_words(char *s, int max, uint32_t bytes)
{
    s[0] = '\0';
    if (bytes < 1024) {
        append_number(s, (int)bytes, max);
        append(s, bytes == 1 ? " byte" : " bytes", max);
    } else if (bytes < 1024 * 1024) {
        append_number(s, (int)((bytes + 512) / 1024), max);
        append(s, " KB", max);
    } else {
        append_number(s, (int)((bytes + 512 * 1024) / (1024 * 1024)), max);
        append(s, " MB", max);
    }
}

/* The main screen's line about the file: how it's going, or how it ended. */
static void file_line(char *s, int max)
{
    int moving = now.file_state == K86_CONNEKT_FILE_SENDING || now.file_state == K86_CONNEKT_FILE_RECEIVING;
    s[0] = '\0';
    if (now.file_state == K86_CONNEKT_FILE_DONE || now.file_state == K86_CONNEKT_FILE_FAILED) {
        append(s, now.file_name, max);
        append(s, ": ", max);
        append(s, now.file_message, max);
        return;
    }
    append(s, now.file_state == K86_CONNEKT_FILE_WAITING ? "Waiting for " :
              now.file_incoming ? "Receiving " : "Sending ", max);
    if (now.file_state == K86_CONNEKT_FILE_WAITING) {
        append(s, now.file_device, max);
        append(s, " to take ", max);
    }
    append(s, now.file_name, max);
    if (moving && now.file_size) {
        append(s, ": ", max);
        append_number(s, (int)((uint64_t)now.file_moved * 100 / now.file_size), max);
        append(s, "%", max);
    }
}

static void draw_home(void)
{
    const struct theme *t = theme_get();
    char text[160];
    copy(text, "This computer: ", sizeof(text));
    append(text, now.name, sizeof(text));
    if (now.own_address[0]) {
        append(text, ", ", sizeof(text));
        append(text, now.own_address, sizeof(text));
    }
    line(14, text, TEXT_SMALL, t->fg_dim);
    for (int i = 0; i < ncards; i++)
        draw_card(i);
    if (!ncards) {
        struct gfx_rect r = empty_card;
        card_frame(r, t->border, 2, t->window_bg);
        gfx_fill_circle(&canvas, r.x + 28, r.y + r.h / 2, 9, t->fg_dim);
        text_draw_fit(&canvas, r.x + 52, r.y + 11, "Nothing connected", r.w - 70, TEXT_HEADING, t->fg_dim);
        text_draw_fit(&canvas, r.x + 52, r.y + 40,
                      now.ndevices ? "A paired device connects when it's on and on this network."
                                   : "Pair a device to get started.", r.w - 70, TEXT_BODY, t->fg_dim);
    }
    if (list.count) {
        line(label_y, "Other paired devices", TEXT_SMALL, t->fg_dim);
        wg_list_draw(&canvas, &list);
    }
    if (file_shown) {
        file_line(text, sizeof(text));
        line(buttons[0].r.y - 24, text, TEXT_BODY,
             now.file_state == K86_CONNEKT_FILE_FAILED ? t->destructive : t->fg);
    } else if (!now.listening)
        line(buttons[0].r.y - 24, "Others can't reach this computer: is another program using its port?",
             TEXT_SMALL, t->destructive);
}

static void draw(void)
{
    const struct theme *t = theme_get();
    char text[160];
    gfx_fill_rect(&canvas, 0, 0, canvas.w, canvas.h, t->window_bg);
    if (screen != S_HOME)               /* there the cards come first */
        line(20, screen == S_PAIR ? "Pair a Device" : screen == S_CODE || screen == S_WAIT ? "Compare the Codes"
                 : screen == S_OFFER ? "A File for You" : "LiteConnekt", TEXT_HEADING, t->fg);
    int y = 56;
    switch (screen) {
    case S_UNAVAILABLE:
        line(y, "LiteConnekt isn't running on this computer.", TEXT_BODY, t->fg);
        break;
    case S_OFF:
        line(y, "Link this computer with a LiteKern Go phone on the same network.", TEXT_BODY, t->fg);
        line(y + 24, "It's off: nothing can reach this computer through it.", TEXT_BODY, t->fg_dim);
        break;
    case S_HOME:
        draw_home();
        break;
    case S_OFFER: {
        copy(text, now.file_device, sizeof(text));
        append(text, " wants to send you a file:", sizeof(text));
        line(y, text, TEXT_BODY, t->fg);
        line(y + 40, now.file_name, TEXT_HEADING, t->fg);
        size_words(text, sizeof(text), now.file_size);
        line(y + 76, text, TEXT_BODY, t->fg_dim);
        line(y + 112, "If you save it, it goes in your Documents/Received folder.", TEXT_BODY, t->fg_dim);
        break;
    }
    case S_PAIR:
        line(y, "Open Pair a Device on the other one too.", TEXT_BODY, t->fg);
        if (now.pair_state == K86_CONNEKT_PAIR_CONNECTING)
            line(y + 24, "Connecting...", TEXT_BODY, t->fg_dim);
        else if (note[0])
            line(y + 24, note, TEXT_BODY, t->destructive);
        wg_list_draw(&canvas, &list);
        if (!now.nfound)
            text_draw(&canvas, list.r.x + 16, list.r.y + 14, "Looking for devices...", TEXT_BODY, t->fg_dim);
        text_draw(&canvas, address.r.x, address.r.y - 22, "Or type its address:", TEXT_SMALL, t->fg_dim);
        wg_entry_draw(&canvas, &address);
        break;
    case S_CODE:
    case S_WAIT: {
        copy(text, screen == S_CODE ? "Does " : "Waiting for ", sizeof(text));
        append(text, now.pair_name, sizeof(text));
        append(text, screen == S_CODE ? " show this same code?" : " to confirm the code.", sizeof(text));
        line(y, text, TEXT_BODY, t->fg);
        char code[8] = { now.code[0], now.code[1], now.code[2], ' ', now.code[3], now.code[4], now.code[5], 0 };
        text_draw(&canvas, (canvas.w - text_width(code, TEXT_LARGE)) / 2, 150, code, TEXT_LARGE, t->fg);
        if (screen == S_CODE)
            line(220, "If they differ, say they don't match: someone may be in between.", TEXT_SMALL, t->fg_dim);
        break;
    }
    case S_RESULT:
        if (now.pair_state == K86_CONNEKT_PAIR_DONE) {
            copy(text, "Paired with ", sizeof(text));
            append(text, now.pair_name, sizeof(text));
            append(text, ".", sizeof(text));
            line(y, text, TEXT_BODY, t->fg);
        } else {
            line(y, "Not paired.", TEXT_BODY, t->fg);
            line(y + 24, now.pair_message, TEXT_BODY, t->destructive);
        }
        break;
    }
    if (!now.may_change && !file_shown && (screen == S_OFF || screen == S_HOME))
        text_draw(&canvas, list.r.x, buttons[0].r.y - 22, "Only an admin can change this.", TEXT_SMALL, t->fg_dim);
    for (int i = 0; i < nbuttons; i++)
        wg_button_draw(&canvas, &buttons[i]);
    if (asking_forget)
        wg_dialog_show(&canvas, &dialog);
    k86_present(0, 0, canvas.w, canvas.h);
}

/* --- asking the shell -------------------------------------------------------------------------- */

/* Do `op` (with `with`'s id, code and address), keep how things then stand. */
static int call(int op, const struct k86_connekt *with)
{
    static struct k86_connekt c;
    memset(&c, 0, sizeof(c));
    c.op = op;
    if (with) {
        memcpy(c.id, with->id, sizeof(c.id));
        memcpy(c.code, with->code, sizeof(c.code));
        memcpy(c.address, with->address, sizeof(c.address));
        c.serial = with->serial;
    }
    int err = k86_connekt(&c);
    if (err != -ENOSYS)
        now = c;
    return err;
}

/* Redraw if anything changed. */
static void refresh(int always)
{
    static struct k86_connekt before;
    before = now;
    call(pairing ? K86_CONNEKT_PAIR : K86_CONNEKT_STATUS, 0);
    before.op = now.op;
    if (always || memcmp(&before, &now, sizeof(now))) {
        arrange();
        draw();
    }
}

static void open_pairing(void)
{
    pairing = 1;
    note[0] = '\0';
    refresh(1);
}

static void close_pairing(void)
{
    pairing = 0;
    call(K86_CONNEKT_PAIR_CLOSE, 0);
    refresh(1);
}

static void connect_to(void)
{
    static struct k86_connekt with;
    memset(&with, 0, sizeof(with));
    if (list.selected >= 0 && list.selected < now.nfound)
        copy(with.address, now.found[list.selected].address, sizeof(with.address));
    else
        copy(with.address, address.text, sizeof(with.address));
    if (!with.address[0]) {
        copy(note, "Choose a device, or type its address.", sizeof(note));
    } else {
        int err = call(K86_CONNEKT_DIAL, &with);
        copy(note, err == -EINVAL ? "An address looks like 192.168.1.20" : err ? "That didn't work." : "",
             sizeof(note));
    }
    refresh(1);
}

static void answer(int yes)
{
    static struct k86_connekt with;
    memset(&with, 0, sizeof(with));
    memcpy(with.id, now.pair_id, sizeof(with.id));      /* the device and code on the screen */
    memcpy(with.code, now.code, sizeof(with.code));
    call(yes ? K86_CONNEKT_ACCEPT : K86_CONNEKT_REJECT, &with);
    refresh(1);
}

static void ask_forget(void)
{
    int place = chosen_place();
    if (place < 0)
        return;
    memcpy(forget_id, now.devices[order[place]].id, sizeof(forget_id));
    copy(dialog_body, "Forget ", sizeof(dialog_body));
    append(dialog_body, now.devices[order[place]].name, sizeof(dialog_body));
    append(dialog_body, "? To link it again you'll compare a new code.", sizeof(dialog_body));
    k86_logf("connekt: forget %s?", now.devices[order[place]].name);
    wg_dialog_init(&dialog, "Forget This Device", dialog_body, "Forget", WG_BUTTON_DESTRUCTIVE, 0);
    asking_forget = 1;
    layout();
    draw();
}

static void forget_result(int chosen)
{
    if (chosen < 0) {
        if (dialog.dirty)
            draw();
        return;
    }
    asking_forget = 0;
    if (chosen > 0) {
        static struct k86_connekt with;
        memset(&with, 0, sizeof(with));
        memcpy(with.id, forget_id, sizeof(with.id));
        call(K86_CONNEKT_FORGET, &with);
    }
    has_chosen = 0;
    refresh(1);
}

/* The screen's button number i. */
static void press(int i)
{
    if (i < 0 || i >= nbuttons || buttons[i].disabled)
        return;
    switch (screen) {
    case S_OFF:
        call(K86_CONNEKT_ON, 0);
        refresh(1);
        break;
    case S_HOME:
        if (i == 0) {
            open_pairing();
        } else if (i == 1) {
            ask_forget();
        } else if (i == 3) {
            static struct k86_connekt with;
            memset(&with, 0, sizeof(with));
            with.serial = now.file_serial;
            call(K86_CONNEKT_CANCEL, &with);
            refresh(1);
        } else {
            call(K86_CONNEKT_OFF, 0);
            refresh(1);
        }
        break;
    case S_PAIR:
        if (i == 0)
            connect_to();
        else
            close_pairing();
        break;
    case S_CODE:
        answer(i == 0);
        break;
    case S_OFFER: {
        if (i == 0 && k86_uptime_ms() - offer_since < GUARD_MS)
            break;                      /* it has only just appeared */
        static struct k86_connekt with;
        memset(&with, 0, sizeof(with));
        with.serial = offer_serial;     /* the file on the screen, no other */
        call(i == 0 ? K86_CONNEKT_TAKE : K86_CONNEKT_DECLINE, &with);
        refresh(1);
        break;
    }
    case S_WAIT:
        close_pairing();
        break;
    case S_RESULT:
        close_pairing();
        if (i == 1)
            open_pairing();
        break;
    default:
        break;
    }
}

/* --- events ------------------------------------------------------------------------------------ */

static void key(const struct key_event *k)
{
    if (asking_forget) {
        forget_result(wg_dialog_key(&dialog, k));
        return;
    }
    if (!k->pressed)
        return;
    if (screen == S_OFFER) {
        if (k->ascii == 'y' || k->ascii == 'Y')
            press(0);
        else if (k->ascii == 'n' || k->ascii == 'N' || k->key == KEY_ESC)
            press(1);
        return;
    }
    if (screen == S_CODE) {
        if (k->ascii == 'y' || k->ascii == 'Y')
            press(0);
        else if (k->ascii == 'n' || k->ascii == 'N' || k->key == KEY_ESC)
            press(1);
        return;
    }
    if (screen == S_PAIR) {
        if (k->key == KEY_ESC) {
            press(1);
            return;
        }
        enum wg_entry_result r = wg_entry_key(&address, k);
        if (r == WG_ENTRY_ACTIVATE) {
            press(0);
        } else if (r == WG_ENTRY_CHANGED) {
            list.selected = -1;                 /* the typed address counts now */
            draw();
        } else if (address.dirty) {
            draw();
        }
        return;
    }
    if (k->key == KEY_ENTER) {
        press(0);
    } else if (k->key == KEY_ESC && (screen == S_WAIT || screen == S_RESULT)) {
        press(0);
    } else if (screen == S_HOME && k->key == KEY_DELETE) {
        press(1);
    } else if (screen == S_HOME && (k->key == KEY_UP || k->key == KEY_DOWN) && now.ndevices) {
        int place = chosen_place();
        place = place < 0 ? 0 : place + (k->key == KEY_DOWN ? 1 : -1);
        choose(place < 0 ? 0 : place >= now.ndevices ? now.ndevices - 1 : place);
        arrange();                      /* selects the list's row, if it's one of those */
        draw();
    }
}

static void pointer(const struct k86_event *ev)
{
    struct wg_pointer p = wg_pointer_make(ev->x, ev->y, ev->buttons, ev->changed, ev->time_ms);
    if (asking_forget) {
        forget_result(wg_dialog_pointer(&dialog, &p));
        return;
    }
    int dirty = 0;
    if (screen == S_HOME && p.down)
        for (int i = 0; i < ncards; i++)
            if (p.x >= cards[i].x && p.x < cards[i].x + cards[i].w && p.y >= cards[i].y &&
                p.y < cards[i].y + cards[i].h) {
                choose(i);
                arrange();
                draw();
                return;
            }
    if ((screen == S_HOME && list.count) || screen == S_PAIR) {
        enum wg_list_result r = wg_list_pointer(&list, &p);
        if (r != WG_LIST_NONE) {
            if (screen == S_HOME && list.selected >= 0)
                choose(ncards + list.selected);
            arrange();
            draw();
        }
        if (r == WG_LIST_ACTIVATE && screen == S_PAIR) {
            connect_to();
            return;
        }
    }
    if (screen == S_PAIR)
        wg_entry_pointer(&address, &p);
    for (int i = 0; i < nbuttons; i++)
        if (wg_button_pointer(&buttons[i], &p)) {
            press(i);
            return;
        }
    for (int i = 0; i < nbuttons; i++)
        dirty |= buttons[i].dirty;
    if (dirty || list.dirty || address.dirty)
        draw();
}

int main(void)
{
    if (k86_window_open(&win))
        return 1;
    canvas = (struct gfx_surface){ win.canvas, win.w, win.h, win.stride };
    list = (struct wg_list){ .selected = -1, .hover = -1, .row = device_row, .last_click_row = -1 };
    refresh(1);
    k86_call(SYS_TIMER_SET, REFRESH_MS, 0, 0, 0);
    for (;;) {
        struct k86_event ev;
        if (k86_wait_event(&ev))
            return 1;
        switch (ev.type) {
        case K86_EVENT_KEY:     key(&ev.key); break;
        case K86_EVENT_POINTER: pointer(&ev); break;
        case K86_EVENT_SCROLL:
            if (!asking_forget && wg_list_scroll(&list, ev.x, ev.y, ev.id))
                draw();
            break;
        case K86_EVENT_TIMER:   refresh(0); break;
        case K86_EVENT_THEME:   draw(); break;
        case K86_EVENT_RESIZE:  canvas.w = ev.x; canvas.h = ev.y; layout(); draw(); break;
        case K86_EVENT_CLOSE:   return 0;
        default:                break;
        }
    }
}
