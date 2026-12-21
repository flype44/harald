/* SPDX-License-Identifier: MPL-2.0 */
/*
 * hfp.c - the logic program for the hands-free service's portable parts
 * (tests/README.md): the RFCOMM multiplexer (hfp/rfcomm.h) and the Audio
 * Gateway (hfp/ag.h), each with a scripted platform around it, side by
 * side and not wired together, time moved by hand.
 *
 *     LogicHfp @<file>       the steps, one a line, from a file
 *     LogicHfp <step>...     or as arguments
 *
 * Numbers are decimal or 0x hexadecimal; octets are hexadecimal pairs and
 * are handed on in a buffer of exactly their size, so that a read past them
 * is the build's to find. Each step, then the state after it as step.N.*:
 *
 *     serve=<server>               rfcomm_serve(); step.N.result is accepted or refused
 *     connect=<device>,<server>    rfcomm_connect(); step.N.result is the port, 0 for none
 *     disconnect=<port>            rfcomm_disconnect()
 *     write=<port>:<hex>           rfcomm_write(); step.N.result is accepted or refused
 *     gone=<device>                rfcomm_gone()
 *     stop                         rfcomm_stop()
 *     opened=<channel>,<mtu>       rfcomm_channel_opened()
 *     incoming=<device>,<psm>,<channel>,<mtu>   rfcomm_channel_incoming()
 *     closed=<channel>             rfcomm_channel_closed()
 *     data=<channel>:<hex>         rfcomm_channel_data()
 *     writable=<channel>           rfcomm_channel_writable()
 *     tick=<ms>                    move the time on and rfcomm_time()
 *     full=<n>                     the platform's send has no room for the next n frames
 *     broken=<n>                   the platform's send refuses the next n frames for good
 *     no_open=<n>                  the platform cannot open the next n channels
 *     port=<index>                 rfcomm_port() as step.N.port.*
 *     session=<device>             rfcomm_session(); step.N.result is yes or no
 *     fcs=<hex>                    the FCS sent after these octets, as step.N.result
 *     ag_open=<port>,<device>      ag_open(); step.N.result is accepted or refused
 *     ag_data=<port>:<hex>         ag_data()
 *     ag_closed=<port>             ag_closed()
 *     ag_port=<index>              ag_port() as step.N.ag.*
 *     record=<server>[,<capacity>] ag_record() into a buffer of capacity octets (AG_RECORD_MAX by default);
 *                                  step.N.record.length and, as hexadecimal, step.N.record.hex
 *     record_channel=<hex>         ag_record_channel(); step.N.result is the channel
 *
 * After each step: wait (rfcomm_wait()), ports (how many the multiplexer
 * has), and what the parts called in the step, in order, as call.K:
 *
 *     open <device> <psm> <security> <channel>     the channel the platform gave, 0 for none
 *     close <channel>
 *     send <channel> <hex>         "full" or "broken" for a send the platform refused
 *     notify <device> <port> <server> open|closed|failed
 *     data <port> <hex>
 *     ag_write <port> <hex>
 *     ag_notify <port> established|ended
 *     ag_features <port> <features>
 *     ag_indicator <port> <number> <value>
 *     ag_battery <port> <percent>
 *     ag_line <port> known|unknown <hex of the line>
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <emu68test/kv.h>
#include <emu68test/logic.h>

#include "hfp/ag.h"
#include "hfp/rfcomm_private.h"

#define CALLS_MAX 200u          /* the parts' calls kept for one step */
#define CALL_TEXT 800u          /* one call as text */
#define SEND_SHOWN 300u         /* octets of a frame or a write that are printed */
#define HEX_PER_OCTET 2u        /* hexadecimal digits in an octet */
#define HEX_BASE 16u            /* the value no hexadecimal digit has */
#define NIBBLE_BITS 4u          /* bits in a hexadecimal digit */
#define LETTER_DIGIT_BASE 10u   /* the value of the digit 'a' */
#define FIRST_CHANNEL 100u      /* the first channel the platform gives */
#define NUMBERS_TEXT 64u        /* the numbers before a step's ':' */
#define SCRIPT_STEPS_MAX 2048   /* steps in a script file */
#define RECORD_BUFFER 256u      /* the largest buffer a record step has */
#define NUMBERS_MAX 4u          /* the most numbers a step takes */
#define RESULT_TEXT 32u         /* a step's result as text */

/* The program's state. */
struct Program
{
    struct Rfcomm *rfcomm;               /* the multiplexer under test */
    struct Ag *ag;                       /* the gateway under test */
    ULONG now;                           /* the time */
    ULONG nextChannel;                   /* the next channel open() gives */
    ULONG full;                          /* frames send() still has no room for */
    ULONG broken;                        /* frames send() still refuses for good */
    ULONG noOpen;                        /* channels open() still cannot open */
    ULONG callCount;                     /* the calls of this step */
    BOOL  hasResult;                     /* the step has a result */
    char  result[RESULT_TEXT];           /* what the step's call returned */
    UBYTE record[RECORD_BUFFER];         /* the record the last record step made */
    ULONG recordLength;                  /* its length */
    BOOL  recorded;                      /* a record step ran in this step */
    char  calls[CALLS_MAX][CALL_TEXT];   /* the calls, as text */
};

static struct Program program;

static void record(struct Program *state, const char *format, ...) __attribute__((format(printf, 2, 3)));
static void result(struct Program *state, const char *format, ...) __attribute__((format(printf, 2, 3)));

/**
 * record() - Keep one of the parts' calls for the step's state.
 * @state: the program
 * @format: printf's format
 */
static void record(struct Program *state, const char *format, ...)
{
    va_list arguments;

    if (state->callCount == CALLS_MAX)
    {
        return;
    }
    va_start(arguments, format);
    vsnprintf(state->calls[state->callCount++], CALL_TEXT, format, arguments);
    va_end(arguments);
}

/**
 * result() - Set the step's result.
 * @state: the program
 * @format: printf's format
 */
static void result(struct Program *state, const char *format, ...)
{
    va_list arguments;

    va_start(arguments, format);
    vsnprintf(state->result, RESULT_TEXT, format, arguments);
    va_end(arguments);
    state->hasResult = TRUE;
}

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
 * read_octets() - Read hexadecimal pairs into a buffer of exactly their size.
 * @text: the pairs, possibly none
 * @length: where the number of octets goes
 *
 * Return: the buffer, to be freed; NULL for a text that is not whole octets, or without memory.
 */
static UBYTE *read_octets(const char *text, ULONG *length)
{
    ULONG digits = (ULONG)strlen(text);
    UBYTE *octets = digits % HEX_PER_OCTET == 0 ? malloc(digits > 0 ? digits / HEX_PER_OCTET : 1) : NULL;

    for (ULONG index = 0; octets != NULL && index < digits; index += HEX_PER_OCTET)
    {
        ULONG high = hex_value(text[index]);
        ULONG low = hex_value(text[index + 1]);

        if (high == HEX_BASE || low == HEX_BASE)
        {
            free(octets);
            return NULL;
        }
        octets[index / HEX_PER_OCTET] = (UBYTE)((high << NIBBLE_BITS) | low);
    }
    *length = digits / HEX_PER_OCTET;

    return octets;
}

/**
 * split_operands() - Read the numbers before a step's ':' and find what follows it.
 * @operands: <number>[,<number>...][:<rest>]
 * @numbers: where the numbers go
 * @count: how many there must be
 * @rest: where the text behind the ':' goes, NULL when there is no ':'
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL split_operands(const char *operands, ULONG *numbers, ULONG count, const char **rest)
{
    char text[NUMBERS_TEXT];
    const char *colon = operands != NULL ? strchr(operands, ':') : NULL;
    size_t length = colon != NULL ? (size_t)(colon - operands) : 0;

    *rest = colon != NULL ? colon + 1 : NULL;
    if (colon == NULL)
    {
        return logic_numbers(operands, numbers, count);
    }
    if (length >= sizeof(text))
    {
        return FALSE;
    }
    memcpy(text, operands, length);
    text[length] = '\0';

    return logic_numbers(text, numbers, count);
}

/**
 * hex_operands() - Read <number>:<hex>.
 * @operands: the operands
 * @number: where the number goes
 * @length: where the number of octets goes
 *
 * Return: the octets, to be freed; NULL for operands that do not read.
 */
static UBYTE *hex_operands(const char *operands, ULONG *number, ULONG *length)
{
    const char *hex;

    if (!split_operands(operands, number, 1, &hex) || hex == NULL)
    {
        return NULL;
    }

    return read_octets(hex, length);
}

/**
 * platform_open() - struct RfcommOps.open: open a channel.
 * @context: the program
 * @device: the device
 * @psm: the PSM
 * @security: what the channel needs
 *
 * Return: the channel; RFCOMM_CHANNEL_NONE while the script says the platform cannot open one.
 */
static ULONG platform_open(APTR context, ULONG device, UWORD psm, UBYTE security)
{
    struct Program *state = context;
    ULONG channel = RFCOMM_CHANNEL_NONE;

    if (state->noOpen > 0)
    {
        state->noOpen--;
    }
    else
    {
        channel = state->nextChannel++;
    }
    record(state, "open %lu %u %u %lu", (unsigned long)device, psm, security, (unsigned long)channel);

    return channel;
}

/**
 * platform_close() - struct RfcommOps.close: close a channel.
 * @context: the program
 * @channel: the channel
 */
static void platform_close(APTR context, ULONG channel)
{
    record(context, "close %lu", (unsigned long)channel);
}

/**
 * platform_send() - struct RfcommOps.send: send a frame.
 * @context: the program
 * @channel: the channel
 * @data: the frame
 * @length: its length in octets
 *
 * Return: an enum RfcommSend, as the script says.
 */
static UBYTE platform_send(APTR context, ULONG channel, const UBYTE *data, ULONG length)
{
    struct Program *state = context;
    char hex[SEND_SHOWN * HEX_PER_OCTET + 1];
    const char *kind = "send";
    UBYTE outcome = RFCOMM_SEND_DONE;

    format_hex(hex, data, length < SEND_SHOWN ? length : SEND_SHOWN);
    if (state->full > 0)
    {
        state->full--;
        kind = "full";
        outcome = RFCOMM_SEND_FULL;
    }
    else if (state->broken > 0)
    {
        state->broken--;
        kind = "broken";
        outcome = RFCOMM_SEND_FAILED;
    }
    record(state, "%s %lu %s", kind, (unsigned long)channel, hex);

    return outcome;
}

/**
 * platform_notify() - struct RfcommOps.notify: something happened to a port.
 * @context: the program
 * @device: the device
 * @port: the port
 * @server: its server channel
 * @notice: an enum RfcommNotice
 */
static void platform_notify(APTR context, ULONG device, ULONG port, UBYTE server, UBYTE notice)
{
    static const char *const names[] = {"open", "closed", "failed"};

    record(context, "notify %lu %lu %u %s", (unsigned long)device, (unsigned long)port, server,
           notice < LOGIC_COUNT_OF(names) ? names[notice] : "?");
}

/**
 * platform_data() - struct RfcommOps.data: data arrived on a port.
 * @context: the program
 * @port: the port
 * @data: the data
 * @length: its length
 */
static void platform_data(APTR context, ULONG port, const UBYTE *data, ULONG length)
{
    char hex[SEND_SHOWN * HEX_PER_OCTET + 1];

    format_hex(hex, data, length < SEND_SHOWN ? length : SEND_SHOWN);
    record(context, "data %lu %s", (unsigned long)port, hex);
}

static const struct RfcommOps rfcommOps = {platform_open, platform_close, platform_send, platform_notify,
                                           platform_data};

/**
 * gateway_write() - struct AgOps.write: the gateway writes on a port.
 * @context: the program
 * @port: the port
 * @data: the octets
 * @length: how many
 *
 * Return: TRUE.
 */
static BOOL gateway_write(APTR context, ULONG port, const UBYTE *data, ULONG length)
{
    char hex[SEND_SHOWN * HEX_PER_OCTET + 1];

    format_hex(hex, data, length < SEND_SHOWN ? length : SEND_SHOWN);
    record(context, "ag_write %lu %s", (unsigned long)port, hex);

    return TRUE;
}

/**
 * gateway_notify() - struct AgOps.notify: the connection is established or ended.
 * @context: the program
 * @port: the port
 * @notice: an enum AgNotice
 */
static void gateway_notify(APTR context, ULONG port, UBYTE notice)
{
    static const char *const names[] = {"established", "ended"};

    record(context, "ag_notify %lu %s", (unsigned long)port, notice < LOGIC_COUNT_OF(names) ? names[notice] : "?");
}

/**
 * gateway_features() - struct AgOps.features: the HF's features.
 * @context: the program
 * @port: the port
 * @features: the bit map
 */
static void gateway_features(APTR context, ULONG port, ULONG features)
{
    record(context, "ag_features %lu %lu", (unsigned long)port, (unsigned long)features);
}

/**
 * gateway_indicator() - struct AgOps.indicator: an HF indicator's value.
 * @context: the program
 * @port: the port
 * @number: the indicator
 * @value: its value
 */
static void gateway_indicator(APTR context, ULONG port, UWORD number, ULONG value)
{
    record(context, "ag_indicator %lu %u %lu", (unsigned long)port, number, (unsigned long)value);
}

/**
 * gateway_battery() - struct AgOps.battery: the battery level.
 * @context: the program
 * @port: the port
 * @percent: the level
 */
static void gateway_battery(APTR context, ULONG port, UBYTE percent)
{
    record(context, "ag_battery %lu %u", (unsigned long)port, percent);
}

/**
 * gateway_line() - struct AgOps.line: a command line.
 * @context: the program
 * @port: the port
 * @line: the line
 * @known: it was answered OK
 */
static void gateway_line(APTR context, ULONG port, const char *line, BOOL known)
{
    char hex[(AG_LINE_MAX + 1) * HEX_PER_OCTET + 1];

    format_hex(hex, (const UBYTE *)line, (ULONG)strlen(line));
    record(context, "ag_line %lu %s %s", (unsigned long)port, known ? "known" : "unknown", hex);
}

static const struct AgOps agOps = {gateway_write,     gateway_notify, gateway_features,
                                   gateway_indicator, gateway_battery, gateway_line};

/**
 * step_numbers() - Read a step's numbers.
 * @operands: the operands
 * @numbers: where they go
 * @count: how many there must be
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_numbers(const char *operands, ULONG *numbers, ULONG count)
{
    return logic_numbers(operands, numbers, count);
}

/**
 * step_serve() - rfcomm_serve().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <server>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_serve(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG server;

    (void)prefix;
    if (!step_numbers(operands, &server, 1))
    {
        return FALSE;
    }
    result(state, "%s", rfcomm_serve(state->rfcomm, (UBYTE)server) ? "accepted" : "refused");

    return TRUE;
}

/**
 * step_connect() - rfcomm_connect().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <device>,<server>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_connect(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG numbers[2];

    (void)prefix;
    if (!step_numbers(operands, numbers, LOGIC_COUNT_OF(numbers)))
    {
        return FALSE;
    }
    result(state, "%lu", (unsigned long)rfcomm_connect(state->rfcomm, numbers[0], (UBYTE)numbers[1]));

    return TRUE;
}

/**
 * step_disconnect() - rfcomm_disconnect().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <port>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_disconnect(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG port;

    (void)prefix;
    if (!step_numbers(operands, &port, 1))
    {
        return FALSE;
    }
    rfcomm_disconnect(state->rfcomm, port);

    return TRUE;
}

/**
 * step_write() - rfcomm_write().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <port>:<hex>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_write(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG port;
    ULONG length;
    UBYTE *data = hex_operands(operands, &port, &length);

    (void)prefix;
    if (data == NULL)
    {
        return FALSE;
    }
    result(state, "%s", rfcomm_write(state->rfcomm, port, data, length) ? "accepted" : "refused");
    free(data);

    return TRUE;
}

/**
 * step_gone() - rfcomm_gone().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <device>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_gone(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG device;

    (void)prefix;
    if (!step_numbers(operands, &device, 1))
    {
        return FALSE;
    }
    rfcomm_gone(state->rfcomm, device);

    return TRUE;
}

/**
 * step_stop() - rfcomm_stop().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: none
 *
 * Return: TRUE.
 */
static BOOL step_stop(void *context, const char *prefix, const char *operands)
{
    (void)prefix;
    (void)operands;
    rfcomm_stop(((struct Program *)context)->rfcomm);

    return TRUE;
}

/**
 * step_opened() - rfcomm_channel_opened().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <channel>,<mtu>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_opened(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG numbers[2];

    (void)prefix;
    if (!step_numbers(operands, numbers, LOGIC_COUNT_OF(numbers)))
    {
        return FALSE;
    }
    rfcomm_channel_opened(state->rfcomm, numbers[0], numbers[1]);

    return TRUE;
}

/**
 * step_incoming() - rfcomm_channel_incoming().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <device>,<psm>,<channel>,<mtu>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_incoming(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG numbers[NUMBERS_MAX];

    (void)prefix;
    if (!step_numbers(operands, numbers, NUMBERS_MAX))
    {
        return FALSE;
    }
    rfcomm_channel_incoming(state->rfcomm, numbers[0], (UWORD)numbers[1], numbers[2], numbers[3]);

    return TRUE;
}

/**
 * step_closed() - rfcomm_channel_closed().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <channel>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_closed(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG channel;

    (void)prefix;
    if (!step_numbers(operands, &channel, 1))
    {
        return FALSE;
    }
    rfcomm_channel_closed(state->rfcomm, channel);

    return TRUE;
}

/**
 * step_data() - rfcomm_channel_data().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <channel>:<hex>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_data(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG channel;
    ULONG length;
    UBYTE *data = hex_operands(operands, &channel, &length);

    (void)prefix;
    if (data == NULL)
    {
        return FALSE;
    }
    rfcomm_channel_data(state->rfcomm, channel, data, length);
    free(data);

    return TRUE;
}

/**
 * step_writable() - rfcomm_channel_writable().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <channel>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_writable(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG channel;

    (void)prefix;
    if (!step_numbers(operands, &channel, 1))
    {
        return FALSE;
    }
    rfcomm_channel_writable(state->rfcomm, channel);

    return TRUE;
}

/**
 * step_tick() - Move the time on and tell the multiplexer.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <ms>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_tick(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG delay;

    (void)prefix;
    if (!step_numbers(operands, &delay, 1))
    {
        return FALSE;
    }
    state->now += delay;
    rfcomm_time(state->rfcomm, state->now);

    return TRUE;
}

/**
 * step_full() - The platform's send has no room for the next frames.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <n>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_full(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return step_numbers(operands, &((struct Program *)context)->full, 1);
}

/**
 * step_broken() - The platform's send refuses the next frames for good.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <n>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_broken(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return step_numbers(operands, &((struct Program *)context)->broken, 1);
}

/**
 * step_no_open() - The platform cannot open the next channels.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <n>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_no_open(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return step_numbers(operands, &((struct Program *)context)->noOpen, 1);
}

/**
 * step_port() - Print rfcomm_port().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: <index>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_port(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    static const char *const states[] = {"waiting", "negotiating", "connecting", "open"};
    struct RfcommPortInfo info;
    ULONG index;

    if (!step_numbers(operands, &index, 1))
    {
        return FALSE;
    }

    BOOL found = rfcomm_port(state->rfcomm, index, &info);

    logic_print_flag(prefix, ".port.found", found);
    if (found)
    {
        logic_print_number(prefix, ".port.id", info.port);
        logic_print_number(prefix, ".port.device", info.device);
        logic_print_number(prefix, ".port.frame", info.frameSize);
        logic_print_text(prefix, ".port.state", info.state < LOGIC_COUNT_OF(states) ? states[info.state] : "?");
        logic_print_number(prefix, ".port.dlci", info.dlci);
        logic_print_number(prefix, ".port.server", info.server);
        logic_print_number(prefix, ".port.credits", info.credits);
        logic_print_number(prefix, ".port.granted", info.granted);
        logic_print_flag(prefix, ".port.initiator", info.initiator);
        logic_print_flag(prefix, ".port.credit_based", info.creditBased);
    }

    return TRUE;
}

/**
 * step_session() - rfcomm_session().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <device>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_session(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG device;

    (void)prefix;
    if (!step_numbers(operands, &device, 1))
    {
        return FALSE;
    }
    result(state, "%s", rfcomm_session(state->rfcomm, device) ? "yes" : "no");

    return TRUE;
}

/**
 * step_fcs() - The FCS sent after some octets.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <hex>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_fcs(void *context, const char *prefix, const char *operands)
{
    ULONG length;
    UBYTE *data = operands != NULL ? read_octets(operands, &length) : NULL;

    (void)prefix;
    if (data == NULL)
    {
        return FALSE;
    }
    result(context, "%u", (unsigned)(RFCOMM_FCS_INITIAL - rfcomm_fcs(data, length)));
    free(data);

    return TRUE;
}

/**
 * step_ag_open() - ag_open().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <port>,<device>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_ag_open(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG numbers[2];

    (void)prefix;
    if (!step_numbers(operands, numbers, LOGIC_COUNT_OF(numbers)))
    {
        return FALSE;
    }
    result(state, "%s", ag_open(state->ag, numbers[0], numbers[1]) ? "accepted" : "refused");

    return TRUE;
}

/**
 * step_ag_data() - ag_data().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <port>:<hex>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_ag_data(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG port;
    ULONG length;
    UBYTE *data = hex_operands(operands, &port, &length);

    (void)prefix;
    if (data == NULL)
    {
        return FALSE;
    }
    ag_data(state->ag, port, data, length);
    free(data);

    return TRUE;
}

/**
 * step_ag_closed() - ag_closed().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <port>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_ag_closed(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG port;

    (void)prefix;
    if (!step_numbers(operands, &port, 1))
    {
        return FALSE;
    }
    ag_closed(state->ag, port);

    return TRUE;
}

/**
 * step_ag_port() - Print ag_port().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: <index>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_ag_port(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    static const char *const states[] = {"features", "indicators", "hf_indicators", "established"};
    struct AgPortInfo info;
    ULONG index;

    if (!step_numbers(operands, &index, 1))
    {
        return FALSE;
    }

    BOOL found = ag_port(state->ag, index, &info);

    logic_print_flag(prefix, ".ag.found", found);
    if (found)
    {
        logic_print_number(prefix, ".ag.port", info.port);
        logic_print_number(prefix, ".ag.device", info.device);
        logic_print_number(prefix, ".ag.features", info.features);
        logic_print_text(prefix, ".ag.state", info.state < LOGIC_COUNT_OF(states) ? states[info.state] : "?");
        logic_print_number(prefix, ".ag.battery", info.battery);
        logic_print_flag(prefix, ".ag.features_known", info.featuresKnown);
        logic_print_flag(prefix, ".ag.battery_known", info.batteryKnown);
    }

    return TRUE;
}

/**
 * step_record() - ag_record() into a buffer.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <server>[,<capacity>]
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_record(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG numbers[2] = {0, AG_RECORD_MAX};
    char text[NUMBERS_TEXT];

    (void)prefix;
    if (operands == NULL || strlen(operands) >= sizeof(text))
    {
        return FALSE;
    }
    strcpy(text, operands);
    if (!logic_numbers(text, numbers, strchr(text, ',') != NULL ? 2u : 1u) || numbers[1] > sizeof(state->record))
    {
        return FALSE;
    }
    memset(state->record, 0xA5, sizeof(state->record));
    state->recordLength = ag_record(state->record, numbers[1], (UBYTE)numbers[0]);
    state->recorded = TRUE;

    return TRUE;
}

/**
 * step_record_channel() - ag_record_channel().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <hex>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_record_channel(void *context, const char *prefix, const char *operands)
{
    ULONG length;
    UBYTE *data = operands != NULL ? read_octets(operands, &length) : NULL;

    (void)prefix;
    if (data == NULL)
    {
        return FALSE;
    }
    result(context, "%u", (unsigned)ag_record_channel(data, length));
    free(data);

    return TRUE;
}

/**
 * print_state() - Print the state after a step, and forget the step's calls.
 * @context: the program
 * @prefix: the step's prefix
 */
static void print_state(const void *context, const char *prefix)
{
    struct Program *state = (struct Program *)context;
    struct RfcommPortInfo info;
    char key[LOGIC_KEY_TEXT];
    char hex[RECORD_BUFFER * HEX_PER_OCTET + 1];
    ULONG ports = 0;

    while (rfcomm_port(state->rfcomm, ports, &info))
    {
        ports++;
    }
    logic_print_number(prefix, ".wait", rfcomm_wait(state->rfcomm));
    logic_print_number(prefix, ".ports", ports);
    if (state->hasResult)
    {
        logic_print_text(prefix, ".result", state->result);
    }
    for (ULONG index = 0; index < state->callCount; index++)
    {
        logic_key(key, prefix, ".call.%lu", (unsigned long)index);
        kv_str(key, state->calls[index]);
    }
    if (state->recorded)
    {
        format_hex(hex, state->record, state->recordLength);
        logic_print_number(prefix, ".record.length", state->recordLength);
        logic_print_text(prefix, ".record.hex", hex);
    }
    state->callCount = 0;
    state->hasResult = FALSE;
    state->recorded = FALSE;
}

static const struct LogicStep steps[] = {
    {"serve", step_serve},
    {"connect", step_connect},
    {"disconnect", step_disconnect},
    {"write", step_write},
    {"gone", step_gone},
    {"stop", step_stop},
    {"opened", step_opened},
    {"incoming", step_incoming},
    {"closed", step_closed},
    {"data", step_data},
    {"writable", step_writable},
    {"tick", step_tick},
    {"full", step_full},
    {"broken", step_broken},
    {"no_open", step_no_open},
    {"port", step_port},
    {"session", step_session},
    {"fcs", step_fcs},
    {"ag_open", step_ag_open},
    {"ag_data", step_ag_data},
    {"ag_closed", step_ag_closed},
    {"ag_port", step_ag_port},
    {"record", step_record},
    {"record_channel", step_record_channel},
};

static const struct LogicProgram logicProgram = {"hfp", steps, LOGIC_COUNT_OF(steps), print_state};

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
 * Return: logic_main()'s return code; KV_RC_ENVIRONMENT without a readable script or without memory.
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
    program.rfcomm = malloc(rfcomm_size());
    program.ag = malloc(ag_size());
    program.nextChannel = FIRST_CHANNEL;
    if (argc == 0 || program.rfcomm == NULL || program.ag == NULL)
    {
        kv_begin("hfp");
        kv_environment("the script cannot be read, or there is no memory");
        return kv_end(KV_RC_ENVIRONMENT);
    }
    rfcomm_init(program.rfcomm, &rfcommOps, &program, program.now);
    ag_init(program.ag, &agOps, &program);

    return logic_main(&logicProgram, &program, argc, argv);
}
