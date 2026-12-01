/* LiteConnekt — what two devices say to each other (docs/LITECONNEKT-PLAN.md).
 * Shared by LiteKern X and, later, LiteKern Go.
 *
 * Inside TLS (tls.h), a stream of frames:
 *
 *   u32 length (of what follows, 1 .. CK_FRAME_MAX)   u8 type   payload
 *
 * Every number is little-endian and written byte by byte (one device is
 * 32-bit, the other 64-bit: no structure goes over the network). A string is
 * a u8 length and that many bytes, no NUL. A receiver ignores types it
 * doesn't know, and bytes after the ones it expects, so a newer version can
 * say more.
 *
 *   HELLO         "LKCN", u16 version, u32 features, u8 kind, u16 port it
 *                 listens on, string name. Each side's first frame.
 *   PAIR_COMMIT   32 bytes   from the one asking to pair (pair.h)
 *   PAIR_NONCE    32 bytes   the answer
 *   PAIR_REVEAL   32 bytes   what was committed to
 *   PAIR_CONFIRM             its user says the codes match
 *   STATUS        i8 battery (0-100, -1 none), u8 charging, u8 locked. Only
 *                 ever sent to a device counted as paired, so the first also
 *                 says "I know you": a connection counts once each side has
 *                 had one. One that doesn't know the sender says BYE.
 *   PING, PONG
 *   BYE           u8 why (CK_BYE_*), then the connection closes
 *
 * Until a device is paired, only HELLO, the PAIR frames and BYE count, and
 * no frame may be longer than CK_FRAME_UNPAIRED. */
#ifndef CONNEKT_PROTO_H
#define CONNEKT_PROTO_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define CK_MAGIC            "LKCN"
#define CK_VERSION          1
#define CK_PORT             47800       /* TCP */
#define CK_BEACON_PORT      47801       /* UDP */
#define CK_FRAME_MAX        65536       /* type and payload */
#define CK_FRAME_UNPAIRED   256
#define CK_NAME             32          /* a device's name, NUL included */
#define CK_FINGERPRINT      32          /* SHA-256 of a device's certificate (tls.h) */

enum ck_kind { CK_KIND_PHONE = 1, CK_KIND_COMPUTER = 2 };

enum ck_frame {
    CK_HELLO = 1, CK_PAIR_COMMIT, CK_PAIR_NONCE, CK_PAIR_REVEAL, CK_PAIR_CONFIRM,
    CK_STATUS, CK_PING, CK_PONG, CK_BYE,
};

enum ck_bye {
    CK_BYE_NOT_PAIRED = 1,  /* we don't know you */
    CK_BYE_NOT_PAIRING,     /* the pairing screen isn't open here */
    CK_BYE_BUSY,            /* pairing with someone else */
    CK_BYE_REJECTED,        /* its user said no, or gave up */
    CK_BYE_PROTOCOL,        /* that made no sense */
    CK_BYE_UNPAIRED,        /* forgotten */
};

/* --- writing -------------------------------------------------------------------------------- */

struct ck_out {
    uint8_t *p;
    size_t len, room;
    int overflow;
};

static inline void ck_put(struct ck_out *o, const void *data, size_t n)
{
    if (o->overflow || n > o->room - o->len) {
        o->overflow = 1;
        return;
    }
    memcpy(o->p + o->len, data, n);
    o->len += n;
}

static inline void ck_put_u8(struct ck_out *o, unsigned v)
{
    uint8_t b = (uint8_t)v;
    ck_put(o, &b, 1);
}

static inline void ck_put_u16(struct ck_out *o, unsigned v)
{
    uint8_t b[2] = { (uint8_t)v, (uint8_t)(v >> 8) };
    ck_put(o, b, 2);
}

static inline void ck_put_u32(struct ck_out *o, uint32_t v)
{
    uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    ck_put(o, b, 4);
}

static inline void ck_put_str(struct ck_out *o, const char *s)
{
    size_t n = strlen(s);
    if (n > 255)
        n = 255;
    ck_put_u8(o, (unsigned)n);
    ck_put(o, s, n);
}

/* --- reading -------------------------------------------------------------------------------- *
 * Reading past the end sets `bad` and gives zeros: check it once, after. */

struct ck_in {
    const uint8_t *p;
    size_t left;
    int bad;
};

static inline void ck_get(struct ck_in *i, void *out, size_t n)
{
    if (i->bad || n > i->left) {
        i->bad = 1;
        memset(out, 0, n);
        return;
    }
    memcpy(out, i->p, n);
    i->p += n;
    i->left -= n;
}

static inline unsigned ck_get_u8(struct ck_in *i)
{
    uint8_t b;
    ck_get(i, &b, 1);
    return b;
}

static inline unsigned ck_get_u16(struct ck_in *i)
{
    uint8_t b[2];
    ck_get(i, b, 2);
    return (unsigned)b[0] | (unsigned)b[1] << 8;
}

static inline uint32_t ck_get_u32(struct ck_in *i)
{
    uint8_t b[4];
    ck_get(i, b, 4);
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}

/* A device's name, made safe to show and to save: printable ASCII only (the
 * screen's fonts have no more), never empty. `out` holds CK_NAME. */
static inline void ck_clean_name(char *out, const char *in, size_t n)
{
    size_t k = 0;
    for (size_t j = 0; j < n && in[j] && k < CK_NAME - 1; j++) {
        unsigned char c = (unsigned char)in[j];
        out[k++] = c >= ' ' && c <= '~' ? (char)c : '?';
    }
    while (k && out[k - 1] == ' ')
        k--;
    if (!k)
        memcpy(out, "?", k = 1);
    out[k] = '\0';
}

static inline void ck_get_name(struct ck_in *i, char *out)
{
    char raw[255];
    unsigned n = ck_get_u8(i);
    ck_get(i, raw, n);
    ck_clean_name(out, raw, i->bad ? 0 : n);
}

#endif
