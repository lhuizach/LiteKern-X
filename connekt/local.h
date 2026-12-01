/* LiteConnekt — what lkx-connektd and the shell say to each other on this
 * device, over a Unix socket (SOCK_SEQPACKET: one message a packet). The
 * shell listens; lkx-connektd connects, and again whenever it loses it. Both
 * are built together, so these are plain structures.
 *
 * The shell decides, lkx-connektd does the networking. The shell says how
 * things should be (CKL_HOST, the whole of it, whenever any of it changes);
 * lkx-connektd says how they are (CKL_VIEW, the same way). The structures
 * have only bytes and 16- and 32-bit numbers, so they're laid out alike for
 * 32-bit and 64-bit programs. The shell treats
 * every byte of a VIEW as untrusted: lkx-connektd is what the network talks
 * to. In particular a pairing only counts once the shell's own user has said
 * yes to that fingerprint (platform/connekthost.c). */
#ifndef CONNEKT_LOCAL_H
#define CONNEKT_LOCAL_H

#include "connekt/proto.h"

#define CKL_VERSION     1
#define CKL_PEERS       8       /* paired devices */
#define CKL_FOUND       8       /* devices seen with their pairing screen open */
#define CKL_ADDRESS     46      /* "192.168.1.23" */
#define CKL_MESSAGE     80

enum ckl_type {
    CKL_HOST = 1,       /* shell -> daemon */
    CKL_DIAL,           /* shell -> daemon: pair with the device at this address */
    CKL_ANSWER,         /* shell -> daemon: the user's yes or no to the code */
    CKL_VIEW,           /* daemon -> shell */
};

struct ckl_peer {
    uint8_t fingerprint[CK_FINGERPRINT];
    char name[CK_NAME];
    uint8_t kind, pad;
    uint16_t port;
    char address[CKL_ADDRESS];      /* where it was last: "" unknown */
};

struct ckl_host {
    uint32_t version;
    uint8_t enabled;                /* 0: no connections, no beacon, nothing */
    uint8_t pairing;                /* the pairing screen is open */
    uint8_t kind;                   /* enum ck_kind */
    uint8_t npeers;
    int8_t battery;                 /* ours: 0-100, or -1 */
    uint8_t charging, locked, pad;
    char name[CK_NAME];             /* ours */
    struct ckl_peer peers[CKL_PEERS];
};

struct ckl_dial {
    char address[CKL_ADDRESS];
    uint16_t port;                  /* 0: CK_PORT */
};

struct ckl_answer {
    uint8_t yes, pad[3];
    uint8_t fingerprint[CK_FINGERPRINT];    /* the device the user saw */
};

struct ckl_found {
    uint8_t fingerprint[CK_FINGERPRINT];
    char name[CK_NAME];
    uint8_t kind, pad;
    uint16_t port;
    char address[CKL_ADDRESS];
};

struct ckl_link {                   /* a paired device that's connected */
    uint8_t fingerprint[CK_FINGERPRINT];
    char name[CK_NAME];
    uint8_t kind;
    int8_t battery;
    uint8_t charging, locked;
    uint16_t port;
    char address[CKL_ADDRESS];
};

enum ckl_pair_state {
    CKL_PAIR_NONE,
    CKL_PAIR_CONNECTING,    /* dialling, then swapping numbers */
    CKL_PAIR_CODE,          /* show the code, ask */
    CKL_PAIR_WAITING,       /* we said yes; the other hasn't yet */
    CKL_PAIR_DONE,          /* both said yes */
    CKL_PAIR_FAILED,        /* `message` says why */
};

struct ckl_pair {
    uint8_t state, kind;
    uint16_t port;
    uint32_t serial;                /* a new number for each pairing */
    char code[8];
    uint8_t fingerprint[CK_FINGERPRINT];
    char name[CK_NAME];
    char address[CKL_ADDRESS];
    char message[CKL_MESSAGE];
};

struct ckl_view {
    uint32_t version;
    uint8_t listening;              /* 1: others can reach us */
    uint8_t nfound, nlinks, pad;
    uint16_t port;
    char address[CKL_ADDRESS];      /* ours, for typing on the other device ("" unknown) */
    struct ckl_found found[CKL_FOUND];
    struct ckl_link links[CKL_PEERS];
    struct ckl_pair pair;
};

struct ckl_msg {
    uint32_t type;
    union {
        struct ckl_host host;
        struct ckl_dial dial;
        struct ckl_answer answer;
        struct ckl_view view;
    } u;
};

/* How long a message of each type is: any other length is refused. */
static inline size_t ckl_size(uint32_t type)
{
    size_t head = offsetof(struct ckl_msg, u);
    switch (type) {
    case CKL_HOST:   return head + sizeof(struct ckl_host);
    case CKL_DIAL:   return head + sizeof(struct ckl_dial);
    case CKL_ANSWER: return head + sizeof(struct ckl_answer);
    case CKL_VIEW:   return head + sizeof(struct ckl_view);
    default:         return 0;
    }
}

#endif
