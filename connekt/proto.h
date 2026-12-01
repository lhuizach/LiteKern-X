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
 * Sending a file, one at a time in a connection, to a device whose HELLO
 * offered CK_FEATURE_FILES. The id is the sender's choice.
 *
 *   FILE_OFFER    u32 id, u32 size, 32 bytes SHA-256, string name   sender
 *   FILE_ACCEPT   u32 id                      receiver: its user said yes
 *   FILE_DATA     u32 id, the next bytes      sender, in order
 *   FILE_RESULT   u32 id, u8 why              receiver: no (at any time), or,
 *                                             once it's saved, CK_FILE_OK
 *   FILE_CANCEL   u32 id, u8 why              sender: it's giving up
 *
 * A file counts as sent only when the receiver says CK_FILE_OK: it has all of
 * it, with that SHA-256, and has saved it.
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
    CK_FILE_OFFER, CK_FILE_ACCEPT, CK_FILE_DATA, CK_FILE_RESULT, CK_FILE_CANCEL,
};

#define CK_FEATURE_FILES    1u          /* HELLO's features */
#define CK_FILE_MAX         (64u * 1024 * 1024)
#define CK_FILE_NAME        64          /* a file's name, NUL included */
#define CK_FILE_PIECE       32768       /* the most FILE_DATA carries */

/* Why a file didn't arrive. Only these numbers travel, never anyone's words. */
enum ck_file_why {
    CK_FILE_OK = 0,
    CK_FILE_DECLINED,       /* its user said no */
    CK_FILE_NOT_ALLOWED,    /* not shared now: locked, or someone else is logged in */
    CK_FILE_BUSY,           /* another file is on its way */
    CK_FILE_TOO_BIG,
    CK_FILE_NO_SPACE,
    CK_FILE_NOT_SAVED,      /* it arrived, but couldn't be saved */
    CK_FILE_DAMAGED,        /* what arrived wasn't what was offered */
    CK_FILE_CANCELLED,
    CK_FILE_TIMEOUT,
    CK_FILE_LOST,           /* the connection went */
    CK_FILE_WHYS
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

/* A file's name from another device, made safe to save and show: no folders
 * (nothing before the last slash is kept), only characters FAT takes, never
 * empty, never only dots. A long one keeps its ending. `out` holds
 * CK_FILE_NAME. */
static inline void ck_clean_file_name(char *out, const char *in, size_t n)
{
    size_t end = 0, start = 0;
    while (end < n && in[end])
        end++;
    for (size_t j = 0; j < end; j++)
        if (in[j] == '/' || in[j] == '\\')
            start = j + 1;
    while (start < end && (in[start] == ' ' || in[start] == '.'))
        start++;
    while (end > start && (in[end - 1] == ' ' || in[end - 1] == '.'))
        end--;
    size_t len = end - start, keep = len, tail = 0;
    if (len > CK_FILE_NAME - 1) {
        for (size_t j = 1; j <= 12 && j < len; j++)
            if (in[end - j] == '.') {
                tail = j;
                break;
            }
        keep = CK_FILE_NAME - 1 - tail;
    } else {
        tail = 0;
    }
    size_t k = 0;
    for (size_t j = 0; j < keep + tail; j++) {
        unsigned char c = (unsigned char)in[j < keep ? start + j : end - tail + (j - keep)];
        out[k++] = c < ' ' || c > '~' || strchr("\"*:<>?|", c) ? '_' : (char)c;
    }
    if (!k)
        memcpy(out, "file", k = 4);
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
