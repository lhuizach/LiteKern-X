/* LiteConnekt — a hostile device on the network, for the tests. It has an
 * identity of its own (so TLS works) and says what it likes.
 *
 *   attacker KEY PORT CHECK        against lkx-connektd on 127.0.0.1:PORT
 *     stranger      say hello and listen: nothing but HELLO may come back
 *     ask           ask to pair (for when pairing is closed): refused
 *     bad-reveal    reveal another number than was committed to: refused
 *     skip-reveal   confirm without revealing: refused
 *     huge          a frame too big for a stranger: refused
 *     early         speak before saying hello: refused
 *     garbage       bytes that aren't TLS: closed
 *     early-file    offer a file without being paired: refused
 *   attacker KEY PORT send CASE
 *     pair properly (the device's user says yes), then send badly. CASE:
 *     wrong-bytes   not what the SHA-256 promised
 *     too-much      more than the size offered
 *     half          hang up half way
 *     huge-offer    over the most a file may be
 *     unasked       data before it was accepted
 *     broken        an offer that makes no sense
 *     names         the name given by the environment's FILE_NAME, sent well
 *   attacker KEY PORT middle TARGET
 *     sit between: accept one device on PORT, and pair with it and with the
 *     one on TARGET at once, so that each shows a code. They must differ.
 *
 * Exit 0: the daemon did what it should. */
#define _GNU_SOURCE
#include "connekt/pair.h"
#include "connekt/proto.h"
#include "connekt/tls.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

static void die(const char *why)
{
    printf("attacker: %s\n", why);
    exit(1);
}

static SSL *wrap(int fd, SSL_CTX *ctx, int accepting)
{
    struct timeval t = { 15, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof(t));
    SSL *s = SSL_new(ctx);
    SSL_set_fd(s, fd);
    if ((accepting ? SSL_accept(s) : SSL_connect(s)) != 1)
        die("no TLS connection");
    return s;
}

static int tcp(int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port),
                             .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)))
        die("can't connect");
    return fd;
}

static void put_frame(SSL *s, int type, const void *p, uint32_t n)
{
    uint8_t buf[1024];
    struct ck_out o = { buf, 0, sizeof(buf), 0 };
    ck_put_u32(&o, n + 1);
    ck_put_u8(&o, (unsigned)type);
    ck_put(&o, p, n);
    SSL_write(s, buf, (int)o.len);
}

static int read_all(SSL *s, uint8_t *p, int n)
{
    while (n) {
        int k = SSL_read(s, p, n);
        if (k <= 0)
            return -1;
        p += k;
        n -= k;
    }
    return 0;
}

/* The next frame's type and payload, or -1 once the connection is closed. */
static int get_frame(SSL *s, uint8_t *p, uint32_t *n)
{
    uint8_t head[5];
    if (read_all(s, head, 5))
        return -1;
    uint32_t len = (uint32_t)head[0] | (uint32_t)head[1] << 8 | (uint32_t)head[2] << 16;
    if (len < 1 || len > 1000 || read_all(s, p, (int)len - 1))
        return -1;
    *n = len - 1;
    return head[4];
}

static void hello(SSL *s)
{
    uint8_t buf[128];
    struct ck_out o = { buf, 0, sizeof(buf), 0 };
    ck_put(&o, CK_MAGIC, 4);
    ck_put_u16(&o, CK_VERSION);
    ck_put_u32(&o, 0);
    ck_put_u8(&o, CK_KIND_COMPUTER);
    ck_put_u16(&o, 1);
    ck_put_str(&o, "Attacker");
    put_frame(s, CK_HELLO, buf, (uint32_t)o.len);
}

static void expect(SSL *s, int want, uint8_t *p)
{
    uint32_t n;
    int type = get_frame(s, p, &n);
    if (type != want) {
        printf("attacker: expected frame %d, got %d\n", want, type);
        exit(1);
    }
}

/* Read until closed. Everything that comes must be a BYE (for this reason if
 * `why` isn't 0). */
static void expect_refusal(SSL *s, int why)
{
    uint8_t p[1000];
    uint32_t n;
    int type, byes = 0;
    while ((type = get_frame(s, p, &n)) >= 0) {
        if (type != CK_BYE)
            die("it sent something other than BYE");
        if (why && (n < 1 || p[0] != why))
            die("it refused for another reason");
        byes++;
    }
    if (why && !byes)
        die("closed without saying why");
}

/* The next frame that isn't a STATUS or a PING. */
static int next_frame(SSL *s, uint8_t *p, uint32_t *n)
{
    int type;
    while ((type = get_frame(s, p, n)) == CK_STATUS || type == CK_PING || type == CK_PONG)
        ;
    return type;
}

static void offer(SSL *s, uint32_t id, uint32_t size, const void *content, uint32_t len, const char *name)
{
    uint8_t buf[512], sha[32];
    EVP_Digest(content, len, sha, NULL, EVP_sha256(), NULL);
    struct ck_out o = { buf, 0, sizeof(buf), 0 };
    ck_put_u32(&o, id);
    ck_put_u32(&o, size);
    ck_put(&o, sha, sizeof(sha));
    ck_put_str(&o, name);
    put_frame(s, CK_FILE_OFFER, buf, (uint32_t)o.len);
}

static void data(SSL *s, uint32_t id, const void *bytes, uint32_t n)
{
    uint8_t buf[900];
    struct ck_out o = { buf, 0, sizeof(buf), 0 };
    ck_put_u32(&o, id);
    ck_put(&o, bytes, n);
    put_frame(s, CK_FILE_DATA, buf, (uint32_t)o.len);
}

/* The next frame must be FILE_RESULT saying this. */
static void result(SSL *s, int why)
{
    uint8_t p[1000];
    uint32_t n;
    if (next_frame(s, p, &n) != CK_FILE_RESULT || n < 5 || p[4] != why) {
        printf("attacker: wanted the answer %d, got %d\n", why, n >= 5 ? p[4] : -1);
        exit(1);
    }
}

static void accepted(SSL *s)
{
    uint8_t p[1000];
    uint32_t n;
    if (next_frame(s, p, &n) != CK_FILE_ACCEPT)
        die("it didn't take the offer");
}

static int send_badly(SSL *s, const char *what)
{
    static char good[800], other[800];
    memset(good, 'g', sizeof(good));
    memset(other, 'b', sizeof(other));
    if (!strcmp(what, "huge-offer")) {
        offer(s, 1, CK_FILE_MAX + 1, good, 1, "huge.bin");
        result(s, CK_FILE_TOO_BIG);
    } else if (!strcmp(what, "broken")) {
        uint8_t p[1000];
        uint32_t n;
        put_frame(s, CK_FILE_OFFER, "short", 5);
        if (next_frame(s, p, &n) != CK_BYE || n < 1 || p[0] != CK_BYE_PROTOCOL)
            die("a broken offer wasn't refused");
    } else if (!strcmp(what, "unasked")) {
        data(s, 9, good, 100);          /* for nothing: ignored */
        offer(s, 9, 100, good, 100, "unasked.bin");
        data(s, 9, other, 100);         /* before the yes: ignored */
        accepted(s);
        data(s, 9, good, 100);
        result(s, CK_FILE_OK);
    } else if (!strcmp(what, "wrong-bytes")) {
        offer(s, 2, sizeof(good), good, sizeof(good), "wrong.bin");
        accepted(s);
        data(s, 2, other, sizeof(other));
        result(s, CK_FILE_DAMAGED);
    } else if (!strcmp(what, "too-much")) {
        offer(s, 3, 100, good, 100, "toomuch.bin");
        accepted(s);
        data(s, 3, good, 101);
        result(s, CK_FILE_DAMAGED);
    } else if (!strcmp(what, "half")) {
        offer(s, 4, sizeof(good), good, sizeof(good), "half.bin");
        accepted(s);
        data(s, 4, good, 400);
        sleep(1);
    } else if (!strcmp(what, "names")) {
        const char *name = getenv("FILE_NAME");
        offer(s, 5, 100, good, 100, name ? name : "x");
        accepted(s);
        data(s, 5, good, 100);
        result(s, CK_FILE_OK);
    } else {
        die("unknown case");
    }
    return 0;
}

static int middle(SSL_CTX *ctx, const struct ck_identity *me, int port, int target)
{
    int l = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port),
                             .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (bind(l, (struct sockaddr *)&a, sizeof(a)) || listen(l, 1))
        die("can't listen");
    printf("attacker: waiting\n");
    SSL *first = wrap(accept(l, NULL, NULL), ctx, 1);   /* the one that thinks we're the other */
    SSL *second = wrap(tcp(target), ctx, 0);
    uint8_t p[1000], fp_first[32], fp_second[32], na[CK_NONCE], nb[CK_NONCE], c[CK_HASH];
    ck_tls_peer(first, fp_first);
    ck_tls_peer(second, fp_second);

    hello(first);
    hello(second);
    expect(first, CK_HELLO, p);
    expect(second, CK_HELLO, p);

    /* towards the second device, we ask */
    ck_pair_nonce(na);
    ck_pair_commitment(c, na, me->fingerprint, fp_second);
    put_frame(second, CK_PAIR_COMMIT, c, sizeof(c));
    expect(second, CK_PAIR_NONCE, p);
    put_frame(second, CK_PAIR_REVEAL, na, sizeof(na));

    /* towards the first, we answer */
    expect(first, CK_PAIR_COMMIT, p);
    ck_pair_nonce(nb);
    put_frame(first, CK_PAIR_NONCE, nb, sizeof(nb));
    expect(first, CK_PAIR_REVEAL, p);

    printf("attacker: both show a code\n");
    fflush(stdout);
    sleep(8);                           /* long enough for the test to read them */
    return 0;
}

int main(int argc, char **argv)
{
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 4)
        die("attacker KEY PORT CHECK");
    struct ck_identity me;
    if (ck_identity_open(&me, argv[1]))
        die("no identity");
    SSL_CTX *ctx = ck_tls_context(&me);
    int port = atoi(argv[2]);
    const char *what = argv[3];
    if (!strcmp(what, "middle") && argc == 5)
        return middle(ctx, &me, port, atoi(argv[4]));
    if (!strcmp(what, "garbage")) {
        int fd = tcp(port);
        char buf[4096];
        memset(buf, 'x', sizeof(buf));
        if (write(fd, buf, sizeof(buf)) < 0)
            die("couldn't write");
        struct timeval t = { 15, 0 };
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof(t));
        ssize_t n;
        while ((n = read(fd, buf, sizeof(buf))) > 0)
            ;
        return 0;                       /* closed (or reset) */
    }

    SSL *s = wrap(tcp(port), ctx, 0);
    uint8_t p[1000], fp[32], na[CK_NONCE], c[CK_HASH];
    ck_tls_peer(s, fp);
    if (!strcmp(what, "early")) {
        uint8_t status[3] = { 50, 0, 0 };
        expect(s, CK_HELLO, p);
        put_frame(s, CK_STATUS, status, sizeof(status));
        expect_refusal(s, CK_BYE_PROTOCOL);
        return 0;
    }
    expect(s, CK_HELLO, p);
    hello(s);
    if (!strcmp(what, "early-file")) {
        offer(s, 1, 4, "evil", 4, "evil.txt");
        expect_refusal(s, CK_BYE_PROTOCOL);
        return 0;
    }
    if (!strcmp(what, "send") && argc == 5) {
        uint8_t nb[CK_NONCE];
        uint32_t n;
        ck_pair_nonce(na);
        ck_pair_commitment(c, na, me.fingerprint, fp);
        put_frame(s, CK_PAIR_COMMIT, c, sizeof(c));
        expect(s, CK_PAIR_NONCE, nb);
        put_frame(s, CK_PAIR_REVEAL, na, sizeof(na));
        put_frame(s, CK_PAIR_CONFIRM, "", 0);
        if (next_frame(s, p, &n) != CK_PAIR_CONFIRM)
            die("it didn't say yes");
        uint8_t status[3] = { 50, 0, 0 };
        put_frame(s, CK_STATUS, status, sizeof(status));
        sleep(1);                       /* for its shell to save the pairing */
        return send_badly(s, argv[4]);
    }
    if (!strcmp(what, "stranger")) {
        uint32_t n;
        int type;
        while ((type = get_frame(s, p, &n)) >= 0)
            if (type != CK_BYE)
                die("it told a stranger something");
        return 0;
    }
    if (!strcmp(what, "huge")) {
        uint8_t head[5] = { 0, 0, 1, 0, CK_PING };      /* 65536 */
        SSL_write(s, head, sizeof(head));
        expect_refusal(s, CK_BYE_PROTOCOL);
        return 0;
    }
    ck_pair_nonce(na);
    ck_pair_commitment(c, na, me.fingerprint, fp);
    put_frame(s, CK_PAIR_COMMIT, c, sizeof(c));
    if (!strcmp(what, "ask")) {
        expect_refusal(s, CK_BYE_NOT_PAIRING);
        return 0;
    }
    expect(s, CK_PAIR_NONCE, p);
    if (!strcmp(what, "bad-reveal")) {
        na[0] ^= 1;
        put_frame(s, CK_PAIR_REVEAL, na, sizeof(na));
        expect_refusal(s, CK_BYE_PROTOCOL);
        return 0;
    }
    if (!strcmp(what, "skip-reveal")) {
        put_frame(s, CK_PAIR_CONFIRM, "", 0);
        expect_refusal(s, CK_BYE_PROTOCOL);
        return 0;
    }
    die("unknown check");
    return 1;
}
