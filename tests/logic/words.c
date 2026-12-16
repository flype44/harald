/* SPDX-License-Identifier: MPL-2.0 */
/*
 * words.c - the logic program for what Harald's programs say of a device (tests/README.md):
 * tools/words.c, each step one call of it.
 *
 *     LogicWords @<file>       the steps, one a line, from a file
 *     LogicWords <step>...     or as arguments
 *
 * Octets and texts go in and out in hexadecimal, so that a test can give and judge any octet.
 *
 *     address=<address>        words_address() of six octets, as .text
 *     kind=<class>             words_kind() of a class of device's three octets, as .text
 *     appearance=<number>      words_appearance(), as .text
 *     signal=<dBm>             words_signal() of a signed decimal number, as .text
 *     status=<code>            words_status() as .known and .text, and words_not_paired() as .failed
 *     latin1=<size>,<text>     words_latin1() of a UTF-8 text into a buffer of exactly that size, as
 *                              .length and .hex
 *     device=<address>,<name>  words_device() with a UTF-8 name, as .hex; "device=<address>" is a
 *                              device without a name
 *     number=<number>          words_number(), as .text
 *     passkey=<text>           words_passkey() of a typed text, as .valid and .number
 *     pin=<text>               words_pin() of a typed text, as .valid
 *     append=<size>,<a>,<b>    words_append() of the text b to the text a in a buffer of exactly that
 *                              size, as .length and .hex
 *     count=<size>,<number>    words_append_number() to the text "n=" in a buffer of exactly that size,
 *                              as .length and .hex
 *     type=<le>                words_type() of 0 or 1, as .text
 *     level=<dBm>              words_signal_level() of a signed decimal number, as .level
 *     state=<connected>,<paired>,<refused>,<guest>,<doing>
 *                              words_state() of four flags and an enum WordsDoing, as .text
 *     service=<uuid>           words_service() as .known and .text
 *     heard=<seconds>          words_heard(), as .text
 *     list=<unnamed>[,<device>]...
 *                              listing_order() (prefs/listing.c) of up to LIST_MAX devices, as .count
 *                              and .order, the listed devices' numbers from 0 with blanks between. A
 *                              device is <name>:<address>:<dBm>:<flags>: the name in hexadecimal, the
 *                              address as text without colons, the strength a signed decimal number or "x" for none,
 *                              the flags any of p (paired), c (connected) and s (stale), or "-"
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <emu68test/kv.h>
#include <emu68test/logic.h>

#include "prefs/listing.h"
#include "tools/words.h"

#define TEXT_MAX 320u           /* octets of a text a step gives or gets */
#define CLASS_SIZE 3u           /* octets of a class of device */
#define DEVICE_TEXT 40u         /* the room words_device() is given */
#define FAILED_TEXT 96u         /* the room words_not_paired() is given */
#define HEX_PER_OCTET 2u        /* hexadecimal digits in an octet */
#define HEX_BASE 16u            /* a hexadecimal digit's values */
#define DECIMAL_BASE 10         /* strtol: decimal */
#define NIBBLE_BITS 4u          /* bits in a hexadecimal digit */
#define LETTER_DIGIT_BASE 10u   /* the value of the digit 'a' */
#define SCRIPT_STEPS_MAX 256    /* steps in a script file */
#define LIST_MAX 12u            /* devices a list step takes */
#define LIST_NAME 32u           /* the room for a listed device's name or address */
#define ORDER_TEXT 4u           /* characters a device's number takes in .order, with its blank */
#define STATE_OPERANDS 5u       /* the numbers of a state step */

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
 * take_hex() - Take the run of hexadecimal pairs at a cursor, as a NUL-terminated text.
 * @cursor: where the run starts; moved behind it
 * @octets: where the octets go, with a NUL after them
 * @size: the room there
 *
 * Return: the octets taken, or -1 for a run of an odd number of digits or one that does not fit.
 */
static LONG take_hex(const char **cursor, UBYTE *octets, ULONG size)
{
    const char *text = *cursor;
    ULONG count = 0;

    while (hex_value(text[0]) < HEX_BASE)
    {
        if (hex_value(text[1]) == HEX_BASE || count + 1 >= size)
        {
            return -1;
        }
        octets[count++] = (UBYTE)((hex_value(text[0]) << NIBBLE_BITS) | hex_value(text[1]));
        text += HEX_PER_OCTET;
    }
    octets[count] = '\0';
    *cursor = text;

    return (LONG)count;
}

/**
 * take_all() - Take a step's operands as one run of hexadecimal pairs and nothing else.
 * @operands: the operands, or NULL
 * @octets: where the octets go, with a NUL after them
 * @size: the room there
 *
 * Return: the octets taken, or -1.
 */
static LONG take_all(const char *operands, UBYTE *octets, ULONG size)
{
    LONG count = operands != NULL ? take_hex(&operands, octets, size) : -1;

    return count >= 0 && *operands == '\0' ? count : -1;
}

/**
 * print_hex() - Print a text's octets in hexadecimal.
 * @prefix: the step's prefix
 * @name: the fact's name, from its dot
 * @text: the text
 */
static void print_hex(const char *prefix, const char *name, const char *text)
{
    char hex[TEXT_MAX * HEX_PER_OCTET + 1];
    ULONG length = (ULONG)strlen(text);

    hex[0] = '\0';
    for (ULONG index = 0; index < length && index < TEXT_MAX; index++)
    {
        sprintf(hex + index * HEX_PER_OCTET, "%02x", (UBYTE)text[index]);
    }
    logic_print_text(prefix, name, hex);
}

/**
 * step_address() - words_address().
 * @context: unused
 * @prefix: the step's prefix
 * @operands: the address's six octets
 *
 * Return: FALSE for anything else.
 */
static BOOL step_address(void *context, const char *prefix, const char *operands)
{
    UBYTE address[WORDS_ADDRESS_SIZE + 1];
    char text[WORDS_ADDRESS_TEXT];

    (void)context;
    if (take_all(operands, address, sizeof(address)) != (LONG)WORDS_ADDRESS_SIZE)
    {
        return FALSE;
    }
    words_address(text, address);
    logic_print_text(prefix, ".text", text);

    return TRUE;
}

/**
 * step_appearance() - words_appearance().
 * @context: unused
 * @prefix: the step's prefix
 * @operands: the appearance
 *
 * Return: FALSE for anything but one number.
 */
static BOOL step_appearance(void *context, const char *prefix, const char *operands)
{
    ULONG appearance;

    (void)context;
    if (!logic_numbers(operands, &appearance, 1))
    {
        return FALSE;
    }
    logic_print_text(prefix, ".text", words_appearance(appearance));

    return TRUE;
}

/**
 * step_kind() - words_kind().
 * @context: unused
 * @prefix: the step's prefix
 * @operands: the class of device's three octets
 *
 * Return: FALSE for anything else.
 */
static BOOL step_kind(void *context, const char *prefix, const char *operands)
{
    UBYTE class[CLASS_SIZE + 1];

    (void)context;
    if (take_all(operands, class, sizeof(class)) != (LONG)CLASS_SIZE)
    {
        return FALSE;
    }
    logic_print_text(prefix, ".text", words_kind(class));

    return TRUE;
}

/**
 * step_signal() - words_signal().
 * @context: unused
 * @prefix: the step's prefix
 * @operands: the strength in dBm, a signed decimal number
 *
 * Return: FALSE for anything else.
 */
static BOOL step_signal(void *context, const char *prefix, const char *operands)
{
    char *end = NULL;
    long rssi = operands != NULL ? strtol(operands, &end, DECIMAL_BASE) : 0;

    (void)context;
    if (operands == NULL || end == operands || *end != '\0')
    {
        return FALSE;
    }
    logic_print_text(prefix, ".text", words_signal((LONG)rssi));

    return TRUE;
}

/**
 * step_status() - words_status() and words_not_paired().
 * @context: unused
 * @prefix: the step's prefix
 * @operands: the status code
 *
 * Return: FALSE for anything else.
 */
static BOOL step_status(void *context, const char *prefix, const char *operands)
{
    char failed[FAILED_TEXT];
    ULONG status;

    (void)context;
    if (!logic_numbers(operands, &status, 1))
    {
        return FALSE;
    }

    const char *sentence = words_status(status);

    logic_print_flag(prefix, ".known", (BOOL)(sentence != NULL));
    logic_print_text(prefix, ".text", sentence != NULL ? sentence : "");
    words_not_paired(failed, sizeof(failed), status);
    logic_print_text(prefix, ".failed", failed);

    return TRUE;
}

/**
 * take_size() - Take a buffer size and its comma off a step's operands.
 * @cursor: the operands, or NULL; moved behind the comma
 * @size: where the size goes
 *
 * Return: FALSE for anything but a size of 1 to TEXT_MAX and a comma.
 */
static BOOL take_size(const char **cursor, ULONG *size)
{
    char *end = NULL;

    if (*cursor == NULL)
    {
        return FALSE;
    }
    *size = (ULONG)strtoul(*cursor, &end, DECIMAL_BASE);
    if (end == *cursor || *end != ',' || *size < 1 || *size > TEXT_MAX)
    {
        return FALSE;
    }
    *cursor = end + 1;

    return TRUE;
}

/**
 * step_latin1() - words_latin1() into a buffer of exactly the size given.
 * @context: unused
 * @prefix: the step's prefix
 * @operands: the size, then the UTF-8 text
 *
 * Return: FALSE for anything else.
 */
static BOOL step_latin1(void *context, const char *prefix, const char *operands)
{
    UBYTE utf8[TEXT_MAX];
    ULONG size;

    (void)context;
    if (!take_size(&operands, &size) || take_all(operands, utf8, sizeof(utf8)) < 0)
    {
        return FALSE;
    }

    char *text = malloc(size);

    if (text == NULL)
    {
        return FALSE;
    }
    logic_print_number(prefix, ".length", words_latin1(text, size, (const char *)utf8));
    print_hex(prefix, ".hex", text);
    free(text);

    return TRUE;
}

/**
 * step_device() - words_device().
 * @context: unused
 * @prefix: the step's prefix
 * @operands: the address's six octets, then for a device with a name a comma and the name in UTF-8
 *
 * Return: FALSE for anything else.
 */
static BOOL step_device(void *context, const char *prefix, const char *operands)
{
    UBYTE address[WORDS_ADDRESS_SIZE + 1];
    UBYTE name[TEXT_MAX];
    char text[DEVICE_TEXT];
    BOOL named;

    (void)context;
    if (operands == NULL || take_hex(&operands, address, sizeof(address)) != (LONG)WORDS_ADDRESS_SIZE)
    {
        return FALSE;
    }
    named = (BOOL)(*operands == ',');
    if (named ? take_all(operands + 1, name, sizeof(name)) < 0 : *operands != '\0')
    {
        return FALSE;
    }
    words_device(text, sizeof(text), named ? (const char *)name : NULL, address);
    print_hex(prefix, ".hex", text);

    return TRUE;
}

/**
 * step_number() - words_number().
 * @context: unused
 * @prefix: the step's prefix
 * @operands: the number
 *
 * Return: FALSE for anything else.
 */
static BOOL step_number(void *context, const char *prefix, const char *operands)
{
    char text[WORDS_NUMBER_TEXT];
    ULONG number;

    (void)context;
    if (!logic_numbers(operands, &number, 1))
    {
        return FALSE;
    }
    words_number(text, number);
    logic_print_text(prefix, ".text", text);

    return TRUE;
}

/**
 * step_passkey() - words_passkey().
 * @context: unused
 * @prefix: the step's prefix
 * @operands: the typed text
 *
 * Return: FALSE for anything else.
 */
static BOOL step_passkey(void *context, const char *prefix, const char *operands)
{
    UBYTE typed[TEXT_MAX];
    ULONG number = 0;

    (void)context;
    if (take_all(operands, typed, sizeof(typed)) < 0)
    {
        return FALSE;
    }
    logic_print_flag(prefix, ".valid", words_passkey((const char *)typed, &number));
    logic_print_number(prefix, ".number", number);

    return TRUE;
}

/**
 * step_pin() - words_pin().
 * @context: unused
 * @prefix: the step's prefix
 * @operands: the typed text
 *
 * Return: FALSE for anything else.
 */
static BOOL step_pin(void *context, const char *prefix, const char *operands)
{
    UBYTE typed[TEXT_MAX];

    (void)context;
    if (take_all(operands, typed, sizeof(typed)) < 0)
    {
        return FALSE;
    }
    logic_print_flag(prefix, ".valid", words_pin((const char *)typed));

    return TRUE;
}

/**
 * step_append() - words_append() in a buffer of exactly the size given.
 * @context: unused
 * @prefix: the step's prefix
 * @operands: the size, the text so far, the text to add
 *
 * Return: FALSE for anything else, and for a text so far that does not fit the buffer.
 */
static BOOL step_append(void *context, const char *prefix, const char *operands)
{
    UBYTE first[TEXT_MAX];
    UBYTE second[TEXT_MAX];
    ULONG size;

    (void)context;
    if (!take_size(&operands, &size))
    {
        return FALSE;
    }

    LONG length = take_hex(&operands, first, sizeof(first));

    if (length < 0 || (ULONG)length >= size || *operands != ',' || take_all(operands + 1, second, sizeof(second)) < 0)
    {
        return FALSE;
    }

    char *text = malloc(size);

    if (text == NULL)
    {
        return FALSE;
    }
    memcpy(text, first, (size_t)length + 1);
    logic_print_number(prefix, ".length", words_append(text, size, (const char *)second));
    print_hex(prefix, ".hex", text);
    free(text);

    return TRUE;
}

/**
 * step_count() - words_append_number() in a buffer of exactly the size given.
 * @context: unused
 * @prefix: the step's prefix
 * @operands: the size, at least 3, and the number
 *
 * Return: FALSE for anything else.
 */
static BOOL step_count(void *context, const char *prefix, const char *operands)
{
    static const char start[] = "n=";
    ULONG number;
    ULONG size;

    (void)context;
    if (!take_size(&operands, &size) || size < sizeof(start) || !logic_numbers(operands, &number, 1))
    {
        return FALSE;
    }

    char *text = malloc(size);

    if (text == NULL)
    {
        return FALSE;
    }
    memcpy(text, start, sizeof(start));
    logic_print_number(prefix, ".length", words_append_number(text, size, number));
    print_hex(prefix, ".hex", text);
    free(text);

    return TRUE;
}

/**
 * take_signed() - Read a step's operands as one signed decimal number.
 * @operands: the operands, or NULL
 * @number: where the number goes
 *
 * Return: FALSE for anything else.
 */
static BOOL take_signed(const char *operands, LONG *number)
{
    char *end = NULL;

    *number = operands != NULL ? (LONG)strtol(operands, &end, DECIMAL_BASE) : 0;

    return (BOOL)(operands != NULL && end != operands && *end == '\0');
}

/**
 * step_type() - words_type().
 * @context: unused
 * @prefix: the step's prefix
 * @operands: 1 for an LE device, 0 for another
 *
 * Return: FALSE for anything but one number.
 */
static BOOL step_type(void *context, const char *prefix, const char *operands)
{
    ULONG le;

    (void)context;
    if (!logic_numbers(operands, &le, 1))
    {
        return FALSE;
    }
    logic_print_text(prefix, ".text", words_type((BOOL)(le != 0)));

    return TRUE;
}

/**
 * step_level() - words_signal_level().
 * @context: unused
 * @prefix: the step's prefix
 * @operands: the strength in dBm, a signed decimal number
 *
 * Return: FALSE for anything else.
 */
static BOOL step_level(void *context, const char *prefix, const char *operands)
{
    LONG rssi;

    (void)context;
    if (!take_signed(operands, &rssi))
    {
        return FALSE;
    }
    logic_print_number(prefix, ".level", words_signal_level(rssi));

    return TRUE;
}

/**
 * step_state() - words_state().
 * @context: unused
 * @prefix: the step's prefix
 * @operands: connected, paired, refused, guest (0 or 1 each) and an enum WordsDoing
 *
 * Return: FALSE for anything but five numbers, the last a WordsDoing.
 */
static BOOL step_state(void *context, const char *prefix, const char *operands)
{
    ULONG numbers[STATE_OPERANDS];

    (void)context;
    if (!logic_numbers(operands, numbers, STATE_OPERANDS) || numbers[4] > WORDS_CONNECTING)
    {
        return FALSE;
    }

    const struct WordsState state = {
        .connected = (BOOL)(numbers[0] != 0),
        .paired = (BOOL)(numbers[1] != 0),
        .refused = (BOOL)(numbers[2] != 0),
        .guest = (BOOL)(numbers[3] != 0),
        .doing = (UBYTE)numbers[4],
    };

    logic_print_text(prefix, ".text", words_state(&state));

    return TRUE;
}

/**
 * step_service() - words_service().
 * @context: unused
 * @prefix: the step's prefix
 * @operands: the service's 16-bit UUID
 *
 * Return: FALSE for anything but one number.
 */
static BOOL step_service(void *context, const char *prefix, const char *operands)
{
    ULONG uuid;

    (void)context;
    if (!logic_numbers(operands, &uuid, 1))
    {
        return FALSE;
    }

    const char *service = words_service(uuid);

    logic_print_flag(prefix, ".known", (BOOL)(service != NULL));
    logic_print_text(prefix, ".text", service != NULL ? service : "");

    return TRUE;
}

/**
 * step_heard() - words_heard().
 * @context: unused
 * @prefix: the step's prefix
 * @operands: the seconds
 *
 * Return: FALSE for anything but one number.
 */
static BOOL step_heard(void *context, const char *prefix, const char *operands)
{
    char text[FAILED_TEXT];
    ULONG seconds;

    (void)context;
    if (!logic_numbers(operands, &seconds, 1))
    {
        return FALSE;
    }
    words_heard(text, sizeof(text), seconds);
    logic_print_text(prefix, ".text", text);

    return TRUE;
}

/* A device of a list step, and where its texts are kept. */
struct ListEntry
{
    struct ListingDevice device;             /* what the list goes by */
    char                 name[LIST_NAME];    /* its name */
    char                 address[LIST_NAME]; /* its address */
};

/**
 * take_field() - Take the text up to a colon, or to the end of a device, off a cursor.
 * @cursor: where the text starts; moved behind its colon, or to its end
 * @text: where the text goes
 * @size: the room there
 *
 * Return: FALSE for a text that does not fit.
 */
static BOOL take_field(const char **cursor, char *text, ULONG size)
{
    ULONG length = (ULONG)strcspn(*cursor, ":,");

    if (length >= size)
    {
        return FALSE;
    }
    memcpy(text, *cursor, length);
    text[length] = '\0';
    *cursor += length + ((*cursor)[length] == ':' ? 1 : 0);

    return TRUE;
}

/**
 * take_listed() - Take one device of a list step.
 * @cursor: where the device starts; moved behind it
 * @entry: where it goes
 *
 * Return: FALSE for anything but <name>:<address>:<dBm>:<flags>.
 */
static BOOL take_listed(const char **cursor, struct ListEntry *entry)
{
    char strength[LIST_NAME];
    char flags[LIST_NAME];
    LONG rssi = 0;

    memset(entry, 0, sizeof(*entry));
    if (take_hex(cursor, (UBYTE *)entry->name, sizeof(entry->name)) < 0 || *(*cursor)++ != ':' ||
        !take_field(cursor, entry->address, sizeof(entry->address)) ||
        !take_field(cursor, strength, sizeof(strength)) || !take_field(cursor, flags, sizeof(flags)))
    {
        return FALSE;
    }
    BOOL signal = (BOOL)(strcmp(strength, "x") != 0);

    if (signal && !take_signed(strength, &rssi))
    {
        return FALSE;
    }
    entry->device.name = entry->name;
    entry->device.address = entry->address;
    entry->device.level = signal ? words_signal_level(rssi) + 1 : 0;
    entry->device.paired = (BOOL)(strchr(flags, 'p') != NULL);
    entry->device.connected = (BOOL)(strchr(flags, 'c') != NULL);
    entry->device.stale = (BOOL)(strchr(flags, 's') != NULL);

    return TRUE;
}

/**
 * step_list() - listing_order().
 * @context: unused
 * @prefix: the step's prefix
 * @operands: whether devices without a name are listed, then the devices
 *
 * Return: FALSE for anything else, and for more than LIST_MAX devices.
 */
static BOOL step_list(void *context, const char *prefix, const char *operands)
{
    static struct ListEntry entries[LIST_MAX];
    const struct ListingDevice *devices[LIST_MAX];
    UBYTE order[LIST_MAX];
    char text[LIST_MAX * ORDER_TEXT + 1] = "";
    ULONG count = 0;

    (void)context;
    if (operands == NULL || (operands[0] != '0' && operands[0] != '1'))
    {
        return FALSE;
    }

    BOOL unnamed = (BOOL)(*operands++ == '1');

    while (*operands == ',')
    {
        operands++;
        if (count == LIST_MAX || !take_listed(&operands, &entries[count]))
        {
            return FALSE;
        }
        devices[count] = &entries[count].device;
        count++;
    }

    ULONG listed = listing_order(devices, count, unnamed, order);

    for (ULONG index = 0; index < listed; index++)
    {
        (void)words_append(text, sizeof(text), index != 0 ? " " : "");
        (void)words_append_number(text, sizeof(text), order[index]);
    }
    logic_print_number(prefix, ".count", listed);
    logic_print_text(prefix, ".order", text);

    return (BOOL)(*operands == '\0');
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
    {"address", step_address},
    {"kind", step_kind},
    {"appearance", step_appearance},
    {"signal", step_signal},
    {"status", step_status},
    {"latin1", step_latin1},
    {"device", step_device},
    {"number", step_number},
    {"passkey", step_passkey},
    {"pin", step_pin},
    {"append", step_append},
    {"count", step_count},
    {"type", step_type},
    {"level", step_level},
    {"state", step_state},
    {"service", step_service},
    {"heard", step_heard},
    {"list", step_list},
};

static const struct LogicProgram logicProgram = {"words", steps, LOGIC_COUNT_OF(steps), print_state};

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
        kv_begin("words");
        kv_environment("the script cannot be read");
        return kv_end(KV_RC_ENVIRONMENT);
    }

    return logic_main(&logicProgram, NULL, argc, argv);
}
