/* SPDX-License-Identifier: MPL-2.0 */
/*
 * audiocx.c - the logic program for what the audio service tells programs, and for HaraldAudioCX's
 * portable part (tests/README.md): the subscribers of audio/notify.c, the battery reading's schedule
 * of audio/battery.c and the players of audiocx/players.c, each step one call.
 *
 *     LogicAudioCx @<file>     the steps, one a line, from a file
 *     LogicAudioCx <step>...   or as arguments
 *
 * Numbers are decimal, or hexadecimal after 0x. Texts go in and out in hexadecimal.
 *
 *     subscribe=<key>,<events>         notify_subscribe(), as .index
 *     unsubscribe=<key>                notify_unsubscribe(), as .known
 *     changed=<events>                 notify_changed()
 *     button=<operation>,<down>        notify_button(), told as the event BUTTON_EVENT
 *     returned=<subscriber>,<slot>     notify_returned()
 *
 *     device=<device>                  battery_device()
 *     channel=<server>                 battery_channel()
 *     established=<device>             battery_established()
 *     level=<device>,<percent>,<source> battery_level()
 *     closed=<device>                  battery_closed()
 *     refresh=0                        battery_refresh()
 *     interval=<milliseconds>          battery_interval()
 *     time=<milliseconds>              battery_time()
 *     refuse=<query>,<connect>         whether the ops refuse from now on (1) or take (0)
 *
 *     defaults=0                       players_defaults()
 *     parse=<text>                     players_parse(), as .count
 *     write=<size>                     players_write() into exactly that room, as .length and the text
 *                                      in hexadecimal, .hex.pieces pieces .hex.<n>
 *     find=<name>                      players_find(), as .index
 *     command=<operation>              players_command(), as .command
 *     text=<player>,<operation>        players_text(), as .known and .text
 *     action=<player>,<command>        players_action(), as .known and .text
 *     signal=<level>                   view_signal_percent(), as .bar
 *     volume=<volume>                  view_volume_percent(), as .bar
 *     percent=<percent>                view_volume_from_percent(), as .volume
 *
 * After every step: what the parts called during it, as .calls and .call.<n> (send <subscriber>
 * <slot> <events> <button> <down>; query <device>; connect <device> <server>; disconnect <device>),
 * then .out and .wanted of the subscribers, .state, .wait, .reading, .told, .percent, .source and
 * .server of the battery, and .players with .player.<n> (name, port and the seven commands).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <emu68test/kv.h>
#include <emu68test/logic.h>

#include "audio/battery.h"
#include "audio/notify.h"
#include "audiocx/players.h"
#include "audiocx/view.h"

#define TEXT_MAX 1200u          /* octets of a text a step gives or gets */
#define HEX_PER_OCTET 2u        /* hexadecimal digits in an octet */
#define HEX_BASE 16u            /* a hexadecimal digit's values */
#define NIBBLE_BITS 4u          /* bits in a hexadecimal digit */
#define HEX_PIECE 64u           /* octets of a text printed as one fact */
#define LETTER_DIGIT_BASE 10u   /* the value of the digit 'a' */
#define SCRIPT_STEPS_MAX 256    /* steps in a script file */
#define CALLS_MAX 32u           /* calls of the parts kept a step */
#define CALL_TEXT 64u           /* a call as text */
#define NAME_TEXT 32u           /* a fact's name */
#define OPERANDS_MAX 3u         /* the numbers a step takes at most */
#define BUTTON_EVENT 0x08u      /* the event buttons are told as: AUDIO_LINK_EVENT_BUTTON's value */
#define CLOSING_EVENT 0x40u     /* the event that ends every subscription: AUDIO_LINK_EVENT_CLOSING's value */

/* What the program works with. */
struct Bench
{
    struct Notify  notify;                      /* the subscribers */
    struct Battery battery;                     /* the battery reading's schedule */
    struct Players players;                     /* the players */
    BOOL           refuseQuery;                 /* ops.query refuses */
    BOOL           refuseConnect;               /* ops.connect refuses */
    ULONG          calls;                       /* calls kept this step */
    char           call[CALLS_MAX][CALL_TEXT];  /* the calls, as text */
};

/**
 * bench_call() - Keep a call of a part as text.
 * @bench: the program
 * @text: the call
 */
static void bench_call(struct Bench *bench, const char *text)
{
    if (bench->calls < CALLS_MAX)
    {
        snprintf(bench->call[bench->calls], CALL_TEXT, "%s", text);
        bench->calls++;
    }
}

/**
 * op_send() - struct NotifyOps.send: kept.
 * @context: the program
 * @subscriber: the subscriber
 * @slot: its message
 * @events: what changed
 * @button: the button
 * @down: whether it went down
 */
static void op_send(APTR context, ULONG subscriber, ULONG slot, ULONG events, UBYTE button, BOOL down)
{
    char text[CALL_TEXT];

    snprintf(text, sizeof(text), "send %lu %lu %lu %u %u", (unsigned long)subscriber, (unsigned long)slot,
             (unsigned long)events, (unsigned)button, down ? 1u : 0u);
    bench_call(context, text);
}

/**
 * op_query() - struct BatteryOps.query: kept; refused when the test said so.
 * @context: the program
 * @device: the device
 *
 * Return: FALSE when refusing.
 */
static BOOL op_query(APTR context, ULONG device)
{
    struct Bench *bench = context;
    char text[CALL_TEXT];

    snprintf(text, sizeof(text), "query %lu", (unsigned long)device);
    bench_call(bench, text);

    return (BOOL)!bench->refuseQuery;
}

/**
 * op_connect() - struct BatteryOps.connect: kept; refused when the test said so.
 * @context: the program
 * @device: the device
 * @server: its server channel
 *
 * Return: FALSE when refusing.
 */
static BOOL op_connect(APTR context, ULONG device, UBYTE server)
{
    struct Bench *bench = context;
    char text[CALL_TEXT];

    snprintf(text, sizeof(text), "connect %lu %u", (unsigned long)device, (unsigned)server);
    bench_call(bench, text);

    return (BOOL)!bench->refuseConnect;
}

/**
 * op_disconnect() - struct BatteryOps.disconnect: kept.
 * @context: the program
 * @device: the device
 */
static void op_disconnect(APTR context, ULONG device)
{
    char text[CALL_TEXT];

    snprintf(text, sizeof(text), "disconnect %lu", (unsigned long)device);
    bench_call(context, text);
}

static const struct NotifyOps notifyOps = {op_send};
static const struct BatteryOps batteryOps = {op_query, op_connect, op_disconnect};

/**
 * take_numbers() - Take a step's numbers, parted by commas.
 * @operands: the step's operands
 * @values: where they go
 * @count: how many there must be
 *
 * Return: FALSE for another count, or for something that is no number.
 */
static BOOL take_numbers(const char *operands, ULONG *values, ULONG count)
{
    const char *cursor = operands;

    for (ULONG index = 0; index < count; index++)
    {
        char *end;

        values[index] = (ULONG)strtoul(cursor, &end, 0);
        if (end == cursor || *end != (index + 1u < count ? ',' : '\0'))
        {
            return FALSE;
        }
        cursor = end + 1;
    }

    return TRUE;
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

    return HEX_BASE;
}

/**
 * take_hex() - Take a text given in hexadecimal.
 * @operands: the hexadecimal digits
 * @text: where the text goes, with a NUL after it
 * @size: the room there
 *
 * Return: the text's length, or -1 for digits that do not pair or do not fit.
 */
static LONG take_hex(const char *operands, char *text, ULONG size)
{
    ULONG count = 0;

    while (operands[0] != '\0')
    {
        if (hex_value(operands[0]) == HEX_BASE || hex_value(operands[1]) == HEX_BASE || count + 1u >= size)
        {
            return -1;
        }
        text[count++] = (char)((hex_value(operands[0]) << NIBBLE_BITS) | hex_value(operands[1]));
        operands += HEX_PER_OCTET;
    }
    text[count] = '\0';

    return (LONG)count;
}

/**
 * print_hex() - Print a text in hexadecimal, in pieces of HEX_PIECE octets: <name>.pieces and <name>.<n>.
 * @prefix: the step's prefix
 * @name: the fact's name, from its dot
 * @text: the text
 * @length: its length
 */
static void print_hex(const char *prefix, const char *name, const char *text, ULONG length)
{
    char key[NAME_TEXT];
    ULONG pieces = (length + HEX_PIECE - 1u) / HEX_PIECE;

    snprintf(key, sizeof(key), "%s.pieces", name);
    logic_print_number(prefix, key, pieces);
    for (ULONG piece = 0; piece < pieces; piece++)
    {
        char hex[HEX_PIECE * HEX_PER_OCTET + 1u];
        ULONG start = piece * HEX_PIECE;

        hex[0] = '\0';
        for (ULONG index = 0; index < HEX_PIECE && start + index < length; index++)
        {
            sprintf(hex + index * HEX_PER_OCTET, "%02x", (unsigned)(UBYTE)text[start + index]);
        }
        snprintf(key, sizeof(key), "%s.%lu", name, (unsigned long)piece);
        logic_print_text(prefix, key, hex);
    }
}

/**
 * step_subscribe() - notify_subscribe().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the key and the events
 *
 * Return: FALSE for anything but two numbers.
 */
static BOOL step_subscribe(void *context, const char *prefix, const char *operands)
{
    struct Bench *bench = context;
    ULONG values[OPERANDS_MAX];

    if (!take_numbers(operands, values, 2))
    {
        return FALSE;
    }
    logic_print_number(prefix, ".index", notify_subscribe(&bench->notify, values[0], values[1]));

    return TRUE;
}

/**
 * step_unsubscribe() - notify_unsubscribe().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the key
 *
 * Return: FALSE for anything but one number.
 */
static BOOL step_unsubscribe(void *context, const char *prefix, const char *operands)
{
    struct Bench *bench = context;
    ULONG values[OPERANDS_MAX];

    if (!take_numbers(operands, values, 1))
    {
        return FALSE;
    }
    logic_print_flag(prefix, ".known", notify_unsubscribe(&bench->notify, values[0]));

    return TRUE;
}

/**
 * step_changed() - notify_changed().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: the events
 *
 * Return: FALSE for anything but one number.
 */
static BOOL step_changed(void *context, const char *prefix, const char *operands)
{
    struct Bench *bench = context;
    ULONG values[OPERANDS_MAX];

    (void)prefix;
    if (!take_numbers(operands, values, 1))
    {
        return FALSE;
    }
    notify_changed(&bench->notify, values[0]);

    return TRUE;
}

/**
 * step_button() - notify_button().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: the operation and whether it went down
 *
 * Return: FALSE for anything but two numbers.
 */
static BOOL step_button(void *context, const char *prefix, const char *operands)
{
    struct Bench *bench = context;
    ULONG values[OPERANDS_MAX];

    (void)prefix;
    if (!take_numbers(operands, values, 2))
    {
        return FALSE;
    }
    notify_button(&bench->notify, (UBYTE)values[0], (BOOL)(values[1] != 0), BUTTON_EVENT);

    return TRUE;
}

/**
 * step_returned() - notify_returned().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: the subscriber and the message's slot
 *
 * Return: FALSE for anything but two numbers.
 */
static BOOL step_returned(void *context, const char *prefix, const char *operands)
{
    struct Bench *bench = context;
    ULONG values[OPERANDS_MAX];

    (void)prefix;
    if (!take_numbers(operands, values, 2))
    {
        return FALSE;
    }
    notify_returned(&bench->notify, values[0], values[1]);

    return TRUE;
}

/**
 * step_battery() - The battery's calls that take numbers: which one is the step's name, read from the prefix's tail.
 * @context: the program
 * @call: which: 'd'evice, 'c'hannel, 'e'stablished, c'l'osed, 'r'efresh, 'i'nterval, 't'ime
 * @operands: the number
 *
 * Return: FALSE for anything but one number.
 */
static BOOL step_battery(void *context, char call, const char *operands)
{
    struct Bench *bench = context;
    ULONG values[OPERANDS_MAX];

    if (!take_numbers(operands, values, 1))
    {
        return FALSE;
    }
    switch (call)
    {
    case 'd':
        battery_device(&bench->battery, values[0]);
        break;
    case 'c':
        battery_channel(&bench->battery, (UBYTE)values[0]);
        break;
    case 'e':
        battery_established(&bench->battery, values[0]);
        break;
    case 'l':
        battery_closed(&bench->battery, values[0]);
        break;
    case 'r':
        battery_refresh(&bench->battery);
        break;
    case 'i':
        battery_interval(&bench->battery, values[0]);
        break;
    default:
        battery_time(&bench->battery, values[0]);
        break;
    }

    return TRUE;
}

/**
 * step_device() - battery_device().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: the device
 *
 * Return: FALSE for anything but one number.
 */
static BOOL step_device(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return step_battery(context, 'd', operands);
}

/**
 * step_channel() - battery_channel().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: the server channel
 *
 * Return: FALSE for anything but one number.
 */
static BOOL step_channel(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return step_battery(context, 'c', operands);
}

/**
 * step_established() - battery_established().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: the device
 *
 * Return: FALSE for anything but one number.
 */
static BOOL step_established(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return step_battery(context, 'e', operands);
}

/**
 * step_closed() - battery_closed().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: the device
 *
 * Return: FALSE for anything but one number.
 */
static BOOL step_closed(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return step_battery(context, 'l', operands);
}

/**
 * step_refresh() - battery_refresh().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: 0
 *
 * Return: FALSE for anything but one number.
 */
static BOOL step_refresh(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return step_battery(context, 'r', operands);
}

/**
 * step_interval() - battery_interval().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: the milliseconds
 *
 * Return: FALSE for anything but one number.
 */
static BOOL step_interval(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return step_battery(context, 'i', operands);
}

/**
 * step_time() - battery_time().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: the time in milliseconds
 *
 * Return: FALSE for anything but one number.
 */
static BOOL step_time(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return step_battery(context, 't', operands);
}

/**
 * step_level() - battery_level().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: the device, the level and who told it
 *
 * Return: FALSE for anything but three numbers.
 */
static BOOL step_level(void *context, const char *prefix, const char *operands)
{
    struct Bench *bench = context;
    ULONG values[OPERANDS_MAX];

    (void)prefix;
    if (!take_numbers(operands, values, OPERANDS_MAX))
    {
        return FALSE;
    }
    battery_level(&bench->battery, values[0], (UBYTE)values[1], (UBYTE)values[2]);

    return TRUE;
}

/**
 * step_refuse() - Say whether the battery's ops refuse from now on.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: 1 or 0 for the query, then for the connection
 *
 * Return: FALSE for anything but two numbers.
 */
static BOOL step_refuse(void *context, const char *prefix, const char *operands)
{
    struct Bench *bench = context;
    ULONG values[OPERANDS_MAX];

    (void)prefix;
    if (!take_numbers(operands, values, 2))
    {
        return FALSE;
    }
    bench->refuseQuery = (BOOL)(values[0] != 0);
    bench->refuseConnect = (BOOL)(values[1] != 0);

    return TRUE;
}

/**
 * step_defaults() - players_defaults().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: unused
 *
 * Return: TRUE.
 */
static BOOL step_defaults(void *context, const char *prefix, const char *operands)
{
    struct Bench *bench = context;

    (void)prefix;
    (void)operands;
    players_defaults(&bench->players);

    return TRUE;
}

/**
 * step_parse() - players_parse().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the file's text, in hexadecimal
 *
 * Return: FALSE for a text that does not read.
 */
static BOOL step_parse(void *context, const char *prefix, const char *operands)
{
    static char text[TEXT_MAX];
    struct Bench *bench = context;
    LONG length = take_hex(operands, text, sizeof(text));

    if (length < 0)
    {
        return FALSE;
    }
    logic_print_number(prefix, ".count", players_parse(&bench->players, text, (ULONG)length));

    return TRUE;
}

/**
 * step_write() - players_write() into a room of exactly the size given.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the size
 *
 * Return: FALSE for anything but one number that fits.
 */
static BOOL step_write(void *context, const char *prefix, const char *operands)
{
    struct Bench *bench = context;
    ULONG values[OPERANDS_MAX];

    if (!take_numbers(operands, values, 1) || values[0] == 0 || values[0] > TEXT_MAX)
    {
        return FALSE;
    }

    char *text = malloc(values[0]);
    ULONG length;

    if (text == NULL)
    {
        return FALSE;
    }
    text[0] = '\0';
    length = players_write(&bench->players, text, values[0]);
    logic_print_number(prefix, ".length", length);
    print_hex(prefix, ".hex", text, length);
    free(text);

    return TRUE;
}

/**
 * step_find() - players_find().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the name, in hexadecimal
 *
 * Return: FALSE for a name that does not read.
 */
static BOOL step_find(void *context, const char *prefix, const char *operands)
{
    struct Bench *bench = context;
    char name[CALL_TEXT];

    if (take_hex(operands, name, sizeof(name)) < 0)
    {
        return FALSE;
    }
    logic_print_number(prefix, ".index", players_find(&bench->players, name));

    return TRUE;
}

/**
 * step_command() - players_command().
 * @context: unused
 * @prefix: the step's prefix
 * @operands: the operation
 *
 * Return: FALSE for anything but one number.
 */
static BOOL step_command(void *context, const char *prefix, const char *operands)
{
    ULONG values[OPERANDS_MAX];

    (void)context;
    if (!take_numbers(operands, values, 1))
    {
        return FALSE;
    }
    logic_print_number(prefix, ".command", players_command((UBYTE)values[0]));

    return TRUE;
}

/**
 * step_text() - players_text().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the player's number and the operation
 *
 * Return: FALSE for anything but two numbers, the first a player's.
 */
static BOOL step_text(void *context, const char *prefix, const char *operands)
{
    struct Bench *bench = context;
    ULONG values[OPERANDS_MAX];

    if (!take_numbers(operands, values, 2) || values[0] >= bench->players.count)
    {
        return FALSE;
    }

    const char *text = players_text(&bench->players.entries[values[0]], (UBYTE)values[1]);

    logic_print_flag(prefix, ".known", (BOOL)(text != NULL));
    logic_print_text(prefix, ".text", text != NULL ? text : "");

    return TRUE;
}

/**
 * step_action() - players_action().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the player's number and the command
 *
 * Return: FALSE for anything but two numbers, the first a player's.
 */
static BOOL step_action(void *context, const char *prefix, const char *operands)
{
    struct Bench *bench = context;
    ULONG values[OPERANDS_MAX];

    if (!take_numbers(operands, values, 2) || values[0] >= bench->players.count)
    {
        return FALSE;
    }

    const char *text = players_action(&bench->players.entries[values[0]], (UBYTE)values[1]);

    logic_print_flag(prefix, ".known", (BOOL)(text != NULL));
    logic_print_text(prefix, ".text", text != NULL ? text : "");

    return TRUE;
}

/**
 * print_players() - Print the players.
 * @bench: the program
 * @prefix: the step's prefix
 */
static void print_players(const struct Bench *bench, const char *prefix)
{
    logic_print_number(prefix, ".players", bench->players.count);
    for (ULONG index = 0; index < bench->players.count; index++)
    {
        const struct PlayersEntry *entry = &bench->players.entries[index];
        char name[NAME_TEXT];
        char text[LOGIC_VALUE_TEXT];

        snprintf(name, sizeof(name), ".player.%lu", (unsigned long)index);
        snprintf(text, sizeof(text), "%s %s %s|%s|%s|%s|%s|%s|%s", entry->name, entry->port,
                 entry->commands[PLAYERS_PLAY], entry->commands[PLAYERS_PAUSE], entry->commands[PLAYERS_STOP],
                 entry->commands[PLAYERS_NEXT], entry->commands[PLAYERS_PREVIOUS], entry->commands[PLAYERS_TOGGLE],
                 entry->commands[PLAYERS_MUTE]);
        logic_print_text(prefix, name, text);
    }
}

/**
 * print_state() - Print the state after a step, and forget the step's calls.
 * @context: the program
 * @prefix: the step's prefix
 */
static void print_state(const void *context, const char *prefix)
{
    struct Bench *bench = (struct Bench *)context;

    logic_print_number(prefix, ".calls", bench->calls);
    for (ULONG index = 0; index < bench->calls; index++)
    {
        char name[NAME_TEXT];

        snprintf(name, sizeof(name), ".call.%lu", (unsigned long)index);
        logic_print_text(prefix, name, bench->call[index]);
    }
    bench->calls = 0;
    logic_print_number(prefix, ".out", notify_out(&bench->notify));
    logic_print_number(prefix, ".wanted", notify_wanted(&bench->notify));
    logic_print_number(prefix, ".state", bench->battery.state);
    logic_print_number(prefix, ".wait", battery_wait(&bench->battery));
    logic_print_flag(prefix, ".reading", battery_reading(&bench->battery));
    logic_print_flag(prefix, ".told", bench->battery.known);
    logic_print_number(prefix, ".percent", bench->battery.percent);
    logic_print_number(prefix, ".source", bench->battery.source);
    logic_print_number(prefix, ".server", bench->battery.server);
    print_players(bench, prefix);
}

/**
 * step_signal() - view_signal_percent().
 * @context: unused
 * @prefix: the step's prefix
 * @operands: the level
 *
 * Return: FALSE for anything but one number.
 */
static BOOL step_signal(void *context, const char *prefix, const char *operands)
{
    ULONG values[OPERANDS_MAX];

    (void)context;
    if (!take_numbers(operands, values, 1))
    {
        return FALSE;
    }
    logic_print_number(prefix, ".bar", view_signal_percent(values[0]));

    return TRUE;
}

/**
 * step_volume() - view_volume_percent().
 * @context: unused
 * @prefix: the step's prefix
 * @operands: the volume
 *
 * Return: FALSE for anything but one number.
 */
static BOOL step_volume(void *context, const char *prefix, const char *operands)
{
    ULONG values[OPERANDS_MAX];

    (void)context;
    if (!take_numbers(operands, values, 1))
    {
        return FALSE;
    }
    logic_print_number(prefix, ".bar", view_volume_percent(values[0]));

    return TRUE;
}

/**
 * step_percent() - view_volume_from_percent().
 * @context: unused
 * @prefix: the step's prefix
 * @operands: the percentage
 *
 * Return: FALSE for anything but one number.
 */
static BOOL step_percent(void *context, const char *prefix, const char *operands)
{
    ULONG values[OPERANDS_MAX];

    (void)context;
    if (!take_numbers(operands, values, 1))
    {
        return FALSE;
    }
    logic_print_number(prefix, ".volume", view_volume_from_percent(values[0]));

    return TRUE;
}

static const struct LogicStep steps[] = {
    {"subscribe", step_subscribe}, {"unsubscribe", step_unsubscribe}, {"changed", step_changed},
    {"button", step_button},       {"returned", step_returned},       {"device", step_device},
    {"channel", step_channel},     {"established", step_established}, {"level", step_level},
    {"closed", step_closed},       {"refresh", step_refresh},         {"interval", step_interval},
    {"time", step_time},           {"refuse", step_refuse},           {"defaults", step_defaults},
    {"parse", step_parse},         {"write", step_write},             {"find", step_find},
    {"command", step_command},     {"text", step_text},
    {"action", step_action},       {"signal", step_signal},           {"volume", step_volume},
    {"percent", step_percent},
};

static const struct LogicProgram logicProgram = {"audiocx", steps, LOGIC_COUNT_OF(steps), print_state};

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
    static struct Bench bench;

    notify_init(&bench.notify, &notifyOps, &bench, CLOSING_EVENT);
    battery_init(&bench.battery, &batteryOps, &bench, 0);
    if (argc == 2 && argv[1][0] == '@')
    {
        script[0] = argv[0];
        argc = read_script(argv[1] + 1, script, SCRIPT_STEPS_MAX);
        argv = script;
    }
    if (argc == 0)
    {
        kv_begin("audiocx");
        kv_environment("the script cannot be read");
        return kv_end(KV_RC_ENVIRONMENT);
    }

    return logic_main(&logicProgram, &bench, argc, argv);
}
