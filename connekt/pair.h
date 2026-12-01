/* LiteConnekt — pairing by comparing a 6-digit code.
 *
 * Over a TLS connection that doesn't yet know who is there (tls.h), the one
 * asking sends a commitment to a random number, hears the other's random
 * number, and only then reveals its own:
 *
 *   asker  -> PAIR_COMMIT  H(nonce A, fingerprint A, fingerprint B)
 *   asker  <- PAIR_NONCE   nonce B
 *   asker  -> PAIR_REVEAL  nonce A       (the answerer checks the commitment)
 *
 * Both then show the code made from both fingerprints and both numbers, and
 * each user confirms that the two screens agree. Someone in the middle has
 * two connections, with other fingerprints on each. Their codes agree only by
 * luck: every number is fixed before its sender can know what code it will
 * lead to, so they can't try numbers until one fits. One try, one chance in
 * a million, and the pairing screen has to be open. */
#ifndef CONNEKT_PAIR_H
#define CONNEKT_PAIR_H

#include "connekt/tls.h"

#include <stdint.h>

#define CK_NONCE    32
#define CK_HASH     32
#define CK_CODE     7       /* six digits and a NUL */

int ck_pair_nonce(uint8_t nonce[CK_NONCE]);
int ck_pair_commitment(uint8_t out[CK_HASH], const uint8_t nonce_a[CK_NONCE],
                       const uint8_t fp_a[CK_FINGERPRINT], const uint8_t fp_b[CK_FINGERPRINT]);
/* A is the one that asked. */
int ck_pair_code(char out[CK_CODE], const uint8_t fp_a[CK_FINGERPRINT], const uint8_t fp_b[CK_FINGERPRINT],
                 const uint8_t nonce_a[CK_NONCE], const uint8_t nonce_b[CK_NONCE]);

#endif
