/* SPDX-License-Identifier: MPL-2.0 */
/*
 * aes.c - AES-128 encryption of one block, from FIPS-197: the S-box, the key expansion and the ten
 * rounds of SubBytes, ShiftRows, MixColumns and AddRoundKey. Octets are in FIPS-197's order, the
 * first octet of the byte string first. The state is kept column by column, as the standard's
 * input mapping gives it.
 */

#include "core/aes.h"

#define AES_ROUNDS 10u                                  /* rounds of a 128-bit key */
#define AES_SCHEDULE_SIZE (AES_BLOCK_SIZE * (AES_ROUNDS + 1u)) /* octets of the expanded key */
#define AES_WORD_SIZE 4u                                /* octets of a word, and rows in a column */
#define AES_COLUMNS 4u                                  /* columns of the state */
#define AES_HIGH_BIT 0x80u                              /* the bit a doubling carries out of */
#define AES_REDUCTION 0x1Bu                             /* the field polynomial's low octet */
#define AES_FIRST_RCON 0x01u                            /* the round constant of the first round */

static const UBYTE sbox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16,
};

/**
 * double_octet() - Multiply an octet by x in GF(2^8), FIPS-197's xtime().
 * @value: the octet
 *
 * Return: the product.
 */
static UBYTE double_octet(UBYTE value)
{
    UBYTE doubled = (UBYTE)(value << 1);

    return (value & AES_HIGH_BIT) != 0 ? (UBYTE)(doubled ^ AES_REDUCTION) : doubled;
}

/**
 * expand_key() - Expand a key into the round keys.
 * @key: the key, AES_BLOCK_SIZE octets
 * @schedule: where the round keys go, AES_SCHEDULE_SIZE octets
 */
static void expand_key(const UBYTE *key, UBYTE *schedule)
{
    UBYTE round_constant = AES_FIRST_RCON;

    for (ULONG index = 0; index < AES_BLOCK_SIZE; index++)
    {
        schedule[index] = key[index];
    }
    for (ULONG start = AES_BLOCK_SIZE; start < AES_SCHEDULE_SIZE; start += AES_WORD_SIZE)
    {
        UBYTE word[AES_WORD_SIZE];
        BOOL first = (BOOL)(start % AES_BLOCK_SIZE == 0);

        for (ULONG row = 0; row < AES_WORD_SIZE; row++)
        {
            /* The first word of a round key takes the last word's rotated, substituted octets. */
            word[row] = first ? sbox[schedule[start - AES_WORD_SIZE + (row + 1u) % AES_WORD_SIZE]]
                              : schedule[start - AES_WORD_SIZE + row];
        }
        if (first)
        {
            word[0] ^= round_constant;
            round_constant = double_octet(round_constant);
        }
        for (ULONG row = 0; row < AES_WORD_SIZE; row++)
        {
            schedule[start + row] = (UBYTE)(schedule[start - AES_BLOCK_SIZE + row] ^ word[row]);
        }
    }
}

/**
 * add_round_key() - XOR a round key into the state.
 * @state: the state
 * @round_key: the round's AES_BLOCK_SIZE octets of the schedule
 */
static void add_round_key(UBYTE *state, const UBYTE *round_key)
{
    for (ULONG index = 0; index < AES_BLOCK_SIZE; index++)
    {
        state[index] ^= round_key[index];
    }
}

/**
 * sub_and_shift() - SubBytes and ShiftRows: row r of the state moves r columns to the left.
 * @state: the state
 */
static void sub_and_shift(UBYTE *state)
{
    UBYTE old[AES_BLOCK_SIZE];

    for (ULONG index = 0; index < AES_BLOCK_SIZE; index++)
    {
        old[index] = state[index];
    }
    for (ULONG column = 0; column < AES_COLUMNS; column++)
    {
        for (ULONG row = 0; row < AES_WORD_SIZE; row++)
        {
            state[column * AES_WORD_SIZE + row] =
                sbox[old[((column + row) % AES_COLUMNS) * AES_WORD_SIZE + row]];
        }
    }
}

/**
 * mix_columns() - MixColumns: each column times the fixed polynomial.
 * @state: the state
 */
static void mix_columns(UBYTE *state)
{
    for (ULONG column = 0; column < AES_COLUMNS; column++)
    {
        UBYTE *cell = state + column * AES_WORD_SIZE;
        UBYTE all = (UBYTE)(cell[0] ^ cell[1] ^ cell[2] ^ cell[3]);
        UBYTE first = cell[0];

        cell[0] ^= (UBYTE)(all ^ double_octet((UBYTE)(cell[0] ^ cell[1])));
        cell[1] ^= (UBYTE)(all ^ double_octet((UBYTE)(cell[1] ^ cell[2])));
        cell[2] ^= (UBYTE)(all ^ double_octet((UBYTE)(cell[2] ^ cell[3])));
        cell[3] ^= (UBYTE)(all ^ double_octet((UBYTE)(cell[3] ^ first)));
    }
}

/**
 * aes_encrypt() - Encrypt one block with AES-128.
 * @key: the key, AES_BLOCK_SIZE octets, in FIPS-197's order
 * @plain: the block to encrypt, the same
 * @cipher: where the encrypted block goes, the same; may be @plain
 */
void aes_encrypt(const UBYTE *key, const UBYTE *plain, UBYTE *cipher)
{
    UBYTE schedule[AES_SCHEDULE_SIZE];
    UBYTE state[AES_BLOCK_SIZE];

    expand_key(key, schedule);
    for (ULONG index = 0; index < AES_BLOCK_SIZE; index++)
    {
        state[index] = plain[index];
    }
    add_round_key(state, schedule);
    for (ULONG round = 1; round <= AES_ROUNDS; round++)
    {
        sub_and_shift(state);
        if (round < AES_ROUNDS)
        {
            mix_columns(state);
        }
        add_round_key(state, schedule + round * AES_BLOCK_SIZE);
    }
    for (ULONG index = 0; index < AES_BLOCK_SIZE; index++)
    {
        cipher[index] = state[index];
    }
    aes_wipe(schedule, sizeof(schedule));
    aes_wipe(state, sizeof(state));
}
