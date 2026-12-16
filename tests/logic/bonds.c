/* SPDX-License-Identifier: MPL-2.0 */
/*
 * bonds.c - the logic program for the bond file's format (tests/README.md): a table of bonds in
 * memory, library/bonds.c to make a file image of it and to read one back.
 *
 *     LogicBonds @<file>       the steps, one a line, from a file
 *     LogicBonds <step>...     or as arguments
 *
 * Octets are written in hexadecimal; an address is as HCI carries it (least significant octet
 * first), so the test compares them with the file's own octets.
 *
 *     add=<address>,<key>,<type>,<pin length>,<adapter>,<class>,<name>
 *                              put a bond in the table's next free slot; the name is its UTF-8
 *                              octets, empty for none
 *     le=<slot>,<kind>,<flags>,<key size>,<diversifier>,<appearance>,<random>,<identity key>
 *                              make the bond in a slot an LE device's
 *     clear                    empty the table
 *     drop=<slot>              empty one slot, leaving a hole
 *     slots=<n>                the slots the calls are given, 1 to CORE_BONDS_MAX; at first all
 *     encode                   bonds_size() and bonds_encode() into a buffer that fits, as
 *                              step.N.size, .length, .image.K (64 octets each) and .sum
 *     small=<n>                bonds_encode() into a buffer of exactly n octets, as .length
 *                              (and .sum of the image when it fitted)
 *     decode=<hex>             bonds_decode() of an image given in hexadecimal, from a buffer of
 *                              exactly its size, as .decoded
 *     table                    each bond of the table as step.N.bond.K.* and the count as .bonds
 *
 * After each step: .used, the slots in use, and .table.sum, the Adler-32 checksum of the table's
 * memory, which a refused decode must leave as it was.
 */

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <emu68test/kv.h>
#include <emu68test/logic.h>

#include "library/bonds.h"

#define ADLER_MODULUS 65521u    /* the Adler-32 checksum's modulus */
#define ADLER_SHIFT 16u         /* where its second sum sits */
#define IMAGE_MAX 5120u         /* the image of a full table of the longest names, with room to spare */
#define CHUNK_OCTETS 64u        /* octets of an image or a name printed on one line */
#define HEX_PER_OCTET 2u        /* hexadecimal digits in an octet */
#define HEX_BASE 16u            /* strtoul: hexadecimal */
#define DECIMAL_BASE 10         /* strtoul: decimal */
#define NIBBLE_BITS 4u          /* bits in a hexadecimal digit */
#define LETTER_DIGIT_BASE 10u   /* the value of the digit 'a' */
#define SCRIPT_STEPS_MAX 2048   /* steps in a script file */

/* The program's state. */
struct Program
{
    struct Bond table[CORE_BONDS_MAX]; /* the bonds in memory */
    ULONG       slots;                 /* the slots the calls are given */
};

static struct Program program;
static UBYTE image[IMAGE_MAX];

/**
 * format_hex() - Write octets as hexadecimal pairs.
 * @text: room for two characters an octet and a NUL
 * @data: the octets
 * @length: how many
 */
static void format_hex(char *text, const UBYTE *data, ULONG length)
{
    for (ULONG index = 0; index < length; index++)
    {
        sprintf(text + index * HEX_PER_OCTET, "%02x", data[index]);
    }
    text[length * HEX_PER_OCTET] = '\0';
}

/**
 * checksum() - The Adler-32 checksum of octets, as zlib computes it.
 * @data: the octets
 * @length: how many
 *
 * Return: the checksum.
 */
static ULONG checksum(const UBYTE *data, ULONG length)
{
    ULONG low = 1;
    ULONG high = 0;

    for (ULONG index = 0; index < length; index++)
    {
        low = (low + data[index]) % ADLER_MODULUS;
        high = (high + low) % ADLER_MODULUS;
    }

    return (high << ADLER_SHIFT) | low;
}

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
 * read_hex() - Read the run of hexadecimal pairs at the start of a text.
 * @text: the text
 * @octets: where they go
 * @size: how many fit there
 *
 * Return: the octets read, or -1 for a run of an odd number of digits or one that is too long.
 */
static LONG read_hex(const char *text, UBYTE *octets, ULONG size)
{
    ULONG count = 0;

    while (hex_value(text[0]) < HEX_BASE)
    {
        if (hex_value(text[1]) == HEX_BASE || count == size)
        {
            return -1;
        }
        octets[count++] = (UBYTE)((hex_value(text[0]) << NIBBLE_BITS) | hex_value(text[1]));
        text += HEX_PER_OCTET;
    }

    return (LONG)count;
}

/**
 * take_octets() - Take a field of a step's operands: exactly @size octets, then a comma.
 * @cursor: where the field starts; moved behind the comma
 * @octets: where the octets go
 * @size: how many there must be
 *
 * Return: FALSE for a field of another size.
 */
static BOOL take_octets(const char **cursor, UBYTE *octets, ULONG size)
{
    if (read_hex(*cursor, octets, size) != (LONG)size || (*cursor)[size * HEX_PER_OCTET] != ',')
    {
        return FALSE;
    }
    *cursor += size * HEX_PER_OCTET + 1;

    return TRUE;
}

/**
 * take_number() - Take a decimal number of a step's operands, then a comma.
 * @cursor: where the field starts; moved behind the comma
 * @number: where it goes
 *
 * Return: FALSE for a field that is no number.
 */
static BOOL take_number(const char **cursor, UBYTE *number)
{
    char *end;
    unsigned long value = strtoul(*cursor, &end, DECIMAL_BASE);

    if (end == *cursor || *end != ',' || value > UCHAR_MAX)
    {
        return FALSE;
    }
    *number = (UBYTE)value;
    *cursor = end + 1;

    return TRUE;
}

/**
 * parse_bond() - Read the operands of an add step.
 * @operands: <address>,<key>,<type>,<pin length>,<adapter>,<class>,<name>
 * @bond: where it goes; cleared first
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL parse_bond(const char *operands, struct Bond *bond)
{
    const char *cursor = operands;
    LONG length;

    memset(bond, 0, sizeof(*bond));
    if (operands == NULL || !take_octets(&cursor, bond->key.address.octets, CORE_ADDRESS_SIZE) ||
        !take_octets(&cursor, bond->key.key, CORE_KEY_SIZE) || !take_number(&cursor, &bond->key.keyType) ||
        !take_number(&cursor, &bond->key.pinLength) || !take_octets(&cursor, bond->adapter.octets, CORE_ADDRESS_SIZE) ||
        !take_octets(&cursor, bond->classOfDevice, CORE_CLASS_SIZE))
    {
        return FALSE;
    }
    length = read_hex(cursor, (UBYTE *)bond->name, BOND_NAME_SIZE - 1);

    return (BOOL)(length >= 0 && cursor[(ULONG)length * HEX_PER_OCTET] == '\0');
}

/**
 * step_add() - Put a bond in the table's next free slot.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: see the header
 *
 * Return: FALSE for operands that do not read, or a table that is full.
 */
static BOOL step_add(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    struct Bond bond;

    (void)prefix;
    if (!parse_bond(operands, &bond))
    {
        return FALSE;
    }
    for (ULONG slot = 0; slot < state->slots; slot++)
    {
        if (!state->table[slot].used)
        {
            state->table[slot] = bond;
            state->table[slot].used = TRUE;
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * step_le() - Make the bond in a slot an LE device's.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: see the header
 *
 * Return: FALSE for operands that do not read, or a slot that holds no bond.
 */
static BOOL step_le(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    unsigned int numbers[6];
    char random[CORE_RANDOM_SIZE * HEX_PER_OCTET + 1];
    char identity[CORE_KEY_SIZE * HEX_PER_OCTET + 1];

    (void)prefix;
    if (operands == NULL || sscanf(operands, "%u,%u,%u,%u,%u,%u,%16[0-9a-fA-F],%32[0-9a-fA-F]", &numbers[0], &numbers[1],
                                   &numbers[2], &numbers[3], &numbers[4], &numbers[5], random, identity) != 8 ||
        numbers[0] >= state->slots || !state->table[numbers[0]].used)
    {
        return FALSE;
    }

    struct Bond *bond = &state->table[numbers[0]];

    bond->key.kind = (UBYTE)numbers[1];
    bond->key.flags = (UBYTE)numbers[2];
    bond->key.keySize = (UBYTE)numbers[3];
    bond->key.diversifier = (UWORD)numbers[4];
    bond->appearance = (UWORD)numbers[5];

    return (BOOL)(read_hex(random, bond->key.random, CORE_RANDOM_SIZE) == (LONG)CORE_RANDOM_SIZE &&
                  read_hex(identity, bond->key.identity, CORE_KEY_SIZE) == (LONG)CORE_KEY_SIZE);
}

/**
 * step_clear() - Empty the table.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: none
 *
 * Return: FALSE for operands.
 */
static BOOL step_clear(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;

    (void)prefix;
    memset(state->table, 0, sizeof(state->table));

    return operands == NULL;
}

/**
 * step_drop() - Empty one slot of the table.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: the slot
 *
 * Return: FALSE for operands that are not a slot.
 */
static BOOL step_drop(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG slot;

    (void)prefix;
    if (!logic_numbers(operands, &slot, 1) || slot >= CORE_BONDS_MAX)
    {
        return FALSE;
    }
    memset(&state->table[slot], 0, sizeof(state->table[slot]));

    return TRUE;
}

/**
 * step_slots() - Set the slots the calls are given.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: how many
 *
 * Return: FALSE for operands that are not a number from 1 to CORE_BONDS_MAX.
 */
static BOOL step_slots(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG number;

    (void)prefix;
    if (!logic_numbers(operands, &number, 1) || number < 1 || number > CORE_BONDS_MAX)
    {
        return FALSE;
    }
    state->slots = number;

    return TRUE;
}

/**
 * print_chunks() - Print octets on lines of CHUNK_OCTETS each, as <prefix><name>.K.
 * @prefix: the step's prefix
 * @name: the keys' name, with its dot
 * @data: the octets
 * @length: how many
 */
static void print_chunks(const char *prefix, const char *name, const UBYTE *data, ULONG length)
{
    char text[CHUNK_OCTETS * HEX_PER_OCTET + 1];
    char key[LOGIC_KEY_TEXT];

    for (ULONG start = 0; start < length; start += CHUNK_OCTETS)
    {
        ULONG count = length - start < CHUNK_OCTETS ? length - start : CHUNK_OCTETS;

        format_hex(text, data + start, count);
        logic_key(key, prefix, "%s.%lu", name, (unsigned long)(start / CHUNK_OCTETS));
        kv_str(key, text);
    }
}

/**
 * step_encode() - Print bonds_size() and the image bonds_encode() makes.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: none
 *
 * Return: FALSE for operands.
 */
static BOOL step_encode(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG length = bonds_encode(state->table, state->slots, image, sizeof(image));

    logic_print_number(prefix, ".size", bonds_size(state->table, state->slots));
    logic_print_number(prefix, ".length", length);
    print_chunks(prefix, ".image", image, length);
    logic_print_number(prefix, ".sum", checksum(image, length));

    return operands == NULL;
}

/**
 * step_small() - Encode into a buffer of exactly the size given.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the buffer's size in octets
 *
 * The buffer is exactly that big, so that a write past it is the host build's to find.
 *
 * Return: FALSE for operands that are not a number, or without memory.
 */
static BOOL step_small(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG size;

    if (!logic_numbers(operands, &size, 1))
    {
        return FALSE;
    }

    UBYTE *buffer = malloc(size > 0 ? size : 1);

    if (buffer == NULL)
    {
        return FALSE;
    }

    ULONG length = bonds_encode(state->table, state->slots, buffer, size);

    logic_print_number(prefix, ".length", length);
    logic_print_number(prefix, ".sum", checksum(buffer, length));
    free(buffer);

    return TRUE;
}

/**
 * step_decode() - Read an image into the table.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the image in hexadecimal, possibly none
 *
 * The buffer is exactly the image's size, so that a read past it is the host build's to find.
 *
 * Return: FALSE for operands that are not whole octets in hexadecimal, or without memory.
 */
static BOOL step_decode(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG digits = operands != NULL ? (ULONG)strlen(operands) : 1;
    ULONG length = digits / HEX_PER_OCTET;
    UBYTE *buffer = digits % HEX_PER_OCTET == 0 ? malloc(length > 0 ? length : 1) : NULL;

    if (buffer == NULL || read_hex(operands, buffer, length) != (LONG)length)
    {
        free(buffer);
        return FALSE;
    }
    logic_print_flag(prefix, ".decoded", bonds_decode(buffer, length, state->table, state->slots));
    free(buffer);

    return TRUE;
}

/**
 * print_le() - Print what the bond of an LE device holds beyond the key.
 * @group: the bond's prefix
 * @bond: the bond
 */
static void print_le(const char *group, const struct Bond *bond)
{
    char text[CORE_KEY_SIZE * HEX_PER_OCTET + 1];

    logic_print_number(group, ".kind", bond->key.kind);
    logic_print_number(group, ".flags", bond->key.flags);
    logic_print_number(group, ".key_size", bond->key.keySize);
    logic_print_number(group, ".diversifier", bond->key.diversifier);
    logic_print_number(group, ".appearance", bond->appearance);
    format_hex(text, bond->key.random, CORE_RANDOM_SIZE);
    logic_print_text(group, ".random", text);
    format_hex(text, bond->key.identity, CORE_KEY_SIZE);
    logic_print_text(group, ".identity", text);
}

/**
 * print_bond() - Print one bond of the table.
 * @prefix: the step's prefix
 * @index: its number among the bonds in use
 * @slot: its slot
 * @bond: the bond
 */
static void print_bond(const char *prefix, ULONG index, ULONG slot, const struct Bond *bond)
{
    char group[LOGIC_KEY_TEXT];
    char text[CORE_KEY_SIZE * HEX_PER_OCTET + 1];
    ULONG length = (ULONG)strlen(bond->name);

    logic_key(group, prefix, ".bond.%lu", (unsigned long)index);
    logic_print_number(group, ".slot", slot);
    format_hex(text, bond->key.address.octets, CORE_ADDRESS_SIZE);
    logic_print_text(group, ".address", text);
    format_hex(text, bond->key.key, CORE_KEY_SIZE);
    logic_print_text(group, ".key", text);
    logic_print_number(group, ".type", bond->key.keyType);
    logic_print_number(group, ".pin_length", bond->key.pinLength);
    format_hex(text, bond->adapter.octets, CORE_ADDRESS_SIZE);
    logic_print_text(group, ".adapter", text);
    format_hex(text, bond->classOfDevice, CORE_CLASS_SIZE);
    logic_print_text(group, ".class", text);
    if (bond->key.kind != CORE_ADDRESS_CLASSIC)
    {
        print_le(group, bond);
    }
    logic_print_number(group, ".name_length", length);
    print_chunks(group, ".name", (const UBYTE *)bond->name, length);
}

/**
 * step_table() - Print every bond in the table.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: none
 *
 * Return: FALSE for operands.
 */
static BOOL step_table(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG count = 0;

    for (ULONG slot = 0; slot < state->slots; slot++)
    {
        if (state->table[slot].used)
        {
            print_bond(prefix, count++, slot, &state->table[slot]);
        }
    }
    logic_print_number(prefix, ".bonds", count);

    return operands == NULL;
}

/**
 * print_state() - Print the state after a step.
 * @context: the program
 * @prefix: the step's prefix
 */
static void print_state(const void *context, const char *prefix)
{
    const struct Program *state = context;
    ULONG used = 0;

    for (ULONG slot = 0; slot < CORE_BONDS_MAX; slot++)
    {
        used += state->table[slot].used ? 1u : 0u;
    }
    logic_print_number(prefix, ".used", used);
    logic_print_number(prefix, ".table.sum", checksum((const UBYTE *)state->table, sizeof(state->table)));
}

static const struct LogicStep steps[] = {
    {"add", step_add},
    {"le", step_le},
    {"clear", step_clear},
    {"drop", step_drop},
    {"slots", step_slots},
    {"encode", step_encode},
    {"small", step_small},
    {"decode", step_decode},
    {"table", step_table},
};

static const struct LogicProgram logicProgram = {"bonds", steps, LOGIC_COUNT_OF(steps), print_state};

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

    program.slots = CORE_BONDS_MAX;
    if (argc == 2 && argv[1][0] == '@')
    {
        script[0] = argv[0];
        argc = read_script(argv[1] + 1, script, SCRIPT_STEPS_MAX);
        argv = script;
    }
    if (argc == 0)
    {
        kv_begin("bonds");
        kv_environment("the script cannot be read");
        return kv_end(KV_RC_ENVIRONMENT);
    }

    return logic_main(&logicProgram, &program, argc, argv);
}
