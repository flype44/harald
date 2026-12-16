/* SPDX-License-Identifier: MPL-2.0 */
/*
 * remote_target.c - what the device sends us: the AV/C commands of AVRCP 4.1
 * and the AVRCP PDUs a target of Category 1 answers (remote.h lists what
 * is answered and what is not, and the codes of the refusals).
 *
 * Every command gets an answer: one that is not understood is answered NOT
 * IMPLEMENTED or REJECTED with the command's operands, as far as one packet
 * carries them (AV/C returns a refused command's operands). A frame too short
 * to be told from another cannot be answered and is dropped.
 */

#include "audio/remote_private.h"

/* One AVRCP PDU of a target: what it is, what command type it takes and who answers it. */
struct PduHandler
{
    void (*handle)(struct Remote *remote, struct RemoteDevice *device, const struct RemoteCommand *command,
                   struct Reader *parameters); /* answer it; the parameters are exactly as long as the PDU says */
    UBYTE pdu;                                 /* enum AvrcpPdu */
    UBYTE type;                                /* the command type it takes: enum AvcCode */
};

/* The operations a PASS THROUGH command is accepted for. */
static const UBYTE operations[] = {
    REMOTE_OPERATION_VOLUME_UP, REMOTE_OPERATION_VOLUME_DOWN, REMOTE_OPERATION_MUTE,
    REMOTE_OPERATION_PLAY,      REMOTE_OPERATION_STOP,        REMOTE_OPERATION_PAUSE,
    REMOTE_OPERATION_REWIND,    REMOTE_OPERATION_FAST_FORWARD, REMOTE_OPERATION_FORWARD,
    REMOTE_OPERATION_BACKWARD,
};

/**
 * target_echo() - Answer a command with its own frame under another response code.
 * @remote: the remote
 * @device: the device
 * @command: the command
 * @response: the response code
 *
 * Only what one packet carries of the frame is sent.
 */
static void target_echo(struct Remote *remote, struct RemoteDevice *device, const struct RemoteCommand *command,
                        UBYTE response)
{
    UBYTE frame[AVRCP_FRAME_MAX];
    ULONG length = command->length < sizeof(frame) ? command->length : sizeof(frame);

    remote_copy(frame, command->frame, length);
    frame[0] = response;
    (void)remote_avctp_send(remote, device, command->label, TRUE, frame, length);
}

/**
 * target_info() - Answer UNIT INFO or SUBUNIT INFO.
 * @remote: the remote
 * @device: the device
 * @command: the command
 * @first: the first operand of the answer
 * @second: the second operand
 * @rest: the other three operands
 */
static void target_info(struct Remote *remote, struct RemoteDevice *device, const struct RemoteCommand *command,
                        UBYTE first, UBYTE second, ULONG rest)
{
    UBYTE frame[AVRCP_FRAME_MAX];
    struct RemoteWriter writer;

    remote_writer_init(&writer, frame, sizeof(frame));
    remote_put_u8(&writer, AVC_STABLE);
    remote_put_u8(&writer, AVC_ADDRESS_UNIT);
    remote_put_u8(&writer, command->opcode);
    remote_put_u8(&writer, first);
    remote_put_u8(&writer, second);
    remote_put_be24(&writer, rest);
    (void)remote_avctp_send(remote, device, command->label, TRUE, frame, writer.length);
}

/**
 * target_unit_info() - Answer UNIT INFO (AVRCP 4.2.1).
 * @remote: the remote
 * @device: the device
 * @command: the command
 *
 * The unit is a Panel and has no company ID of its own.
 */
static void target_unit_info(struct Remote *remote, struct RemoteDevice *device, const struct RemoteCommand *command)
{
    if (command->address != AVC_ADDRESS_UNIT)
    {
        target_echo(remote, device, command, AVC_NOT_IMPLEMENTED);
    }
    else if (command->type != AVC_STATUS)
    {
        target_echo(remote, device, command, AVC_REJECTED);
    }
    else
    {
        target_info(remote, device, command, AVC_UNIT_INFO_OPERAND, AVC_PANEL_TYPE, AVC_COMPANY_NONE);
    }
}

/**
 * target_subunit_info() - Answer SUBUNIT INFO (AVRCP 4.2.2).
 * @remote: the remote
 * @device: the device
 * @command: the command
 *
 * Page 0 has the Panel subunit, its maximum ID 0, and nothing else; the page is returned as it came.
 */
static void target_subunit_info(struct Remote *remote, struct RemoteDevice *device,
                                const struct RemoteCommand *command)
{
    struct Reader operands = command->operands;
    UBYTE page = reader_u8(&operands);

    if (command->address != AVC_ADDRESS_UNIT)
    {
        target_echo(remote, device, command, AVC_NOT_IMPLEMENTED);
    }
    else if (command->type != AVC_STATUS || reader_failed(&operands) ||
             ((page >> AVC_PAGE_SHIFT) & AVC_PAGE_MASK) != 0)
    {
        target_echo(remote, device, command, AVC_REJECTED);
    }
    else
    {
        target_info(remote, device, command, page, AVC_PANEL_TYPE, AVC_COMPANY_NONE);
    }
}

/**
 * remote_target_release() - Release the button that is held down.
 * @remote: the remote
 * @device: the device
 *
 * The platform is told when one was held.
 */
void remote_target_release(struct Remote *remote, struct RemoteDevice *device)
{
    UBYTE operation = device->held;

    if (operation == 0)
    {
        return;
    }
    device->held = 0;
    remote_disarm(device, REMOTE_TIMER_PRESS);
    remote->ops->button(remote->context, device->id, operation, FALSE);
}

/**
 * target_button() - A button went down or up.
 * @remote: the remote
 * @device: the device
 * @operation: the operation: an enum RemoteOperation
 * @down: down, not up
 *
 * A press repeated while held tells nothing and holds the button another REMOTE_PRESS_MS; a press of another
 * releases the one held first; a release of one not held tells nothing.
 */
static void target_button(struct Remote *remote, struct RemoteDevice *device, UBYTE operation, BOOL down)
{
    if (!down)
    {
        if (device->held == operation)
        {
            remote_target_release(remote, device);
        }
        return;
    }
    if (device->held != operation)
    {
        remote_target_release(remote, device);
        device->held = operation;
        remote->ops->button(remote->context, device->id, operation, TRUE);
    }
    remote_arm(remote, device, REMOTE_TIMER_PRESS, REMOTE_PRESS_MS);
}

/**
 * target_known() - Whether an operation is one that is accepted.
 * @operation: the operation ID
 *
 * Return: TRUE when it is in enum RemoteOperation.
 */
static BOOL target_known(UBYTE operation)
{
    for (ULONG index = 0; index < sizeof(operations); index++)
    {
        if (operations[index] == operation)
        {
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * target_pass_through() - Answer a PASS THROUGH command (AVRCP 4.4.1).
 * @remote: the remote
 * @device: the device
 * @command: the command
 *
 * An operation of enum RemoteOperation, press or release, is ACCEPTED with the command's operands and reported.
 * An address that is not Panel, and an operation ID that is not one of those, the vendor unique one included, are
 * NOT IMPLEMENTED. A command that is not CONTROL, one whose operands end early or are longer than its data
 * length says, and one of these operations with data, are REJECTED.
 */
static void target_pass_through(struct Remote *remote, struct RemoteDevice *device,
                                const struct RemoteCommand *command)
{
    struct Reader operands = command->operands;
    UBYTE state = reader_u8(&operands);
    UBYTE data = reader_u8(&operands);
    UBYTE operation = state & AVC_OPERATION_MASK;

    if (command->address != AVC_ADDRESS_PANEL)
    {
        target_echo(remote, device, command, AVC_NOT_IMPLEMENTED);
    }
    else if (command->type != AVC_CONTROL || reader_failed(&operands))
    {
        target_echo(remote, device, command, AVC_REJECTED);
    }
    else if (!target_known(operation))
    {
        target_echo(remote, device, command, AVC_NOT_IMPLEMENTED);
    }
    else if (data != 0 || reader_left(&operands) != 0)
    {
        target_echo(remote, device, command, AVC_REJECTED);
    }
    else
    {
        target_echo(remote, device, command, AVC_ACCEPTED);
        target_button(remote, device, operation, (BOOL)((state & AVC_STATE_RELEASE) == 0));
    }
}

/**
 * target_reply() - Answer with an AVRCP PDU.
 * @remote: the remote
 * @device: the device
 * @to: the command, or what is left of one: its label and address
 * @response: the response code
 * @pdu: the PDU ID
 * @parameters: the PDU's parameters
 * @length: their length in octets
 */
static void target_reply(struct Remote *remote, struct RemoteDevice *device, const struct RemoteCommand *to,
                         UBYTE response, UBYTE pdu, const UBYTE *parameters, ULONG length)
{
    UBYTE frame[AVRCP_FRAME_MAX];
    struct RemoteWriter writer;

    remote_writer_init(&writer, frame, sizeof(frame));
    remote_put_u8(&writer, response);
    remote_put_u8(&writer, to->address);
    remote_put_u8(&writer, AVC_VENDOR_DEPENDENT);
    remote_put_be24(&writer, REMOTE_COMPANY_ID);
    remote_put_u8(&writer, pdu);
    remote_put_u8(&writer, 0);
    remote_put_be16(&writer, (UWORD)length);
    remote_put_bytes(&writer, parameters, length);
    if (!writer.failed)
    {
        (void)remote_avctp_send(remote, device, to->label, TRUE, frame, writer.length);
    }
}

/**
 * target_reject() - Refuse an AVRCP PDU with an error code (AVRCP 6.15.1).
 * @remote: the remote
 * @device: the device
 * @command: the command
 * @pdu: the PDU ID to answer under
 * @code: an enum AvrcpError
 */
static void target_reject(struct Remote *remote, struct RemoteDevice *device, const struct RemoteCommand *command,
                          UBYTE pdu, UBYTE code)
{
    target_reply(remote, device, command, AVC_REJECTED, pdu, &code, sizeof(code));
}

/**
 * pdu_capabilities() - Answer GetCapabilities (AVRCP 6.4.1).
 * @remote: the remote
 * @device: the device
 * @command: the command
 * @parameters: the capability ID
 *
 * The company IDs are the Bluetooth SIG's alone; the events are playback status changed and track changed.
 */
static void pdu_capabilities(struct Remote *remote, struct RemoteDevice *device, const struct RemoteCommand *command,
                             struct Reader *parameters)
{
    UBYTE capability = reader_u8(parameters);
    UBYTE reply[AVRCP_FRAME_MAX];
    struct RemoteWriter writer;

    remote_writer_init(&writer, reply, sizeof(reply));
    remote_put_u8(&writer, capability);
    if (reader_failed(parameters) || reader_left(parameters) != 0)
    {
        target_reject(remote, device, command, AVRCP_GET_CAPABILITIES, AVRCP_ERROR_PARAMETER_CONTENT);
        return;
    }
    if (capability == AVRCP_CAPABILITY_COMPANY)
    {
        remote_put_u8(&writer, 1);
        remote_put_be24(&writer, REMOTE_COMPANY_ID);
    }
    else if (capability == AVRCP_CAPABILITY_EVENTS)
    {
        remote_put_u8(&writer, AVRCP_CAPABILITY_EVENTS_COUNT);
        remote_put_u8(&writer, AVRCP_EVENT_PLAYBACK_STATUS);
        remote_put_u8(&writer, AVRCP_EVENT_TRACK_CHANGED);
    }
    else
    {
        target_reject(remote, device, command, AVRCP_GET_CAPABILITIES, AVRCP_ERROR_INVALID_PARAMETER);
        return;
    }
    target_reply(remote, device, command, AVC_STABLE, AVRCP_GET_CAPABILITIES, reply, writer.length);
}

/**
 * pdu_play_status() - Answer GetPlayStatus (AVRCP 6.7.1).
 * @remote: the remote
 * @device: the device
 * @command: the command
 * @parameters: none
 *
 * The length and the position of the track are not known.
 */
static void pdu_play_status(struct Remote *remote, struct RemoteDevice *device, const struct RemoteCommand *command,
                            struct Reader *parameters)
{
    UBYTE reply[AVRCP_FRAME_MAX];
    struct RemoteWriter writer;

    if (reader_left(parameters) != 0)
    {
        target_reject(remote, device, command, AVRCP_GET_PLAY_STATUS, AVRCP_ERROR_PARAMETER_CONTENT);
        return;
    }
    remote_writer_init(&writer, reply, sizeof(reply));
    remote_put_be32(&writer, AVRCP_UNKNOWN);
    remote_put_be32(&writer, AVRCP_UNKNOWN);
    remote_put_u8(&writer, remote->playback);
    target_reply(remote, device, command, AVC_STABLE, AVRCP_GET_PLAY_STATUS, reply, writer.length);
}

/**
 * pdu_element_attributes() - Answer GetElementAttributes (AVRCP 6.6.1).
 * @remote: the remote
 * @device: the device
 * @command: the command
 * @parameters: the identifier (0, the playing track, is all there is), the number of attributes asked for and their IDs
 *
 * No track is selected: the answer is the one attribute the specification demands, the title, of no length.
 */
static void pdu_element_attributes(struct Remote *remote, struct RemoteDevice *device,
                                   const struct RemoteCommand *command, struct Reader *parameters)
{
    UBYTE reply[AVRCP_FRAME_MAX];
    struct RemoteWriter writer;

    ULONG identifierHigh = reader_be32(parameters);
    ULONG identifierLow = reader_be32(parameters);
    UBYTE count = reader_u8(parameters);

    reader_skip(parameters, count * AVRCP_ATTRIBUTE_SIZE);
    if (reader_failed(parameters) || reader_left(parameters) != 0 || identifierHigh != 0 || identifierLow != 0)
    {
        target_reject(remote, device, command, AVRCP_GET_ELEMENT_ATTRIBUTES, AVRCP_ERROR_PARAMETER_CONTENT);
        return;
    }
    remote_writer_init(&writer, reply, sizeof(reply));
    remote_put_u8(&writer, 1);
    remote_put_be32(&writer, AVRCP_TITLE_ATTRIBUTE);
    remote_put_be16(&writer, AVRCP_CHARSET_UTF8);
    remote_put_be16(&writer, 0);
    target_reply(remote, device, command, AVC_STABLE, AVRCP_GET_ELEMENT_ATTRIBUTES, reply, writer.length);
}

/**
 * target_playback_reply() - Tell a device what the playback status is.
 * @remote: the remote
 * @device: the device
 * @label: the label of its registration
 * @response: AVC_INTERIM or AVC_CHANGED
 */
static void target_playback_reply(struct Remote *remote, struct RemoteDevice *device, UBYTE label, UBYTE response)
{
    const struct RemoteCommand to = {.label = label, .address = AVC_ADDRESS_PANEL};
    const UBYTE reply[] = {AVRCP_EVENT_PLAYBACK_STATUS, remote->playback};

    target_reply(remote, device, &to, response, AVRCP_REGISTER_NOTIFICATION, reply, sizeof(reply));
}

/**
 * pdu_register() - Answer RegisterNotification (AVRCP 6.7.2).
 * @remote: the remote
 * @device: the device
 * @command: the command
 * @parameters: the event ID and the playback interval
 *
 * Playback status changed and track changed are answered INTERIM; the first is completed by remote_playback(),
 * the second never. Another event is refused.
 */
static void pdu_register(struct Remote *remote, struct RemoteDevice *device, const struct RemoteCommand *command,
                         struct Reader *parameters)
{
    UBYTE event = reader_u8(parameters);
    UBYTE track[1 + AVRCP_NO_TRACK_OCTETS] = {AVRCP_EVENT_TRACK_CHANGED};

    if (reader_failed(parameters) || reader_left(parameters) != AVRCP_NOTIFY_PARAMETERS - 1u)
    {
        target_reject(remote, device, command, AVRCP_REGISTER_NOTIFICATION, AVRCP_ERROR_PARAMETER_CONTENT);
    }
    else if (event == AVRCP_EVENT_PLAYBACK_STATUS)
    {
        device->playRegistered = TRUE;
        device->playLabel = command->label;
        target_playback_reply(remote, device, command->label, AVC_INTERIM);
    }
    else if (event == AVRCP_EVENT_TRACK_CHANGED)
    {
        device->trackRegistered = TRUE;
        device->trackLabel = command->label;
        for (ULONG index = 1; index < sizeof(track); index++)
        {
            track[index] = AVC_UNUSED;
        }
        target_reply(remote, device, command, AVC_INTERIM, AVRCP_REGISTER_NOTIFICATION, track, sizeof(track));
    }
    else
    {
        target_reject(remote, device, command, AVRCP_REGISTER_NOTIFICATION, AVRCP_ERROR_INVALID_PARAMETER);
    }
}

/**
 * remote_playback() - The player started, paused or stopped.
 * @remote: the remote
 * @status: what it does now: an enum RemotePlayback
 *
 * A device that registered for the change is told, and its registration is over. What the device is told
 * afterwards is the new status.
 */
void remote_playback(struct Remote *remote, UBYTE status)
{
    if (status == remote->playback)
    {
        return;
    }
    remote->playback = status;
    for (ULONG slot = 0; slot < REMOTE_DEVICES; slot++)
    {
        struct RemoteDevice *device = &remote->devices[slot];

        if (device->used && device->playRegistered)
        {
            device->playRegistered = FALSE;
            target_playback_reply(remote, device, device->playLabel, AVC_CHANGED);
        }
    }
}

static const struct PduHandler handlers[] = {
    {pdu_capabilities, AVRCP_GET_CAPABILITIES, AVC_STATUS},
    {pdu_element_attributes, AVRCP_GET_ELEMENT_ATTRIBUTES, AVC_STATUS},
    {pdu_play_status, AVRCP_GET_PLAY_STATUS, AVC_STATUS},
    {pdu_register, AVRCP_REGISTER_NOTIFICATION, AVC_NOTIFY},
};

/**
 * target_handler() - Find the handler of a PDU.
 * @pdu: the PDU ID
 *
 * Return: its entry, NULL for a PDU that is not handled.
 */
static const struct PduHandler *target_handler(UBYTE pdu)
{
    for (ULONG index = 0; index < sizeof(handlers) / sizeof(handlers[0]); index++)
    {
        if (handlers[index].pdu == pdu)
        {
            return &handlers[index];
        }
    }

    return NULL;
}

/**
 * target_pdu() - Answer an AVRCP PDU (AVRCP 6.3.1).
 * @remote: the remote
 * @device: the device
 * @command: the command
 * @operands: what follows the company ID
 *
 * A frame that ends inside the PDU header is REJECTED with its operands. The PDU is refused with an error code
 * when it is fragmented, when it is not one of the handled PDUs or not of the command type it takes, and when
 * its length is not the octets that follow; else it is answered.
 */
static void target_pdu(struct Remote *remote, struct RemoteDevice *device, const struct RemoteCommand *command,
                       struct Reader *operands)
{
    UBYTE pdu = reader_u8(operands);
    UBYTE packet = reader_u8(operands) & AVRCP_PACKET_TYPE_MASK;
    UWORD length = reader_be16(operands);
    const struct PduHandler *handler = target_handler(pdu);
    struct Reader parameters;

    if (reader_failed(operands))
    {
        target_echo(remote, device, command, AVC_REJECTED);
    }
    else if (packet != 0 || handler == NULL || handler->type != command->type)
    {
        target_reject(remote, device, command, pdu, AVRCP_ERROR_INVALID_COMMAND);
    }
    else if (length != reader_left(operands))
    {
        target_reject(remote, device, command, pdu, AVRCP_ERROR_PARAMETER_CONTENT);
    }
    else
    {
        reader_sub(operands, &parameters, length);
        handler->handle(remote, device, command, &parameters);
    }
}

/**
 * target_vendor() - Answer a VENDOR DEPENDENT command (AVRCP 4.3.1).
 * @remote: the remote
 * @device: the device
 * @command: the command
 *
 * A frame that ends inside the company ID is REJECTED with its operands. A company ID other than the Bluetooth
 * SIG's, or an address that is not Panel or Unit, is NOT IMPLEMENTED. The rest is an AVRCP PDU.
 */
static void target_vendor(struct Remote *remote, struct RemoteDevice *device, const struct RemoteCommand *command)
{
    struct Reader operands = command->operands;
    ULONG company = remote_read_be24(&operands);

    if (reader_failed(&operands))
    {
        target_echo(remote, device, command, AVC_REJECTED);
    }
    else if (company != REMOTE_COMPANY_ID ||
             (command->address != AVC_ADDRESS_PANEL && command->address != AVC_ADDRESS_UNIT))
    {
        target_echo(remote, device, command, AVC_NOT_IMPLEMENTED);
    }
    else
    {
        target_pdu(remote, device, command, &operands);
    }
}

/**
 * remote_target_command() - An AV/C command arrived.
 * @remote: the remote
 * @device: the device
 * @label: its transaction label
 * @frame: the AV/C frame
 * @length: its length in octets
 *
 * A frame of fewer than the three header octets is dropped.
 */
void remote_target_command(struct Remote *remote, struct RemoteDevice *device, UBYTE label, const UBYTE *frame,
                           ULONG length)
{
    struct RemoteCommand command;
    struct Reader reader;

    reader_init(&reader, frame, length);
    command.type = reader_u8(&reader) & AVC_TYPE_MASK;
    command.address = reader_u8(&reader);
    command.opcode = reader_u8(&reader);
    if (reader_failed(&reader))
    {
        return;
    }
    command.frame = frame;
    command.length = length;
    command.label = label;
    command.operands = reader;
    switch (command.opcode)
    {
    case AVC_UNIT_INFO:
        target_unit_info(remote, device, &command);
        break;
    case AVC_SUBUNIT_INFO:
        target_subunit_info(remote, device, &command);
        break;
    case AVC_PASS_THROUGH:
        target_pass_through(remote, device, &command);
        break;
    case AVC_VENDOR_DEPENDENT:
        target_vendor(remote, device, &command);
        break;
    default:
        target_echo(remote, device, &command, AVC_NOT_IMPLEMENTED);
        break;
    }
}

/**
 * remote_target_reset() - Forget what the device registered for.
 * @device: the device
 */
void remote_target_reset(struct RemoteDevice *device)
{
    device->playRegistered = FALSE;
    device->trackRegistered = FALSE;
}
