/* LiteConnekt — connekt/tls.c, checked. Real connections over this computer's
 * own network (127.0.0.1), the two ends in two processes.
 *
 *   tls_test DIR          every check (DIR: an empty folder for the keys)
 *   tls_test listen PORT KEY          wait for one device and say who it was
 *   tls_test connect HOST PORT KEY    connect to it and say who it is
 *
 * The last two are for trying it between two computers. */
#define _GNU_SOURCE
#include "connekt/tls.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <openssl/err.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

static int checks, failed;

static void check(int ok, const char *what)
{
    checks++;
    if (!ok)
        failed++;
    printf("%s  %s\n", ok ? "pass" : "FAIL", what);
}

static void patience(int fd)
{
    struct timeval t = { 5, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof(t));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &t, sizeof(t));
}

/* A listening socket; *port 0 picks one and writes it back. */
static int listen_on(const char *host, int *port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)*port) };
    inet_pton(AF_INET, host, &a.sin_addr);
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    socklen_t n = sizeof(a);
    if (fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof(a)) || listen(fd, 1) ||
        getsockname(fd, (struct sockaddr *)&a, &n)) {
        perror("listen");
        exit(2);
    }
    *port = ntohs(a.sin_port);
    return fd;
}

static int connect_to(const char *host, int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port) };
    if (inet_pton(AF_INET, host, &a.sin_addr) != 1)
        return -1;
    patience(fd);
    if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof(a))) {
        close(fd);
        return -1;
    }
    return fd;
}

/* The accepting end, in a process of its own: it sends "welcome" only to the
 * device it expects, and ends with 0 if that happened. */
static pid_t server(int listener, SSL_CTX *ctx, const uint8_t *expected)
{
    pid_t pid = fork();
    if (pid)
        return pid;
    int fd = accept(listener, NULL, NULL), result = 1;
    patience(fd);
    SSL *ssl = SSL_new(ctx);
    SSL_set_fd(ssl, fd);
    char word[8] = "";
    if (SSL_accept(ssl) == 1 && ck_tls_peer_is(ssl, expected) &&
        SSL_read(ssl, word, 5) == 5 && !memcmp(word, "hello", 5) &&
        SSL_write(ssl, "welcome", 7) == 7)
        result = 0;
    SSL_shutdown(ssl);
    _exit(result);
}

/* One connection: did each end accept the other, and did the words arrive?
 * Returns 1 only if both did. *served: what the accepting end made of it. */
static int talk(SSL_CTX *server_ctx, const uint8_t *server_expects,
                SSL_CTX *client_ctx, const uint8_t *client_expects, int *served)
{
    int port = 0, listener = listen_on("127.0.0.1", &port);
    pid_t pid = server(listener, server_ctx, server_expects);
    int fd = connect_to("127.0.0.1", port), ok = 0, status = 0;
    close(listener);
    SSL *ssl = SSL_new(client_ctx);
    SSL_set_fd(ssl, fd);
    char word[8] = "";
    if (SSL_connect(ssl) == 1 && ck_tls_peer_is(ssl, client_expects) &&
        SSL_write(ssl, "hello", 5) == 5 &&
        SSL_read(ssl, word, 7) == 7 && !memcmp(word, "welcome", 7))
        ok = 1;
    SSL_free(ssl);
    close(fd);
    waitpid(pid, &status, 0);
    *served = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    ERR_clear_error();
    return ok;
}

static void hex(const uint8_t *f, char *out)
{
    for (int i = 0; i < CK_FINGERPRINT; i++)
        sprintf(out + 2 * i, "%02x", f[i]);
}

/* Between two computers. */
static int by_hand(const char *host, int port, const char *key, int listening)
{
    struct ck_identity id;
    if (ck_identity_open(&id, key)) {
        fprintf(stderr, "can't open the identity in %s\n", key);
        return 2;
    }
    char text[2 * CK_FINGERPRINT + 1];
    hex(id.fingerprint, text);
    printf("this device: %s\n", text);

    SSL_CTX *ctx = ck_tls_context(&id);
    int fd;
    if (listening) {
        int listener = listen_on("0.0.0.0", &port);
        printf("waiting on port %d\n", port);
        fflush(stdout);
        fd = accept(listener, NULL, NULL);
        patience(fd);
    } else {
        fd = connect_to(host, port);
        if (fd < 0) {
            fprintf(stderr, "can't reach %s port %d\n", host, port);
            return 1;
        }
    }
    SSL *ssl = SSL_new(ctx);
    SSL_set_fd(ssl, fd);
    uint8_t other[CK_FINGERPRINT];
    if ((listening ? SSL_accept(ssl) : SSL_connect(ssl)) != 1 || ck_tls_peer(ssl, other)) {
        ERR_print_errors_fp(stderr);
        return 1;
    }
    hex(other, text);
    printf("other device: %s\n%s %s\n", text, SSL_get_version(ssl), SSL_get_cipher(ssl));
    char word[8] = "";
    int ok = listening
        ? SSL_read(ssl, word, 5) == 5 && SSL_write(ssl, "welcome", 7) == 7
        : SSL_write(ssl, "hello", 5) == 5 && SSL_read(ssl, word, 7) == 7;
    printf("%s\n", ok ? "data went both ways" : "no data");
    return ok ? 0 : 1;
}

int main(int argc, char **argv)
{
    signal(SIGPIPE, SIG_IGN);           /* a refused connection mustn't end us */
    if (argc == 4 && !strcmp(argv[1], "listen"))
        return by_hand(NULL, atoi(argv[2]), argv[3], 1);
    if (argc == 5 && !strcmp(argv[1], "connect"))
        return by_hand(argv[2], atoi(argv[3]), argv[4], 0);
    if (argc != 2) {
        fprintf(stderr, "tls_test DIR | listen PORT KEY | connect HOST PORT KEY\n");
        return 2;
    }

    char pc_key[512], phone_key[512], other_key[512], path[512];
    snprintf(pc_key, sizeof(pc_key), "%s/pc.pem", argv[1]);
    snprintf(phone_key, sizeof(phone_key), "%s/phone.pem", argv[1]);
    snprintf(other_key, sizeof(other_key), "%s/stranger.pem", argv[1]);

    struct ck_identity pc, phone, stranger, again;
    if (ck_identity_open(&pc, pc_key) || ck_identity_open(&phone, phone_key) ||
        ck_identity_open(&stranger, other_key)) {
        check(0, "three identities are made");
        return 1;
    }
    check(memcmp(pc.fingerprint, phone.fingerprint, CK_FINGERPRINT) &&
          memcmp(pc.fingerprint, stranger.fingerprint, CK_FINGERPRINT),
          "each device gets its own identity");

    struct stat st;
    check(!stat(pc_key, &st) && (st.st_mode & 0777) == 0600, "only its owner can read the key");

    int same = !ck_identity_open(&again, pc_key) &&
               !memcmp(pc.fingerprint, again.fingerprint, CK_FINGERPRINT);
    ck_identity_close(&again);
    check(same, "opened again, it's the same identity");

    chmod(pc_key, 0644);
    check(ck_identity_open(&again, pc_key) == -1, "a key others can read is refused");
    chmod(pc_key, 0600);

    snprintf(path, sizeof(path), "%s/damaged.pem", argv[1]);
    FILE *f = fopen(path, "w");
    fputs("not a key\n", f);
    fclose(f);
    chmod(path, 0600);
    int refused = ck_identity_open(&again, path) == -1;
    check(refused && !stat(path, &st) && st.st_size == 10,
          "a damaged file is refused and left as it is");

    SSL_CTX *a = ck_tls_context(&pc), *b = ck_tls_context(&phone), *c = ck_tls_context(&stranger);
    if (!a || !b || !c) {
        check(0, "the TLS contexts are made");
        return 1;
    }
    int served;
    int ok = talk(a, phone.fingerprint, b, pc.fingerprint, &served);
    check(ok && served, "two paired devices connect, and data goes both ways");

    ok = talk(a, phone.fingerprint, c, pc.fingerprint, &served);
    check(!ok && !served, "a stranger connecting in is refused");

    ok = talk(c, phone.fingerprint, b, pc.fingerprint, &served);
    check(!ok && !served, "a stranger answering in a paired device's place is refused");

    SSL_CTX *bare = SSL_CTX_new(TLS_client_method());
    ok = talk(a, phone.fingerprint, bare, pc.fingerprint, &served);
    check(!ok && !served, "a connection with no certificate is refused");

    SSL_CTX *old = ck_tls_context(&phone);
    SSL_CTX_set_min_proto_version(old, TLS1_2_VERSION);
    SSL_CTX_set_max_proto_version(old, TLS1_2_VERSION);
    ok = talk(a, phone.fingerprint, old, pc.fingerprint, &served);
    check(!ok && !served, "TLS 1.2 is refused");

    SSL_CTX_free(a);
    SSL_CTX_free(b);
    SSL_CTX_free(c);
    SSL_CTX_free(bare);
    SSL_CTX_free(old);
    ck_identity_close(&pc);
    ck_identity_close(&phone);
    ck_identity_close(&stranger);

    printf("%d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
