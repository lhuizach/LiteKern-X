/* LiteConnekt — lkx-connektd: this device's side of the network
 * (docs/LITECONNEKT-PLAN.md). Shared by LiteKern X and, later, LiteKern Go.
 *
 * It runs as an account of its own with no way to the disk, screen or input.
 * What it should be doing comes from the shell (local.h); what other devices
 * send it (proto.h) it checks, and tells the shell. One thread, one poll()
 * loop, nothing blocks on the network.
 *
 *   LKX_CONNEKT_SOCKET   the shell's socket (needed)
 *   LKX_CONNEKT_STATE    a folder for this device's identity (needed)
 *   LKX_CONNEKT_PORT     the TCP port to listen on (CK_PORT)
 *   LKX_CONNEKT_BEACON   "listen-port,address,port": where beacons are heard
 *                        and sent (CK_BEACON_PORT,255.255.255.255,CK_BEACON_PORT:
 *                        every network this computer is on). For tests.
 *
 * Without the shell it does nothing at all: no listening, no beacon. */
#define _GNU_SOURCE
#include "connekt/local.h"
#include "connekt/pair.h"
#include "connekt/proto.h"
#include "connekt/tls.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <openssl/err.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define LINKS           12              /* connections at once */
#define STRANGERS       4               /* of them, ones not (yet) paired and connected */
#define OPEN_MS         10000           /* to connect, shake hands and say who it is */
#define PAIR_MS         120000          /* for both users to compare the code */
#define QUIET_MS        15000           /* a connection that says nothing this long is gone */
#define PING_MS         5000
#define CLOSE_MS        2000
#define DIAL_MS         3000
#define FALLBACK_MS     12000           /* the other side's wait before it dials too */
#define BEACON_MS       2000
#define FOUND_MS        7000
#define JUST_PAIRED_MS  5000            /* until the shell's list has it */
#define BEACON_MAGIC    "LKCB"
#define BEACON_PAIRING  1
#define IN_ROOM         (4 + CK_FRAME_MAX)
#define OUT_ROOM        (2 * (4 + CK_FRAME_MAX))

/* L_WAITING: paired here, and not yet heard that it counts us as paired too. */
enum link_state { L_FREE, L_CONNECTING, L_HANDSHAKE, L_HELLO, L_WAITING, L_PAIRING, L_READY, L_CLOSING };
enum pair_step { P_NONE, P_WANT_COMMIT, P_WANT_NONCE, P_WANT_REVEAL, P_CODE };

struct link {
    enum link_state state;
    int fd;
    SSL *ssl;
    int dialled, want_pair;             /* we made the connection; and to pair */
    int want_write;                     /* TLS is waiting to write */
    uint32_t started, last_in, last_ping, deadline, grace_until;
    uint8_t fp[CK_FINGERPRINT];
    int have_fp;
    uint8_t wanted[CK_FINGERPRINT];     /* dialling a paired device: only it will do */
    int has_wanted;
    char name[CK_NAME], address[CKL_ADDRESS];
    uint8_t kind;
    uint16_t port;                      /* where it listens */
    int8_t battery;
    uint8_t charging, locked;
    enum pair_step step;
    uint8_t mine[CK_NONCE], theirs[CK_NONCE], commitment[CK_HASH];
    int said_yes, heard_yes;
    uint8_t in[IN_ROOM], out[OUT_ROOM];
    size_t in_len, out_len;
};

static struct link links[LINKS];
static struct ck_identity me;
static SSL_CTX *tls;
static struct ckl_host host;            /* as the shell last said; all zero without it */
static int host_fd = -1, listener = -1, beacon_fd = -1;
static uint16_t tcp_port = CK_PORT, beacon_listen = CK_BEACON_PORT, beacon_to = CK_BEACON_PORT;
static char beacon_address[CKL_ADDRESS] = "255.255.255.255";
static const char *socket_path;

static struct { struct ckl_found f; uint32_t seen; } found[CKL_FOUND];
/* What each paired device's beacon last said, by its place in host.peers. */
static struct heard { uint8_t fp[CK_FINGERPRINT]; char address[CKL_ADDRESS]; uint16_t port; uint32_t seen; }
    heard[CKL_PEERS];
static struct { uint8_t fp[CK_FINGERPRINT]; uint32_t next; unsigned tries; } dials[CKL_PEERS];
static struct ckl_pair pairing;
static struct link *pair_link;
static struct ckl_view sent_view;
static int view_sent;

static uint32_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}

static int passed(uint32_t when, uint32_t now)
{
    return (int32_t)(now - when) >= 0;
}

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...)
{
    va_list a;
    va_start(a, fmt);
    fprintf(stderr, "connektd: ");
    vfprintf(stderr, fmt, a);
    fputc('\n', stderr);
    va_end(a);
}

static void copy_text(char *to, const char *from, size_t room)
{
    size_t n = strnlen(from, room - 1);
    memcpy(to, from, n);
    to[n] = '\0';
}

static const struct ckl_peer *peer_of(const uint8_t *fp)
{
    for (int i = 0; i < host.npeers; i++)
        if (!memcmp(host.peers[i].fingerprint, fp, CK_FINGERPRINT))
            return &host.peers[i];
    return NULL;
}

static struct link *ready_link(const uint8_t *fp)
{
    for (int i = 0; i < LINKS; i++)
        if (links[i].state == L_READY && !memcmp(links[i].fp, fp, CK_FINGERPRINT))
            return &links[i];
    return NULL;
}

/* --- pairing's state -------------------------------------------------------------------------- */

static void pair_failed(const char *why)
{
    pairing.state = CKL_PAIR_FAILED;
    pairing.code[0] = '\0';
    copy_text(pairing.message, why, sizeof(pairing.message));
    say("pairing failed: %s", why);
    pair_link = NULL;
}

static void pair_begin(struct link *l, int state)
{
    uint32_t serial = pairing.serial + 1;
    memset(&pairing, 0, sizeof(pairing));
    pairing.serial = serial;
    pairing.state = (uint8_t)state;
    pair_link = l;
}

/* --- a link's output --------------------------------------------------------------------------- */

static void link_free(struct link *l)
{
    if (l->ssl)
        SSL_free(l->ssl);
    close(l->fd);
    ERR_clear_error();
    memset(l, 0, sizeof(*l));
}

/* Gone at once. `why`: what to tell the user, if it was pairing. */
static void drop(struct link *l, const char *why)
{
    if (l == pair_link)
        pair_failed(why);
    if (l->state == L_READY)
        say("%s disconnected: %s", l->name, why);
    link_free(l);
}

static int queue(struct link *l, int type, const void *payload, size_t n)
{
    if (n + 1 > CK_FRAME_MAX || l->out_len + 5 + n > OUT_ROOM)
        return -1;
    struct ck_out o = { l->out + l->out_len, 0, OUT_ROOM - l->out_len, 0 };
    ck_put_u32(&o, (uint32_t)n + 1);
    ck_put_u8(&o, (unsigned)type);
    if (n)
        ck_put(&o, payload, n);
    l->out_len += o.len;
    return 0;
}

/* Write what's waiting. -1: the connection is broken. */
static int flush(struct link *l)
{
    l->want_write = 0;
    while (l->out_len) {
        int n = SSL_write(l->ssl, l->out, (int)l->out_len);
        if (n <= 0) {
            int e = SSL_get_error(l->ssl, n);
            ERR_clear_error();
            if (e == SSL_ERROR_WANT_WRITE) {
                l->want_write = 1;
                return 0;
            }
            return e == SSL_ERROR_WANT_READ ? 0 : -1;
        }
        l->out_len -= (size_t)n;
        memmove(l->out, l->out + n, l->out_len);
    }
    return 0;
}

static void send_frame(struct link *l, int type, const void *payload, size_t n)
{
    if (queue(l, type, payload, n) || flush(l))
        drop(l, "The connection broke");
}

/* Say why, then close once the other side has had a chance to hear it. */
static void bye(struct link *l, int code, const char *why)
{
    uint8_t c = (uint8_t)code;
    if (l == pair_link)
        pair_failed(why);
    if (l->state == L_READY)
        say("%s disconnected: %s", l->name, why);
    if (queue(l, CK_BYE, &c, 1) || flush(l)) {
        link_free(l);
        return;
    }
    l->state = L_CLOSING;
    l->deadline = now_ms() + CLOSE_MS;
}

static void send_hello(struct link *l)
{
    uint8_t buf[128];
    struct ck_out o = { buf, 0, sizeof(buf), 0 };
    ck_put(&o, CK_MAGIC, 4);
    ck_put_u16(&o, CK_VERSION);
    ck_put_u32(&o, 0);                          /* features: none yet */
    ck_put_u8(&o, host.kind);
    ck_put_u16(&o, tcp_port);
    ck_put_str(&o, host.name);
    send_frame(l, CK_HELLO, buf, o.len);
}

static void send_status(struct link *l)
{
    uint8_t b[3] = { (uint8_t)host.battery, host.charging, host.locked };
    send_frame(l, CK_STATUS, b, sizeof(b));
}

static void ready(struct link *l)
{
    struct link *old;
    while ((old = ready_link(l->fp)) && old != l)
        drop(old, "replaced by a newer connection");
    l->state = L_READY;
    l->step = P_NONE;
    l->last_in = l->last_ping = now_ms();
    say("%s connected", l->name);
    send_status(l);
}

static void pair_finish(struct link *l)
{
    pairing.state = CKL_PAIR_DONE;
    pairing.code[0] = '\0';
    pair_link = NULL;
    l->grace_until = now_ms() + JUST_PAIRED_MS;
    say("paired with %s", l->name);
    ready(l);
}

static void show_code(struct link *l, const uint8_t *fp_asker, const uint8_t *fp_answerer,
                      const uint8_t *nonce_asker, const uint8_t *nonce_answerer)
{
    char code[CK_CODE];
    if (ck_pair_code(code, fp_asker, fp_answerer, nonce_asker, nonce_answerer)) {
        bye(l, CK_BYE_PROTOCOL, "Couldn't make a code");
        return;
    }
    l->step = P_CODE;
    pairing.state = CKL_PAIR_CODE;
    memcpy(pairing.code, code, sizeof(code));
    memcpy(pairing.fingerprint, l->fp, CK_FINGERPRINT);
    memcpy(pairing.name, l->name, CK_NAME);
    memcpy(pairing.address, l->address, CKL_ADDRESS);
    pairing.kind = l->kind;
    pairing.port = l->port;
}

/* --- what arrives ------------------------------------------------------------------------------ */

static void hello(struct link *l, struct ck_in *in)
{
    char magic[4];
    ck_get(in, magic, 4);
    unsigned version = ck_get_u16(in);
    ck_get_u32(in);                             /* features */
    unsigned kind = ck_get_u8(in);
    unsigned port = ck_get_u16(in);
    ck_get_name(in, l->name);
    if (in->bad || memcmp(magic, CK_MAGIC, 4) || version < 1 ||
        (kind != CK_KIND_PHONE && kind != CK_KIND_COMPUTER) || !port) {
        bye(l, CK_BYE_PROTOCOL, "That isn't a LiteConnekt device");
        return;
    }
    l->kind = (uint8_t)kind;
    l->port = (uint16_t)port;
    l->battery = -1;
    if (l->want_pair) {
        uint8_t c[CK_HASH];
        if (ck_pair_nonce(l->mine) || ck_pair_commitment(c, l->mine, me.fingerprint, l->fp)) {
            bye(l, CK_BYE_PROTOCOL, "Couldn't start pairing");
            return;
        }
        l->state = L_PAIRING;
        l->step = P_WANT_NONCE;
        l->deadline = now_ms() + PAIR_MS;
        memcpy(pairing.name, l->name, CK_NAME);
        send_frame(l, CK_PAIR_COMMIT, c, sizeof(c));
    } else if (peer_of(l->fp)) {
        /* Our STATUS says we count it as paired; its own will say the same
         * of us. Until then it isn't "connected": it may have forgotten us. */
        l->state = L_WAITING;
        l->deadline = now_ms() + OPEN_MS;
        send_status(l);
    } else {
        /* A stranger (or a paired device that has forgotten us dialling to
         * pair): all it may do now is ask. */
        l->state = L_PAIRING;
        l->step = P_WANT_COMMIT;
        l->deadline = now_ms() + OPEN_MS;
    }
}

/* A request to pair: only while our pairing screen is open, one at a time. */
static void asked_to_pair(struct link *l, struct ck_in *in)
{
    uint8_t c[CK_HASH];
    ck_get(in, c, sizeof(c));
    if (in->bad) {
        bye(l, CK_BYE_PROTOCOL, "A broken message");
        return;
    }
    if (!host.pairing) {
        bye(l, CK_BYE_NOT_PAIRING, "Pairing isn't open");
        return;
    }
    if (pair_link && pair_link != l) {
        bye(l, CK_BYE_BUSY, "Busy pairing");
        return;
    }
    if (ck_pair_nonce(l->mine)) {
        bye(l, CK_BYE_PROTOCOL, "Couldn't start pairing");
        return;
    }
    memcpy(l->commitment, c, sizeof(c));
    pair_begin(l, CKL_PAIR_CONNECTING);
    memcpy(pairing.name, l->name, CK_NAME);
    l->state = L_PAIRING;
    l->step = P_WANT_REVEAL;
    l->said_yes = l->heard_yes = 0;
    l->deadline = now_ms() + PAIR_MS;
    send_frame(l, CK_PAIR_NONCE, l->mine, CK_NONCE);
}

static void heard_bye(struct link *l, unsigned code)
{
    drop(l, code == CK_BYE_NOT_PAIRING ? "Open Pair a Device on the other one too"
          : code == CK_BYE_BUSY ? "The other device is pairing with another one"
          : code == CK_BYE_REJECTED ? "The other device cancelled"
          : code == CK_BYE_NOT_PAIRED || code == CK_BYE_UNPAIRED ? "The other device doesn't know this one"
          : "The other device ended the connection");
}

static void pairing_frame(struct link *l, int type, struct ck_in *in)
{
    if (type == CK_PAIR_COMMIT && l->step == P_WANT_COMMIT) {
        asked_to_pair(l, in);
    } else if (type == CK_PAIR_NONCE && l->step == P_WANT_NONCE && l == pair_link) {
        ck_get(in, l->theirs, CK_NONCE);
        if (in->bad) {
            bye(l, CK_BYE_PROTOCOL, "A broken message");
            return;
        }
        if (queue(l, CK_PAIR_REVEAL, l->mine, CK_NONCE) || flush(l)) {
            drop(l, "The connection broke");
            return;
        }
        show_code(l, me.fingerprint, l->fp, l->mine, l->theirs);
    } else if (type == CK_PAIR_REVEAL && l->step == P_WANT_REVEAL && l == pair_link) {
        uint8_t c[CK_HASH];
        ck_get(in, l->theirs, CK_NONCE);
        if (in->bad || ck_pair_commitment(c, l->theirs, l->fp, me.fingerprint) ||
            CRYPTO_memcmp(c, l->commitment, CK_HASH)) {
            bye(l, CK_BYE_PROTOCOL, "The other device's numbers didn't add up");
            return;
        }
        show_code(l, l->fp, me.fingerprint, l->theirs, l->mine);
    } else if (type == CK_PAIR_CONFIRM && l->step == P_CODE && l == pair_link) {
        l->heard_yes = 1;
        if (l->said_yes)
            pair_finish(l);
    } else if (type == CK_STATUS && l->step == P_WANT_COMMIT) {
        /* It counts us as paired, and we don't. */
        bye(l, CK_BYE_NOT_PAIRED, "Not paired");
    } else if (type == CK_STATUS || type == CK_PING || type == CK_PONG) {
        /* from one that thinks we're paired already: not counted */
    } else {
        bye(l, CK_BYE_PROTOCOL, "An unexpected message");
    }
}

static void heard_status(struct link *l, struct ck_in *in)
{
    int battery = (int8_t)ck_get_u8(in);
    unsigned charging = ck_get_u8(in), locked = ck_get_u8(in);
    if (!in->bad) {
        l->battery = (int8_t)(battery < 0 || battery > 100 ? -1 : battery);
        l->charging = charging <= 2 ? (uint8_t)charging : 0;
        l->locked = locked != 0;
    }
}

static void frame(struct link *l, int type, const uint8_t *p, size_t n)
{
    struct ck_in in = { p, n, 0 };
    if (type == CK_BYE) {
        heard_bye(l, ck_get_u8(&in));
        return;
    }
    switch (l->state) {
    case L_HELLO:
        if (type == CK_HELLO)
            hello(l, &in);
        else
            bye(l, CK_BYE_PROTOCOL, "It didn't say who it is");
        break;
    case L_PAIRING:
        pairing_frame(l, type, &in);
        break;
    case L_WAITING:
        if (type == CK_STATUS) {
            heard_status(l, &in);
            ready(l);
        } else if (type == CK_PAIR_COMMIT) {
            /* paired here, but it's pairing again: as from a stranger */
            l->state = L_PAIRING;
            l->step = P_WANT_COMMIT;
            asked_to_pair(l, &in);
        }
        break;
    case L_READY:
        if (type == CK_STATUS) {
            heard_status(l, &in);
        } else if (type == CK_PING) {
            send_frame(l, CK_PONG, NULL, 0);
        } else if (type == CK_PAIR_COMMIT) {
            /* paired here, but it's pairing again: as from a stranger */
            l->step = P_WANT_COMMIT;
            asked_to_pair(l, &in);
        }
        break;                          /* anything else: a newer version's */
    default:
        break;
    }
}

/* Read what has come and act on each whole frame. */
static void readable(struct link *l)
{
    for (int round = 0; round < 16 && l->state != L_FREE; round++) {
        int n = SSL_read(l->ssl, l->in + l->in_len, (int)(IN_ROOM - l->in_len));
        if (n <= 0) {
            int e = SSL_get_error(l->ssl, n);
            ERR_clear_error();
            if (e != SSL_ERROR_WANT_READ && e != SSL_ERROR_WANT_WRITE)
                drop(l, "The connection closed");
            return;
        }
        if (l->state == L_CLOSING)
            continue;                   /* thrown away */
        l->in_len += (size_t)n;
        l->last_in = now_ms();
        size_t at = 0;
        while (l->state != L_FREE && l->state != L_CLOSING && l->in_len - at >= 4) {
            struct ck_in head = { l->in + at, 4, 0 };
            uint32_t len = ck_get_u32(&head);
            uint32_t most = l->state == L_READY ? CK_FRAME_MAX : CK_FRAME_UNPAIRED;
            if (len < 1 || len > most) {
                bye(l, CK_BYE_PROTOCOL, "A message of the wrong size");
                break;
            }
            if (l->in_len - at - 4 < len)
                break;
            const uint8_t *f = l->in + at + 4;
            at += 4 + len;
            frame(l, f[0], f + 1, len - 1);
        }
        if (l->state == L_FREE)
            return;
        if (l->state == L_CLOSING) {
            l->in_len = 0;
        } else {
            l->in_len -= at;
            memmove(l->in, l->in + at, l->in_len);
        }
    }
}

static void handshake(struct link *l)
{
    int r = SSL_do_handshake(l->ssl);
    if (r != 1) {
        int e = SSL_get_error(l->ssl, r);
        ERR_clear_error();
        l->want_write = e == SSL_ERROR_WANT_WRITE;
        if (e != SSL_ERROR_WANT_READ && e != SSL_ERROR_WANT_WRITE)
            drop(l, "Couldn't make a secure connection");
        return;
    }
    l->want_write = 0;
    if (ck_tls_peer(l->ssl, l->fp)) {
        drop(l, "Couldn't make a secure connection");
        return;
    }
    l->have_fp = 1;
    if (!memcmp(l->fp, me.fingerprint, CK_FINGERPRINT)) {
        drop(l, "That's this device");
        return;
    }
    /* Someone else is at that address now (even another paired device, which
     * has its own connection): hang up before saying anything. */
    if (l->has_wanted && memcmp(l->fp, l->wanted, CK_FINGERPRINT)) {
        drop(l, "Another device answered");
        return;
    }
    l->state = L_HELLO;
    send_hello(l);
}

/* --- making connections ------------------------------------------------------------------------ */

static struct link *new_link(int fd, int dialled)
{
    int strangers = 0;
    for (int i = 0; i < LINKS; i++)
        strangers += links[i].state != L_FREE && links[i].state != L_READY && !links[i].dialled;
    if (!dialled && strangers >= STRANGERS)
        return NULL;
    for (int i = 0; i < LINKS; i++) {
        struct link *l = &links[i];
        if (l->state != L_FREE)
            continue;
        memset(l, 0, sizeof(*l));
        l->fd = fd;
        l->dialled = dialled;
        l->started = l->last_in = now_ms();
        l->deadline = l->started + OPEN_MS;
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        l->ssl = SSL_new(tls);
        if (!l->ssl || SSL_set_fd(l->ssl, fd) != 1) {
            SSL_free(l->ssl);
            memset(l, 0, sizeof(*l));
            return NULL;
        }
        SSL_set_mode(l->ssl, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
        if (dialled)
            SSL_set_connect_state(l->ssl);
        else
            SSL_set_accept_state(l->ssl);
        l->state = dialled ? L_CONNECTING : L_HANDSHAKE;
        return l;
    }
    return NULL;
}

static struct link *dial(const char *address, uint16_t port)
{
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port) };
    if (inet_pton(AF_INET, address, &a.sin_addr) != 1)
        return NULL;
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return NULL;
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)) && errno != EINPROGRESS) {
        close(fd);
        return NULL;
    }
    struct link *l = new_link(fd, 1);
    if (!l) {
        close(fd);
        return NULL;
    }
    copy_text(l->address, address, sizeof(l->address));
    return l;
}

static void accept_one(void)
{
    struct sockaddr_in a;
    socklen_t n = sizeof(a);
    int fd = accept4(listener, (struct sockaddr *)&a, &n, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (fd < 0)
        return;
    struct link *l = new_link(fd, 0);
    if (!l) {
        close(fd);
        return;
    }
    inet_ntop(AF_INET, &a.sin_addr, l->address, sizeof(l->address));
}

/* Keep paired devices connected. The one with the smaller fingerprint dials,
 * so the two don't both. But it may be the only one that can't get through (a
 * firewall, an address it never learnt), so the other dials too once they've
 * been apart for FALLBACK_MS. Each tries where the device's beacon came from
 * and where it was last, by turns: a beacon can be forged (only the TLS
 * connection proves anything). */
static void dial_peers(uint32_t now)
{
    for (int i = 0; i < host.npeers; i++) {
        const struct ckl_peer *p = &host.peers[i];
        int first = memcmp(me.fingerprint, p->fingerprint, CK_FINGERPRINT) < 0;
        uint32_t wait = first ? DIAL_MS : FALLBACK_MS;
        if (memcmp(dials[i].fp, p->fingerprint, CK_FINGERPRINT)) {
            memcpy(dials[i].fp, p->fingerprint, CK_FINGERPRINT);
            dials[i].next = first ? now : now + FALLBACK_MS;
            dials[i].tries = 0;
        }
        /* While they're connected, the other side's wait starts afresh. */
        if (!first && ready_link(p->fingerprint))
            dials[i].next = now + FALLBACK_MS;
        if (!passed(dials[i].next, now))
            continue;
        int busy = 0;
        for (int j = 0; j < LINKS; j++) {
            const struct link *l = &links[j];
            if (l->state == L_FREE || l->state == L_CLOSING)
                continue;
            if ((l->have_fp && !memcmp(l->fp, p->fingerprint, CK_FINGERPRINT)) ||
                (!l->have_fp && l->has_wanted && !memcmp(l->wanted, p->fingerprint, CK_FINGERPRINT)))
                busy = 1;
        }
        if (busy)
            continue;
        int fresh = heard[i].seen && now - heard[i].seen < FOUND_MS &&
                    !memcmp(heard[i].fp, p->fingerprint, CK_FINGERPRINT);
        int use_beacon = fresh && (!p->address[0] || !(dials[i].tries & 1));
        const char *address = use_beacon ? heard[i].address : p->address;
        uint16_t port = use_beacon ? heard[i].port : p->port;
        dials[i].next = now + wait;
        dials[i].tries++;
        struct link *made = address[0] && port ? dial(address, port) : NULL;
        if (made) {
            memcpy(made->wanted, p->fingerprint, CK_FINGERPRINT);
            made->has_wanted = 1;
        }
    }
}

/* --- beacons ------------------------------------------------------------------------------------ */

static void beacon_send(void)
{
    uint8_t buf[128];
    struct ck_out o = { buf, 0, sizeof(buf), 0 };
    ck_put(&o, BEACON_MAGIC, 4);
    ck_put_u16(&o, CK_VERSION);
    ck_put_u8(&o, host.pairing ? BEACON_PAIRING : 0);
    ck_put_u8(&o, host.kind);
    ck_put_u16(&o, tcp_port);
    ck_put(&o, me.fingerprint, CK_FINGERPRINT);
    ck_put_str(&o, host.pairing ? host.name : "");     /* the name only while pairing */

    struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(beacon_to) };
    if (inet_pton(AF_INET, beacon_address, &to.sin_addr) != 1)
        return;
    struct ifaddrs *all = NULL;
    if (to.sin_addr.s_addr == INADDR_BROADCAST && !getifaddrs(&all)) {
        /* 255.255.255.255 only goes out of one network card: each one's own */
        for (struct ifaddrs *i = all; i; i = i->ifa_next) {
            if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !i->ifa_broadaddr ||
                !(i->ifa_flags & IFF_UP) || !(i->ifa_flags & IFF_BROADCAST))
                continue;
            to.sin_addr = ((struct sockaddr_in *)(void *)i->ifa_broadaddr)->sin_addr;
            sendto(beacon_fd, buf, o.len, 0, (struct sockaddr *)&to, sizeof(to));
        }
        freeifaddrs(all);
    } else {
        sendto(beacon_fd, buf, o.len, 0, (struct sockaddr *)&to, sizeof(to));
    }
}

static void beacon_read(uint32_t now)
{
    for (int round = 0; round < 32; round++) {
        uint8_t buf[256];
        struct sockaddr_in a;
        socklen_t n = sizeof(a);
        ssize_t got = recvfrom(beacon_fd, buf, sizeof(buf), 0, (struct sockaddr *)&a, &n);
        if (got < 0)
            return;
        struct ck_in in = { buf, (size_t)got, 0 };
        char magic[4];
        struct ckl_found f;
        memset(&f, 0, sizeof(f));
        ck_get(&in, magic, 4);
        unsigned version = ck_get_u16(&in), flags = ck_get_u8(&in), kind = ck_get_u8(&in);
        f.port = (uint16_t)ck_get_u16(&in);
        ck_get(&in, f.fingerprint, CK_FINGERPRINT);
        ck_get_name(&in, f.name);
        if (in.bad || memcmp(magic, BEACON_MAGIC, 4) || version < 1 || !f.port ||
            (kind != CK_KIND_PHONE && kind != CK_KIND_COMPUTER) ||
            !memcmp(f.fingerprint, me.fingerprint, CK_FINGERPRINT))
            continue;
        f.kind = (uint8_t)kind;
        inet_ntop(AF_INET, &a.sin_addr, f.address, sizeof(f.address));
        for (int i = 0; i < host.npeers; i++)
            if (!memcmp(host.peers[i].fingerprint, f.fingerprint, CK_FINGERPRINT)) {
                memcpy(heard[i].fp, f.fingerprint, CK_FINGERPRINT);
                memcpy(heard[i].address, f.address, sizeof(f.address));
                heard[i].port = f.port;
                heard[i].seen = now;
            }
        int slot = -1;
        for (int i = 0; i < CKL_FOUND; i++)
            if (found[i].seen && !memcmp(found[i].f.fingerprint, f.fingerprint, CK_FINGERPRINT))
                slot = i;
        if (!(flags & BEACON_PAIRING)) {
            if (slot >= 0)
                found[slot].seen = 0;
            continue;
        }
        for (int i = 0; i < CKL_FOUND && slot < 0; i++)
            if (!found[i].seen)
                slot = i;
        if (slot >= 0) {
            found[slot].f = f;
            found[slot].seen = now ? now : 1;
        }
    }
}

/* --- on and off -------------------------------------------------------------------------------- */

static int open_listener(void)
{
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0), one = 1;
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(tcp_port) };
    if (fd < 0)
        return -1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) || listen(fd, 4)) {
        close(fd);
        return -1;
    }
    return fd;
}

static int open_beacon(void)
{
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0), one = 1;
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(beacon_listen) };
    if (fd < 0)
        return -1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    if (bind(fd, (struct sockaddr *)&a, sizeof(a))) {
        close(fd);
        return -1;
    }
    return fd;
}

static void switch_off(void)
{
    for (int i = 0; i < LINKS; i++)
        if (links[i].state != L_FREE)
            drop(&links[i], "LiteConnekt was turned off");
    if (listener >= 0)
        close(listener);
    if (beacon_fd >= 0)
        close(beacon_fd);
    listener = beacon_fd = -1;
    memset(found, 0, sizeof(found));
    memset(heard, 0, sizeof(heard));
    memset(dials, 0, sizeof(dials));
}

/* --- the shell --------------------------------------------------------------------------------- */

static void host_lost(void)
{
    say("lost the shell");
    close(host_fd);
    host_fd = -1;
    /* Without the shell nothing is allowed. */
    switch_off();
    memset(&host, 0, sizeof(host));
    memset(&pairing, 0, sizeof(pairing));
}

static void new_host(const struct ckl_host *h)
{
    struct ckl_host was = host;
    host = *h;
    if (host.npeers > CKL_PEERS)
        host.npeers = CKL_PEERS;
    host.name[CK_NAME - 1] = '\0';
    for (int i = 0; i < CKL_PEERS; i++) {
        host.peers[i].name[CK_NAME - 1] = '\0';
        host.peers[i].address[CKL_ADDRESS - 1] = '\0';
    }
    if (!host.enabled) {
        if (was.enabled) {
            say("off");
            switch_off();
        }
        memset(&pairing, 0, sizeof(pairing));
        return;
    }
    if (was.pairing && !host.pairing) {
        if (pair_link)
            bye(pair_link, CK_BYE_REJECTED, "Cancelled");
        uint32_t serial = pairing.serial;
        memset(&pairing, 0, sizeof(pairing));
        pairing.serial = serial;
    }
    for (int i = 0; i < LINKS; i++) {
        struct link *l = &links[i];
        if (l->state != L_READY)
            continue;
        if (!peer_of(l->fp) && passed(l->grace_until, now_ms()))
            bye(l, CK_BYE_UNPAIRED, "No longer paired");
        else if (was.battery != host.battery || was.charging != host.charging || was.locked != host.locked)
            send_status(l);
    }
}

static void shell_dial(const struct ckl_dial *d)
{
    if (!host.enabled || !host.pairing)
        return;
    char address[CKL_ADDRESS];
    copy_text(address, d->address, sizeof(address));
    if (pair_link) {
        struct link *old = pair_link;
        pair_link = NULL;
        bye(old, CK_BYE_REJECTED, "Cancelled");
    }
    struct link *l = dial(address, d->port ? d->port : CK_PORT);
    pair_begin(l, CKL_PAIR_CONNECTING);
    if (!l)
        pair_failed("Couldn't reach that address");
    else
        l->want_pair = 1;
}

static void shell_answer(const struct ckl_answer *a)
{
    struct link *l = pair_link;
    if (!l || l->step != P_CODE || memcmp(l->fp, a->fingerprint, CK_FINGERPRINT))
        return;
    if (!a->yes) {
        bye(l, CK_BYE_REJECTED, "Cancelled");
        return;
    }
    if (l->said_yes)
        return;
    l->said_yes = 1;
    pairing.state = CKL_PAIR_WAITING;
    if (queue(l, CK_PAIR_CONFIRM, NULL, 0) || flush(l))
        drop(l, "The connection broke");
    else if (l->heard_yes)
        pair_finish(l);
}

static void host_read(void)
{
    static struct ckl_msg m;
    ssize_t n = recv(host_fd, &m, sizeof(m), MSG_DONTWAIT | MSG_TRUNC);
    if (n < 0 && (errno == EAGAIN || errno == EINTR))
        return;
    if (n < (ssize_t)sizeof(m.type) || (size_t)n != ckl_size(m.type)) {
        host_lost();
        return;
    }
    if (m.type == CKL_HOST && m.u.host.version == CKL_VERSION)
        new_host(&m.u.host);
    else if (m.type == CKL_DIAL)
        shell_dial(&m.u.dial);
    else if (m.type == CKL_ANSWER)
        shell_answer(&m.u.answer);
    else
        host_lost();
}

static void host_connect(void)
{
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    copy_text(a.sun_path, socket_path, sizeof(a.sun_path));
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return;
    if (connect(fd, (struct sockaddr *)&a, sizeof(a))) {
        close(fd);
        return;
    }
    host_fd = fd;
    view_sent = 0;
    say("connected to the shell");
}

static void own_address(char *out, size_t room)
{
    struct ifaddrs *all = NULL;
    out[0] = '\0';
    if (getifaddrs(&all))
        return;
    for (struct ifaddrs *i = all; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !(i->ifa_flags & IFF_UP) ||
            (i->ifa_flags & IFF_LOOPBACK))
            continue;
        inet_ntop(AF_INET, &((struct sockaddr_in *)(void *)i->ifa_addr)->sin_addr, out, (socklen_t)room);
        break;
    }
    freeifaddrs(all);
}

static void send_view(uint32_t now)
{
    static struct ckl_msg m;
    static char address[CKL_ADDRESS];
    static uint32_t address_at;
    if (!address_at || now - address_at > 3000) {
        own_address(address, sizeof(address));
        address_at = now ? now : 1;
    }
    memset(&m, 0, sizeof(m));
    m.type = CKL_VIEW;
    struct ckl_view *v = &m.u.view;
    v->version = CKL_VERSION;
    v->listening = listener >= 0;
    v->port = tcp_port;
    memcpy(v->address, address, sizeof(address));
    for (int i = 0; i < CKL_FOUND && host.pairing; i++)
        if (found[i].seen && now - found[i].seen < FOUND_MS)
            v->found[v->nfound++] = found[i].f;
    for (int i = 0; i < LINKS && v->nlinks < CKL_PEERS; i++) {
        const struct link *l = &links[i];
        if (l->state != L_READY)
            continue;
        struct ckl_link *o = &v->links[v->nlinks++];
        memcpy(o->fingerprint, l->fp, CK_FINGERPRINT);
        memcpy(o->name, l->name, CK_NAME);
        memcpy(o->address, l->address, CKL_ADDRESS);
        o->kind = l->kind;
        o->port = l->port;
        o->battery = l->battery;
        o->charging = l->charging;
        o->locked = l->locked;
    }
    v->pair = pairing;
    if (view_sent && !memcmp(v, &sent_view, sizeof(*v)))
        return;
    if (send(host_fd, &m, ckl_size(CKL_VIEW), MSG_DONTWAIT | MSG_NOSIGNAL) == (ssize_t)ckl_size(CKL_VIEW)) {
        sent_view = *v;
        view_sent = 1;
    } else if (errno != EAGAIN) {
        host_lost();
    }
}

/* --- the loop ----------------------------------------------------------------------------------- */

static void timers(uint32_t now)
{
    for (int i = 0; i < LINKS; i++) {
        struct link *l = &links[i];
        if (l->state == L_FREE)
            continue;
        if (l->state == L_READY) {
            if (now - l->last_in > QUIET_MS) {
                drop(l, "It stopped answering");
            } else if (now - l->last_ping >= PING_MS) {
                l->last_ping = now;
                send_frame(l, CK_PING, NULL, 0);
            }
        } else if (passed(l->deadline, now)) {
            if (l->state == L_PAIRING)
                bye(l, CK_BYE_REJECTED, "Pairing took too long");
            else
                drop(l, l->state == L_CONNECTING ? "Couldn't reach that device" : "It didn't answer");
        }
    }
}

static void run(void)
{
    uint32_t next_beacon = 0, next_host = 0, next_listen = 0;
    for (;;) {
        uint32_t now = now_ms();
        if (host_fd < 0 && passed(next_host, now)) {
            next_host = now + 1000;
            host_connect();
        }
        if (host.enabled) {
            if ((listener < 0 || beacon_fd < 0) && passed(next_listen, now)) {
                next_listen = now + 3000;
                if (listener < 0 && (listener = open_listener()) >= 0)
                    say("listening on port %u", tcp_port);
                else if (listener < 0)
                    say("can't listen on port %u: %s", tcp_port, strerror(errno));
                if (beacon_fd < 0 && (beacon_fd = open_beacon()) < 0)
                    say("no beacons: %s", strerror(errno));
                next_beacon = now;
            }
            if (beacon_fd >= 0 && passed(next_beacon, now)) {
                next_beacon = now + BEACON_MS;
                beacon_send();
            }
            dial_peers(now);
        }
        timers(now);
        if (host_fd >= 0)
            send_view(now);

        struct pollfd fds[3 + LINKS];
        struct link *whose[3 + LINKS] = { 0 };
        int n = 0, ih = -1, il = -1, ib = -1;
        if (host_fd >= 0)
            fds[ih = n++] = (struct pollfd){ host_fd, POLLIN, 0 };
        if (listener >= 0)
            fds[il = n++] = (struct pollfd){ listener, POLLIN, 0 };
        if (beacon_fd >= 0)
            fds[ib = n++] = (struct pollfd){ beacon_fd, POLLIN, 0 };
        for (int i = 0; i < LINKS; i++) {
            struct link *l = &links[i];
            if (l->state == L_FREE)
                continue;
            short ev = l->state == L_CONNECTING ? POLLOUT : (short)(POLLIN | (l->want_write ? POLLOUT : 0));
            whose[n] = l;
            fds[n++] = (struct pollfd){ l->fd, ev, 0 };
        }
        if (poll(fds, (nfds_t)n, 250) <= 0)
            continue;
        now = now_ms();
        if (ib >= 0 && fds[ib].revents)
            beacon_read(now);
        if (il >= 0 && fds[il].revents)
            accept_one();
        for (int i = 0; i < n; i++) {
            struct link *l = whose[i];
            if (!l || !fds[i].revents || l->state == L_FREE || l->fd != fds[i].fd)
                continue;
            if (l->state == L_CONNECTING) {
                int err = 0;
                socklen_t len = sizeof(err);
                if (getsockopt(l->fd, SOL_SOCKET, SO_ERROR, &err, &len) || err) {
                    drop(l, "Couldn't reach that device");
                    continue;
                }
                l->state = L_HANDSHAKE;
            }
            if (l->state == L_HANDSHAKE) {
                handshake(l);
                continue;
            }
            if (l->out_len && flush(l)) {
                drop(l, "The connection broke");
                continue;
            }
            readable(l);
        }
        /* The shell last, so that what it says applies to what has come. */
        if (ih >= 0 && fds[ih].revents && host_fd == fds[ih].fd)
            host_read();
    }
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    socket_path = getenv("LKX_CONNEKT_SOCKET");
    const char *state = getenv("LKX_CONNEKT_STATE");
    if (!socket_path || !state) {
        say("needs LKX_CONNEKT_SOCKET and LKX_CONNEKT_STATE");
        return 2;
    }
    const char *s = getenv("LKX_CONNEKT_PORT");
    if (s && atoi(s) > 0 && atoi(s) < 65536)
        tcp_port = (uint16_t)atoi(s);
    s = getenv("LKX_CONNEKT_BEACON");
    unsigned in_port, out_port;
    char address[CKL_ADDRESS];
    if (s && sscanf(s, "%u,%45[0-9.],%u", &in_port, address, &out_port) == 3) {
        beacon_listen = (uint16_t)in_port;
        beacon_to = (uint16_t)out_port;
        memcpy(beacon_address, address, sizeof(address));
    }
    char path[512];
    snprintf(path, sizeof(path), "%s/identity.pem", state);
    if (ck_identity_open(&me, path) || !(tls = ck_tls_context(&me))) {
        say("can't use the identity in %s", path);
        return 1;
    }
    run();
}
