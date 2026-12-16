/* SPDX-License-Identifier: MPL-2.0 */
/*
 * btsnoop.h - the btsnoop packet trace format, which Wireshark reads.
 *
 * A file is a header followed by records, each a record header and one
 * packet in the form the transport carries it: the type octet, then the
 * HCI packet. All numbers are big-endian.
 */

#ifndef HARALD_CORE_BTSNOOP_H
#define HARALD_CORE_BTSNOOP_H

#include <byteorder.h>
#include <types.h>

#define BTSNOOP_PACKED __attribute__((packed))
#define BTSNOOP_MAGIC_SIZE 8u /* the identification pattern */

/* The file header. */
struct BtsnoopHeader
{
    UBYTE  magic[BTSNOOP_MAGIC_SIZE]; /* "btsnoop" and a NUL */
    __be32 version;                   /* BTSNOOP_VERSION */
    __be32 datalink;                  /* BTSNOOP_DATALINK_UART */
} BTSNOOP_PACKED;

/* A record header; the packet follows. */
struct BtsnoopRecord
{
    __be32 originalLength; /* the packet's length */
    __be32 includedLength; /* how much of it follows: all of it */
    __be32 flags;          /* enum BtsnoopFlag */
    __be32 drops;          /* packets lost before this one, in total */
    __be64 timestamp;      /* microseconds since midnight, 1 January 0 AD */
} BTSNOOP_PACKED;

/* Record flags. */
enum BtsnoopFlag : ULONG
{
    BTSNOOP_RECEIVED = 1u << 0, /* controller to host; clear: host to controller */
    BTSNOOP_COMMAND = 1u << 1,  /* a command or an event; clear: data */
};

_Static_assert(sizeof(struct BtsnoopHeader) == 16, "BtsnoopHeader");
_Static_assert(sizeof(struct BtsnoopRecord) == 24, "BtsnoopRecord");

void btsnoop_header(struct BtsnoopHeader *header);
void btsnoop_record(struct BtsnoopRecord *record, const UBYTE *packet, ULONG length, BOOL received, ULONG seconds,
                    ULONG microseconds);

#endif /* HARALD_CORE_BTSNOOP_H */
