/* SPDX-License-Identifier: MPL-2.0 */
/*
 * reader.h - the one bounds-checked reader for data whose shape the peer
 * decides: SDP data elements, attribute lists, inquiry-response and
 * advertising fields, HID descriptors. Fixed layouts are packed structs
 * instead (hci.h).
 *
 * A read past the end returns 0 and marks the reader failed; every later
 * read fails too, so a parser checks reader_failed() once, at the end.
 */

#ifndef HARALD_CORE_READER_H
#define HARALD_CORE_READER_H

#include <exec/types.h>

/* A position in a buffer of known length. */
struct Reader
{
    const UBYTE *data;   /* the buffer */
    ULONG        length; /* its length in octets */
    ULONG        position; /* the next octet to read */
    BOOL         failed; /* a read went past the end */
};

void reader_init(struct Reader *reader, const UBYTE *data, ULONG length);
ULONG reader_left(const struct Reader *reader);
BOOL reader_failed(const struct Reader *reader);
UBYTE reader_u8(struct Reader *reader);
UWORD reader_le16(struct Reader *reader);
ULONG reader_le32(struct Reader *reader);
UWORD reader_be16(struct Reader *reader);
ULONG reader_be32(struct Reader *reader);
const UBYTE *reader_bytes(struct Reader *reader, ULONG count);
void reader_skip(struct Reader *reader, ULONG count);
void reader_sub(struct Reader *reader, struct Reader *part, ULONG count);

#endif /* HARALD_CORE_READER_H */
