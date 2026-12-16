/* SPDX-License-Identifier: MPL-2.0 */
/*
 * smp_crypto.c - the Security Manager's functions e, ah, c1 and s1 (Core Specification 7.0,
 * Volume 3, Part H, section 2.2) over AES-128. The specification writes its values most
 * significant octet first; ours are wire order, least significant first, so e reverses what goes
 * into the cipher and what comes out, and the functions built on it lay their inputs out in wire
 * order directly.
 */

#include "core/aes.h"
#include "core/smp_crypto.h"

#define SMP_DOUBLE_ADDRESS (2u * SMP_ADDRESS_SIZE) /* octets of the two addresses of c1's second block */
#define SMP_KIND_MASK 1u                           /* the one bit of an address type */
#define SMP_HALF_SIZE 8u                           /* octets of the half of a random value s1 keeps */

/**
 * reverse() - Copy octets in the opposite order.
 * @from: the octets
 * @to: where they go, SMP_KEY_SIZE octets; not @from
 */
static void reverse(const UBYTE *from, UBYTE *to)
{
    for (ULONG index = 0; index < SMP_KEY_SIZE; index++)
    {
        to[index] = from[SMP_KEY_SIZE - 1u - index];
    }
}

/**
 * smp_e() - The security function e: AES-128 of a block under a key (2.2.1).
 * @key: the key, SMP_KEY_SIZE octets, least significant first
 * @plain: the plaintext, the same
 * @cipher: where the encrypted data goes, the same; may be @plain
 */
void smp_e(const UBYTE *key, const UBYTE *plain, UBYTE *cipher)
{
    UBYTE swappedKey[SMP_KEY_SIZE];
    UBYTE swappedBlock[SMP_KEY_SIZE];

    reverse(key, swappedKey);
    reverse(plain, swappedBlock);
    aes_encrypt(swappedKey, swappedBlock, swappedBlock);
    reverse(swappedBlock, cipher);
    aes_wipe(swappedKey, sizeof(swappedKey));
    aes_wipe(swappedBlock, sizeof(swappedBlock));
}

/**
 * smp_ah() - The random address hash function ah (2.2.2).
 * @key: the identity resolving key, SMP_KEY_SIZE octets
 * @random: the prand, SMP_HASH_SIZE octets
 * @hash: where the hash goes, SMP_HASH_SIZE octets
 */
void smp_ah(const UBYTE *key, const UBYTE *random, UBYTE *hash)
{
    UBYTE block[SMP_KEY_SIZE];

    for (ULONG index = 0; index < SMP_KEY_SIZE; index++)
    {
        block[index] = index < SMP_HASH_SIZE ? random[index] : 0;
    }
    smp_e(key, block, block);
    for (ULONG index = 0; index < SMP_HASH_SIZE; index++)
    {
        hash[index] = block[index];
    }
    aes_wipe(block, sizeof(block));
}

/**
 * smp_c1() - The confirm value generation function c1 for LE legacy pairing (2.2.3).
 * @key: the temporary key, SMP_KEY_SIZE octets
 * @random: the random value being confirmed, the same
 * @request: the Pairing Request PDU, SMP_PAIRING_SIZE octets, as sent
 * @response: the Pairing Response PDU, the same
 * @initiatorKind: the initiator's address type, 0 public, 1 random
 * @initiator: the initiator's address, SMP_ADDRESS_SIZE octets, as HCI carries it
 * @responderKind: the responder's address type, 0 public, 1 random
 * @responder: the responder's address, the same
 * @confirm: where the confirm value goes, SMP_KEY_SIZE octets
 */
void smp_c1(const UBYTE *key, const UBYTE *random, const UBYTE *request, const UBYTE *response,
            UBYTE initiatorKind, const UBYTE *initiator, UBYTE responderKind, const UBYTE *responder,
            UBYTE *confirm)
{
    UBYTE block[SMP_KEY_SIZE];
    ULONG offset = 0;

    /* p1 = pres || preq || rat' || iat', least significant octet first: iat', rat', preq, pres. */
    block[offset++] = (UBYTE)(initiatorKind & SMP_KIND_MASK);
    block[offset++] = (UBYTE)(responderKind & SMP_KIND_MASK);
    for (ULONG index = 0; index < SMP_PAIRING_SIZE; index++)
    {
        block[offset++] = request[index];
    }
    for (ULONG index = 0; index < SMP_PAIRING_SIZE; index++)
    {
        block[offset++] = response[index];
    }
    for (ULONG index = 0; index < SMP_KEY_SIZE; index++)
    {
        block[index] ^= random[index];
    }
    smp_e(key, block, block);

    /* p2 = padding || ia || ra: ra first, then ia, then four zero octets. */
    for (ULONG index = 0; index < SMP_KEY_SIZE; index++)
    {
        UBYTE second = 0;

        if (index < SMP_ADDRESS_SIZE)
        {
            second = responder[index];
        }
        else if (index < SMP_DOUBLE_ADDRESS)
        {
            second = initiator[index - SMP_ADDRESS_SIZE];
        }
        block[index] ^= second;
    }
    smp_e(key, block, confirm);
    aes_wipe(block, sizeof(block));
}

/**
 * smp_s1() - The key generation function s1 for LE legacy pairing (2.2.4).
 * @key: the temporary key, SMP_KEY_SIZE octets
 * @responderRandom: the responder's random value (r1), the same; its low half is used
 * @initiatorRandom: the initiator's random value (r2), the same; its low half is used
 * @result: where the short term key goes, SMP_KEY_SIZE octets
 */
void smp_s1(const UBYTE *key, const UBYTE *responderRandom, const UBYTE *initiatorRandom, UBYTE *result)
{
    UBYTE block[SMP_KEY_SIZE];

    /* r' = r1' || r2', least significant first: r2' then r1'. */
    for (ULONG index = 0; index < SMP_HALF_SIZE; index++)
    {
        block[index] = initiatorRandom[index];
        block[SMP_HALF_SIZE + index] = responderRandom[index];
    }
    smp_e(key, block, result);
    aes_wipe(block, sizeof(block));
}
