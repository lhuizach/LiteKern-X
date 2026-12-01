/* LiteConnekt — pairing's commitment and code (pair.h). */
#include "connekt/pair.h"

#include <openssl/evp.h>
#include <openssl/rand.h>
#include <stdio.h>
#include <string.h>

/* SHA-256 of a label (its NUL too) and `n` pieces of 32 bytes. */
static int hash(uint8_t out[CK_HASH], const char *label, const uint8_t *const *parts, int n)
{
    EVP_MD_CTX *c = EVP_MD_CTX_new();
    int ok = c && EVP_DigestInit_ex(c, EVP_sha256(), NULL) == 1 &&
             EVP_DigestUpdate(c, label, strlen(label) + 1) == 1;
    for (int i = 0; ok && i < n; i++)
        ok = EVP_DigestUpdate(c, parts[i], 32) == 1;
    ok = ok && EVP_DigestFinal_ex(c, out, NULL) == 1;
    EVP_MD_CTX_free(c);
    return ok ? 0 : -1;
}

int ck_pair_nonce(uint8_t nonce[CK_NONCE])
{
    return RAND_bytes(nonce, CK_NONCE) == 1 ? 0 : -1;
}

int ck_pair_commitment(uint8_t out[CK_HASH], const uint8_t nonce_a[CK_NONCE],
                       const uint8_t fp_a[CK_FINGERPRINT], const uint8_t fp_b[CK_FINGERPRINT])
{
    const uint8_t *parts[] = { nonce_a, fp_a, fp_b };
    return hash(out, "LiteConnekt pairing commitment", parts, 3);
}

int ck_pair_code(char out[CK_CODE], const uint8_t fp_a[CK_FINGERPRINT], const uint8_t fp_b[CK_FINGERPRINT],
                 const uint8_t nonce_a[CK_NONCE], const uint8_t nonce_b[CK_NONCE])
{
    const uint8_t *parts[] = { fp_a, fp_b, nonce_a, nonce_b };
    uint8_t h[CK_HASH];
    if (hash(h, "LiteConnekt pairing code", parts, 4))
        return -1;
    uint64_t v = 0;
    for (int i = 0; i < 8; i++)
        v = v << 8 | h[i];                  /* 64 bits: the remainder is as good as even */
    snprintf(out, CK_CODE, "%06u", (unsigned)(v % 1000000));
    return 0;
}
