/* SPDX-License-Identifier: MPL-2.0 */
/*
 * crypto.c - the logic program for the Security Manager's arithmetic (tests/README.md):
 * core/aes.c and core/smp_crypto.c, each step one call.
 *
 *     LogicCrypto @<file>       the steps, one a line, from a file
 *     LogicCrypto <step>...     or as arguments
 *
 * Every value goes in and out in hexadecimal, a byte string's first octet first. The operands of a
 * step are separated by commas. A result is printed as .result.
 *
 *     aes=<key>,<plain>        aes_encrypt(); the octets in FIPS-197's order
 *     e=<key>,<plain>          smp_e(); the octets in wire order, least significant first
 *     c1=<key>,<random>,<request>,<response>,<initiator kind>,<initiator>,<responder kind>,<responder>
 *                              smp_c1(); the kinds are 0 or 1, the PDUs and addresses in wire order
 *     s1=<key>,<r1>,<r2>       smp_s1(), r1 the responder's random value and r2 the initiator's
 *     ah=<key>,<random>        smp_ah(); the random value is three octets
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <emu68test/kv.h>
#include <emu68test/logic.h>

#include "core/aes.h"
#include "core/smp_crypto.h"

#define HEX_PER_OCTET 2u        /* hexadecimal digits in an octet */
#define HEX_BASE 16u            /* a hexadecimal digit's values */
#define DECIMAL_BASE 10         /* strtoul: decimal */
#define NIBBLE_BITS 4u          /* bits in a hexadecimal digit */
#define LETTER_DIGIT_BASE 10u   /* the value of the digit 'a' */
#define SCRIPT_STEPS_MAX 256    /* steps in a script file */
#define KIND_MAX 1u             /* the highest address type */

/**
 * hex_value() - The value of a hexadecimal digit.
 * @digit: the character
 *
 * Return: 0 to 15, or HEX_BASE for a character that is no digit.
 */
static ULONG hex_value(char digit)
{
    if (digit >= '0' && digit <= '9')
    {
        return (ULONG)(digit - '0');
    }
    if (digit >= 'a' && digit <= 'f')
    {
        return (ULONG)(digit - 'a') + LETTER_DIGIT_BASE;
    }
    if (digit >= 'A' && digit <= 'F')
    {
        return (ULONG)(digit - 'A') + LETTER_DIGIT_BASE;
    }

    return HEX_BASE;
}

/**
 * take_octets() - Take exactly a number of octets, in hexadecimal, off a step's operands.
 * @cursor: the operands; moved behind the octets and the comma that follows them
 * @octets: where they go
 * @count: how many there must be
 * @last: whether no operand follows
 *
 * Return: FALSE for a run of another length, a character that is no digit, or a wrong separator.
 */
static BOOL take_octets(const char **cursor, UBYTE *octets, ULONG count, BOOL last)
{
    const char *text = *cursor;

    if (text == NULL)
    {
        return FALSE;
    }
    for (ULONG index = 0; index < count; index++)
    {
        ULONG high = hex_value(text[0]);
        ULONG low = high < HEX_BASE ? hex_value(text[1]) : HEX_BASE;

        if (low == HEX_BASE)
        {
            return FALSE;
        }
        octets[index] = (UBYTE)((high << NIBBLE_BITS) | low);
        text += HEX_PER_OCTET;
    }
    if (last ? *text != '\0' : *text != ',')
    {
        return FALSE;
    }
    *cursor = last ? text : text + 1;

    return TRUE;
}

/**
 * take_kind() - Take an address type and its comma off a step's operands.
 * @cursor: the operands; moved behind the comma
 * @kind: where the type goes
 *
 * Return: FALSE for anything but 0 or 1 and a comma.
 */
static BOOL take_kind(const char **cursor, UBYTE *kind)
{
    char *end = NULL;
    unsigned long value = *cursor != NULL ? strtoul(*cursor, &end, DECIMAL_BASE) : 0;

    if (*cursor == NULL || end == *cursor || *end != ',' || value > KIND_MAX)
    {
        return FALSE;
    }
    *kind = (UBYTE)value;
    *cursor = end + 1;

    return TRUE;
}

/**
 * print_result() - Print a result's octets as the step's .result, in hexadecimal.
 * @prefix: the step's prefix
 * @octets: the octets
 * @count: how many
 */
static void print_result(const char *prefix, const UBYTE *octets, ULONG count)
{
    char hex[SMP_KEY_SIZE * HEX_PER_OCTET + 1u];

    for (ULONG index = 0; index < count; index++)
    {
        sprintf(hex + index * HEX_PER_OCTET, "%02x", octets[index]);
    }
    logic_print_text(prefix, ".result", hex);
}

/**
 * take_pair() - Take the two blocks of a step that has a key and a block.
 * @operands: the operands
 * @key: where the key goes, SMP_KEY_SIZE octets
 * @block: where the block goes
 * @size: its size in octets
 *
 * Return: FALSE for anything else.
 */
static BOOL take_pair(const char *operands, UBYTE *key, UBYTE *block, ULONG size)
{
    return take_octets(&operands, key, SMP_KEY_SIZE, FALSE) && take_octets(&operands, block, size, TRUE);
}

/**
 * step_aes() - aes_encrypt().
 * @context: unused
 * @prefix: the step's prefix
 * @operands: the key and the plaintext, 16 octets each
 *
 * Return: FALSE for anything else.
 */
static BOOL step_aes(void *context, const char *prefix, const char *operands)
{
    UBYTE key[AES_BLOCK_SIZE];
    UBYTE plain[AES_BLOCK_SIZE];
    UBYTE cipher[AES_BLOCK_SIZE];

    (void)context;
    if (!take_pair(operands, key, plain, sizeof(plain)))
    {
        return FALSE;
    }
    aes_encrypt(key, plain, cipher);
    print_result(prefix, cipher, sizeof(cipher));

    return TRUE;
}

/**
 * step_e() - smp_e().
 * @context: unused
 * @prefix: the step's prefix
 * @operands: the key and the plaintext, 16 octets each
 *
 * Return: FALSE for anything else.
 */
static BOOL step_e(void *context, const char *prefix, const char *operands)
{
    UBYTE key[SMP_KEY_SIZE];
    UBYTE plain[SMP_KEY_SIZE];
    UBYTE cipher[SMP_KEY_SIZE];

    (void)context;
    if (!take_pair(operands, key, plain, sizeof(plain)))
    {
        return FALSE;
    }
    smp_e(key, plain, cipher);
    print_result(prefix, cipher, sizeof(cipher));

    return TRUE;
}

/**
 * step_ah() - smp_ah().
 * @context: unused
 * @prefix: the step's prefix
 * @operands: the key (16 octets) and the random value (3 octets)
 *
 * Return: FALSE for anything else.
 */
static BOOL step_ah(void *context, const char *prefix, const char *operands)
{
    UBYTE key[SMP_KEY_SIZE];
    UBYTE random[SMP_HASH_SIZE];
    UBYTE hash[SMP_HASH_SIZE];

    (void)context;
    if (!take_pair(operands, key, random, sizeof(random)))
    {
        return FALSE;
    }
    smp_ah(key, random, hash);
    print_result(prefix, hash, sizeof(hash));

    return TRUE;
}

/**
 * step_s1() - smp_s1().
 * @context: unused
 * @prefix: the step's prefix
 * @operands: the key, the responder's random value and the initiator's, 16 octets each
 *
 * Return: FALSE for anything else.
 */
static BOOL step_s1(void *context, const char *prefix, const char *operands)
{
    UBYTE key[SMP_KEY_SIZE];
    UBYTE responder[SMP_KEY_SIZE];
    UBYTE initiator[SMP_KEY_SIZE];
    UBYTE result[SMP_KEY_SIZE];

    (void)context;
    if (!take_octets(&operands, key, sizeof(key), FALSE) || !take_octets(&operands, responder, sizeof(responder), FALSE) ||
        !take_octets(&operands, initiator, sizeof(initiator), TRUE))
    {
        return FALSE;
    }
    smp_s1(key, responder, initiator, result);
    print_result(prefix, result, sizeof(result));

    return TRUE;
}

/**
 * step_c1() - smp_c1().
 * @context: unused
 * @prefix: the step's prefix
 * @operands: the key, the random value, the request, the response, the initiator's type and
 *            address, the responder's type and address
 *
 * Return: FALSE for anything else.
 */
static BOOL step_c1(void *context, const char *prefix, const char *operands)
{
    UBYTE key[SMP_KEY_SIZE];
    UBYTE random[SMP_KEY_SIZE];
    UBYTE request[SMP_PAIRING_SIZE];
    UBYTE response[SMP_PAIRING_SIZE];
    UBYTE initiator[SMP_ADDRESS_SIZE];
    UBYTE responder[SMP_ADDRESS_SIZE];
    UBYTE initiatorKind;
    UBYTE responderKind;
    UBYTE confirm[SMP_KEY_SIZE];

    (void)context;
    if (!take_octets(&operands, key, sizeof(key), FALSE) || !take_octets(&operands, random, sizeof(random), FALSE) ||
        !take_octets(&operands, request, sizeof(request), FALSE) ||
        !take_octets(&operands, response, sizeof(response), FALSE) || !take_kind(&operands, &initiatorKind) ||
        !take_octets(&operands, initiator, sizeof(initiator), FALSE) || !take_kind(&operands, &responderKind) ||
        !take_octets(&operands, responder, sizeof(responder), TRUE))
    {
        return FALSE;
    }
    smp_c1(key, random, request, response, initiatorKind, initiator, responderKind, responder, confirm);
    print_result(prefix, confirm, sizeof(confirm));

    return TRUE;
}

/**
 * print_state() - Print the state after a step: the program has none.
 * @context: unused
 * @prefix: the step's prefix
 */
static void print_state(const void *context, const char *prefix)
{
    (void)context;
    (void)prefix;
}

static const struct LogicStep steps[] = {
    {"aes", step_aes},
    {"e", step_e},
    {"c1", step_c1},
    {"s1", step_s1},
    {"ah", step_ah},
};

static const struct LogicProgram logicProgram = {"crypto", steps, LOGIC_COUNT_OF(steps), print_state};

/**
 * read_script() - Read a script file's lines as arguments.
 * @name: the file's name
 * @arguments: where the arguments go, from index 1
 * @max: how many fit there
 *
 * Return: the argument count with the program's name, 0 when the file cannot be read.
 */
static int read_script(const char *name, char **arguments, int max)
{
    FILE *file = fopen(name, "rb");
    long size = 0;
    char *text;
    int count = 1;

    if (file == NULL)
    {
        return 0;
    }
    if (fseek(file, 0, SEEK_END) == 0)
    {
        size = ftell(file);
        rewind(file);
    }
    text = size > 0 ? malloc((size_t)size + 1) : NULL;
    if (text == NULL || fread(text, 1, (size_t)size, file) != (size_t)size)
    {
        fclose(file);
        return 0;
    }
    fclose(file);
    text[size] = '\0';
    for (char *line = strtok(text, "\r\n"); line != NULL && count < max; line = strtok(NULL, "\r\n"))
    {
        arguments[count++] = line;
    }

    return count;
}

/**
 * main() - Take the steps.
 * @argc: the argument count
 * @argv: the steps, or @<file> naming a file of them
 *
 * Return: logic_main()'s return code; KV_RC_ENVIRONMENT without a readable script.
 */
int main(int argc, char **argv)
{
    static char *script[SCRIPT_STEPS_MAX];

    if (argc == 2 && argv[1][0] == '@')
    {
        script[0] = argv[0];
        argc = read_script(argv[1] + 1, script, SCRIPT_STEPS_MAX);
        argv = script;
    }
    if (argc == 0)
    {
        kv_begin("crypto");
        kv_environment("the script cannot be read");
        return kv_end(KV_RC_ENVIRONMENT);
    }

    return logic_main(&logicProgram, NULL, argc, argv);
}
