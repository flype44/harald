/* SPDX-License-Identifier: MPL-2.0 */
/*
 * remote_avctp.c - AVCTP 1.4 on the control channel (AVCTP 4 and 6): the
 * packet header, the transaction label, the profile ID, and fragmented
 * messages in the direction they arrive.
 *
 * A message arrives as one packet or as a start packet, continue packets and
 * an end packet. A fragmented one is assembled into the device's buffer and
 * given on whole; it is dropped, without a word, when anything about it is
 * wrong: AVCTP 6.1.2 asks the receiver to check what the start packet
 * promised (the number of packets, the length of start and continue
 * packets) and to discard what is incomplete, and a lost packet cannot be
 * told apart from a message that was never whole. A new start packet, or a
 * single packet, while one is being assembled drops the old one: the
 * messages of a channel are not interleaved.
 *
 * What is sent is one packet always (remote.h says why). The packets a
 * device cannot take at the moment are kept in order in the device's outbox.
 */

#include "audio/remote_private.h"

/* A message as it arrives, whole. */
struct AvctpMessage
{
    const UBYTE *frame;    /* its AV/C frame */
    ULONG        length;   /* its length in octets */
    UWORD        profile;  /* its profile ID */
    UBYTE        label;    /* its transaction label */
    BOOL         response; /* a response, not a command */
    BOOL         invalid;  /* the IPID bit: the profile ID of the command it answers is not registered */
};

/**
 * avctp_queue() - Keep a packet until the device can be sent to.
 * @device: the device
 * @packet: the packet
 * @length: its length in octets
 *
 * A packet beyond REMOTE_OUTBOX is dropped.
 */
static void avctp_queue(struct RemoteDevice *device, const UBYTE *packet, ULONG length)
{
    if (device->outCount >= REMOTE_OUTBOX)
    {
        return;
    }

    ULONG slot = (device->outHead + device->outCount) % REMOTE_OUTBOX;

    remote_copy(device->out[slot], packet, length);
    device->outLength[slot] = length;
    device->outCount++;
}

/**
 * avctp_transmit() - Send a packet, or keep it when there is no room or something is kept already.
 * @remote: the remote
 * @device: the device, its channel open
 * @packet: the packet
 * @length: its length in octets
 */
static void avctp_transmit(struct Remote *remote, struct RemoteDevice *device, const UBYTE *packet, ULONG length)
{
    if (device->outCount == 0 && remote->ops->send(remote->context, device->channel, packet, length) != REMOTE_SEND_FULL)
    {
        return;
    }
    avctp_queue(device, packet, length);
}

/**
 * remote_avctp_flush() - Send what was kept, now that the device can take it.
 * @remote: the remote
 * @device: the device
 */
void remote_avctp_flush(struct Remote *remote, struct RemoteDevice *device)
{
    while (device->outCount > 0 && device->state == REMOTE_STATE_OPEN)
    {
        UBYTE result = remote->ops->send(remote->context, device->channel, device->out[device->outHead],
                                         device->outLength[device->outHead]);

        if (result == REMOTE_SEND_FULL)
        {
            return;
        }
        device->outHead = (UBYTE)((device->outHead + 1u) % REMOTE_OUTBOX);
        device->outCount--;
    }
}

/**
 * avctp_header() - The first octet of a single packet.
 * @label: the transaction label
 * @response: a response, not a command
 * @invalid: the IPID bit
 *
 * Return: the octet.
 */
static UBYTE avctp_header(UBYTE label, BOOL response, BOOL invalid)
{
    return (UBYTE)((label << AVCTP_LABEL_SHIFT) | (AVCTP_SINGLE << AVCTP_TYPE_SHIFT) |
                   (response ? AVCTP_RESPONSE_BIT : 0) | (invalid ? AVCTP_INVALID_BIT : 0));
}

/**
 * remote_avctp_send() - Send an AV/C frame as one packet.
 * @remote: the remote
 * @device: the device, its channel open
 * @label: the transaction label
 * @response: a response, not a command
 * @frame: the AV/C frame
 * @length: its length in octets
 *
 * Return: FALSE when the packet is more than REMOTE_SEND_MAX or the channel's MTU carries; nothing was sent.
 */
BOOL remote_avctp_send(struct Remote *remote, struct RemoteDevice *device, UBYTE label, BOOL response,
                       const UBYTE *frame, ULONG length)
{
    UBYTE packet[REMOTE_SEND_MAX];
    struct RemoteWriter writer;

    remote_writer_init(&writer, packet, sizeof(packet));
    remote_put_u8(&writer, avctp_header(label, response, FALSE));
    remote_put_be16(&writer, REMOTE_PROFILE_ID);
    remote_put_bytes(&writer, frame, length);
    if (writer.failed || writer.length > device->mtu)
    {
        return FALSE;
    }
    avctp_transmit(remote, device, packet, writer.length);

    return TRUE;
}

/**
 * avctp_invalid() - Answer a command of a profile that is not registered (AVCTP 7.2).
 * @remote: the remote
 * @device: the device
 * @message: the command
 *
 * The answer is the three-octet header with the profile ID copied and the IPID bit set, and nothing else.
 */
static void avctp_invalid(struct Remote *remote, struct RemoteDevice *device, const struct AvctpMessage *message)
{
    UBYTE packet[AVCTP_HEADER_SIZE];
    struct RemoteWriter writer;

    remote_writer_init(&writer, packet, sizeof(packet));
    remote_put_u8(&writer, avctp_header(message->label, TRUE, TRUE));
    remote_put_be16(&writer, message->profile);
    if (device->mtu >= sizeof(packet))
    {
        avctp_transmit(remote, device, packet, writer.length);
    }
}

/**
 * avctp_deliver() - Give a whole message to the layer above.
 * @remote: the remote
 * @device: the device
 * @message: the message
 *
 * A command of another profile is answered, a response of another profile is dropped. A response with the IPID
 * bit is what the device says of our command: it is given on with no frame.
 */
static void avctp_deliver(struct Remote *remote, struct RemoteDevice *device, const struct AvctpMessage *message)
{
    if (!message->response && message->profile != REMOTE_PROFILE_ID)
    {
        avctp_invalid(remote, device, message);
    }
    else if (!message->response)
    {
        remote_target_command(remote, device, message->label, message->frame, message->length);
    }
    else if (message->profile == REMOTE_PROFILE_ID)
    {
        remote_volume_response(remote, device, message->label, message->invalid ? NULL : message->frame,
                               message->length);
    }
}

/**
 * avctp_single() - Take a packet that holds a whole message.
 * @remote: the remote
 * @device: the device
 * @reader: the packet, after its first octet
 * @message: the message, its label, kind and IPID bit read
 */
static void avctp_single(struct Remote *remote, struct RemoteDevice *device, struct Reader *reader,
                         struct AvctpMessage *message)
{
    device->assembling = FALSE;
    message->profile = reader_be16(reader);
    message->length = reader_left(reader);
    message->frame = reader_bytes(reader, message->length);
    if (!reader_failed(reader))
    {
        avctp_deliver(remote, device, message);
    }
}

/**
 * avctp_start() - Take the first packet of a fragmented message.
 * @remote: the remote
 * @device: the device
 * @reader: the packet, after its first octet
 * @message: the message, its label, kind and IPID bit read
 * @total: the length of the whole packet
 *
 * A command of another profile is answered at once and not assembled; so is one too long for REMOTE_FRAME_MAX.
 */
static void avctp_start(struct Remote *remote, struct RemoteDevice *device, struct Reader *reader,
                        struct AvctpMessage *message, ULONG total)
{
    UBYTE count = reader_u8(reader);

    message->profile = reader_be16(reader);
    device->assembling = FALSE;

    ULONG length = reader_left(reader);
    const UBYTE *frame = reader_bytes(reader, length);

    if (reader_failed(reader) || count < AVCTP_START_COUNT_MIN || length > REMOTE_FRAME_MAX)
    {
        return;
    }
    if (message->profile != REMOTE_PROFILE_ID)
    {
        message->frame = frame;
        message->length = length;
        avctp_deliver(remote, device, message);
        return;
    }
    remote_copy(device->assembly, frame, length);
    device->assembling = TRUE;
    device->assemblyLabel = message->label;
    device->assemblyResponse = message->response;
    device->assemblyCount = count;
    device->assemblyReceived = 1;
    device->assemblyPacket = total;
    device->assemblyLength = length;
}

/**
 * avctp_belongs() - Whether a continue or end packet belongs to the message being assembled.
 * @device: the device
 * @message: the packet's label and kind
 * @length: the octets of AV/C frame it carries
 *
 * Return: FALSE with no message being assembled, another label or kind, or more than REMOTE_FRAME_MAX in all.
 */
static BOOL avctp_belongs(const struct RemoteDevice *device, const struct AvctpMessage *message, ULONG length)
{
    return (BOOL)(device->assembling && device->assemblyLabel == message->label &&
                  device->assemblyResponse == message->response &&
                  length <= REMOTE_FRAME_MAX - device->assemblyLength);
}

/**
 * avctp_shaped() - Whether a continue or end packet is what the start packet promised.
 * @device: the device
 * @total: the length of the whole packet
 * @last: the end packet, not a continue packet
 *
 * A continue packet is as long as the start packet and is not the last one counted; an end packet is the last one
 * counted and no longer (AVCTP 6.1.2).
 *
 * Return: TRUE when it is.
 */
static BOOL avctp_shaped(const struct RemoteDevice *device, ULONG total, BOOL last)
{
    BOOL final = (BOOL)(device->assemblyReceived + 1u == device->assemblyCount);

    if (last)
    {
        return (BOOL)(final && total <= device->assemblyPacket);
    }

    return (BOOL)(!final && total == device->assemblyPacket);
}

/**
 * avctp_continue() - Take a continue or end packet.
 * @remote: the remote
 * @device: the device
 * @reader: the packet, after its first octet
 * @message: the packet's label and kind
 * @total: the length of the whole packet
 * @last: the end packet, not a continue packet
 *
 * A packet that does not fit drops the message being assembled; the end packet gives it on.
 */
static void avctp_continue(struct Remote *remote, struct RemoteDevice *device, struct Reader *reader,
                           struct AvctpMessage *message, ULONG total, BOOL last)
{
    ULONG length = reader_left(reader);
    const UBYTE *frame = reader_bytes(reader, length);

    if (reader_failed(reader) || !avctp_belongs(device, message, length) || !avctp_shaped(device, total, last))
    {
        device->assembling = FALSE;
        return;
    }
    remote_copy(device->assembly + device->assemblyLength, frame, length);
    device->assemblyLength += length;
    device->assemblyReceived++;
    if (last)
    {
        device->assembling = FALSE;
        message->profile = REMOTE_PROFILE_ID;
        message->frame = device->assembly;
        message->length = device->assemblyLength;
        avctp_deliver(remote, device, message);
    }
}

/**
 * remote_avctp_receive() - A packet arrived on a device's control channel.
 * @remote: the remote
 * @device: the device
 * @data: the packet
 * @length: its length in octets
 */
void remote_avctp_receive(struct Remote *remote, struct RemoteDevice *device, const UBYTE *data, ULONG length)
{
    struct Reader reader;
    struct AvctpMessage message;

    reader_init(&reader, data, length);

    UBYTE header = reader_u8(&reader);

    if (reader_failed(&reader))
    {
        return;
    }
    remote_clear(&message, sizeof(message));
    message.label = header >> AVCTP_LABEL_SHIFT;
    message.response = (BOOL)((header & AVCTP_RESPONSE_BIT) != 0);
    message.invalid = (BOOL)((header & AVCTP_INVALID_BIT) != 0);
    switch ((header >> AVCTP_TYPE_SHIFT) & AVCTP_TYPE_MASK)
    {
    case AVCTP_SINGLE:
        avctp_single(remote, device, &reader, &message);
        break;
    case AVCTP_START:
        avctp_start(remote, device, &reader, &message, length);
        break;
    case AVCTP_CONTINUE:
        avctp_continue(remote, device, &reader, &message, length, FALSE);
        break;
    default:
        avctp_continue(remote, device, &reader, &message, length, TRUE);
        break;
    }
}

/**
 * remote_avctp_reset() - Forget a message being assembled and what was kept to send.
 * @device: the device
 */
void remote_avctp_reset(struct RemoteDevice *device)
{
    device->assembling = FALSE;
    device->outHead = 0;
    device->outCount = 0;
}
