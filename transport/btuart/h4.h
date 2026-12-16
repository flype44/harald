/* SPDX-License-Identifier: MPL-2.0 */
/*
 * h4.h - the UART transport layer's framing (Core Specification, Volume 4
 * Part A), receive side: a stream of octets in, whole HCI packets out.
 *
 * Each packet on the line is one octet of packet type and the HCI packet,
 * whose header says how long it is. Nothing marks a packet's start, so the
 * framer has to stay in step: an octet that is no packet type, or a length
 * no packet may have, means it is not. It then counts an error and looks
 * for a packet type in the next octet. A run of errors without a packet in
 * between means the stream is lost; the owner resets the controller.
 *
 * Portable: no operating-system calls.
 */

#ifndef BTUART_H4_H
#define BTUART_H4_H

#include <exec/types.h>

#define H4_PAYLOAD_MAX 1024u                   /* the longest data packet's payload taken */
#define H4_HEADER_MAX 4u                       /* the longest packet header */
#define H4_PACKET_MAX (1u + H4_HEADER_MAX + H4_PAYLOAD_MAX) /* the longest packet with its type octet */
#define H4_EVENT_MAX (1u + 2u + 255u)          /* the longest event with its type octet */
#define H4_SYNCHRONOUS_MAX (1u + 3u + 255u)    /* the longest synchronous data packet with its type octet */
#define H4_ERRORS_MAX 64u                      /* errors in a row after which the stream is lost */

/* The type octets of the packets a controller sends (the same numbers as enum HciTransportPacket). */
enum H4Type : UBYTE
{
    H4_TYPE_ACL = 2,         /* HCI ACL Data packet */
    H4_TYPE_SYNCHRONOUS = 3, /* HCI Synchronous Data packet */
    H4_TYPE_EVENT = 4,       /* HCI Event packet */
    H4_TYPE_ISO = 5,         /* HCI ISO Data packet */
};

/* A packet type of a chip's own that the framer passes over. */
struct H4Extra
{
    UBYTE type;   /* the type octet */
    UBYTE length; /* the octets that follow it, always this many */
};

/* What takes a whole packet: type octet first, valid during the call. */
typedef void (*H4Sink)(APTR context, const UBYTE *packet, ULONG length);

/* The framer. Private to h4.c. */
struct H4Framer
{
    const struct H4Extra *extras;                /* the chip's own packet types */
    ULONG                 extraCount;            /* how many */
    H4Sink                sink;                  /* what takes the packets */
    APTR                  context;               /* its argument */
    ULONG                 have;                  /* octets of the packet gathered */
    ULONG                 need;                  /* octets the state gathers up to */
    ULONG                 skip;                  /* octets of a passed-over packet still to come */
    ULONG                 errors;                /* errors in a row */
    ULONG                 framingErrors;         /* errors in all */
    UBYTE                 state;                 /* enum H4State */
    UBYTE                 packet[H4_PACKET_MAX]; /* the packet being gathered */
};

void h4_init(struct H4Framer *framer, const struct H4Extra *extras, ULONG extraCount, H4Sink sink, APTR context);
void h4_reset(struct H4Framer *framer);
void h4_feed(struct H4Framer *framer, const UBYTE *data, ULONG length);
BOOL h4_lost(const struct H4Framer *framer);
ULONG h4_errors(const struct H4Framer *framer);

#endif /* BTUART_H4_H */
