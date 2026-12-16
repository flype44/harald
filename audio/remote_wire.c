/* SPDX-License-Identifier: MPL-2.0 */
/*
 * remote_wire.c - the writer that frames and records are built with, and the
 * small helpers the remote's files share. Writing past the end of the buffer
 * marks the writer failed and writes nothing more, as the core's reader does
 * for reading.
 */

#include "audio/remote_private.h"

#define OCTET_BITS 8u   /* bits in an octet */
#define WORD_BITS 16u   /* bits in two octets */

/**
 * remote_clear() - Zero memory.
 * @memory: the memory
 * @length: its length in octets
 */
void remote_clear(APTR memory, ULONG length)
{
    UBYTE *octets = memory;

    for (ULONG index = 0; index < length; index++)
    {
        octets[index] = 0;
    }
}

/**
 * remote_copy() - Copy octets; the areas do not overlap.
 * @to: where they go
 * @from: the octets
 * @length: how many
 */
void remote_copy(UBYTE *to, const UBYTE *from, ULONG length)
{
    for (ULONG index = 0; index < length; index++)
    {
        to[index] = from[index];
    }
}

/**
 * remote_writer_init() - Start writing a buffer.
 * @writer: the writer
 * @data: the buffer
 * @capacity: its size in octets
 */
void remote_writer_init(struct RemoteWriter *writer, UBYTE *data, ULONG capacity)
{
    writer->data = data;
    writer->capacity = capacity;
    writer->length = 0;
    writer->failed = FALSE;
}

/**
 * remote_put_u8() - Write one octet.
 * @writer: the writer
 * @value: the octet
 */
void remote_put_u8(struct RemoteWriter *writer, UBYTE value)
{
    if (writer->failed || writer->length >= writer->capacity)
    {
        writer->failed = TRUE;
        return;
    }
    writer->data[writer->length++] = value;
}

/**
 * remote_put_be16() - Write a 16-bit number, most significant octet first.
 * @writer: the writer
 * @value: the number
 */
void remote_put_be16(struct RemoteWriter *writer, UWORD value)
{
    remote_put_u8(writer, (UBYTE)(value >> OCTET_BITS));
    remote_put_u8(writer, (UBYTE)value);
}

/**
 * remote_put_be24() - Write a 24-bit number, most significant octet first.
 * @writer: the writer
 * @value: the number; its top octet is not written
 */
void remote_put_be24(struct RemoteWriter *writer, ULONG value)
{
    remote_put_u8(writer, (UBYTE)(value >> WORD_BITS));
    remote_put_be16(writer, (UWORD)value);
}

/**
 * remote_put_be32() - Write a 32-bit number, most significant octet first.
 * @writer: the writer
 * @value: the number
 */
void remote_put_be32(struct RemoteWriter *writer, ULONG value)
{
    remote_put_be16(writer, (UWORD)(value >> WORD_BITS));
    remote_put_be16(writer, (UWORD)value);
}

/**
 * remote_put_bytes() - Write octets.
 * @writer: the writer
 * @data: the octets
 * @length: how many
 */
void remote_put_bytes(struct RemoteWriter *writer, const UBYTE *data, ULONG length)
{
    if (writer->failed || length > writer->capacity - writer->length)
    {
        writer->failed = TRUE;
        return;
    }
    remote_copy(writer->data + writer->length, data, length);
    writer->length += length;
}

/**
 * remote_read_be24() - Read a 24-bit number, most significant octet first.
 * @reader: the reader
 *
 * Return: the number; 0 once the reader has failed.
 */
ULONG remote_read_be24(struct Reader *reader)
{
    ULONG high = reader_u8(reader);
    ULONG low = reader_be16(reader);

    return (high << WORD_BITS) | low;
}
