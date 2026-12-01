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

#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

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
    /* Files. The bytes go in a memory file (memfd) whose descriptor comes
     * with the message: the shell reads or makes it, and seals its size, so
     * lkx-connektd never needs the disk and can't shrink it under the shell. */
    CKL_SEND,           /* shell -> daemon, with a file: send it */
    CKL_TAKE,           /* shell -> daemon: yes (with an empty file) or no to an offer */
    CKL_SAVED,          /* shell -> daemon: what became of a file that arrived */
    CKL_CANCEL,         /* shell -> daemon: give the transfer up */
};

/* The shell numbers what it sends from 1; lkx-connektd numbers what arrives
 * with this bit set. */
#define CKL_INCOMING    0x80000000u

struct ckl_send {
    uint32_t serial, size;
    uint8_t fingerprint[CK_FINGERPRINT];
    char name[CK_FILE_NAME];
};

struct ckl_verdict {                /* CKL_TAKE, CKL_SAVED, CKL_CANCEL */
    uint32_t serial;
    uint8_t why, pad[3];            /* enum ck_file_why; TAKE and SAVED: CK_FILE_OK is yes */
};

enum ckl_file_state {
    CKL_FILE_NONE,
    CKL_FILE_OFFERED,       /* ours, waiting for their yes */
    CKL_FILE_SENDING,
    CKL_FILE_SENT,          /* all gone; waiting to hear that it was saved */
    CKL_FILE_ASKING,        /* theirs, waiting for our yes */
    CKL_FILE_RECEIVING,
    CKL_FILE_ARRIVED,       /* all here and the SHA-256 right: the shell saves it */
    CKL_FILE_DONE,
    CKL_FILE_FAILED,        /* `why` */
};

struct ckl_transfer {               /* the one transfer, or how the last one ended */
    uint8_t state, why, incoming, pad;
    uint32_t serial, size, moved;
    uint8_t fingerprint[CK_FINGERPRINT];
    char name[CK_FILE_NAME];
};

struct ckl_peer {
    uint8_t fingerprint[CK_FINGERPRINT];
    char name[CK_NAME];
    uint8_t kind;
    uint8_t files;                  /* 1: files may go to and come from it now */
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
    uint8_t takes_files, pad[3];    /* its HELLO offered it */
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
    struct ckl_transfer file;
};

struct ckl_msg {
    uint32_t type;
    union {
        struct ckl_host host;
        struct ckl_dial dial;
        struct ckl_answer answer;
        struct ckl_view view;
        struct ckl_send send;
        struct ckl_verdict verdict;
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
    case CKL_SEND:   return head + sizeof(struct ckl_send);
    case CKL_TAKE:
    case CKL_SAVED:
    case CKL_CANCEL: return head + sizeof(struct ckl_verdict);
    default:         return 0;
    }
}

/* A message, with a file's descriptor when `fd` isn't -1. 0, or -1. */
static inline int ckl_send_message(int sock, const struct ckl_msg *m, int fd, int flags)
{
    union { char space[CMSG_SPACE(sizeof(int))]; struct cmsghdr align; } control;
    struct iovec iov = { (void *)(uintptr_t)m, ckl_size(m->type) };
    struct msghdr h = { .msg_iov = &iov, .msg_iovlen = 1 };
    if (fd >= 0) {
        memset(&control, 0, sizeof(control));
        h.msg_control = control.space;
        h.msg_controllen = sizeof(control.space);
        struct cmsghdr *c = CMSG_FIRSTHDR(&h);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(c), &fd, sizeof(int));
    }
    return sendmsg(sock, &h, flags | MSG_NOSIGNAL) == (ssize_t)iov.iov_len ? 0 : -1;
}

/* One message into *m, and the descriptor that came with it (or -1) into
 * *fd: the caller closes it. Returns the message's length as sent (which may
 * be wrong: compare with ckl_size()), 0 once closed, or -1 with errno. */
static inline ssize_t ckl_receive(int sock, struct ckl_msg *m, int *fd, int flags)
{
    union { char space[CMSG_SPACE(4 * sizeof(int))]; struct cmsghdr align; } control;
    struct iovec iov = { m, sizeof(*m) };
    struct msghdr h = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = control.space,
                        .msg_controllen = sizeof(control.space) };
    *fd = -1;
    ssize_t n = recvmsg(sock, &h, flags | MSG_TRUNC | MSG_CMSG_CLOEXEC);
    if (n < 0)
        return n;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&h); c; c = CMSG_NXTHDR(&h, c))
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS)
            for (size_t i = 0; i < (c->cmsg_len - CMSG_LEN(0)) / sizeof(int); i++) {
                int got;
                memcpy(&got, CMSG_DATA(c) + i * sizeof(int), sizeof(int));
                if (*fd < 0)
                    *fd = got;
                else
                    close(got);         /* more than one: not ours to keep */
            }
    return n;
}

#endif
