/* LiteConnekt — the shell's side (connekthost.h).
 *
 * Everything lkx-connektd sends is untrusted: it's what the network talks to.
 * Strings are made safe before they're shown or saved, and a device becomes
 * paired only when the user here has said yes to that very device and code.
 *
 * What's kept, /LiteKern/connekt.txt:
 *   enabled yes | no
 *   peer <fingerprint, 64 hex> phone|computer <port> <address, or -> <name> */
#ifdef LKX_CONNEKT

#define _GNU_SOURCE                     /* accept4, struct ucred */
#include "platform/connekthost.h"
#include "connekt/local.h"
#include "kernel/apps.h"
#include "kernel/errno.h"
#include "kernel/lockscreen.h"
#include "kernel/machine.h"
#include "kernel/printk.h"
#include "kernel/settings.h"
#include "kernel/timing.h"
#include "kernel/users.h"

#include <errno.h>          /* Linux's errno; the numbers it shares with the kernel's match */
#include <poll.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#define APP_PROGRAM     "apps/connekt/connekt.lkx"  /* the only caller answered */
#define SAVED_FILE      "connekt.txt"
#define SAVED_MAX       4096
#define PAIRING_MS      4000            /* the app says "still open" every 2 s at most */
#define UPDATE_MS       1000

static int listener = -1, client = -1;
static uid_t daemon_uid;
static struct ckl_host host;            /* what lkx-connektd should be doing */
static struct ckl_host told;            /* what it was last told */
static int told_any;
static struct ckl_view view;            /* what it last said, made safe */
static uint32_t pairing_seen, updated;
/* What the user said yes to: only that may become paired. */
static struct { int on; uint32_t serial; uint8_t fp[CK_FINGERPRINT]; char code[8]; } approved;

/* --- strings from outside ------------------------------------------------------------------ */

static void clean_name(char *s, int size)
{
    char out[CK_NAME];
    ck_clean_name(out, s, (size_t)(size < CK_NAME ? size : CK_NAME) - 1);
    memcpy(s, out, strlen(out) + 1);
}

/* Digits and dots only ("" if it's anything else): it goes in the saved file. */
static void clean_address(char *s, int size)
{
    s[size - 1] = '\0';
    if (strspn(s, "0123456789.") != strlen(s) || strlen(s) > 15)
        s[0] = '\0';
}

static void clean_view(struct ckl_view *v)
{
    if (v->nfound > CKL_FOUND)
        v->nfound = CKL_FOUND;
    if (v->nlinks > CKL_PEERS)
        v->nlinks = CKL_PEERS;
    clean_address(v->address, sizeof(v->address));
    for (int i = 0; i < CKL_FOUND; i++) {
        clean_name(v->found[i].name, sizeof(v->found[i].name));
        clean_address(v->found[i].address, sizeof(v->found[i].address));
    }
    for (int i = 0; i < CKL_PEERS; i++) {
        clean_name(v->links[i].name, sizeof(v->links[i].name));
        clean_address(v->links[i].address, sizeof(v->links[i].address));
        if (v->links[i].battery < -1 || v->links[i].battery > 100)
            v->links[i].battery = -1;
    }
    struct ckl_pair *p = &v->pair;
    clean_name(p->name, sizeof(p->name));
    clean_address(p->address, sizeof(p->address));
    p->code[sizeof(p->code) - 1] = '\0';
    if (strlen(p->code) != 6 || strspn(p->code, "0123456789") != 6)
        p->code[0] = '\0';
    p->message[sizeof(p->message) - 1] = '\0';
    for (char *m = p->message; *m; m++)
        if (*m < ' ' || *m > '~')
            *m = '?';
    if (p->state > CKL_PAIR_FAILED || (p->state == CKL_PAIR_CODE && !p->code[0]))
        p->state = CKL_PAIR_NONE;
}

/* --- what's kept ---------------------------------------------------------------------------- */

static int peer_at(const uint8_t *fp)
{
    for (int i = 0; i < host.npeers; i++)
        if (!memcmp(host.peers[i].fingerprint, fp, CK_FINGERPRINT))
            return i;
    return -1;
}

static void save(void)
{
    static char text[SAVED_MAX];
    int n = snprintf(text, sizeof(text), "enabled %s\n", host.enabled ? "yes" : "no");
    for (int i = 0; i < host.npeers; i++) {
        const struct ckl_peer *p = &host.peers[i];
        n += snprintf(text + n, sizeof(text) - (size_t)n, "peer ");
        for (int k = 0; k < CK_FINGERPRINT; k++)
            n += snprintf(text + n, sizeof(text) - (size_t)n, "%02x", p->fingerprint[k]);
        n += snprintf(text + n, sizeof(text) - (size_t)n, " %s %u %s %s\n",
                      p->kind == CK_KIND_PHONE ? "phone" : "computer", p->port,
                      p->address[0] ? p->address : "-", p->name);
    }
    int err = settings_write_file(SAVED_FILE, text, (uint32_t)n);
    if (err)
        kprintf("connekt: not saved (%s)\n", errno_name(err));
}

static int hex_digit(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

static void load(void)
{
    static char text[SAVED_MAX + 1];
    int n = settings_read_file(SAVED_FILE, text, SAVED_MAX);
    if (n < 0)
        return;
    text[n] = '\0';
    for (char *line = strtok(text, "\n"); line; line = strtok(NULL, "\n")) {
        if (!strcmp(line, "enabled yes")) {
            host.enabled = 1;
            continue;
        }
        char hex[65], kind[9], address[16];
        unsigned port;
        int name_at = 0;
        if (sscanf(line, "peer %64s %8s %u %15s %n", hex, kind, &port, address, &name_at) != 4 ||
            !name_at || strlen(hex) != 64 || port > 65535 || host.npeers == CKL_PEERS)
            continue;
        struct ckl_peer p;
        memset(&p, 0, sizeof(p));
        int bad = 0;
        for (int i = 0; i < CK_FINGERPRINT; i++) {
            int a = hex_digit(hex[2 * i]), b = hex_digit(hex[2 * i + 1]);
            bad |= a < 0 || b < 0;
            p.fingerprint[i] = (uint8_t)(a << 4 | b);
        }
        if (bad || peer_at(p.fingerprint) >= 0)
            continue;
        p.kind = !strcmp(kind, "phone") ? CK_KIND_PHONE : CK_KIND_COMPUTER;
        p.port = (uint16_t)port;
        if (strcmp(address, "-"))
            memcpy(p.address, address, strlen(address));
        clean_address(p.address, sizeof(p.address));
        ck_clean_name(p.name, line + name_at, strlen(line + name_at));
        host.peers[host.npeers++] = p;
    }
}

/* --- talking to lkx-connektd ------------------------------------------------------------------ */

static void lost(void)
{
    if (client < 0)
        return;
    close(client);
    client = -1;
    told_any = 0;
    memset(&view, 0, sizeof(view));
    approved.on = 0;
    kprintf("connekt: lkx-connektd has gone\n");
}

static void post(const struct ckl_msg *m)
{
    if (client >= 0 && send(client, m, ckl_size(m->type), MSG_DONTWAIT | MSG_NOSIGNAL) !=
                           (ssize_t)ckl_size(m->type))
        lost();
}

/* Tell it how things should be, if that has changed. */
static void tell(void)
{
    if (client < 0 || (told_any && !memcmp(&told, &host, sizeof(host))))
        return;
    static struct ckl_msg m;
    m.type = CKL_HOST;
    m.u.host = host;
    told = host;
    told_any = 1;
    post(&m);
}

/* What's about this machine now. */
static void refresh(void)
{
    struct k86_machine machine;
    machine_status(&machine);
    host.battery = (int8_t)(machine.battery < 0 || machine.battery > 100 ? -1 : machine.battery);
    host.charging = (uint8_t)(machine.battery < 0 ? 0 : machine.charging);
    host.locked = lockscreen_active() != 0;
}

static void pairing_close(const char *why)
{
    if (!host.pairing)
        return;
    host.pairing = 0;
    approved.on = 0;
    kprintf("connekt: pairing closed (%s)\n", why);
    tell();
}

static void add_peer(const struct ckl_pair *p)
{
    int at = peer_at(p->fingerprint);
    if (at < 0) {
        if (host.npeers == CKL_PEERS) {
            kprintf("connekt: no room for another device\n");
            return;
        }
        at = host.npeers++;
    }
    struct ckl_peer *peer = &host.peers[at];
    memset(peer, 0, sizeof(*peer));
    memcpy(peer->fingerprint, p->fingerprint, CK_FINGERPRINT);
    memcpy(peer->name, p->name, CK_NAME);
    memcpy(peer->address, p->address, CKL_ADDRESS);
    peer->kind = p->kind == CK_KIND_PHONE ? CK_KIND_PHONE : CK_KIND_COMPUTER;
    peer->port = p->port;
    kprintf("connekt: paired with %s\n", peer->name);
    save();
    tell();
}

static int was_connected(const struct ckl_view *v, const uint8_t *fp)
{
    for (int i = 0; i < v->nlinks; i++)
        if (!memcmp(v->links[i].fingerprint, fp, CK_FINGERPRINT))
            return 1;
    return 0;
}

static void heard(struct ckl_view *v)
{
    clean_view(v);
    if (v->pair.state != view.pair.state || v->pair.serial != view.pair.serial) {
        static const char *const state[] = { "none", "connecting", "code", "waiting", "done", "failed" };
        kprintf("connekt: pairing %s%s%s%s%s\n", state[v->pair.state], v->pair.name[0] ? " with " : "",
                v->pair.name, v->pair.state == CKL_PAIR_FAILED ? ": " : "",
                v->pair.state == CKL_PAIR_FAILED ? v->pair.message : "");
    }
    if (v->pair.state == CKL_PAIR_DONE && approved.on && v->pair.serial == approved.serial &&
        !memcmp(v->pair.fingerprint, approved.fp, CK_FINGERPRINT)) {
        approved.on = 0;
        add_peer(&v->pair);
    }
    int changed = 0;
    for (int i = 0; i < v->nlinks; i++) {
        const struct ckl_link *l = &v->links[i];
        int at = peer_at(l->fingerprint);
        if (at < 0)
            continue;
        if (!was_connected(&view, l->fingerprint))
            kprintf("connekt: %s connected\n", host.peers[at].name);
        /* Where it is now, for next time. */
        struct ckl_peer *p = &host.peers[at];
        if (l->address[0] && l->port && (strcmp(p->address, l->address) || p->port != l->port)) {
            memcpy(p->address, l->address, CKL_ADDRESS);
            p->port = l->port;
            changed = 1;
        }
    }
    for (int i = 0; i < view.nlinks; i++)
        if (!was_connected(v, view.links[i].fingerprint))
            kprintf("connekt: %s disconnected\n", view.links[i].name);
    view = *v;
    if (changed) {
        save();
        tell();
    }
}

/* Only lkx-connektd's account, or the shell's own (the tests). */
static int allowed(int fd)
{
    struct ucred who;
    socklen_t n = sizeof(who);
    return !getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &who, &n) && n == sizeof(who) &&
           (who.uid == daemon_uid || who.uid == geteuid());
}

void connekthost_init(void)
{
    const char *path = getenv("LKX_CONNEKT_SOCKET");
    daemon_uid = geteuid();
    const char *user = getenv("LKX_CONNEKT_USER");
    struct passwd *pw = user ? getpwnam(user) : NULL;
    if (pw)
        daemon_uid = pw->pw_uid;
    else if (user)
        kprintf("connekt: no account %s\n", user);

    host.version = CKL_VERSION;
    host.kind = CK_KIND_COMPUTER;
    const char *name = getenv("LKX_CONNEKT_NAME");
    if (!name)
        name = "LiteKern X";
    ck_clean_name(host.name, name, strlen(name));
    load();
    if (!path) {
        kprintf("connekt: unavailable (no LKX_CONNEKT_SOCKET)\n");
        return;
    }
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    if (strlen(path) >= sizeof(a.sun_path)) {
        kprintf("connekt: the socket's path is too long\n");
        return;
    }
    strcpy(a.sun_path, path);
    unlink(path);
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    /* Anyone may knock; who is let in is checked as they arrive. */
    if (fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof(a)) || chmod(path, 0666) || listen(fd, 4)) {
        kprintf("connekt: can't listen at %s\n", path);
        if (fd >= 0)
            close(fd);
        return;
    }
    listener = fd;
    kprintf("connekt: ready, %s, %u paired\n", host.enabled ? "on" : "off", host.npeers);
}

int connekthost_fds(struct pollfd *out, int max)
{
    int n = 0;
    if (listener >= 0 && n < max)
        out[n++] = (struct pollfd){ listener, POLLIN, 0 };
    if (client >= 0 && n < max)
        out[n++] = (struct pollfd){ client, POLLIN, 0 };
    return n;
}

void connekthost_poll(void)
{
    if (listener < 0)
        return;
    int fd;
    while ((fd = accept4(listener, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC)) >= 0) {
        if (!allowed(fd)) {
            kprintf("connekt: refused a program under another account\n");
            close(fd);
            continue;
        }
        lost();
        client = fd;
        kprintf("connekt: lkx-connektd is here\n");
    }
    for (int i = 0; i < 16 && client >= 0; i++) {
        static struct ckl_msg m;
        ssize_t n = recv(client, &m, sizeof(m), MSG_DONTWAIT | MSG_TRUNC);
        if (n < 0 && (errno == EAGAIN || errno == EINTR))
            break;
        if (n != (ssize_t)ckl_size(CKL_VIEW) || m.type != CKL_VIEW || m.u.view.version != CKL_VERSION)
            lost();
        else
            heard(&m.u.view);
    }
    uint32_t now = uptime_ms();
    if (host.pairing && lockscreen_active())
        pairing_close("the screen is locked");
    else if (host.pairing && now - pairing_seen > PAIRING_MS)
        pairing_close("its screen has gone");
    if (!updated || now - updated >= UPDATE_MS) {
        updated = now ? now : 1;
        refresh();
    }
    tell();
}

/* --- the app's calls -------------------------------------------------------------------------- */

static int may_change(void)
{
    const struct user *u = users_get(users_current());
    return u && u->admin && !lockscreen_active();
}

static void address_text(char *out, size_t room, const char *ip, uint16_t port)
{
    if (ip[0] && port)
        snprintf(out, room, "%s:%u", ip, port);
    else
        out[0] = '\0';
}

static void status(struct k86_connekt *c)
{
    memset((char *)c + offsetof(struct k86_connekt, available), 0,
           sizeof(*c) - offsetof(struct k86_connekt, available));
    memset(c->code, 0, sizeof(c->code));
    int change = may_change();
    c->available = client >= 0;
    c->enabled = host.enabled;
    c->may_change = change;
    c->listening = view.listening;
    memcpy(c->name, host.name, sizeof(c->name));
    address_text(c->own_address, sizeof(c->own_address), view.address, view.port);
    /* A code and who's nearby are for whoever may act on them. */
    if (change && host.pairing) {
        c->pair_state = view.pair.state;
        if (view.pair.state == CKL_PAIR_CODE || view.pair.state == CKL_PAIR_WAITING)
            memcpy(c->code, view.pair.code, sizeof(c->code));
        memcpy(c->pair_id, view.pair.fingerprint, sizeof(c->pair_id));
        memcpy(c->pair_name, view.pair.name, sizeof(c->pair_name));
        memcpy(c->pair_message, view.pair.message, sizeof(c->pair_message));
        for (int i = 0; i < view.nfound && i < K86_CONNEKT_DEVICES; i++) {
            struct k86_connekt_device *d = &c->found[c->nfound++];
            memcpy(d->id, view.found[i].fingerprint, sizeof(d->id));
            memcpy(d->name, view.found[i].name, sizeof(d->name));
            address_text(d->address, sizeof(d->address), view.found[i].address, view.found[i].port);
            d->phone = view.found[i].kind == CK_KIND_PHONE;
            d->battery = -1;
        }
    }
    for (int i = 0; i < host.npeers && i < K86_CONNEKT_DEVICES; i++) {
        const struct ckl_peer *p = &host.peers[i];
        struct k86_connekt_device *d = &c->devices[c->ndevices++];
        memcpy(d->id, p->fingerprint, sizeof(d->id));
        memcpy(d->name, p->name, sizeof(d->name));
        address_text(d->address, sizeof(d->address), p->address, p->port);
        d->phone = p->kind == CK_KIND_PHONE;
        d->battery = -1;
        for (int k = 0; k < view.nlinks && host.enabled; k++)
            if (!memcmp(view.links[k].fingerprint, p->fingerprint, CK_FINGERPRINT)) {
                d->connected = 1;
                d->battery = view.links[k].battery;
                d->charging = view.links[k].charging;
                d->locked = view.links[k].locked;
            }
    }
}

static int dial(const char *address)
{
    static struct ckl_msg m;
    memset(&m, 0, sizeof(m));
    m.type = CKL_DIAL;
    char text[K86_CONNEKT_ADDRESS];
    memcpy(text, address, sizeof(text));
    text[sizeof(text) - 1] = '\0';
    unsigned port = CK_PORT;
    char *colon = strchr(text, ':');
    if (colon) {
        *colon = '\0';
        char *end;
        port = (unsigned)strtoul(colon + 1, &end, 10);
        if (*end || !port || port > 65535)
            return -EINVAL;
    }
    unsigned a, b, c, d;
    char extra;
    if (sscanf(text, "%3u.%3u.%3u.%3u%c", &a, &b, &c, &d, &extra) != 4 || a > 255 || b > 255 || c > 255 || d > 255)
        return -EINVAL;
    snprintf(m.u.dial.address, sizeof(m.u.dial.address), "%u.%u.%u.%u", a, b, c, d);
    m.u.dial.port = (uint16_t)port;
    approved.on = 0;
    post(&m);
    return 0;
}

static int answer(const struct k86_connekt *c, int yes)
{
    if (!host.pairing || view.pair.state != CKL_PAIR_CODE)
        return -EINVAL;
    static struct ckl_msg m;
    memset(&m, 0, sizeof(m));
    m.type = CKL_ANSWER;
    m.u.answer.yes = (uint8_t)yes;
    memcpy(m.u.answer.fingerprint, view.pair.fingerprint, CK_FINGERPRINT);
    if (yes) {
        /* Yes to what was on the screen, and nothing that has replaced it. */
        if (memcmp(c->id, view.pair.fingerprint, CK_FINGERPRINT) ||
            strncmp(c->code, view.pair.code, sizeof(c->code)))
            return -EINVAL;
        approved.on = 1;
        approved.serial = view.pair.serial;
        memcpy(approved.fp, view.pair.fingerprint, CK_FINGERPRINT);
    }
    kprintf("connekt: the user said the codes %s\n", yes ? "match" : "don't match");
    post(&m);
    return 0;
}

int connekthost_call(struct k86_connekt *c, const void *caller)
{
    const struct app *a = caller;
    if (!a || !a->lkx || strcmp(a->lkx, APP_PROGRAM)) {
        kprintf("connekt: refused %s\n", a && a->name ? a->name : "an unknown app");
        return -EPERM;
    }
    int err = 0;
    if (c->op != K86_CONNEKT_STATUS) {
        if (!may_change())
            err = -EPERM;
        else switch (c->op) {
        case K86_CONNEKT_ON:
        case K86_CONNEKT_OFF:
            if (host.enabled != (c->op == K86_CONNEKT_ON)) {
                host.enabled = c->op == K86_CONNEKT_ON;
                if (!host.enabled)
                    pairing_close("turned off");
                kprintf("connekt: turned %s\n", host.enabled ? "on" : "off");
                save();
            }
            break;
        case K86_CONNEKT_PAIR:
            if (!host.enabled || client < 0) {
                err = -ENODEV;
                break;
            }
            if (!host.pairing)
                kprintf("connekt: pairing open\n");
            host.pairing = 1;
            pairing_seen = uptime_ms();
            break;
        case K86_CONNEKT_PAIR_CLOSE:
            pairing_close("closed");
            break;
        case K86_CONNEKT_DIAL:
            tell();             /* "pairing is open" must arrive first */
            err = host.pairing && client >= 0 ? dial(c->address) : -EINVAL;
            break;
        case K86_CONNEKT_ACCEPT:
        case K86_CONNEKT_REJECT:
            err = answer(c, c->op == K86_CONNEKT_ACCEPT);
            break;
        case K86_CONNEKT_FORGET: {
            int at = peer_at(c->id);
            if (at < 0) {
                err = -ENOENT;
                break;
            }
            kprintf("connekt: forgot %s\n", host.peers[at].name);
            memmove(&host.peers[at], &host.peers[at + 1], (size_t)(host.npeers - at - 1) * sizeof(host.peers[0]));
            memset(&host.peers[--host.npeers], 0, sizeof(host.peers[0]));
            save();
            break;
        }
        default:
            err = -EINVAL;
        }
        tell();
    }
    status(c);
    return err;
}

#endif
