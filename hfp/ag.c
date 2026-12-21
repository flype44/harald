/* SPDX-License-Identifier: MPL-2.0 */
/*
 * ag.c - the gateway's ports, command lines and answers (hfp/ag.h says what
 * is decided). A command is looked up in one table, in order, the exact
 * names before those that take arguments; its action adds what it answers
 * to the reply, and says whether the command ends OK or ERROR.
 */

#include "hfp/ag_private.h"

/* The indicators of +CIND, in order (HFP 5.2; 3GPP TS 27.007 8.9) and their values here. */
#define AG_INDICATOR_LIST                                                                                            \
    "+CIND: (\"service\",(0,1)),(\"call\",(0,1)),(\"callsetup\",(0-3)),(\"callheld\",(0-2)),(\"signal\",(0-5))," \
    "(\"roam\",(0,1)),(\"battchg\",(0-5))"
#define AG_INDICATOR_VALUES "+CIND: 1,0,0,0,5,0,5" /* service, no call, none set up or held, full signal, home, full battery */
#define AG_BIND_LIST "+BIND: (2)"                  /* the HF indicators we take: the battery */
#define AG_BIND_STATE "+BIND: 2,1"                 /* the battery indicator, enabled */
#define AG_AT "AT"                                 /* the prefix of every command */
#define AG_OK "OK"                                 /* the final result of a command done */
#define AG_ERROR "ERROR"                           /* the final result of a command refused */
#define AG_XAPL "+XAPL=iPhone,"                    /* the answer to AT+XAPL, before the features taken (Apple 31.1) */
#define AG_PERCENT 100u                            /* a percentage's whole */

/* A command of the table. */
struct AgCommand
{
    const char *name; /* the name after "AT" */
    BOOL exact;       /* the command is the name alone; otherwise arguments follow */
    BOOL (*take)(struct Ag *ag, struct AgPort *port, const char *arguments, struct AgReply *reply); /* the action */
};

/**
 * ag_size() - The memory the gateway needs.
 *
 * Return: its size in octets.
 */
ULONG ag_size(void)
{
    return sizeof(struct Ag);
}

/**
 * ag_init() - Start a gateway with no port.
 * @ag: its memory, ag_size() octets
 * @ops: the platform's calls
 * @context: handed to them
 */
void ag_init(struct Ag *ag, const struct AgOps *ops, APTR context)
{
    ag->ops = ops;
    ag->context = context;
    for (ULONG index = 0; index < AG_PORTS; index++)
    {
        ag->ports[index].used = FALSE;
    }
}

/**
 * port_find() - The slot of a port.
 * @ag: the gateway
 * @number: the platform's number for the port
 *
 * Return: the slot, NULL for a port not served.
 */
static struct AgPort *port_find(struct Ag *ag, ULONG number)
{
    for (ULONG index = 0; index < AG_PORTS; index++)
    {
        if (ag->ports[index].used && ag->ports[index].port == number)
        {
            return &ag->ports[index];
        }
    }

    return NULL;
}

/**
 * ag_open() - Serve a port that opened to a hands-free device.
 * @ag: the gateway
 * @port: the platform's number for it
 * @device: the device
 *
 * Return: FALSE when AG_PORTS are served already.
 */
BOOL ag_open(struct Ag *ag, ULONG port, ULONG device)
{
    for (ULONG index = 0; index < AG_PORTS; index++)
    {
        struct AgPort *slot = &ag->ports[index];

        if (!slot->used)
        {
            *slot = (struct AgPort){.port = port, .device = device, .used = TRUE, .state = AG_STATE_FEATURES};
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * ag_closed() - A port closed: forget it, and say so when its connection was established.
 * @ag: the gateway
 * @port: the platform's number for it
 */
void ag_closed(struct Ag *ag, ULONG port)
{
    struct AgPort *slot = port_find(ag, port);

    if (slot == NULL)
    {
        return;
    }
    if (slot->state == AG_STATE_ESTABLISHED)
    {
        ag->ops->notify(ag->context, port, AG_NOTICE_ENDED);
    }
    slot->used = FALSE;
}

/**
 * establish() - The Service Level Connection is established.
 * @ag: the gateway
 * @port: the port
 */
static void establish(struct Ag *ag, struct AgPort *port)
{
    if (port->state != AG_STATE_ESTABLISHED)
    {
        port->state = AG_STATE_ESTABLISHED;
        ag->ops->notify(ag->context, port->port, AG_NOTICE_ESTABLISHED);
    }
}

/**
 * tell_battery() - The HF told its battery level: keep it and tell the platform.
 * @ag: the gateway
 * @port: the port
 * @percent: the level, in percent
 */
static void tell_battery(struct Ag *ag, struct AgPort *port, UBYTE percent)
{
    port->battery = percent;
    port->batteryKnown = TRUE;
    ag->ops->battery(ag->context, port->port, percent);
}

/**
 * take_brsf() - AT+BRSF=<features>: the HF's features; ours in answer (HFP 4.2.1.1).
 * @ag: the gateway
 * @port: the port
 * @arguments: the features
 * @reply: the answer
 *
 * Return: FALSE for a bit map that does not read.
 */
static BOOL take_brsf(struct Ag *ag, struct AgPort *port, const char *arguments, struct AgReply *reply)
{
    ULONG features;

    if (!ag_number(&arguments, &features) || *arguments != '\0')
    {
        return FALSE;
    }
    port->features = features;
    port->featuresKnown = TRUE;
    if (port->state == AG_STATE_FEATURES)
    {
        port->state = AG_STATE_INDICATORS;
    }
    ag->ops->features(ag->context, port->port, features);
    ag_reply_text(reply, "\r\n+BRSF: ");
    ag_reply_number(reply, AG_FEATURE_HF_INDICATORS);
    ag_reply_text(reply, "\r\n");

    return TRUE;
}

/**
 * take_cind_list() - AT+CIND=?: the indicators and their ranges.
 * @ag: the gateway, unused
 * @port: the port, unused
 * @arguments: none
 * @reply: the answer
 *
 * Return: TRUE.
 */
static BOOL take_cind_list(struct Ag *ag, struct AgPort *port, const char *arguments, struct AgReply *reply)
{
    (void)ag;
    (void)port;
    (void)arguments;
    ag_reply_result(reply, AG_INDICATOR_LIST);

    return TRUE;
}

/**
 * take_cind_values() - AT+CIND?: the indicators' values.
 * @ag: the gateway, unused
 * @port: the port, unused
 * @arguments: none
 * @reply: the answer
 *
 * Return: TRUE.
 */
static BOOL take_cind_values(struct Ag *ag, struct AgPort *port, const char *arguments, struct AgReply *reply)
{
    (void)ag;
    (void)port;
    (void)arguments;
    ag_reply_result(reply, AG_INDICATOR_VALUES);

    return TRUE;
}

/**
 * take_cmer() - AT+CMER=...: reporting is enabled; the connection is established here unless both sides take HF
 * indicators (HFP 4.2.1.3, 4.2.1.5).
 * @ag: the gateway
 * @port: the port
 * @arguments: mode, keyp, disp, ind
 * @reply: the answer, unused
 *
 * Return: TRUE.
 */
static BOOL take_cmer(struct Ag *ag, struct AgPort *port, const char *arguments, struct AgReply *reply)
{
    (void)arguments;
    (void)reply;
    if (port->state != AG_STATE_INDICATORS)
    {
        return TRUE;
    }
    if ((port->features & AG_HF_FEATURE_INDICATORS) != 0)
    {
        port->state = AG_STATE_HF_INDICATORS;
    }
    else
    {
        establish(ag, port);
    }

    return TRUE;
}

/**
 * take_bind_list() - AT+BIND=?: the HF indicators we take (HFP 4.35.2).
 * @ag: the gateway, unused
 * @port: the port, unused
 * @arguments: none
 * @reply: the answer
 *
 * Return: TRUE.
 */
static BOOL take_bind_list(struct Ag *ag, struct AgPort *port, const char *arguments, struct AgReply *reply)
{
    (void)ag;
    (void)port;
    (void)arguments;
    ag_reply_result(reply, AG_BIND_LIST);

    return TRUE;
}

/**
 * take_bind_state() - AT+BIND?: which are enabled; the last step of the connection (HFP 4.35.3, 4.2.1.5).
 * @ag: the gateway
 * @port: the port
 * @arguments: none
 * @reply: the answer
 *
 * Return: TRUE.
 */
static BOOL take_bind_state(struct Ag *ag, struct AgPort *port, const char *arguments, struct AgReply *reply)
{
    (void)arguments;
    ag_reply_result(reply, AG_BIND_STATE);
    if (port->state == AG_STATE_HF_INDICATORS)
    {
        establish(ag, port);
    }

    return TRUE;
}

/**
 * take_biev() - AT+BIEV=<indicator>,<value>: the battery level (HFP 4.35.5; Assigned Numbers 6.10.1).
 * @ag: the gateway
 * @port: the port
 * @arguments: the indicator and its value
 * @reply: the answer, unused
 *
 * Return: FALSE for another indicator, a value out of range, or arguments that do not read.
 */
static BOOL take_biev(struct Ag *ag, struct AgPort *port, const char *arguments, struct AgReply *reply)
{
    ULONG number;
    ULONG value;

    (void)reply;
    if (!ag_number(&arguments, &number) || *arguments++ != ',' || !ag_number(&arguments, &value) ||
        *arguments != '\0' || number != AG_INDICATOR_BATTERY || value > AG_BATTERY_MAX)
    {
        return FALSE;
    }
    ag->ops->indicator(ag->context, port->port, (UWORD)number, value);
    tell_battery(ag, port, (UBYTE)value);

    return TRUE;
}

/**
 * take_xapl() - AT+XAPL=<vendor>-<product>-<version>,<features>: Apple's commands are enabled; the features we take
 * are answered (Apple 31.1).
 * @ag: the gateway, unused
 * @port: the port, unused
 * @arguments: the device's identity and features
 * @reply: the answer
 *
 * Return: FALSE when the features do not read.
 */
static BOOL take_xapl(struct Ag *ag, struct AgPort *port, const char *arguments, struct AgReply *reply)
{
    const char *features = NULL;
    ULONG value;

    (void)ag;
    (void)port;
    for (const char *at = arguments; *at != '\0'; at++)
    {
        if (*at == ',')
        {
            features = at + 1;
        }
    }
    if (features == NULL || !ag_number(&features, &value) || *features != '\0')
    {
        return FALSE;
    }
    ag_reply_text(reply, "\r\n" AG_XAPL);
    ag_reply_number(reply, value & (AG_VENDOR_FEATURE_BATTERY | AG_VENDOR_FEATURE_DOCK));
    ag_reply_text(reply, "\r\n");

    return TRUE;
}

/**
 * read_pair() - Read one key and value of AT+IPHONEACCEV.
 * @arguments: where they start, after a comma; moved past them
 * @key: where the key goes
 * @value: where the value goes
 *
 * Return: FALSE when they do not read, or a battery level is out of range.
 */
static BOOL read_pair(const char **arguments, ULONG *key, ULONG *value)
{
    if (*(*arguments)++ != ',' || !ag_number(arguments, key) || *(*arguments)++ != ',' || !ag_number(arguments, value))
    {
        return FALSE;
    }

    return (BOOL)(*key != AG_VENDOR_KEY_BATTERY || *value <= AG_VENDOR_BATTERY_MAX);
}

/**
 * take_accessory() - AT+IPHONEACCEV=<count>,<key>,<value>...: the battery level among the device's state (Apple 32.1).
 * @ag: the gateway
 * @port: the port
 * @arguments: the count and the pairs
 * @reply: the answer, unused
 *
 * The level, 0 to 9, is told as a percentage, rounded to the nearest.
 *
 * Return: FALSE for a report that does not read, or a level out of range.
 */
static BOOL take_accessory(struct Ag *ag, struct AgPort *port, const char *arguments, struct AgReply *reply)
{
    ULONG count;
    ULONG battery = AG_VENDOR_BATTERY_MAX + 1u;

    (void)reply;
    if (!ag_number(&arguments, &count) || count == 0 || count > AG_VENDOR_PAIRS_MAX)
    {
        return FALSE;
    }
    for (ULONG index = 0; index < count; index++)
    {
        ULONG key;
        ULONG value;

        if (!read_pair(&arguments, &key, &value))
        {
            return FALSE;
        }
        battery = key == AG_VENDOR_KEY_BATTERY ? value : battery;
    }
    if (*arguments != '\0')
    {
        return FALSE;
    }
    if (battery <= AG_VENDOR_BATTERY_MAX)
    {
        tell_battery(ag, port, (UBYTE)((battery * AG_PERCENT + AG_VENDOR_BATTERY_MAX / 2u) / AG_VENDOR_BATTERY_MAX));
    }

    return TRUE;
}

/**
 * take_ok() - A command acknowledged and otherwise ignored.
 * @ag: the gateway, unused
 * @port: the port, unused
 * @arguments: unused
 * @reply: the answer, unused
 *
 * Return: TRUE.
 */
static BOOL take_ok(struct Ag *ag, struct AgPort *port, const char *arguments, struct AgReply *reply)
{
    (void)ag;
    (void)port;
    (void)arguments;
    (void)reply;

    return TRUE;
}

static const struct AgCommand commands[] = {
    {"+BRSF=", FALSE, take_brsf},       {"+CIND=?", TRUE, take_cind_list}, {"+CIND?", TRUE, take_cind_values},
    {"+CMER=", FALSE, take_cmer},       {"+BIND=?", TRUE, take_bind_list}, {"+BIND?", TRUE, take_bind_state},
    {"+BIND=", FALSE, take_ok},         {"+BIEV=", FALSE, take_biev},      {"+BIA=", FALSE, take_ok},
    {"+NREC=", FALSE, take_ok},         {"+VGS=", FALSE, take_ok},         {"+VGM=", FALSE, take_ok},
    {"+CMEE=", FALSE, take_ok},         {"+CLIP=", FALSE, take_ok},        {"+CCWA=", FALSE, take_ok},
    {"+BAC=", FALSE, take_ok},          {"+COPS=", FALSE, take_ok},        {"+CLCC", TRUE, take_ok},
    {"+CNUM", TRUE, take_ok},           {"+XAPL=", FALSE, take_xapl},      {"+IPHONEACCEV=", FALSE, take_accessory},
};

/**
 * run_command() - Look a command up and run it.
 * @ag: the gateway
 * @port: the port
 * @line: the line
 * @reply: the answer, its final result not yet added
 *
 * Return: TRUE when it is known and done; FALSE for ERROR.
 */
static BOOL run_command(struct Ag *ag, struct AgPort *port, const char *line, struct AgReply *reply)
{
    const char *command = ag_match(line, AG_AT, FALSE);

    if (command == NULL)
    {
        return FALSE;
    }
    for (ULONG index = 0; index < sizeof(commands) / sizeof(commands[0]); index++)
    {
        const char *arguments = ag_match(command, commands[index].name, commands[index].exact);

        if (arguments != NULL)
        {
            return commands[index].take(ag, port, arguments, reply);
        }
    }

    return FALSE;
}

/**
 * take_line() - A command line is whole: answer it, and tell the platform of it.
 * @ag: the gateway
 * @port: the port
 */
static void take_line(struct Ag *ag, struct AgPort *port)
{
    struct AgReply reply = {.length = 0, .failed = FALSE};
    BOOL known = FALSE;

    port->line[port->length] = '\0';
    if (!port->overflow)
    {
        known = run_command(ag, port, port->line, &reply);
    }
    if (!known)
    {
        reply.length = 0;
        reply.failed = FALSE;
    }
    ag_reply_result(&reply, known ? AG_OK : AG_ERROR);
    ag->ops->line(ag->context, port->port, port->line, known);
    if (!reply.failed && port_find(ag, port->port) == port)
    {
        (void)ag->ops->write(ag->context, port->port, (const UBYTE *)reply.text, reply.length);
    }
    port->length = 0;
    port->overflow = FALSE;
}

/**
 * take_octet() - One octet of a command line.
 * @ag: the gateway
 * @port: the port
 * @octet: the octet
 */
static void take_octet(struct Ag *ag, struct AgPort *port, UBYTE octet)
{
    char character = (char)octet;

    if (character == AG_CR)
    {
        if (port->length > 0 || port->overflow)
        {
            take_line(ag, port);
        }
    }
    else if (character == AG_LF || (character == AG_BLANK && port->length == 0))
    {
        return;
    }
    else if (port->length < AG_LINE_MAX)
    {
        port->line[port->length++] = character;
    }
    else
    {
        port->overflow = TRUE;
    }
}

/**
 * ag_data() - What arrived on a port: command lines, whole or in part.
 * @ag: the gateway
 * @port: the platform's number for the port
 * @data: the octets
 * @length: how many
 */
void ag_data(struct Ag *ag, ULONG port, const UBYTE *data, ULONG length)
{
    struct AgPort *slot = port_find(ag, port);

    for (ULONG index = 0; slot != NULL && slot->used && index < length; index++)
    {
        take_octet(ag, slot, data[index]);
    }
}

/**
 * ag_port() - Describe a port served.
 * @ag: the gateway
 * @index: the port's place among those served, from 0
 * @info: where its description goes
 *
 * Return: FALSE when fewer are served.
 */
BOOL ag_port(const struct Ag *ag, ULONG index, struct AgPortInfo *info)
{
    for (ULONG slot = 0; slot < AG_PORTS; slot++)
    {
        const struct AgPort *port = &ag->ports[slot];

        if (!port->used || index-- != 0)
        {
            continue;
        }
        *info = (struct AgPortInfo){.port = port->port, .device = port->device, .features = port->features,
                                    .state = port->state, .battery = port->battery,
                                    .featuresKnown = port->featuresKnown, .batteryKnown = port->batteryKnown};
        return TRUE;
    }

    return FALSE;
}
