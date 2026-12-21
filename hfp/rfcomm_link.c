/* SPDX-License-Identifier: MPL-2.0 */
/*
 * rfcomm_link.c - the frames of a session (RFCOMM 4.2, 5.1.3; TS 07.10 5.3,
 * 5.4): what a SABM, UA, DM, DISC or UIH frame of the device does, how
 * ours are addressed, and the data of a port going out under credit-based
 * flow control (RFCOMM 6.5).
 *
 * The C/R bit of an address (TS 07.10 5.2.1.2, Table 1): a command of the
 * session's initiator has it set, one of the responder clear; a response
 * the other way round. A UIH frame is addressed as a command whatever it
 * carries (TS 07.10 5.4.3.1, RFCOMM 5.1.3).
 */

#include "hfp/rfcomm_private.h"

/**
 * send_raw() - Hand a frame to the platform.
 * @rfcomm: the multiplexer
 * @session: its session
 * @frame: the frame
 * @length: its length
 *
 * Return: an enum RfcommSend; a channel without room is remembered until it is writable.
 */
static UBYTE send_raw(struct Rfcomm *rfcomm, struct RfcommSession *session, const UBYTE *frame, ULONG length)
{
    UBYTE result = rfcomm->ops->send(rfcomm->context, session->channel, frame, length);

    if (result == RFCOMM_SEND_FULL)
    {
        session->full = TRUE;
    }

    return result;
}

/**
 * rfcomm_send_frame() - Send a SABM, UA, DM or DISC frame, with its P/F bit set.
 * @rfcomm: the multiplexer
 * @session: the session
 * @dlci: the DLCI
 * @control: an enum RfcommControl
 * @command: it is a command (SABM, DISC), not a response (UA, DM)
 */
void rfcomm_send_frame(struct Rfcomm *rfcomm, struct RfcommSession *session, UBYTE dlci, UBYTE control, BOOL command)
{
    UBYTE frame[RFCOMM_FRAME_OVERHEAD];
    BOOL cr = command ? session->initiator : !session->initiator;
    ULONG length = rfcomm_frame_build(frame, rfcomm_address(dlci, cr), (UBYTE)(control | RFCOMM_POLL), NULL, 0, NULL);

    (void)send_raw(rfcomm, session, frame, length);
}

/**
 * rfcomm_send_message() - Send a control message on DLCI 0.
 * @rfcomm: the multiplexer
 * @session: the session
 * @type: an enum RfcommType
 * @command: it is a command, not a response
 * @values: its values
 * @length: their length, at most RFCOMM_MESSAGE_VALUES_MAX
 */
void rfcomm_send_message(struct Rfcomm *rfcomm, struct RfcommSession *session, UBYTE type, BOOL command,
                         const UBYTE *values, ULONG length)
{
    UBYTE message[RFCOMM_MESSAGE_VALUES_MAX + RFCOMM_MESSAGE_HEADER];
    UBYTE frame[sizeof(message) + RFCOMM_FRAME_OVERHEAD];

    if (length > RFCOMM_MESSAGE_VALUES_MAX)
    {
        return;
    }
    message[0] = (UBYTE)(type | RFCOMM_EA | (command ? RFCOMM_CR : 0u));
    message[1] = (UBYTE)((length << RFCOMM_LENGTH_SHIFT) | RFCOMM_EA);
    for (ULONG index = 0; index < length; index++)
    {
        message[RFCOMM_MESSAGE_HEADER + index] = values[index];
    }

    ULONG size = rfcomm_frame_build(frame, rfcomm_address(0, session->initiator), RFCOMM_UIH, message,
                                    length + RFCOMM_MESSAGE_HEADER, NULL);

    (void)send_raw(rfcomm, session, frame, size);
}

/**
 * credits_owed() - The credits to give the device with the next frame of a port.
 * @session: the port's session
 * @port: the port
 *
 * Return: how many: none while it has more than RFCOMM_CREDITS_LOW, or without credit-based flow control.
 */
static UBYTE credits_owed(const struct RfcommSession *session, const struct RfcommPort *port)
{
    if (!session->creditBased || port->granted > RFCOMM_CREDITS_LOW)
    {
        return 0;
    }

    return (UBYTE)(RFCOMM_CREDITS_GIVEN - port->granted);
}

/**
 * send_data() - Send one UIH frame of a port: data, credits, or both.
 * @rfcomm: the multiplexer
 * @session: the port's session
 * @port: the port
 * @length: the octets of its outbox to send, possibly none
 * @give: the credits to give, 0 for no credit octet
 *
 * Return: an enum RfcommSend.
 */
static UBYTE send_data(struct Rfcomm *rfcomm, struct RfcommSession *session, struct RfcommPort *port, ULONG length,
                       UBYTE give)
{
    UBYTE frame[RFCOMM_FRAME_SIZE + RFCOMM_FRAME_OVERHEAD];
    UBYTE control = give != 0 ? (UBYTE)(RFCOMM_UIH | RFCOMM_POLL) : (UBYTE)RFCOMM_UIH;
    ULONG size = rfcomm_frame_build(frame, rfcomm_address(port->dlci, session->initiator), control, port->outbox,
                                    length, give != 0 ? &give : NULL);
    UBYTE result = send_raw(rfcomm, session, frame, size);

    if (result == RFCOMM_SEND_DONE)
    {
        port->granted = (UBYTE)(port->granted + give);
    }

    return result;
}

/**
 * take_sent() - Take sent octets out of a port's outbox.
 * @port: the port
 * @length: how many were sent
 */
static void take_sent(struct RfcommPort *port, ULONG length)
{
    for (ULONG index = length; index < port->outLength; index++)
    {
        port->outbox[index - length] = port->outbox[index];
    }
    port->outLength -= length;
}

/**
 * may_send() - Whether a port may send a frame of data now.
 * @session: its session
 * @port: the port
 *
 * Return: TRUE when it is open, has data, the channel has room and, under credits, it holds one.
 */
static BOOL may_send(const struct RfcommSession *session, const struct RfcommPort *port)
{
    return (BOOL)(port->state == RFCOMM_PORT_OPEN && port->outLength > 0 && !session->full &&
                  (!session->creditBased || port->credits > 0));
}

/**
 * flush_frame() - Send one frame of what waits on a port.
 * @rfcomm: the multiplexer
 * @session: its session
 * @port: the port
 *
 * Return: TRUE when it went and more may follow; FALSE when the channel is full or refused it, and then what waits
 * is kept or, refused for good, dropped.
 */
static BOOL flush_frame(struct Rfcomm *rfcomm, struct RfcommSession *session, struct RfcommPort *port)
{
    UBYTE give = credits_owed(session, port);
    ULONG room = give != 0 ? port->frameSize - 1u : port->frameSize;
    ULONG length = port->outLength < room ? port->outLength : room;
    UBYTE result = send_data(rfcomm, session, port, length, give);

    if (result != RFCOMM_SEND_DONE)
    {
        if (result == RFCOMM_SEND_FAILED)
        {
            port->outLength = 0;
        }
        return FALSE;
    }
    if (session->creditBased)
    {
        port->credits--;
    }
    take_sent(port, length);

    return TRUE;
}

/**
 * rfcomm_flush() - Send what waits on a port as far as credits and room allow, and give credits back when they run
 * low.
 * @rfcomm: the multiplexer
 * @port: the port
 *
 * A frame carries at most the frame size, one octet less with a credit
 * octet (RFCOMM 6.5.2). Without a frame of data to carry them the credits go
 * in an empty frame, which needs no credit of ours.
 */
void rfcomm_flush(struct Rfcomm *rfcomm, struct RfcommPort *port)
{
    if (port->session == RFCOMM_SESSION_NONE || rfcomm->sessions[port->session].state != RFCOMM_SESSION_OPEN)
    {
        return;
    }

    struct RfcommSession *session = &rfcomm->sessions[port->session];

    while (may_send(session, port) && flush_frame(rfcomm, session, port))
    {
    }

    UBYTE give = credits_owed(session, port);

    if (give != 0 && port->state == RFCOMM_PORT_OPEN && !session->full)
    {
        (void)send_data(rfcomm, session, port, 0, give);
    }
}

/**
 * sabm_port() - The port a device's SABM opens: one its PN made, or a new one to a server channel of ours.
 * @rfcomm: the multiplexer
 * @session: the session
 * @dlci: the DLCI
 *
 * Return: the port, NULL for a DLCI nobody serves or before the multiplexer runs.
 */
static struct RfcommPort *sabm_port(struct Rfcomm *rfcomm, struct RfcommSession *session, UBYTE dlci)
{
    UBYTE server = (UBYTE)(dlci >> RFCOMM_SERVER_SHIFT);
    struct RfcommPort *port = rfcomm_port_of(rfcomm, session, dlci);

    if (port != NULL || session->state != RFCOMM_SESSION_OPEN || !rfcomm_serves(rfcomm, server))
    {
        return port;
    }
    port = rfcomm_port_new(rfcomm, session->device, server, FALSE);
    if (port != NULL)
    {
        port->session = rfcomm_session_index(rfcomm, session);
        port->dlci = dlci;
    }

    return port;
}

/**
 * link_sabm() - The device opens the multiplexer, or a port to a server channel of ours.
 * @rfcomm: the multiplexer
 * @session: the session
 * @dlci: the DLCI
 *
 * A port to a channel nobody serves, or before the multiplexer runs, is refused with DM; one open already is
 * acknowledged again.
 */
static void link_sabm(struct Rfcomm *rfcomm, struct RfcommSession *session, UBYTE dlci)
{
    if (dlci == 0)
    {
        rfcomm_send_frame(rfcomm, session, 0, RFCOMM_UA, FALSE);
        if (session->state == RFCOMM_SESSION_ACCEPTING)
        {
            rfcomm_session_up(rfcomm, session);
        }
        return;
    }

    struct RfcommPort *port = sabm_port(rfcomm, session, dlci);

    if (port == NULL || port->initiator || port->state == RFCOMM_PORT_OPEN)
    {
        BOOL open = (BOOL)(port != NULL && port->state == RFCOMM_PORT_OPEN);

        rfcomm_send_frame(rfcomm, session, dlci, open ? RFCOMM_UA : RFCOMM_DM, FALSE);
        return;
    }
    rfcomm_send_frame(rfcomm, session, dlci, RFCOMM_UA, FALSE);
    rfcomm_port_opened(rfcomm, port);
}

/**
 * link_ua() - The device took our SABM: the multiplexer runs, or our port is open.
 * @rfcomm: the multiplexer
 * @session: the session
 * @dlci: the DLCI
 */
static void link_ua(struct Rfcomm *rfcomm, struct RfcommSession *session, UBYTE dlci)
{
    if (dlci == 0)
    {
        if (session->state == RFCOMM_SESSION_STARTING)
        {
            rfcomm_session_up(rfcomm, session);
        }
        return;
    }

    struct RfcommPort *port = rfcomm_port_of(rfcomm, session, dlci);

    if (port != NULL && port->state == RFCOMM_PORT_CONNECTING)
    {
        rfcomm_port_opened(rfcomm, port);
    }
}

/**
 * link_end() - The device refused a port (DM) or closed it (DISC): the port ends, and a session left without
 * ports by a refusal ends with it.
 * @rfcomm: the multiplexer
 * @session: the session
 * @dlci: the DLCI; 0 ends the session
 * @refused: it was DM
 */
static void link_end(struct Rfcomm *rfcomm, struct RfcommSession *session, UBYTE dlci, BOOL refused)
{
    if (dlci == 0)
    {
        rfcomm_session_end(rfcomm, session, TRUE);
        return;
    }

    struct RfcommPort *port = rfcomm_port_of(rfcomm, session, dlci);

    if (port == NULL)
    {
        return;
    }
    rfcomm_port_end(rfcomm, port);
    if (refused && port->initiator)
    {
        UBYTE index = rfcomm_session_index(rfcomm, session);
        BOOL others = FALSE;

        for (ULONG slot = 0; slot < RFCOMM_PORTS; slot++)
        {
            others = (BOOL)(others || (rfcomm->ports[slot].used && rfcomm->ports[slot].session == index));
        }
        if (!others)
        {
            rfcomm_session_end(rfcomm, session, TRUE);
        }
    }
}

/**
 * link_disc() - The device closes a port, or the multiplexer: UA, or DM for a port that is not open.
 * @rfcomm: the multiplexer
 * @session: the session
 * @dlci: the DLCI
 */
static void link_disc(struct Rfcomm *rfcomm, struct RfcommSession *session, UBYTE dlci)
{
    const struct RfcommPort *port = rfcomm_port_of(rfcomm, session, dlci);
    BOOL open = (BOOL)(dlci == 0 || (port != NULL && port->state == RFCOMM_PORT_OPEN));

    rfcomm_send_frame(rfcomm, session, dlci, open ? RFCOMM_UA : RFCOMM_DM, FALSE);
    link_end(rfcomm, session, dlci, FALSE);
}

/**
 * link_data() - A UIH frame on a port: its credits, then its data to the platform.
 * @rfcomm: the multiplexer
 * @session: the session
 * @frame: the frame
 *
 * A frame on a port that is not open is dropped.
 */
static void link_data(struct Rfcomm *rfcomm, struct RfcommSession *session, const struct RfcommFrame *frame)
{
    struct RfcommPort *port = rfcomm_port_of(rfcomm, session, frame->dlci);

    if (port == NULL || port->state != RFCOMM_PORT_OPEN)
    {
        return;
    }

    ULONG credits = (ULONG)port->credits + frame->credits;

    port->credits = credits > RFCOMM_CREDITS_MAX ? (UBYTE)RFCOMM_CREDITS_MAX : (UBYTE)credits;
    if (frame->length > 0)
    {
        if (port->granted > 0)
        {
            port->granted--;
        }
        rfcomm->ops->data(rfcomm->context, rfcomm_port_number(rfcomm, port), frame->info, frame->length);
    }
    if (port->used)
    {
        rfcomm_flush(rfcomm, port);
    }
}

/**
 * rfcomm_link_frame() - Take a frame of the device.
 * @rfcomm: the multiplexer
 * @session: the session it came on
 * @frame: the frame, its FCS checked
 */
void rfcomm_link_frame(struct Rfcomm *rfcomm, struct RfcommSession *session, const struct RfcommFrame *frame)
{
    switch (frame->control)
    {
    case RFCOMM_SABM:
        link_sabm(rfcomm, session, frame->dlci);
        break;
    case RFCOMM_UA:
        link_ua(rfcomm, session, frame->dlci);
        break;
    case RFCOMM_DM:
        link_end(rfcomm, session, frame->dlci, TRUE);
        break;
    case RFCOMM_DISC:
        link_disc(rfcomm, session, frame->dlci);
        break;
    case RFCOMM_UIH:
        if (frame->dlci == 0)
        {
            rfcomm_control(rfcomm, session, frame->info, frame->length);
        }
        else
        {
            link_data(rfcomm, session, frame);
        }
        break;
    default:
        break;
    }
}
