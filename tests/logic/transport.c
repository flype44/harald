/* SPDX-License-Identifier: MPL-2.0 */
/*
 * transport.c - the logic program for btuart.device's portable parts
 * (tests/README.md): the framer of transport/btuart/h4.c with a chip's own
 * packet types as the device gives them, and the packet ring of ring.c.
 *
 *     LogicTransport @<file>   the steps, one a line, from a file
 *     LogicTransport <step>... or as arguments
 *
 * Octets are written in hexadecimal.
 *
 *     feed=<hex>               h4_feed(); each packet it completes as step.N.packet.K
 *     run=<type>,<length>,<count>   h4_feed() of <count> packets of a type, each with a payload of
 *                              <length> octets counting up, fed in one call; .packets says how many
 *                              arrived whole and .intact whether each was as sent
 *     reset                    h4_reset()
 *     ring=<size>              ring_init() with storage of that size
 *     put=<hex>                ring_put() as .put
 *     fill=<length>            ring_put() of that many octets counting up from 0, as .put
 *     take                     ring_take() as .taken (the packet) and .length
 *     drop                     ring_take() without a buffer, as .length
 *     clear                    ring_clear()
 *
 * After each step: .errors (h4_errors()), .lost (h4_lost()), .next (ring_next()).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <emu68test/kv.h>
#include <emu68test/logic.h>

#include "transport/btuart/h4.h"
#include "transport/btuart/ring.h"

#define RING_MAX 4096u        /* the largest ring a script may ask for */
#define PACKETS_MAX 16u       /* packets of one feed that are printed */
#define HEX_PER_OCTET 2u      /* hexadecimal digits in an octet */
#define HEX_BASE 16           /* strtoul: hexadecimal */
#define SCRIPT_STEPS_MAX 512  /* steps in a script file */
#define OCTET_BITS 8u         /* bits in an octet */
#define OCTET_MASK 0xFFu      /* one octet of a number */
#define ACL_HEADER 4u         /* an ACL data packet's header */
#define EVENT_HEADER 2u       /* an event's header */

/* The program's state. */
struct Program
{
    struct H4Framer   framer;                     /* the framer under test */
    struct PacketRing ring;                       /* the ring under test */
    UBYTE             storage[RING_MAX];          /* its storage */
    ULONG             packets;                    /* packets the framer delivered in this step */
    ULONG             intact;                     /* of them, how many were what run= sent */
    ULONG             runLength;                  /* the payload length run= sends, 0 outside run= */
    const char       *prefix;                     /* the step's prefix, for the sink */
};

/* The packet types of its own a Broadcom chip sends, as btuart.device passes them over. */
static const struct H4Extra extras[] = {{0x07, 63}, {0x00, 0}, {0x31, 0}, {0x34, 0}};

static struct Program program;

/**
 * format_hex() - Write octets as hexadecimal.
 * @text: where to; two characters an octet and a NUL
 * @data: the octets
 * @length: how many
 */
static void format_hex(char *text, const UBYTE *data, ULONG length)
{
    for (ULONG index = 0; index < length; index++)
    {
        sprintf(text + index * HEX_PER_OCTET, "%02x", (unsigned int)data[index]);
    }
    text[length * HEX_PER_OCTET] = '\0';
}

/**
 * parse_hex() - Read octets written as hexadecimal pairs.
 * @text: the text
 * @data: where the octets go
 * @max: how many fit there
 *
 * Return: the number of octets, -1 for text that is not pairs of digits or is too long.
 */
static LONG parse_hex(const char *text, UBYTE *data, ULONG max)
{
    ULONG length = (ULONG)strlen(text);
    char pair[HEX_PER_OCTET + 1] = "";

    if (length % HEX_PER_OCTET != 0 || length / HEX_PER_OCTET > max)
    {
        return -1;
    }
    for (ULONG index = 0; index < length / HEX_PER_OCTET; index++)
    {
        char *end = NULL;

        memcpy(pair, text + index * HEX_PER_OCTET, HEX_PER_OCTET);
        data[index] = (UBYTE)strtoul(pair, &end, HEX_BASE);
        if (end != pair + HEX_PER_OCTET)
        {
            return -1;
        }
    }

    return (LONG)(length / HEX_PER_OCTET);
}

/**
 * payload_is_counting() - Whether a packet's payload counts up from 0.
 * @payload: the payload
 * @length: its length
 *
 * Return: TRUE when every octet is its index, modulo 256.
 */
static BOOL payload_is_counting(const UBYTE *payload, ULONG length)
{
    for (ULONG index = 0; index < length; index++)
    {
        if (payload[index] != (UBYTE)(index & OCTET_MASK))
        {
            return FALSE;
        }
    }

    return TRUE;
}

/**
 * sink() - The framer's sink: print the packet, or check it against what run= sent.
 * @context: the program
 * @packet: the packet, type octet first
 * @length: its length
 */
static void sink(APTR context, const UBYTE *packet, ULONG length)
{
    struct Program *state = context;
    char key[LOGIC_KEY_TEXT];
    static char text[H4_PACKET_MAX * HEX_PER_OCTET + 1];

    if (state->runLength != 0)
    {
        ULONG header = 1u + (packet[0] == H4_TYPE_EVENT ? EVENT_HEADER : ACL_HEADER);

        if (length == header + state->runLength && payload_is_counting(packet + header, state->runLength))
        {
            state->intact++;
        }
    }
    else if (state->packets < PACKETS_MAX)
    {
        format_hex(text, packet, length);
        logic_key(key, state->prefix, ".packet.%lu", (unsigned long)state->packets);
        kv_str(key, text);
    }
    state->packets++;
}

/**
 * step_feed() - Feed the framer octets.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the octets
 *
 * Return: FALSE for operands that are not octets.
 */
static BOOL step_feed(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    static UBYTE data[H4_PACKET_MAX * 2u];
    LONG length = operands != NULL ? parse_hex(operands, data, sizeof(data)) : -1;

    if (length < 0)
    {
        return FALSE;
    }
    state->prefix = prefix;
    h4_feed(&state->framer, data, (ULONG)length);
    logic_print_number(prefix, ".packets", state->packets);

    return TRUE;
}

/**
 * step_run() - Feed the framer a run of packets in one call.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the packet type, the payload length and the count
 *
 * Return: FALSE for operands that are not three numbers, or a run that is too long.
 */
static BOOL step_run(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    static UBYTE data[H4_PACKET_MAX * 4u];
    ULONG numbers[3];
    ULONG used = 0;

    if (!logic_numbers(operands, numbers, 3) || numbers[1] == 0 ||
        numbers[2] * (1u + ACL_HEADER + numbers[1]) > sizeof(data))
    {
        return FALSE;
    }
    for (ULONG packet = 0; packet < numbers[2]; packet++)
    {
        data[used++] = (UBYTE)numbers[0];
        if (numbers[0] == H4_TYPE_EVENT)
        {
            data[used++] = 0x0E;
            data[used++] = (UBYTE)numbers[1];
        }
        else
        {
            data[used++] = 0x01;
            data[used++] = 0x20;
            data[used++] = (UBYTE)(numbers[1] & OCTET_MASK);
            data[used++] = (UBYTE)(numbers[1] >> OCTET_BITS);
        }
        for (ULONG index = 0; index < numbers[1]; index++)
        {
            data[used++] = (UBYTE)(index & OCTET_MASK);
        }
    }
    state->prefix = prefix;
    state->runLength = numbers[1];
    h4_feed(&state->framer, data, used);
    state->runLength = 0;
    logic_print_number(prefix, ".packets", state->packets);
    logic_print_number(prefix, ".intact", state->intact);

    return TRUE;
}

/**
 * step_reset() - Start the framer again at a packet boundary.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: unused
 *
 * Return: TRUE.
 */
static BOOL step_reset(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;

    (void)prefix;
    (void)operands;
    h4_reset(&state->framer);

    return TRUE;
}

/**
 * step_ring() - Give the ring storage of a size.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: the size
 *
 * Return: FALSE for a size that is no number or larger than the program's storage.
 */
static BOOL step_ring(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG size = 0;

    (void)prefix;
    if (!logic_numbers(operands, &size, 1) || size > RING_MAX)
    {
        return FALSE;
    }
    ring_init(&state->ring, state->storage, size);

    return TRUE;
}

/**
 * step_put() - Put a packet into the ring.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the packet's octets
 *
 * Return: FALSE for operands that are not octets.
 */
static BOOL step_put(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    static UBYTE data[RING_MAX];
    LONG length = operands != NULL ? parse_hex(operands, data, sizeof(data)) : -1;

    if (length < 0)
    {
        return FALSE;
    }
    logic_print_flag(prefix, ".put", ring_put(&state->ring, data, (ULONG)length));

    return TRUE;
}

/**
 * step_fill() - Put a packet of a length into the ring.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the length
 *
 * Return: FALSE for a length that is no number or larger than the program's storage.
 */
static BOOL step_fill(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    static UBYTE data[RING_MAX];
    ULONG length = 0;

    if (!logic_numbers(operands, &length, 1) || length > sizeof(data))
    {
        return FALSE;
    }
    for (ULONG index = 0; index < length; index++)
    {
        data[index] = (UBYTE)(index & OCTET_MASK);
    }
    logic_print_flag(prefix, ".put", ring_put(&state->ring, data, length));

    return TRUE;
}

/**
 * step_take() - Take the oldest packet out of the ring.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: unused
 *
 * Return: TRUE.
 */
static BOOL step_take(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    static UBYTE data[RING_MAX];
    static char text[RING_MAX * HEX_PER_OCTET + 1];
    ULONG length = ring_take(&state->ring, data);

    (void)operands;
    format_hex(text, data, length < LOGIC_VALUE_TEXT / HEX_PER_OCTET ? length : 0);
    logic_print_text(prefix, ".taken", text);
    logic_print_number(prefix, ".length", length);
    logic_print_flag(prefix, ".counting", payload_is_counting(data, length));

    return TRUE;
}

/**
 * step_drop() - Take the oldest packet out of the ring without keeping it.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: unused
 *
 * Return: TRUE.
 */
static BOOL step_drop(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;

    (void)operands;
    logic_print_number(prefix, ".length", ring_take(&state->ring, NULL));

    return TRUE;
}

/**
 * step_clear() - Empty the ring.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: unused
 *
 * Return: TRUE.
 */
static BOOL step_clear(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;

    (void)prefix;
    (void)operands;
    ring_clear(&state->ring);

    return TRUE;
}

/**
 * print_state() - Print the state after a step, and start counting packets again.
 * @context: the program
 * @prefix: the step's prefix
 */
static void print_state(const void *context, const char *prefix)
{
    struct Program *state = (struct Program *)context;

    logic_print_number(prefix, ".errors", h4_errors(&state->framer));
    logic_print_flag(prefix, ".lost", h4_lost(&state->framer));
    logic_print_number(prefix, ".next", ring_next(&state->ring));
    state->packets = 0;
    state->intact = 0;
}

static const struct LogicStep steps[] = {
    {"feed", step_feed}, {"run", step_run},   {"reset", step_reset}, {"ring", step_ring},   {"put", step_put},
    {"fill", step_fill}, {"take", step_take}, {"drop", step_drop},   {"clear", step_clear},
};

static const struct LogicProgram logicProgram = {"transport", steps, LOGIC_COUNT_OF(steps), print_state};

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
    static char text[65536];
    FILE *file = fopen(name, "r");
    int count = 1;

    if (file == NULL)
    {
        return 0;
    }

    size_t size = fread(text, 1, sizeof(text) - 1, file);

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

    h4_init(&program.framer, extras, LOGIC_COUNT_OF(extras), sink, &program);
    ring_init(&program.ring, program.storage, RING_MAX);
    if (argc == 2 && argv[1][0] == '@')
    {
        script[0] = argv[0];
        argc = read_script(argv[1] + 1, script, SCRIPT_STEPS_MAX);
        argv = script;
    }
    if (argc == 0)
    {
        kv_begin("transport");
        kv_environment("the script cannot be read");
        return kv_end(KV_RC_ENVIRONMENT);
    }

    return logic_main(&logicProgram, &program, argc, argv);
}
