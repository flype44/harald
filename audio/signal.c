/* SPDX-License-Identifier: MPL-2.0 */
/*
 * signal.c - AVDTP's framing of signals (AVDTP 8.2 to 8.4) on a device's
 * signalling channel.
 *
 * Out: a whole message is queued and goes out as one single packet when
 * it fits the channel's MTU, else as a start packet, continue packets and
 * an end packet, each but the last filled to the MTU (8.4.5). The packets
 * of one message go out before any of the next (8.3). A packet that finds
 * no room is sent again when the channel is writable; a message the
 * channel refuses for good is dropped, and its command, if it was one,
 * is left to its timer.
 *
 * In: a single packet is a message; a start packet begins one, which its
 * continue packets and its end packet complete. What 8.4.6 calls corrupt
 * is dropped: a continue or end packet without a start, or with another
 * transaction label or message type than its start; an end packet that
 * comes before as many packets as the start announced, or a continue
 * packet after them; a message longer than AUDIO_SOURCE_SIGNAL_MAX. A
 * single or start packet that comes in the middle of a message ends that
 * message unfinished (it may be an Abort, 8.3).
 *
 * A whole message goes to acceptor.c when it is a command, to initiator.c
 * when it is an answer.
 */

#include "audio/source_private.h"

/**
 * signal_header() - The header octet of a packet.
 * @label: the transaction label
 * @packet: an enum AvdtpPacket
 * @message: an enum AvdtpMessage
 *
 * Return: the octet.
 */
static UBYTE signal_header(UBYTE label, UBYTE packet, UBYTE message)
{
    return (UBYTE)(((label & AVDTP_LABEL_MASK) << AVDTP_LABEL_SHIFT) | ((packet & AVDTP_PACKET_MASK) << AVDTP_PACKET_SHIFT) |
                   (message & AVDTP_MESSAGE_MASK));
}

/**
 * signal_reset() - Forget what was queued to send and what was being put together.
 * @device: the device
 */
void signal_reset(struct AudioDevice *device)
{
    device->outbox.head = 0;
    device->outbox.count = 0;
    device->outbox.sent = 0;
    device->assembly.active = FALSE;
    device->assembly.length = 0;
}

/**
 * signal_packets() - How many packets a message goes out in.
 * @length: the message's length in its single-packet form
 * @mtu: the channel's MTU, more than AVDTP_START_HEADER
 *
 * Return: the number of packets.
 */
static ULONG signal_packets(ULONG length, ULONG mtu)
{
    if (length <= mtu)
    {
        return 1;
    }

    ULONG rest = length - AVDTP_SINGLE_HEADER - (mtu - AVDTP_START_HEADER);
    ULONG room = mtu - AVDTP_FOLLOW_HEADER;

    return 1 + (rest + room - 1) / room;
}

/**
 * signal_packet() - Build one packet of a fragmented message.
 * @message: the message in its single-packet form
 * @length: its length
 * @mtu: the channel's MTU, less than @length
 * @index: which packet, from 0
 * @count: how many there are
 * @packet: room for the packet: at least @length octets
 *
 * Return: the packet's length.
 */
static ULONG signal_packet(const UBYTE *message, ULONG length, ULONG mtu, ULONG index, ULONG count, UBYTE *packet)
{
    UBYTE label = (UBYTE)(message[0] >> AVDTP_LABEL_SHIFT);
    UBYTE type = (UBYTE)(message[0] & AVDTP_MESSAGE_MASK);
    const UBYTE *body = message + AVDTP_SINGLE_HEADER;
    ULONG first = mtu - AVDTP_START_HEADER;

    if (index == 0)
    {
        packet[0] = signal_header(label, AVDTP_PACKET_START, type);
        packet[1] = (UBYTE)count;
        packet[2] = message[1];
        audio_copy(packet + AVDTP_START_HEADER, body, first);
        return mtu;
    }

    ULONG offset = first + (index - 1) * (mtu - AVDTP_FOLLOW_HEADER);
    ULONG left = length - AVDTP_SINGLE_HEADER - offset;
    ULONG size = left < mtu - AVDTP_FOLLOW_HEADER ? left : mtu - AVDTP_FOLLOW_HEADER;

    packet[0] = signal_header(label, index + 1 == count ? AVDTP_PACKET_END : AVDTP_PACKET_CONTINUE, type);
    audio_copy(packet + AVDTP_FOLLOW_HEADER, body + offset, size);

    return AVDTP_FOLLOW_HEADER + size;
}

/**
 * signal_pop() - Drop the oldest queued message.
 * @outbox: the queue
 */
static void signal_pop(struct AudioOutbox *outbox)
{
    outbox->head = (UBYTE)((outbox->head + 1) % AUDIO_OUTBOX);
    outbox->count--;
    outbox->sent = 0;
}

/**
 * signal_next() - Send the next packet of the oldest queued message.
 * @source: the source
 * @device: the device, its signalling channel open and something queued
 *
 * Return: FALSE when the channel has no room now.
 */
static BOOL signal_next(struct AudioSource *source, struct AudioDevice *device)
{
    struct AudioOutbox *outbox = &device->outbox;
    const UBYTE *message = outbox->messages[outbox->head];
    ULONG length = outbox->lengths[outbox->head];
    ULONG mtu = device->signaling.mtu;
    ULONG count = mtu > AVDTP_START_HEADER ? signal_packets(length, mtu) : 0;
    UBYTE packet[AUDIO_MESSAGE_MAX];
    UBYTE result = AUDIO_SOURCE_SEND_FAILED;

    if (count == 1)
    {
        result = source->ops->send(source->context, device->signaling.id, message, length);
    }
    else if (count > 1 && count <= AVDTP_PACKETS_MAX)
    {
        ULONG size = signal_packet(message, length, mtu, outbox->sent, count, packet);

        result = source->ops->send(source->context, device->signaling.id, packet, size);
    }
    if (result == AUDIO_SOURCE_SEND_FULL)
    {
        return FALSE;
    }
    if (result == AUDIO_SOURCE_SEND_FAILED || ++outbox->sent == count)
    {
        signal_pop(outbox);
    }

    return TRUE;
}

/**
 * signal_flush() - Send what is queued for a device, as far as the channel takes it.
 * @source: the source
 * @device: the device
 *
 * Without an open signalling channel the queue is dropped.
 */
void signal_flush(struct AudioSource *source, struct AudioDevice *device)
{
    if (device->signaling.state != AUDIO_CHANNEL_OPEN)
    {
        device->outbox.count = 0;
        device->outbox.sent = 0;
        return;
    }
    while (device->outbox.count > 0 && signal_next(source, device))
    {
    }
}

/**
 * signal_send() - Queue a message for a device's signalling channel and send what can go.
 * @source: the source
 * @device: the device
 * @label: the transaction label
 * @message: an enum AvdtpMessage
 * @signal: the signal identifier
 * @parameters: the parameters, NULL for none
 * @length: their length in octets
 *
 * A message is dropped when there is no open signalling channel or no
 * room in the queue.
 */
void signal_send(struct AudioSource *source, struct AudioDevice *device, UBYTE label, UBYTE message, UBYTE signal,
                 const UBYTE *parameters, ULONG length)
{
    struct AudioOutbox *outbox = &device->outbox;
    ULONG slot = (outbox->head + outbox->count) % AUDIO_OUTBOX;
    UBYTE *queued = outbox->messages[slot];

    if (device->signaling.state != AUDIO_CHANNEL_OPEN || outbox->count == AUDIO_OUTBOX ||
        length > AUDIO_MESSAGE_MAX - AVDTP_SINGLE_HEADER)
    {
        return;
    }
    queued[0] = signal_header(label, AVDTP_PACKET_SINGLE, message);
    queued[1] = (UBYTE)(signal & AVDTP_SIGNAL_MASK);
    if (parameters != NULL)
    {
        audio_copy(queued + AVDTP_SINGLE_HEADER, parameters, length);
    }
    outbox->lengths[slot] = (UBYTE)(AVDTP_SINGLE_HEADER + length);
    outbox->count++;
    signal_flush(source, device);
}

/**
 * signal_deliver() - Hand a whole message on.
 * @source: the source
 * @device: the device
 * @message: the message in its single-packet form
 * @length: its length, at least AVDTP_SINGLE_HEADER
 */
static void signal_deliver(struct AudioSource *source, struct AudioDevice *device, const UBYTE *message, ULONG length)
{
    UBYTE label = (UBYTE)(message[0] >> AVDTP_LABEL_SHIFT);
    UBYTE type = (UBYTE)(message[0] & AVDTP_MESSAGE_MASK);
    UBYTE signal = (UBYTE)(message[1] & AVDTP_SIGNAL_MASK);

    if (type == AVDTP_COMMAND)
    {
        acceptor_command(source, device, label, signal, message + AVDTP_SINGLE_HEADER, length - AVDTP_SINGLE_HEADER);
    }
    else
    {
        initiator_answer(source, device, label, type, signal, message + AVDTP_SINGLE_HEADER,
                         length - AVDTP_SINGLE_HEADER);
    }
}

/**
 * signal_start() - A start packet came: begin putting a message together.
 * @source: the source
 * @device: the device
 * @data: the packet
 * @length: its length, at least AVDTP_START_HEADER
 */
static void signal_start(struct AudioSource *source, struct AudioDevice *device, const UBYTE *data, ULONG length)
{
    struct AudioAssembly *assembly = &device->assembly;
    ULONG body = length - AVDTP_START_HEADER;

    if (data[1] == 0 || AVDTP_SINGLE_HEADER + body > AUDIO_SOURCE_SIGNAL_MAX)
    {
        return;
    }
    assembly->data[0] = (UBYTE)(data[0] & ~(AVDTP_PACKET_MASK << AVDTP_PACKET_SHIFT));
    assembly->data[1] = data[2];
    audio_copy(assembly->data + AVDTP_SINGLE_HEADER, data + AVDTP_START_HEADER, body);
    assembly->length = AVDTP_SINGLE_HEADER + body;
    assembly->label = (UBYTE)(data[0] >> AVDTP_LABEL_SHIFT);
    assembly->expected = data[1];
    assembly->received = 1;
    assembly->active = (BOOL)(assembly->expected > 1);
    if (!assembly->active)
    {
        signal_deliver(source, device, assembly->data, assembly->length);
    }
}

/**
 * signal_follow() - A continue or end packet came.
 * @source: the source
 * @device: the device
 * @data: the packet
 * @length: its length, at least AVDTP_FOLLOW_HEADER
 * @end: it is an end packet
 */
static void signal_follow(struct AudioSource *source, struct AudioDevice *device, const UBYTE *data, ULONG length,
                          BOOL end)
{
    struct AudioAssembly *assembly = &device->assembly;
    ULONG body = length - AVDTP_FOLLOW_HEADER;

    if (!assembly->active || (data[0] >> AVDTP_LABEL_SHIFT) != assembly->label ||
        (data[0] & AVDTP_MESSAGE_MASK) != (assembly->data[0] & AVDTP_MESSAGE_MASK) ||
        assembly->length + body > AUDIO_SOURCE_SIGNAL_MAX)
    {
        assembly->active = FALSE;
        return;
    }
    audio_copy(assembly->data + assembly->length, data + AVDTP_FOLLOW_HEADER, body);
    assembly->length += body;
    assembly->received++;
    if (end || assembly->received >= assembly->expected)
    {
        assembly->active = FALSE;
    }
    if (end && assembly->received == assembly->expected)
    {
        signal_deliver(source, device, assembly->data, assembly->length);
    }
}

/**
 * signal_receive() - A packet arrived on a device's signalling channel.
 * @source: the source
 * @device: the device
 * @data: the packet
 * @length: its length in octets
 */
void signal_receive(struct AudioSource *source, struct AudioDevice *device, const UBYTE *data, ULONG length)
{
    if (length < AVDTP_FOLLOW_HEADER)
    {
        return;
    }

    UBYTE packet = (UBYTE)((data[0] >> AVDTP_PACKET_SHIFT) & AVDTP_PACKET_MASK);

    if (packet == AVDTP_PACKET_SINGLE || packet == AVDTP_PACKET_START)
    {
        device->assembly.active = FALSE;
    }
    switch (packet)
    {
    case AVDTP_PACKET_SINGLE:
        if (length >= AVDTP_SINGLE_HEADER)
        {
            signal_deliver(source, device, data, length);
        }
        break;
    case AVDTP_PACKET_START:
        if (length >= AVDTP_START_HEADER)
        {
            signal_start(source, device, data, length);
        }
        break;
    default:
        signal_follow(source, device, data, length, (BOOL)(packet == AVDTP_PACKET_END));
        break;
    }
}
