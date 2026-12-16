/* SPDX-License-Identifier: MPL-2.0 */
/*
 * ring.c - a ring of whole packets (ring.h).
 */

#include "transport/btuart/ring.h"

#define OCTET_BITS 8u        /* bits in an octet */
#define OCTET_MASK 0xFFu     /* one octet of a number */
#define RING_PACKET_MAX 0xFFFFu /* the longest packet the stored length can say */

/**
 * ring_init() - Set a ring up, empty.
 * @ring: the ring
 * @buffer: its storage
 * @size: the storage's size in octets
 */
void ring_init(struct PacketRing *ring, UBYTE *buffer, ULONG size)
{
    ring->buffer = buffer;
    ring->size = size;
    ring_clear(ring);
}

/**
 * ring_clear() - Drop every packet.
 * @ring: the ring
 */
void ring_clear(struct PacketRing *ring)
{
    ring->head = 0;
    ring->fill = 0;
}

/**
 * ring_octet() - Where the octet at an offset from the oldest packet's start is.
 * @ring: the ring
 * @offset: the offset, less than the ring's size
 *
 * Return: the octet's place in the storage.
 */
static UBYTE *ring_octet(const struct PacketRing *ring, ULONG offset)
{
    ULONG position = ring->head + offset;

    if (position >= ring->size)
    {
        position -= ring->size;
    }

    return &ring->buffer[position];
}

/**
 * ring_put() - Store a packet behind the others.
 * @ring: the ring
 * @packet: the packet
 * @length: its length in octets, at least one
 *
 * Return: FALSE when it does not fit whole; nothing is stored then.
 */
BOOL ring_put(struct PacketRing *ring, const UBYTE *packet, ULONG length)
{
    if (length == 0 || length > RING_PACKET_MAX || length + RING_LENGTH_SIZE > ring->size - ring->fill)
    {
        return FALSE;
    }
    *ring_octet(ring, ring->fill) = (UBYTE)(length & OCTET_MASK);
    *ring_octet(ring, ring->fill + 1u) = (UBYTE)(length >> OCTET_BITS);
    for (ULONG index = 0; index < length; index++)
    {
        *ring_octet(ring, ring->fill + RING_LENGTH_SIZE + index) = packet[index];
    }
    ring->fill += RING_LENGTH_SIZE + length;

    return TRUE;
}

/**
 * ring_next() - The length of the oldest packet.
 * @ring: the ring
 *
 * Return: its length in octets, 0 when the ring is empty.
 */
ULONG ring_next(const struct PacketRing *ring)
{
    if (ring->fill == 0)
    {
        return 0;
    }

    return (ULONG)*ring_octet(ring, 0) | ((ULONG)*ring_octet(ring, 1) << OCTET_BITS);
}

/**
 * ring_take() - Take the oldest packet out.
 * @ring: the ring
 * @to: where its octets go, ring_next() of them; NULL drops the packet
 *
 * Return: the packet's length, 0 when the ring is empty.
 */
ULONG ring_take(struct PacketRing *ring, UBYTE *to)
{
    ULONG length = ring_next(ring);

    if (length == 0)
    {
        return 0;
    }
    for (ULONG index = 0; to != NULL && index < length; index++)
    {
        to[index] = *ring_octet(ring, RING_LENGTH_SIZE + index);
    }
    ring->head = (ULONG)(ring_octet(ring, RING_LENGTH_SIZE + length - 1u) - ring->buffer) + 1u;
    if (ring->head == ring->size)
    {
        ring->head = 0;
    }
    ring->fill -= RING_LENGTH_SIZE + length;

    return length;
}
