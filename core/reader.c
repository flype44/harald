/* SPDX-License-Identifier: MPL-2.0 */
/*
 * reader.c - the one bounds-checked reader for variable-shape data.
 */

#include "core/reader.h"

#define OCTET_BITS 8u /* bits in an octet */

/**
 * reader_init() - Start reading a buffer.
 * @reader: the reader
 * @data: the buffer
 * @length: its length in octets
 */
void reader_init(struct Reader *reader, const UBYTE *data, ULONG length)
{
    reader->data = data;
    reader->length = length;
    reader->position = 0;
    reader->failed = FALSE;
}

/**
 * reader_left() - How much is left to read.
 * @reader: the reader
 *
 * Return: the octets left, 0 once the reader has failed.
 */
ULONG reader_left(const struct Reader *reader)
{
    return reader->failed ? 0 : reader->length - reader->position;
}

/**
 * reader_failed() - Whether a read went past the end.
 * @reader: the reader
 *
 * Return: TRUE when what was read is not to be trusted.
 */
BOOL reader_failed(const struct Reader *reader)
{
    return reader->failed;
}

/**
 * reader_bytes() - Read a run of octets in place.
 * @reader: the reader
 * @count: how many
 *
 * Return: the octets in the buffer, NULL when fewer are left.
 */
const UBYTE *reader_bytes(struct Reader *reader, ULONG count)
{
    if (count > reader_left(reader))
    {
        reader->failed = TRUE;
        return NULL;
    }

    const UBYTE *bytes = reader->data + reader->position;

    reader->position += count;

    return bytes;
}

/**
 * reader_skip() - Pass over octets.
 * @reader: the reader
 * @count: how many
 */
void reader_skip(struct Reader *reader, ULONG count)
{
    (void)reader_bytes(reader, count);
}

/**
 * reader_number() - Read an unsigned number of up to four octets.
 * @reader: the reader
 * @count: its size in octets
 * @bigEndian: most significant octet first
 *
 * Return: the number, 0 when fewer octets are left.
 */
static ULONG reader_number(struct Reader *reader, ULONG count, BOOL bigEndian)
{
    const UBYTE *bytes = reader_bytes(reader, count);
    ULONG value = 0;

    if (bytes == NULL)
    {
        return 0;
    }
    for (ULONG index = 0; index < count; index++)
    {
        ULONG octet = bytes[bigEndian ? index : count - 1 - index];

        value = (value << OCTET_BITS) | octet;
    }

    return value;
}

/**
 * reader_u8() - Read one octet.
 * @reader: the reader
 *
 * Return: the octet, 0 when none is left.
 */
UBYTE reader_u8(struct Reader *reader)
{
    return (UBYTE)reader_number(reader, sizeof(UBYTE), FALSE);
}

/**
 * reader_le16() - Read a little-endian 16-bit number.
 * @reader: the reader
 *
 * Return: the number, 0 when fewer octets are left.
 */
UWORD reader_le16(struct Reader *reader)
{
    return (UWORD)reader_number(reader, sizeof(UWORD), FALSE);
}

/**
 * reader_le32() - Read a little-endian 32-bit number.
 * @reader: the reader
 *
 * Return: the number, 0 when fewer octets are left.
 */
ULONG reader_le32(struct Reader *reader)
{
    return reader_number(reader, sizeof(ULONG), FALSE);
}

/**
 * reader_be16() - Read a big-endian 16-bit number.
 * @reader: the reader
 *
 * Return: the number, 0 when fewer octets are left.
 */
UWORD reader_be16(struct Reader *reader)
{
    return (UWORD)reader_number(reader, sizeof(UWORD), TRUE);
}

/**
 * reader_be32() - Read a big-endian 32-bit number.
 * @reader: the reader
 *
 * Return: the number, 0 when fewer octets are left.
 */
ULONG reader_be32(struct Reader *reader)
{
    return reader_number(reader, sizeof(ULONG), TRUE);
}

/**
 * reader_sub() - Split off the next octets as a reader of their own.
 * @reader: the reader
 * @part: the reader for the part
 * @count: the part's length in octets
 *
 * When fewer octets are left, both readers are failed.
 */
void reader_sub(struct Reader *reader, struct Reader *part, ULONG count)
{
    const UBYTE *bytes = reader_bytes(reader, count);

    reader_init(part, bytes, bytes == NULL ? 0 : count);
    part->failed = reader->failed;
}
