/* LiteConnekt — TLS between two devices (docs/LITECONNEKT-PLAN.md). Shared by
 * LiteKern X and, later, LiteKern Go, so it uses only OpenSSL and the C
 * library.
 *
 * Each device makes its own key and certificate once. There's no certificate
 * authority: a device is known by its certificate's fingerprint (SHA-256 of
 * its DER form), saved when the two are paired. Both sides must show a
 * certificate, and TLS 1.3 is the only version. Names and dates in the
 * certificate aren't checked (the phone's clock may be wrong): the
 * fingerprint is the identity.
 *
 * THE HANDSHAKE ALONE PROVES NOTHING ABOUT WHO IS THERE. It accepts any
 * certificate whose owner holds its key. After it, the caller must compare
 * ck_tls_peer() with the fingerprint it expects (ck_tls_peer_is()), or treat
 * the other side as unpaired, before sending or believing anything.
 * In TLS 1.3 the connecting side finishes first, so it only hears that it was
 * refused when it reads. */
#ifndef CONNEKT_TLS_H
#define CONNEKT_TLS_H

#include "connekt/proto.h"

#include <openssl/ssl.h>
#include <stdint.h>

struct ck_identity {
    EVP_PKEY *key;
    X509 *cert;
    uint8_t fingerprint[CK_FINGERPRINT];
};

/* The identity kept in the file `path` (key and certificate, readable by its
 * owner only), made first if there's no file. 0, or -1: it couldn't be read or
 * made. A damaged file is left as it is, never replaced: a new identity would
 * silently unpair every device. */
int ck_identity_open(struct ck_identity *id, const char *path);
void ck_identity_close(struct ck_identity *id);

/* A context for connections as `id`, in either direction. NULL on failure. */
SSL_CTX *ck_tls_context(const struct ck_identity *id);

/* The other side's fingerprint, after the handshake. 0, or -1: it showed no
 * certificate. */
int ck_tls_peer(const SSL *ssl, uint8_t out[CK_FINGERPRINT]);

/* 1 if the other side is the device with this fingerprint, else 0. */
int ck_tls_peer_is(const SSL *ssl, const uint8_t expected[CK_FINGERPRINT]);

#endif
