/* SPDX-License-Identifier: MPL-2.0 */
/*
 * rfcomm_frame.c - RFCOMM's frames (RFCOMM 5.1, 6.5.2; TS 07.10 5.2): the
 * basic option without its flags. An address octet, a control octet, a
 * length of one or two octets, the credit octet of a UIH frame that carries
 * credits, the information, the FCS.
 *
 * The FCS is TS 07.10's CRC (5.2.1.6), computed bit by bit in the reflected
 * form of its Annex B.3: the register starts at 0xFF, the ones complement
 * is sent, and a frame that is whole leaves 0xCF once its FCS is run
 * through too. It covers the address and the control field of a UIH frame,
 * and the length field as well for the others (RFCOMM 5.1.1).
 */

#include "hfp/rfcomm_private.h"

/**
 * rfcomm_fcs() - The FCS of some octets.
 * @data: the octets
 * @length: how many
 *
 * Return: the register after them, before the ones complement: RFCOMM_FCS_GOOD when they end in their own FCS.
 */
UBYTE rfcomm_fcs(const UBYTE *data, ULONG length)
{
    UBYTE fcs = RFCOMM_FCS_INITIAL;

    for (ULONG index = 0; index < length; index++)
    {
        fcs ^= data[index];
        for (ULONG bit = 0; bit < RFCOMM_OCTET_BITS; bit++)
        {
            fcs = (fcs & 1u) != 0 ? (UBYTE)((fcs >> 1) ^ RFCOMM_FCS_POLYNOMIAL) : (UBYTE)(fcs >> 1);
        }
    }

    return fcs;
}

/**
 * rfcomm_address() - The address octet of a DLCI.
 * @dlci: the DLCI
 * @cr: the C/R bit
 *
 * Return: the octet.
 */
UBYTE rfcomm_address(UBYTE dlci, BOOL cr)
{
    return (UBYTE)(RFCOMM_EA | (cr ? RFCOMM_CR : 0u) | (UBYTE)(dlci << RFCOMM_DLCI_SHIFT));
}

/**
 * frame_length() - Read a frame's length field.
 * @reader: the frame, at its length field
 *
 * Return: the length; the reader is failed when the field is cut short.
 */
static ULONG frame_length(struct Reader *reader)
{
    UBYTE first = reader_u8(reader);
    ULONG length = (ULONG)first >> RFCOMM_LENGTH_SHIFT;

    if ((first & RFCOMM_EA) == 0)
    {
        length |= (ULONG)reader_u8(reader) << RFCOMM_LENGTH_HIGH_SHIFT;
    }

    return length;
}

/**
 * rfcomm_frame_read() - Take a frame apart and check its FCS.
 * @data: the frame: one L2CAP packet
 * @length: its length
 * @creditBased: credit-based flow control is in use on the session: a UIH frame with P/F on a DLCI other than 0
 *               has a credit octet
 * @frame: where its fields go; the information points into @data
 *
 * Return: FALSE for a frame that is cut short, longer than its length says, or whose FCS is wrong.
 */
BOOL rfcomm_frame_read(const UBYTE *data, ULONG length, BOOL creditBased, struct RfcommFrame *frame)
{
    struct Reader reader;

    reader_init(&reader, data, length);

    UBYTE address = reader_u8(&reader);
    UBYTE control = reader_u8(&reader);
    ULONG size = frame_length(&reader);
    ULONG header = reader.position;

    frame->dlci = (UBYTE)((address >> RFCOMM_DLCI_SHIFT) & RFCOMM_DLCI_MASK);
    frame->control = (UBYTE)(control & ~RFCOMM_POLL);
    frame->poll = (BOOL)((control & RFCOMM_POLL) != 0);
    frame->credits = 0;
    if (frame->control == RFCOMM_UIH && frame->poll && frame->dlci != 0 && creditBased)
    {
        frame->credits = reader_u8(&reader);
    }
    frame->info = reader_bytes(&reader, size);
    frame->length = size;

    UBYTE fcs = reader_u8(&reader);
    ULONG covered = frame->control == RFCOMM_UIH ? RFCOMM_UIH_COVERED : header;

    if (reader_failed(&reader) || reader_left(&reader) != 0)
    {
        return FALSE;
    }

    UBYTE check[RFCOMM_HEADER_MAX + 1];

    for (ULONG index = 0; index < covered; index++)
    {
        check[index] = data[index];
    }
    check[covered] = fcs;

    return (BOOL)(rfcomm_fcs(check, covered + 1u) == RFCOMM_FCS_GOOD);
}

/**
 * rfcomm_frame_build() - Build a frame.
 * @out: room for @length + RFCOMM_FRAME_OVERHEAD octets
 * @address: the address octet
 * @control: the control octet, P/F included
 * @info: the information
 * @length: its length
 * @credit: the credit octet, NULL for none
 *
 * Return: the frame's length.
 */
ULONG rfcomm_frame_build(UBYTE *out, UBYTE address, UBYTE control, const UBYTE *info, ULONG length, const UBYTE *credit)
{
    ULONG at = 0;

    out[at++] = address;
    out[at++] = control;
    if (length <= RFCOMM_LENGTH_SHORT)
    {
        out[at++] = (UBYTE)((length << RFCOMM_LENGTH_SHIFT) | RFCOMM_EA);
    }
    else
    {
        out[at++] = (UBYTE)((length & RFCOMM_LENGTH_SHORT) << RFCOMM_LENGTH_SHIFT);
        out[at++] = (UBYTE)(length >> RFCOMM_LENGTH_HIGH_SHIFT);
    }

    ULONG covered = (control & ~RFCOMM_POLL) == RFCOMM_UIH ? RFCOMM_UIH_COVERED : at;
    UBYTE fcs = (UBYTE)(RFCOMM_FCS_INITIAL - rfcomm_fcs(out, covered));

    if (credit != NULL)
    {
        out[at++] = *credit;
    }
    for (ULONG index = 0; index < length; index++)
    {
        out[at++] = info[index];
    }
    out[at++] = fcs;

    return at;
}
