/* LiteConnekt — TLS between two devices (tls.h). */
#define _GNU_SOURCE
#include "connekt/tls.h"

#include <errno.h>
#include <fcntl.h>
#include <openssl/crypto.h>
#include <openssl/ec.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/x509.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fingerprint(const X509 *cert, uint8_t out[CK_FINGERPRINT])
{
    unsigned n = 0;
    return X509_digest(cert, EVP_sha256(), out, &n) == 1 && n == CK_FINGERPRINT ? 0 : -1;
}

/* A new P-256 key and a certificate signed with it. */
static int generate(struct ck_identity *id)
{
    id->key = EVP_EC_gen("P-256");
    id->cert = X509_new();
    if (!id->key || !id->cert)
        return -1;

    uint8_t serial[8];
    if (RAND_bytes(serial, sizeof(serial)) != 1)
        return -1;
    serial[0] &= 0x7f;                  /* positive */
    BIGNUM *n = BN_bin2bn(serial, sizeof(serial), NULL);
    int ok = n && BN_to_ASN1_INTEGER(n, X509_get_serialNumber(id->cert));
    BN_free(n);

    X509_NAME *name = X509_get_subject_name(id->cert);
    return ok &&
           X509_set_version(id->cert, 2) == 1 &&        /* v3 */
           /* fixed dates: nothing checks them, and the clock may be wrong */
           ASN1_TIME_set_string(X509_getm_notBefore(id->cert), "20260101000000Z") == 1 &&
           ASN1_TIME_set_string(X509_getm_notAfter(id->cert), "20991231235959Z") == 1 &&
           X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                                      (const unsigned char *)"LiteConnekt", -1, -1, 0) == 1 &&
           X509_set_issuer_name(id->cert, name) == 1 &&
           X509_set_pubkey(id->cert, id->key) == 1 &&
           X509_sign(id->cert, id->key, EVP_sha256()) > 0
           ? 0 : -1;
}

/* Written beside `path` and put in place only when whole. link() rather than
 * rename(), so two programs starting at once can't replace each other's. */
static int save(const struct ck_identity *id, const char *path)
{
    char tmp[1024];
    if ((size_t)snprintf(tmp, sizeof(tmp), "%s.%ld.new", path, (long)getpid()) >= sizeof(tmp))
        return -1;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0)
        return -1;
    FILE *f = fdopen(fd, "w");
    if (!f) {
        close(fd);
        unlink(tmp);
        return -1;
    }
    int ok = PEM_write_PrivateKey(f, id->key, NULL, NULL, 0, NULL, NULL) == 1 &&
             PEM_write_X509(f, id->cert) == 1 &&
             fflush(f) == 0 && fsync(fd) == 0;
    ok = fclose(f) == 0 && ok;
    if (ok)
        ok = link(tmp, path) == 0;
    unlink(tmp);
    return ok ? 0 : -1;
}

/* 0; 1 if there's no file; -1 if there is one and it can't be used. */
static int load(struct ck_identity *id, const char *path)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return errno == ENOENT ? 1 : -1;
    struct stat st;
    /* others may not read the key, or have put it there */
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 077)) {
        close(fd);
        return -1;
    }
    FILE *f = fdopen(fd, "r");
    if (!f) {
        close(fd);
        return -1;
    }
    id->key = PEM_read_PrivateKey(f, NULL, NULL, (void *)"");   /* never asks for a passphrase */
    id->cert = id->key ? PEM_read_X509(f, NULL, NULL, NULL) : NULL;
    fclose(f);
    return id->cert && X509_check_private_key(id->cert, id->key) == 1 ? 0 : -1;
}

int ck_identity_open(struct ck_identity *id, const char *path)
{
    memset(id, 0, sizeof(*id));
    int r = load(id, path);
    if (r == 1) {
        r = generate(id);
        if (!r)
            r = save(id, path);
    }
    if (!r)
        r = fingerprint(id->cert, id->fingerprint);
    if (r)
        ck_identity_close(id);
    return r ? -1 : 0;
}

void ck_identity_close(struct ck_identity *id)
{
    EVP_PKEY_free(id->key);
    X509_free(id->cert);
    memset(id, 0, sizeof(*id));
}

/* Any certificate passes the handshake, which still makes its owner prove it
 * has the key. Who it is gets decided afterwards, by fingerprint (tls.h). */
static int any_certificate(int ok, X509_STORE_CTX *store)
{
    (void)ok;
    (void)store;
    return 1;
}

SSL_CTX *ck_tls_context(const struct ck_identity *id)
{
    SSL_CTX *ctx = SSL_CTX_new(TLS_method());
    if (!ctx)
        return NULL;
    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, any_certificate);
    /* No resumed sessions: every connection shows its certificate afresh. */
    SSL_CTX_set_session_cache_mode(ctx, SSL_SESS_CACHE_OFF);
    SSL_CTX_set_options(ctx, SSL_OP_NO_TICKET);
    if (SSL_CTX_set_min_proto_version(ctx, TLS1_3_VERSION) != 1 ||
        SSL_CTX_set_num_tickets(ctx, 0) != 1 ||
        SSL_CTX_use_certificate(ctx, id->cert) != 1 ||
        SSL_CTX_use_PrivateKey(ctx, id->key) != 1) {
        SSL_CTX_free(ctx);
        return NULL;
    }
    return ctx;
}

int ck_tls_peer(const SSL *ssl, uint8_t out[CK_FINGERPRINT])
{
    if (!SSL_is_init_finished(ssl))
        return -1;
    X509 *cert = SSL_get0_peer_certificate(ssl);
    return cert ? fingerprint(cert, out) : -1;
}

int ck_tls_peer_is(const SSL *ssl, const uint8_t expected[CK_FINGERPRINT])
{
    uint8_t got[CK_FINGERPRINT];
    return !ck_tls_peer(ssl, got) && !CRYPTO_memcmp(got, expected, CK_FINGERPRINT);
}
