/* SPDX-License-Identifier: MPL-2.0 */
/*
 * btsnoop.c - the btsnoop packet trace format.
 */

#include "core/btsnoop.h"
#include "core/hci.h"

#define BTSNOOP_VERSION 1u          /* the format's version */
#define BTSNOOP_DATALINK_UART 1002u /* packets as the UART transport frames them */
#define MICROSECONDS 1000000ull     /* in a second */

/* The Amiga's time starts on 1 January 1978, the format's at midnight on
 * 1 January 0 AD; the format's value for 1 January 1970 is 0x00DCDDB30F2F8000
 * and 1978 is 252460800 seconds after that. */
#define BTSNOOP_EPOCH_1970 0x00DCDDB30F2F8000ull
#define SECONDS_1970_TO_1978 252460800ull

/**
 * btsnoop_header() - Make the file header.
 * @header: where to
 */
void btsnoop_header(struct BtsnoopHeader *header)
{
    static const UBYTE magic[BTSNOOP_MAGIC_SIZE] = {'b', 't', 's', 'n', 'o', 'o', 'p', '\0'};

    for (ULONG index = 0; index < BTSNOOP_MAGIC_SIZE; index++)
    {
        header->magic[index] = magic[index];
    }
    header->version = be32(BTSNOOP_VERSION);
    header->datalink = be32(BTSNOOP_DATALINK_UART);
}

/**
 * btsnoop_record() - Make the record header for one packet.
 * @record: where to
 * @packet: the packet, type octet first
 * @length: its length in octets, at least 1
 * @received: it came from the controller
 * @seconds: the time, seconds since 1 January 1978
 * @microseconds: and the microseconds within the second
 */
void btsnoop_record(struct BtsnoopRecord *record, const UBYTE *packet, ULONG length, BOOL received, ULONG seconds,
                    ULONG microseconds)
{
    ULONG flags = received ? BTSNOOP_RECEIVED : 0;
    u64 timestamp = BTSNOOP_EPOCH_1970 + (SECONDS_1970_TO_1978 + seconds) * MICROSECONDS + microseconds;

    if (packet[0] == HCI_PACKET_COMMAND || packet[0] == HCI_PACKET_EVENT)
    {
        flags |= BTSNOOP_COMMAND;
    }
    record->originalLength = be32(length);
    record->includedLength = be32(length);
    record->flags = be32(flags);
    record->drops = be32(0);
    record->timestamp = be64(timestamp);
}
