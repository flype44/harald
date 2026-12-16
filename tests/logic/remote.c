/* SPDX-License-Identifier: MPL-2.0 */
/*
 * remote.c - the logic program for the remote control (tests/README.md): the
 * remote (audio/remote.h) with a scripted platform around it, time moved by
 * hand.
 *
 *     LogicRemote @<file>       the steps, one a line, from a file
 *     LogicRemote <step>...     or as arguments
 *
 * Numbers are decimal or 0x hexadecimal; octets are hexadecimal pairs and
 * are handed to the remote in a buffer of exactly their size, so that a
 * read past them is the build's to find. Each step, then the state after it
 * as step.N.*:
 *
 *     init=<seed>                  remote_init() again, with this seed
 *     audio_up=<device>[,<initiated>[,<central>]]   remote_audio_up(), initiated and central 0 or 1 (0 default);
 *                                  step.N.result is accepted or refused
 *     release=<device>             remote_release()
 *     gone=<device>                remote_gone()
 *     stop                         remote_stop()
 *     opened=<channel>,<mtu>       remote_channel_opened()
 *     incoming=<device>,<psm>,<channel>,<mtu>   remote_channel_incoming()
 *     closed=<channel>             remote_channel_closed()
 *     data=<channel>:<hex>         remote_channel_data(); no octets for an empty packet
 *     writable=<channel>           remote_channel_writable()
 *     set_volume=<device>,<volume> remote_set_volume(); step.N.result is accepted or refused
 *     playback=<status>            remote_playback()
 *     tick=<ms>                    move the time on and remote_time()
 *     full=<n>                     the platform's send has no room for the next n packets
 *     broken=<n>                   the platform's send refuses the next n packets for good
 *     no_open=<n>                  the platform cannot open the next n channels
 *     device=<index>               remote_device() as step.N.device.*
 *     record=<kind>[,<capacity>]   remote_record_target() (0) or remote_record_controller() (1) into a buffer of
 *                                  capacity octets (REMOTE_RECORD_MAX by default); step.N.record.length and, as
 *                                  hexadecimal, step.N.record.hex
 *
 * After each step: wait (remote_wait()), devices (how many the remote serves),
 * and what the remote called in the step, in order, as call.K:
 *
 *     open <device> <psm> <security> <channel>     the channel the platform gave, 0 for none
 *     close <channel>
 *     send <channel> <hex>         "full" or "broken" for a send the platform refused
 *     notify <device> ready|ended|failed
 *     button <device> <operation> down|up
 *     volume <device> <volume>
 *     absolute <device> yes|no
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <emu68test/kv.h>
#include <emu68test/logic.h>

#include "audio/remote.h"

#define CALLS_MAX 200u          /* the remote's calls kept for one step */
#define CALL_TEXT 200u          /* one call as text */
#define SEND_SHOWN 80u          /* octets of a sent packet that are printed */
#define HEX_PER_OCTET 2u        /* hexadecimal digits in an octet */
#define HEX_BASE 16u            /* the value no hexadecimal digit has */
#define NIBBLE_BITS 4u          /* bits in a hexadecimal digit */
#define LETTER_DIGIT_BASE 10u   /* the value of the digit 'a' */
#define FIRST_CHANNEL 100u      /* the first channel the platform gives the remote */
#define NUMBERS_TEXT 64u        /* the numbers before a step's ':' */
#define SCRIPT_STEPS_MAX 2048   /* steps in a script file */
#define SEED 0x12345678u        /* the seed the program starts with */
#define RECORD_BUFFER 256u      /* the largest buffer a record step has */
#define RECORD_KIND_CONTROLLER 1u /* the record step's kind for the controller record */

/* The program's state. */
struct Program
{
    struct Remote *remote;               /* the remote under test */
    ULONG now;                           /* the time */
    ULONG nextChannel;                   /* the next channel open() gives */
    ULONG full;                          /* packets send() still has no room for */
    ULONG broken;                        /* packets send() still refuses for good */
    ULONG noOpen;                        /* channels open() still cannot open */
    ULONG callCount;                     /* the calls of this step */
    const char *result;                  /* what the step's call returned, NULL for none */
    UBYTE record[RECORD_BUFFER];         /* the record the last record step made */
    ULONG recordLength;                  /* its length */
    BOOL  recorded;                      /* a record step ran in this step */
    char  calls[CALLS_MAX][CALL_TEXT];   /* the calls, as text */
};

static struct Program program;

static void record(struct Program *state, const char *format, ...) __attribute__((format(printf, 2, 3)));

/**
 * record() - Keep one of the remote's calls for the step's state.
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
 * platform_open() - struct RemoteOps.open: open a channel.
 * @context: the program
 * @device: the device
 * @psm: the PSM
 * @security: what the channel needs
 *
 * Return: the channel; REMOTE_CHANNEL_NONE while the script says the platform cannot open one.
 */
static ULONG platform_open(APTR context, ULONG device, UWORD psm, UBYTE security)
{
    struct Program *state = context;
    ULONG channel = REMOTE_CHANNEL_NONE;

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
 * platform_close() - struct RemoteOps.close: close a channel.
 * @context: the program
 * @channel: the channel
 */
static void platform_close(APTR context, ULONG channel)
{
    record(context, "close %lu", (unsigned long)channel);
}

/**
 * platform_send() - struct RemoteOps.send: send a packet.
 * @context: the program
 * @channel: the channel
 * @data: the packet
 * @length: its length in octets
 *
 * Return: an enum RemoteSend, as the script says.
 */
static UBYTE platform_send(APTR context, ULONG channel, const UBYTE *data, ULONG length)
{
    struct Program *state = context;
    char hex[SEND_SHOWN * HEX_PER_OCTET + 1];
    const char *kind = "send";
    UBYTE result = REMOTE_SEND_DONE;

    format_hex(hex, data, length < SEND_SHOWN ? length : SEND_SHOWN);
    if (state->full > 0)
    {
        state->full--;
        kind = "full";
        result = REMOTE_SEND_FULL;
    }
    else if (state->broken > 0)
    {
        state->broken--;
        kind = "broken";
        result = REMOTE_SEND_FAILED;
    }
    record(state, "%s %lu %s", kind, (unsigned long)channel, hex);

    return result;
}

/**
 * platform_notify() - struct RemoteOps.notify: something happened to a device's channel.
 * @context: the program
 * @device: the device
 * @notice: an enum RemoteNotice
 */
static void platform_notify(APTR context, ULONG device, UBYTE notice)
{
    static const char *const names[] = {"ready", "ended", "failed"};

    record(context, "notify %lu %s", (unsigned long)device, notice < LOGIC_COUNT_OF(names) ? names[notice] : "?");
}

/**
 * platform_button() - struct RemoteOps.button: a button went down or up.
 * @context: the program
 * @device: the device
 * @operation: the operation ID
 * @down: down, not up
 */
static void platform_button(APTR context, ULONG device, UBYTE operation, BOOL down)
{
    record(context, "button %lu %u %s", (unsigned long)device, operation, down ? "down" : "up");
}

/**
 * platform_volume() - struct RemoteOps.volume: the device's volume is this.
 * @context: the program
 * @device: the device
 * @volume: the volume
 */
static void platform_volume(APTR context, ULONG device, UBYTE volume)
{
    record(context, "volume %lu %u", (unsigned long)device, volume);
}

/**
 * platform_absolute() - struct RemoteOps.absolute: whether the device's volume is the remote's to set.
 * @context: the program
 * @device: the device
 * @supported: it is
 */
static void platform_absolute(APTR context, ULONG device, BOOL supported)
{
    record(context, "absolute %lu %s", (unsigned long)device, supported ? "yes" : "no");
}

static const struct RemoteOps platformOps = {
    platform_open, platform_close, platform_send, platform_notify, platform_button, platform_volume, platform_absolute,
};

/**
 * step_init() - remote_init() again.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <seed>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_init(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG seed;

    (void)prefix;
    if (!logic_numbers(operands, &seed, 1))
    {
        return FALSE;
    }
    remote_init(state->remote, &platformOps, state, state->now, seed);

    return TRUE;
}

/**
 * step_audio_up() - remote_audio_up().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <device>[,<initiated>[,<central>]]
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_audio_up(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG numbers[3] = {0, 0, 0};
    char text[NUMBERS_TEXT];
    ULONG count = 1;

    (void)prefix;
    if (operands == NULL || strlen(operands) >= sizeof(text))
    {
        return FALSE;
    }
    strcpy(text, operands);
    for (const char *comma = strchr(text, ','); comma != NULL; comma = strchr(comma + 1, ','))
    {
        count++;
    }
    if (count > LOGIC_COUNT_OF(numbers) || !logic_numbers(text, numbers, count))
    {
        return FALSE;
    }
    state->result = remote_audio_up(state->remote, numbers[0], (BOOL)(numbers[1] != 0), (BOOL)(numbers[2] != 0))
                        ? "accepted"
                        : "refused";

    return TRUE;
}

/**
 * step_device_call() - Run a step of one device or channel number.
 * @operands: <device> or <channel>
 * @call: the remote's function
 * @remote: the remote
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_device_call(const char *operands, void (*call)(struct Remote *, ULONG), struct Remote *remote)
{
    ULONG device;

    if (!logic_numbers(operands, &device, 1))
    {
        return FALSE;
    }
    call(remote, device);

    return TRUE;
}

/**
 * step_release() - remote_release().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <device>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_release(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return step_device_call(operands, remote_release, ((struct Program *)context)->remote);
}

/**
 * step_gone() - remote_gone().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <device>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_gone(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return step_device_call(operands, remote_gone, ((struct Program *)context)->remote);
}

/**
 * step_stop() - remote_stop().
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
    remote_stop(((struct Program *)context)->remote);

    return TRUE;
}

/**
 * step_opened() - remote_channel_opened().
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
    if (!logic_numbers(operands, numbers, LOGIC_COUNT_OF(numbers)))
    {
        return FALSE;
    }
    remote_channel_opened(state->remote, numbers[0], numbers[1]);

    return TRUE;
}

/**
 * step_incoming() - remote_channel_incoming().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <device>,<psm>,<channel>,<mtu>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_incoming(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG numbers[4];

    (void)prefix;
    if (!logic_numbers(operands, numbers, LOGIC_COUNT_OF(numbers)))
    {
        return FALSE;
    }
    remote_channel_incoming(state->remote, numbers[0], (UWORD)numbers[1], numbers[2], numbers[3]);

    return TRUE;
}

/**
 * step_closed() - remote_channel_closed().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <channel>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_closed(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return step_device_call(operands, remote_channel_closed, ((struct Program *)context)->remote);
}

/**
 * step_writable() - remote_channel_writable().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <channel>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_writable(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return step_device_call(operands, remote_channel_writable, ((struct Program *)context)->remote);
}

/**
 * step_data() - remote_channel_data().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <channel>:<hex>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_data(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    const char *hex;
    ULONG channel;
    ULONG length;
    UBYTE *packet;

    (void)prefix;
    if (!split_operands(operands, &channel, 1, &hex) || hex == NULL)
    {
        return FALSE;
    }
    packet = read_octets(hex, &length);
    if (packet == NULL)
    {
        return FALSE;
    }
    remote_channel_data(state->remote, channel, packet, length);
    free(packet);

    return TRUE;
}

/**
 * step_set_volume() - remote_set_volume().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <device>,<volume>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_set_volume(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG numbers[2];

    (void)prefix;
    if (!logic_numbers(operands, numbers, LOGIC_COUNT_OF(numbers)))
    {
        return FALSE;
    }
    state->result = remote_set_volume(state->remote, numbers[0], (UBYTE)numbers[1]) ? "accepted" : "refused";

    return TRUE;
}

/**
 * step_playback() - remote_playback().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <status>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_playback(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG status;

    (void)prefix;
    if (!logic_numbers(operands, &status, 1))
    {
        return FALSE;
    }
    remote_playback(state->remote, (UBYTE)status);

    return TRUE;
}

/**
 * step_tick() - Move the time on and tell the remote.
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
    if (!logic_numbers(operands, &delay, 1))
    {
        return FALSE;
    }
    state->now += delay;
    remote_time(state->remote, state->now);

    return TRUE;
}

/**
 * step_full() - The platform's send has no room for the next packets.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <n>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_full(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return logic_numbers(operands, &((struct Program *)context)->full, 1);
}

/**
 * step_broken() - The platform's send refuses the next packets for good.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <n>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_broken(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return logic_numbers(operands, &((struct Program *)context)->broken, 1);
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

    return logic_numbers(operands, &((struct Program *)context)->noOpen, 1);
}

/**
 * step_device() - Print remote_device().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: <index>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_device(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    static const char *const states[] = {"waiting", "opening", "open"};
    static const char *const volumes[] = {"idle", "trying", "active", "unsupported"};
    struct RemoteDeviceInfo info;
    ULONG index;
    BOOL found;

    if (!logic_numbers(operands, &index, 1))
    {
        return FALSE;
    }
    found = remote_device(state->remote, index, &info);
    logic_print_flag(prefix, ".device.found", found);
    if (found)
    {
        logic_print_number(prefix, ".device.id", info.device);
        logic_print_number(prefix, ".device.channel", info.channel);
        logic_print_number(prefix, ".device.mtu", info.mtu);
        logic_print_text(prefix, ".device.state", info.state < LOGIC_COUNT_OF(states) ? states[info.state] : "?");
        logic_print_text(prefix, ".device.volume", info.volume < LOGIC_COUNT_OF(volumes) ? volumes[info.volume] : "?");
        logic_print_number(prefix, ".device.level", info.level);
        logic_print_number(prefix, ".device.held", info.held);
    }

    return TRUE;
}

/**
 * step_record() - Make a service record into a buffer.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <kind>[,<capacity>]
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_record(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG numbers[2] = {0, REMOTE_RECORD_MAX};
    char text[NUMBERS_TEXT];
    ULONG count = 1;

    (void)prefix;
    if (operands == NULL || strlen(operands) >= sizeof(text))
    {
        return FALSE;
    }
    strcpy(text, operands);
    if (strchr(text, ',') != NULL)
    {
        count = 2;
    }
    if (!logic_numbers(text, numbers, count) || numbers[1] > sizeof(state->record))
    {
        return FALSE;
    }
    memset(state->record, 0xA5, sizeof(state->record));
    state->recordLength = numbers[0] == RECORD_KIND_CONTROLLER
                              ? remote_record_controller(state->record, numbers[1])
                              : remote_record_target(state->record, numbers[1]);
    state->recorded = TRUE;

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
    struct RemoteDeviceInfo info;
    char key[LOGIC_KEY_TEXT];
    char hex[RECORD_BUFFER * HEX_PER_OCTET + 1];
    ULONG devices = 0;

    while (remote_device(state->remote, devices, &info))
    {
        devices++;
    }
    logic_print_number(prefix, ".wait", remote_wait(state->remote));
    logic_print_number(prefix, ".devices", devices);
    if (state->result != NULL)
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
    state->result = NULL;
    state->recorded = FALSE;
}

static const struct LogicStep steps[] = {
    {"init", step_init},
    {"audio_up", step_audio_up},
    {"release", step_release},
    {"gone", step_gone},
    {"stop", step_stop},
    {"opened", step_opened},
    {"incoming", step_incoming},
    {"closed", step_closed},
    {"data", step_data},
    {"writable", step_writable},
    {"set_volume", step_set_volume},
    {"playback", step_playback},
    {"tick", step_tick},
    {"full", step_full},
    {"broken", step_broken},
    {"no_open", step_no_open},
    {"device", step_device},
    {"record", step_record},
};

static const struct LogicProgram logicProgram = {"remote", steps, LOGIC_COUNT_OF(steps), print_state};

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
    program.remote = malloc(remote_size());
    program.nextChannel = FIRST_CHANNEL;
    if (argc == 0 || program.remote == NULL)
    {
        kv_begin("remote");
        kv_environment("the script cannot be read, or there is no memory");
        return kv_end(KV_RC_ENVIRONMENT);
    }
    remote_init(program.remote, &platformOps, &program, program.now, SEED);

    return logic_main(&logicProgram, &program, argc, argv);
}
