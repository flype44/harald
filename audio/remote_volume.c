/* SPDX-License-Identifier: MPL-2.0 */
/*
 * remote_volume.c - the device's volume, with us as the controller (AVRCP
 * 5.8 and 6.13): the registration for its volume-changed event, and
 * SetAbsoluteVolume.
 *
 * When the channel is open the remote sends RegisterNotification for the
 * volume event. The device answers INTERIM with its volume now: it holds an
 * absolute volume, the platform is told, and the volume is followed from
 * then on. When the volume changes on the device it answers CHANGED with the
 * new one and the registration is over (AVRCP 6.7.2): the remote registers
 * again at once. A refusal, NOT IMPLEMENTED, a profile ID the device does not
 * know, an answer that is not the one asked for, or no answer in
 * REMOTE_RESPONSE_MS ends the attempt for this channel: the platform is told
 * that there is no absolute volume and nothing more is sent.
 *
 * SetAbsoluteVolume is a CONTROL command, one at a time: a volume asked for
 * while one is under way waits, and only the latest is sent. The device's
 * answer carries the volume it set, which may differ (6.13.2); the platform
 * is told when it does. The device does not complete the registration for a
 * volume we set (6.13.3), so none is expected.
 */

#include "audio/remote_private.h"

/**
 * volume_label() - Choose the transaction label of a command of ours.
 * @device: the device
 *
 * The next one in turn that no outstanding command holds.
 *
 * Return: the label.
 */
static UBYTE volume_label(struct RemoteDevice *device)
{
    do
    {
        device->nextLabel = (UBYTE)((device->nextLabel + 1u) % AVCTP_LABELS);
    } while ((device->registerBusy && device->nextLabel == device->registerLabel) ||
             (device->setBusy && device->nextLabel == device->setLabel));

    return device->nextLabel;
}

/**
 * volume_send() - Send an AVRCP command to the device.
 * @remote: the remote
 * @device: the device
 * @type: the command type: an enum AvcCode
 * @pdu: the PDU ID
 * @parameters: the PDU's parameters
 * @length: their length in octets
 *
 * Return: the label it went under.
 */
static UBYTE volume_send(struct Remote *remote, struct RemoteDevice *device, UBYTE type, UBYTE pdu,
                         const UBYTE *parameters, ULONG length)
{
    UBYTE frame[AVRCP_FRAME_MAX];
    struct RemoteWriter writer;
    UBYTE label = volume_label(device);

    remote_writer_init(&writer, frame, sizeof(frame));
    remote_put_u8(&writer, type);
    remote_put_u8(&writer, AVC_ADDRESS_PANEL);
    remote_put_u8(&writer, AVC_VENDOR_DEPENDENT);
    remote_put_be24(&writer, REMOTE_COMPANY_ID);
    remote_put_u8(&writer, pdu);
    remote_put_u8(&writer, 0);
    remote_put_be16(&writer, (UWORD)length);
    remote_put_bytes(&writer, parameters, length);
    if (!writer.failed)
    {
        (void)remote_avctp_send(remote, device, label, FALSE, frame, writer.length);
    }

    return label;
}

/**
 * volume_register() - Register for the volume-changed event.
 * @remote: the remote
 * @device: the device
 *
 * The device is waited for REMOTE_RESPONSE_MS for its INTERIM answer.
 */
static void volume_register(struct Remote *remote, struct RemoteDevice *device)
{
    const UBYTE parameters[AVRCP_NOTIFY_PARAMETERS] = {AVRCP_EVENT_VOLUME};

    device->registerLabel = volume_send(remote, device, AVC_NOTIFY, AVRCP_REGISTER_NOTIFICATION, parameters,
                                        sizeof(parameters));
    device->registerBusy = TRUE;
    device->awaitInterim = TRUE;
    remote_arm(remote, device, REMOTE_TIMER_REGISTER, REMOTE_RESPONSE_MS);
}

/**
 * remote_volume_start() - The channel is open: ask for the device's volume.
 * @remote: the remote
 * @device: the device
 */
void remote_volume_start(struct Remote *remote, struct RemoteDevice *device)
{
    device->volumeState = REMOTE_VOLUME_TRYING;
    volume_register(remote, device);
}

/**
 * remote_volume_reset() - The channel is gone: forget the volume's state.
 * @device: the device
 *
 * The timers are the caller's. The labels were the channel's: the next channel starts again at the first.
 */
void remote_volume_reset(struct RemoteDevice *device)
{
    device->volumeState = REMOTE_VOLUME_IDLE;
    device->nextLabel = 0;
    device->levelKnown = FALSE;
    device->level = 0;
    device->registerBusy = FALSE;
    device->awaitInterim = FALSE;
    device->setBusy = FALSE;
    device->wantedPending = FALSE;
    device->absoluteTold = FALSE;
    device->absoluteValue = FALSE;
}

/**
 * volume_absolute() - Tell the platform whether the device's volume is ours to set, when that is news.
 * @remote: the remote
 * @device: the device
 * @supported: it is
 */
static void volume_absolute(struct Remote *remote, struct RemoteDevice *device, BOOL supported)
{
    if (device->absoluteTold && device->absoluteValue == supported)
    {
        return;
    }
    device->absoluteTold = TRUE;
    device->absoluteValue = supported;
    remote->ops->absolute(remote->context, device->id, supported);
}

/**
 * volume_report() - Take the volume the device gave, and tell the platform when it is news.
 * @remote: the remote
 * @device: the device
 * @volume: the volume; its top bit is reserved and ignored
 */
static void volume_report(struct Remote *remote, struct RemoteDevice *device, UBYTE volume)
{
    UBYTE level = volume & AVRCP_VOLUME_MASK;

    if (device->levelKnown && device->level == level)
    {
        return;
    }
    device->levelKnown = TRUE;
    device->level = level;
    remote->ops->volume(remote->context, device->id, level);
}

/**
 * volume_fail() - The device has no usable absolute volume on this channel.
 * @remote: the remote
 * @device: the device
 *
 * Nothing outstanding is waited for any more, and nothing is sent until the channel is opened again.
 */
static void volume_fail(struct Remote *remote, struct RemoteDevice *device)
{
    device->volumeState = REMOTE_VOLUME_UNSUPPORTED;
    device->registerBusy = FALSE;
    device->awaitInterim = FALSE;
    device->setBusy = FALSE;
    device->wantedPending = FALSE;
    remote_disarm(device, REMOTE_TIMER_REGISTER);
    remote_disarm(device, REMOTE_TIMER_SET);
    volume_absolute(remote, device, FALSE);
}

/**
 * volume_answer() - Take the first part of an answer to one of our AVRCP commands apart.
 * @frame: the AV/C frame, NULL for the answer of an invalid profile ID
 * @length: its length in octets
 * @pdu: the PDU ID it must answer
 * @parameters: where the PDU's parameters go
 *
 * Return: the response code, 0 (a code no answer has) for a frame that is no answer to the PDU.
 */
static UBYTE volume_answer(const UBYTE *frame, ULONG length, UBYTE pdu, struct Reader *parameters)
{
    struct Reader reader;

    reader_init(parameters, NULL, 0);
    if (frame == NULL)
    {
        return 0;
    }
    reader_init(&reader, frame, length);

    UBYTE code = reader_u8(&reader) & AVC_TYPE_MASK;

    reader_skip(&reader, 1);

    UBYTE opcode = reader_u8(&reader);
    ULONG company = remote_read_be24(&reader);
    UBYTE answered = reader_u8(&reader);

    reader_skip(&reader, 1);

    UWORD size = reader_be16(&reader);

    if (reader_failed(&reader) || opcode != AVC_VENDOR_DEPENDENT || company != REMOTE_COMPANY_ID || answered != pdu ||
        size > reader_left(&reader))
    {
        return 0;
    }
    reader_sub(&reader, parameters, size);

    return code;
}

/**
 * volume_registered() - The device answered the registration.
 * @remote: the remote
 * @device: the device
 * @frame: the AV/C frame, NULL for the answer of an invalid profile ID
 * @length: its length in octets
 *
 * INTERIM or CHANGED with the volume event and a volume: the volume is followed, and a CHANGED, which completes
 * the registration, is followed by another. Anything else ends the attempt.
 */
static void volume_registered(struct Remote *remote, struct RemoteDevice *device, const UBYTE *frame, ULONG length)
{
    struct Reader parameters;
    UBYTE code = volume_answer(frame, length, AVRCP_REGISTER_NOTIFICATION, &parameters);
    UBYTE event = reader_u8(&parameters);
    UBYTE volume = reader_u8(&parameters);

    if ((code != AVC_INTERIM && code != AVC_CHANGED) || reader_failed(&parameters) || event != AVRCP_EVENT_VOLUME)
    {
        volume_fail(remote, device);
        return;
    }
    device->awaitInterim = FALSE;
    remote_disarm(device, REMOTE_TIMER_REGISTER);
    device->volumeState = REMOTE_VOLUME_ACTIVE;
    volume_absolute(remote, device, TRUE);
    volume_report(remote, device, volume);
    if (code == AVC_CHANGED)
    {
        device->registerBusy = FALSE;
        volume_register(remote, device);
    }
}

/**
 * volume_set() - Send SetAbsoluteVolume.
 * @remote: the remote
 * @device: the device
 * @volume: the volume, 0 to REMOTE_VOLUME_MAX
 *
 * The volume is taken as the device's from now on: the answer says if it is not.
 */
static void volume_set(struct Remote *remote, struct RemoteDevice *device, UBYTE volume)
{
    device->levelKnown = TRUE;
    device->level = volume;
    device->setLabel = volume_send(remote, device, AVC_CONTROL, AVRCP_SET_ABSOLUTE_VOLUME, &volume, sizeof(volume));
    device->setBusy = TRUE;
    remote_arm(remote, device, REMOTE_TIMER_SET, REMOTE_RESPONSE_MS);
}

/**
 * volume_set_answered() - The device answered SetAbsoluteVolume.
 * @remote: the remote
 * @device: the device
 * @frame: the AV/C frame, NULL for the answer of an invalid profile ID
 * @length: its length in octets
 *
 * INTERIM is waited on for another REMOTE_RESPONSE_MS. ACCEPTED with the volume set is taken, and a volume that
 * waited is sent now. Anything else ends the attempt.
 */
static void volume_set_answered(struct Remote *remote, struct RemoteDevice *device, const UBYTE *frame, ULONG length)
{
    struct Reader parameters;
    UBYTE code = volume_answer(frame, length, AVRCP_SET_ABSOLUTE_VOLUME, &parameters);
    UBYTE volume = reader_u8(&parameters);

    if (code == AVC_INTERIM)
    {
        remote_arm(remote, device, REMOTE_TIMER_SET, REMOTE_RESPONSE_MS);
        return;
    }
    if (code != AVC_ACCEPTED || reader_failed(&parameters))
    {
        volume_fail(remote, device);
        return;
    }
    device->setBusy = FALSE;
    remote_disarm(device, REMOTE_TIMER_SET);
    volume_report(remote, device, volume);
    if (device->wantedPending)
    {
        device->wantedPending = FALSE;
        if (device->wanted != device->level)
        {
            volume_set(remote, device, device->wanted);
        }
    }
}

/**
 * remote_volume_response() - A response arrived on a device's channel.
 * @remote: the remote
 * @device: the device
 * @label: its transaction label
 * @frame: its AV/C frame, NULL for an answer of an invalid profile ID
 * @length: its length in octets
 *
 * One that answers no command of ours is ignored.
 */
void remote_volume_response(struct Remote *remote, struct RemoteDevice *device, UBYTE label, const UBYTE *frame,
                            ULONG length)
{
    if (device->registerBusy && label == device->registerLabel)
    {
        volume_registered(remote, device, frame, length);
    }
    else if (device->setBusy && label == device->setLabel)
    {
        volume_set_answered(remote, device, frame, length);
    }
}

/**
 * remote_volume_timeout() - A command of ours was not answered in time.
 * @remote: the remote
 * @device: the device
 */
void remote_volume_timeout(struct Remote *remote, struct RemoteDevice *device)
{
    volume_fail(remote, device);
}

/**
 * remote_set_volume() - Set the device's volume.
 * @remote: the remote
 * @device: the platform's name for the device
 * @volume: the volume, 0 to REMOTE_VOLUME_MAX; more is taken as REMOTE_VOLUME_MAX
 *
 * A volume that is the one known is not sent. One asked for while another is under way is sent when that is
 * answered, and the latest wins.
 *
 * Return: FALSE when the device's volume is not ours to set: it has no open channel, has not answered the
 * registration yet, or has no absolute volume. Nothing was sent; the platform scales the samples itself.
 */
BOOL remote_set_volume(struct Remote *remote, ULONG device, UBYTE volume)
{
    struct RemoteDevice *found = remote_find(remote, device);
    UBYTE level = volume < REMOTE_VOLUME_MAX ? volume : (UBYTE)REMOTE_VOLUME_MAX;

    if (found == NULL || found->state != REMOTE_STATE_OPEN || found->volumeState != REMOTE_VOLUME_ACTIVE)
    {
        return FALSE;
    }
    if (found->setBusy)
    {
        found->wanted = level;
        found->wantedPending = TRUE;
    }
    else if (!found->levelKnown || found->level != level)
    {
        volume_set(remote, found, level);
    }

    return TRUE;
}
