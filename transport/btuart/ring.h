/* SPDX-License-Identifier: MPL-2.0 */
/*
 * ring.h - a ring of whole packets.
 *
 * The transport keeps two: received packets wait in one for a read, and
 * packets to send wait in the other for the line. A packet is stored as its
 * length (two octets) and its octets, and either fits whole or is refused.
 * The ring does no locking: its owner keeps the interrupt out.
 *
 * Portable: no operating-system calls.
 */

#ifndef BTUART_RING_H
#define BTUART_RING_H

#include <exec/types.h>

#define RING_LENGTH_SIZE 2u /* octets that hold a stored packet's length */

/* The ring. Private to ring.c. */
struct PacketRing
{
    UBYTE *buffer; /* the storage */
    ULONG  size;   /* its size in octets */
    ULONG  head;   /* where the oldest packet starts */
    ULONG  fill;   /* octets in use */
};

void ring_init(struct PacketRing *ring, UBYTE *buffer, ULONG size);
void ring_clear(struct PacketRing *ring);
BOOL ring_put(struct PacketRing *ring, const UBYTE *packet, ULONG length);
ULONG ring_next(const struct PacketRing *ring);
ULONG ring_take(struct PacketRing *ring, UBYTE *to);

#endif /* BTUART_RING_H */
