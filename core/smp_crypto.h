/* SPDX-License-Identifier: MPL-2.0 */
/*
 * smp_crypto.h - the Security Manager's cryptographic functions for LE legacy pairing and private
 * address resolution (Core Specification 7.0, Volume 3, Part H, section 2.2): e, ah, c1 and s1.
 *
 * Every multi-octet value is an array in wire order, least significant octet first, exactly as it
 * sits in an SMP PDU or an HCI parameter, so callers swap nothing; the swap to the specification's
 * most significant first notation happens inside.
 */

#ifndef HARALD_CORE_SMP_CRYPTO_H
#define HARALD_CORE_SMP_CRYPTO_H

#include <exec/types.h>

#define SMP_KEY_SIZE 16u     /* a 128-bit key or value */
#define SMP_PAIRING_SIZE 7u  /* a Pairing Request or Response, opcode included */
#define SMP_HASH_SIZE 3u     /* the hash and the prand of a resolvable private address */
#define SMP_ADDRESS_SIZE 6u  /* a device address */

void smp_e(const UBYTE *key, const UBYTE *plain, UBYTE *cipher);
void smp_c1(const UBYTE *key, const UBYTE *random, const UBYTE *request, const UBYTE *response,
            UBYTE initiatorKind, const UBYTE *initiator, UBYTE responderKind, const UBYTE *responder,
            UBYTE *confirm);
void smp_s1(const UBYTE *key, const UBYTE *responderRandom, const UBYTE *initiatorRandom, UBYTE *result);
void smp_ah(const UBYTE *key, const UBYTE *random, UBYTE *hash);

#endif /* HARALD_CORE_SMP_CRYPTO_H */
