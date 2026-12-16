/* SPDX-License-Identifier: MPL-2.0 */
/*
 * h4.c - the UART transport layer's framing, receive side (h4.h).
 */

#include "transport/btuart/h4.h"

#define OCTET_BITS 8u /* bits in an octet */

/* What the framer is gathering. */
enum H4State : UBYTE
{
    H4_STATE_TYPE,   /* the next octet is a packet type */
    H4_STATE_HEADER, /* the packet's header */
    H4_STATE_BODY,   /* what follows the header */
    H4_STATE_SKIP,   /* a packet of the chip's own, passed over */
};

/* How one packet type is laid out. */
struct H4Kind
{
    UBYTE type;       /* the type octet */
    UBYTE header;     /* the header's length */
    UBYTE lengthAt;   /* where in the header the payload's length is */
    UBYTE lengthSize; /* how many octets hold it, least significant first */
    UWORD payloadMax; /* the longest payload taken */
};

/* The packet types a controller sends. */
static const struct H4Kind kinds[] = {
    {H4_TYPE_ACL, 4, 2, 2, H4_PAYLOAD_MAX},
    {H4_TYPE_SYNCHRONOUS, 3, 2, 1, 255},
    {H4_TYPE_EVENT, 2, 1, 1, 255},
    {H4_TYPE_ISO, 4, 2, 2, H4_PAYLOAD_MAX},
};

#define H4_KINDS (sizeof(kinds) / sizeof(kinds[0]))

/**
 * h4_reset() - Start again at a packet boundary.
 * @framer: the framer
 *
 * What was gathered of a packet is dropped, and the run of errors forgotten.
 */
void h4_reset(struct H4Framer *framer)
{
    framer->state = H4_STATE_TYPE;
    framer->have = 0;
    framer->need = 0;
    framer->skip = 0;
    framer->errors = 0;
}

/**
 * h4_init() - Set a framer up.
 * @framer: the framer
 * @extras: the chip's own packet types to pass over, or NULL
 * @extraCount: how many
 * @sink: what takes each whole packet
 * @context: its argument
 */
void h4_init(struct H4Framer *framer, const struct H4Extra *extras, ULONG extraCount, H4Sink sink, APTR context)
{
    framer->extras = extras;
    framer->extraCount = extraCount;
    framer->sink = sink;
    framer->context = context;
    framer->framingErrors = 0;
    h4_reset(framer);
}

/**
 * h4_lost() - Whether the stream is out of step for good.
 * @framer: the framer
 *
 * Return: TRUE after H4_ERRORS_MAX errors without a packet in between.
 */
BOOL h4_lost(const struct H4Framer *framer)
{
    return (BOOL)(framer->errors >= H4_ERRORS_MAX);
}

/**
 * h4_errors() - How many times the stream was found out of step.
 * @framer: the framer
 *
 * Return: the count since h4_init().
 */
ULONG h4_errors(const struct H4Framer *framer)
{
    return framer->framingErrors;
}

/**
 * h4_error() - The stream is out of step: count it and look for a packet type next.
 * @framer: the framer
 */
static void h4_error(struct H4Framer *framer)
{
    framer->framingErrors++;
    if (framer->errors < H4_ERRORS_MAX)
    {
        framer->errors++;
    }
    framer->state = H4_STATE_TYPE;
    framer->have = 0;
}

/**
 * h4_kind() - Find a packet type's layout.
 * @type: the type octet
 *
 * Return: the layout, NULL for a type no controller sends.
 */
static const struct H4Kind *h4_kind(UBYTE type)
{
    for (ULONG index = 0; index < H4_KINDS; index++)
    {
        if (kinds[index].type == type)
        {
            return &kinds[index];
        }
    }

    return NULL;
}

/**
 * h4_extra() - Start passing over a packet of the chip's own.
 * @framer: the framer
 * @type: the type octet
 *
 * Return: FALSE when the chip has no such type.
 */
static BOOL h4_extra(struct H4Framer *framer, UBYTE type)
{
    for (ULONG index = 0; index < framer->extraCount; index++)
    {
        if (framer->extras[index].type == type)
        {
            framer->skip = framer->extras[index].length;
            framer->state = framer->skip != 0 ? H4_STATE_SKIP : H4_STATE_TYPE;
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * h4_type() - Take a packet's type octet.
 * @framer: the framer
 * @type: the octet
 */
static void h4_type(struct H4Framer *framer, UBYTE type)
{
    const struct H4Kind *kind = h4_kind(type);

    if (kind != NULL)
    {
        framer->packet[0] = type;
        framer->have = 1;
        framer->need = 1u + kind->header;
        framer->state = H4_STATE_HEADER;
    }
    else if (!h4_extra(framer, type))
    {
        h4_error(framer);
    }
}

/**
 * h4_deliver() - A packet is whole: hand it on and start the next.
 * @framer: the framer
 */
static void h4_deliver(struct H4Framer *framer)
{
    ULONG length = framer->have;

    h4_reset(framer);
    framer->sink(framer->context, framer->packet, length);
}

/**
 * h4_header() - A packet's header is in: find how much follows.
 * @framer: the framer
 */
static void h4_header(struct H4Framer *framer)
{
    const struct H4Kind *kind = h4_kind(framer->packet[0]);
    const UBYTE *field = &framer->packet[1u + kind->lengthAt];
    ULONG payload = field[0];

    if (kind->lengthSize > 1)
    {
        payload |= (ULONG)field[1] << OCTET_BITS;
    }
    if (payload > kind->payloadMax)
    {
        h4_error(framer);
    }
    else if (payload == 0)
    {
        h4_deliver(framer);
    }
    else
    {
        framer->need = framer->have + payload;
        framer->state = H4_STATE_BODY;
    }
}

/**
 * h4_gather() - Copy octets into the packet being gathered.
 * @framer: the framer, in the header or the body
 * @data: the octets
 * @length: how many there are
 *
 * Return: how many were taken; the state has moved on when the part is whole.
 */
static ULONG h4_gather(struct H4Framer *framer, const UBYTE *data, ULONG length)
{
    ULONG wanted = framer->need - framer->have;
    ULONG taken = length < wanted ? length : wanted;

    for (ULONG index = 0; index < taken; index++)
    {
        framer->packet[framer->have + index] = data[index];
    }
    framer->have += taken;
    if (framer->have == framer->need)
    {
        if (framer->state == H4_STATE_HEADER)
        {
            h4_header(framer);
        }
        else
        {
            h4_deliver(framer);
        }
    }

    return taken;
}

/**
 * h4_pass() - Pass over octets of a packet of the chip's own.
 * @framer: the framer, skipping
 * @length: how many octets there are
 *
 * Return: how many were passed over.
 */
static ULONG h4_pass(struct H4Framer *framer, ULONG length)
{
    ULONG taken = length < framer->skip ? length : framer->skip;

    framer->skip -= taken;
    if (framer->skip == 0)
    {
        framer->state = H4_STATE_TYPE;
    }

    return taken;
}

/**
 * h4_feed() - Take octets from the line.
 * @framer: the framer
 * @data: the octets, in the order they arrived
 * @length: how many there are
 *
 * The sink is called once for each packet they complete.
 */
void h4_feed(struct H4Framer *framer, const UBYTE *data, ULONG length)
{
    ULONG position = 0;

    while (position < length)
    {
        if (framer->state == H4_STATE_TYPE)
        {
            h4_type(framer, data[position]);
            position++;
        }
        else if (framer->state == H4_STATE_SKIP)
        {
            position += h4_pass(framer, length - position);
        }
        else
        {
            position += h4_gather(framer, data + position, length - position);
        }
    }
}
