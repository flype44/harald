/* SPDX-License-Identifier: MPL-2.0 */
/*
 * aes.h - AES-128 block encryption (FIPS-197), the one block cipher the Security Manager's
 * functions need. Encryption only, one block, no modes.
 */

#ifndef HARALD_CORE_AES_H
#define HARALD_CORE_AES_H

#include <exec/types.h>

#define AES_BLOCK_SIZE 16u  /* octets of a block, and of a key */

/**
 * aes_wipe() - Overwrite secret octets so that the compiler cannot drop the stores.
 * @memory: the octets
 * @length: how many
 */
static inline void aes_wipe(UBYTE *memory, ULONG length)
{
    volatile UBYTE *secret = memory;

    for (ULONG index = 0; index < length; index++)
    {
        secret[index] = 0;
    }
}

void aes_encrypt(const UBYTE *key, const UBYTE *plain, UBYTE *cipher);

#endif /* HARALD_CORE_AES_H */
