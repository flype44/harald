/* SPDX-License-Identifier: MPL-2.0 */
/*
 * sdp_data.c - walking the data elements of service records, and judging
 * whether they hold together (Volume 3 Part B, 3).
 */

#include "core/limits.h"
#include "core/sdp.h"

#define SIZE_INDEX_MASK 0x07u    /* the size index */
#define OCTET_BITS 8u            /* bits in an octet */
#define UUID_SHORT_AT 0u         /* where a 16- or 32-bit UUID's value sits in its 128-bit form */
#define SIZES_FIXED ((1u << SDP_SIZE_1) | (1u << SDP_SIZE_2) | (1u << SDP_SIZE_4) | (1u << SDP_SIZE_8) | \
                     (1u << SDP_SIZE_16))                                   /* the sizes of an integer */
#define SIZES_UUID ((1u << SDP_SIZE_2) | (1u << SDP_SIZE_4) | (1u << SDP_SIZE_16)) /* of a UUID */
#define SIZES_VARIABLE ((1u << SDP_SIZE_IN_8) | (1u << SDP_SIZE_IN_16) | (1u << SDP_SIZE_IN_32)) /* of the rest */

/* The Bluetooth base UUID (2.5.1); a 16- or 32-bit UUID's value replaces its first four octets. */
static const UBYTE sdpBase[SDP_UUID_SIZE] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
                                             0x80, 0x00, 0x00, 0x80, 0x5F, 0x9B, 0x34, 0xFB};

/**
 * sdp_element() - Read the next data element.
 * @reader: where the element starts; left behind the element
 * @element: where its type, value and length go
 *
 * Return: FALSE when the buffer ends inside the element; the reader has then failed.
 */
BOOL sdp_element(struct Reader *reader, struct SdpElement *element)
{
    UBYTE header = reader_u8(reader);
    ULONG index = header & SIZE_INDEX_MASK;
    ULONG length;

    element->type = (UBYTE)(header >> SDP_TYPE_SHIFT);
    element->index = (UBYTE)index;
    if (index <= SDP_SIZE_16)
    {
        length = element->type == SDP_NIL ? 0 : 1u << index;
    }
    else if (index == SDP_SIZE_IN_8)
    {
        length = reader_u8(reader);
    }
    else if (index == SDP_SIZE_IN_16)
    {
        length = reader_be16(reader);
    }
    else
    {
        length = reader_be32(reader);
    }
    element->length = length;
    element->value = reader_bytes(reader, length);

    return (BOOL)!reader_failed(reader);
}

/**
 * sdp_number() - The value of an element that is a number.
 * @element: an integer, a boolean, or a UUID of 16 or 32 bits
 *
 * Return: the value; of a longer one, its first four octets.
 */
ULONG sdp_number(const struct SdpElement *element)
{
    ULONG value = 0;

    for (ULONG index = 0; index < element->length && index < sizeof(ULONG); index++)
    {
        value = (value << OCTET_BITS) | element->value[index];
    }

    return value;
}

/**
 * sdp_enter() - Start reading the elements inside a sequence or an alternative.
 * @element: the element
 * @inside: the reader for what it holds
 *
 * Return: FALSE when the element is neither.
 */
BOOL sdp_enter(const struct SdpElement *element, struct Reader *inside)
{
    if (element->type != SDP_SEQUENCE && element->type != SDP_ALTERNATIVE)
    {
        return FALSE;
    }
    reader_init(inside, element->value, element->length);

    return TRUE;
}

/**
 * sdp_record() - Find one record's attribute list in a search's result.
 * @lists: the result: a sequence of attribute lists
 * @length: its length in octets
 * @index: the record, counting from 0
 * @record: the reader for the record's attributes
 *
 * Return: FALSE when the result has no such record, or does not hold together.
 */
BOOL sdp_record(const UBYTE *lists, ULONG length, ULONG index, struct Reader *record)
{
    struct Reader reader;
    struct Reader inside;
    struct SdpElement element;

    reader_init(&reader, lists, length);
    if (!sdp_element(&reader, &element) || !sdp_enter(&element, &inside))
    {
        return FALSE;
    }
    for (ULONG count = 0; reader_left(&inside) > 0; count++)
    {
        if (!sdp_element(&inside, &element))
        {
            return FALSE;
        }
        if (count == index)
        {
            return sdp_enter(&element, record);
        }
    }

    return FALSE;
}

/**
 * sdp_attribute() - Find an attribute's value in a record.
 * @record: the record's attributes, as sdp_record() gave them; not moved
 * @attribute: the attribute ID
 * @value: where the value's element goes
 *
 * Return: FALSE when the record has no such attribute, or does not hold together.
 */
BOOL sdp_attribute(const struct Reader *record, UWORD attribute, struct SdpElement *value)
{
    struct Reader reader = *record;
    struct SdpElement id;

    while (reader_left(&reader) > 0)
    {
        if (!sdp_element(&reader, &id) || !sdp_element(&reader, value))
        {
            return FALSE;
        }
        if (id.type == SDP_UNSIGNED && sdp_number(&id) == attribute)
        {
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * sdp_proper() - Tell whether an element's size index is one its type allows (3.2).
 * @element: the element, as sdp_element() read it
 *
 * Return: FALSE for a reserved type, or a size its type does not have.
 */
BOOL sdp_proper(const struct SdpElement *element)
{
    static const UBYTE allowed[] = {
        [SDP_NIL] = 1u << SDP_SIZE_1,      [SDP_UNSIGNED] = SIZES_FIXED,       [SDP_SIGNED] = SIZES_FIXED,
        [SDP_UUID] = SIZES_UUID,           [SDP_TEXT] = SIZES_VARIABLE,        [SDP_BOOLEAN] = 1u << SDP_SIZE_1,
        [SDP_SEQUENCE] = SIZES_VARIABLE,   [SDP_ALTERNATIVE] = SIZES_VARIABLE, [SDP_URL] = SIZES_VARIABLE,
    };

    return (BOOL)(element->type < sizeof(allowed) && ((allowed[element->type] >> element->index) & 1u) != 0);
}

/**
 * sdp_well_formed() - Tell whether data elements stand back to back and hold together.
 * @data: the elements
 * @length: their length in octets
 *
 * Every element must fit, have a size its type allows, and a sequence or
 * an alternative must hold whole elements that fill it exactly. Sequences
 * are walked without recursion, at most CORE_SDP_DEPTH_MAX inside each
 * other.
 *
 * Return: TRUE when they do.
 */
BOOL sdp_well_formed(const UBYTE *data, ULONG length)
{
    struct Reader levels[CORE_SDP_DEPTH_MAX + 1];
    ULONG depth = 0;

    reader_init(&levels[0], data, length);
    for (;;)
    {
        struct SdpElement element;
        struct Reader inside;

        if (reader_left(&levels[depth]) == 0)
        {
            if (depth == 0)
            {
                return TRUE;
            }
            depth--;
            continue;
        }
        if (!sdp_element(&levels[depth], &element) || !sdp_proper(&element))
        {
            return FALSE;
        }
        if (sdp_enter(&element, &inside))
        {
            if (depth == CORE_SDP_DEPTH_MAX)
            {
                return FALSE;
            }
            levels[++depth] = inside;
        }
    }
}

/**
 * sdp_uuid128() - A UUID element's value in its 128-bit form (2.5.1).
 * @element: the element
 * @uuid: SDP_UUID_SIZE octets, most significant first
 *
 * A 16- or 32-bit UUID stands for its value placed in the Bluetooth base
 * UUID; so UUIDs of any size compare by value.
 *
 * Return: FALSE for an element that is no UUID, or one of a size UUIDs do not have.
 */
BOOL sdp_uuid128(const struct SdpElement *element, UBYTE *uuid)
{
    if (element->type != SDP_UUID || !sdp_proper(element))
    {
        return FALSE;
    }
    if (element->length == SDP_UUID_SIZE)
    {
        for (ULONG index = 0; index < SDP_UUID_SIZE; index++)
        {
            uuid[index] = element->value[index];
        }
        return TRUE;
    }

    ULONG value = sdp_number(element);

    for (ULONG index = 0; index < SDP_UUID_SIZE; index++)
    {
        uuid[index] = sdpBase[index];
    }
    for (ULONG index = 0; index < sizeof(ULONG); index++)
    {
        uuid[UUID_SHORT_AT + index] = (UBYTE)(value >> ((sizeof(ULONG) - 1u - index) * OCTET_BITS));
    }

    return TRUE;
}
