/* SPDX-License-Identifier: MPL-2.0 */
/*
 * rfcomm.c - the multiplexer's sessions and ports, what the platform calls,
 * and the timers (rfcomm.h says what is decided).
 *
 * A port is named to the platform by its slot's index plus one. A session
 * lives as long as its L2CAP channel; a port as long as its data link
 * connection, or until its session ends.
 */

#include "hfp/rfcomm_private.h"

/**
 * rfcomm_size() - The memory the multiplexer needs.
 *
 * Return: its size in octets.
 */
ULONG rfcomm_size(void)
{
    return sizeof(struct Rfcomm);
}

/**
 * rfcomm_init() - Start a multiplexer with no session and no server channel.
 * @rfcomm: its memory, rfcomm_size() octets
 * @ops: the platform's calls
 * @context: handed to them
 * @now: the time, in milliseconds
 */
void rfcomm_init(struct Rfcomm *rfcomm, const struct RfcommOps *ops, APTR context, ULONG now)
{
    UBYTE *octets = (UBYTE *)rfcomm;

    for (ULONG index = 0; index < sizeof(*rfcomm); index++)
    {
        octets[index] = 0;
    }
    rfcomm->ops = ops;
    rfcomm->context = context;
    rfcomm->now = now;
}

/**
 * rfcomm_session_index() - The index of a session's slot.
 * @rfcomm: the multiplexer
 * @session: the session
 *
 * Return: the index.
 */
UBYTE rfcomm_session_index(const struct Rfcomm *rfcomm, const struct RfcommSession *session)
{
    return (UBYTE)(session - rfcomm->sessions);
}

/**
 * rfcomm_port_number() - The number the platform knows a port by.
 * @rfcomm: the multiplexer
 * @port: the port
 *
 * Return: the number, never RFCOMM_PORT_NONE.
 */
ULONG rfcomm_port_number(const struct Rfcomm *rfcomm, const struct RfcommPort *port)
{
    return (ULONG)(port - rfcomm->ports) + 1u;
}

/**
 * port_find() - The port of a number.
 * @rfcomm: the multiplexer
 * @number: the number
 *
 * Return: the port, NULL when no port in use has it.
 */
static struct RfcommPort *port_find(struct Rfcomm *rfcomm, ULONG number)
{
    if (number == RFCOMM_PORT_NONE || number > RFCOMM_PORTS || !rfcomm->ports[number - 1u].used)
    {
        return NULL;
    }

    return &rfcomm->ports[number - 1u];
}

/**
 * session_of_device() - A device's session.
 * @rfcomm: the multiplexer
 * @device: the device
 *
 * Return: the session, NULL for none.
 */
static struct RfcommSession *session_of_device(struct Rfcomm *rfcomm, ULONG device)
{
    for (ULONG index = 0; index < RFCOMM_SESSIONS; index++)
    {
        struct RfcommSession *session = &rfcomm->sessions[index];

        if (session->state != RFCOMM_SESSION_FREE && session->device == device)
        {
            return session;
        }
    }

    return NULL;
}

/**
 * session_of_channel() - The session on an L2CAP channel.
 * @rfcomm: the multiplexer
 * @channel: the channel
 *
 * Return: the session, NULL for none.
 */
static struct RfcommSession *session_of_channel(struct Rfcomm *rfcomm, ULONG channel)
{
    for (ULONG index = 0; index < RFCOMM_SESSIONS; index++)
    {
        struct RfcommSession *session = &rfcomm->sessions[index];

        if (session->state != RFCOMM_SESSION_FREE && channel != RFCOMM_CHANNEL_NONE && session->channel == channel)
        {
            return session;
        }
    }

    return NULL;
}

/**
 * session_new() - Take a free session slot.
 * @rfcomm: the multiplexer
 * @device: the device it is to
 * @initiator: we start it
 *
 * Return: the session, NULL when every slot is in use.
 */
static struct RfcommSession *session_new(struct Rfcomm *rfcomm, ULONG device, BOOL initiator)
{
    for (ULONG index = 0; index < RFCOMM_SESSIONS; index++)
    {
        struct RfcommSession *session = &rfcomm->sessions[index];

        if (session->state == RFCOMM_SESSION_FREE)
        {
            *session = (struct RfcommSession){.device = device, .initiator = initiator,
                                              .mtu = RFCOMM_FRAME_SIZE_DEFAULT + RFCOMM_FRAME_OVERHEAD};
            return session;
        }
    }

    return NULL;
}

/**
 * session_has_ports() - Whether a session carries a port.
 * @rfcomm: the multiplexer
 * @session: the session
 *
 * Return: TRUE when one is in use on it.
 */
static BOOL session_has_ports(const struct Rfcomm *rfcomm, const struct RfcommSession *session)
{
    UBYTE index = rfcomm_session_index(rfcomm, session);

    for (ULONG slot = 0; slot < RFCOMM_PORTS; slot++)
    {
        if (rfcomm->ports[slot].used && rfcomm->ports[slot].session == index)
        {
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * rfcomm_arm() - Set a timer.
 * @rfcomm: the multiplexer
 * @deadline: the timer's deadline
 * @timed: its flag
 * @delay: in how many milliseconds it runs out
 */
void rfcomm_arm(const struct Rfcomm *rfcomm, ULONG *deadline, BOOL *timed, ULONG delay)
{
    *deadline = rfcomm->now + delay;
    *timed = TRUE;
}

/**
 * rfcomm_serves() - Whether a server channel is served here.
 * @rfcomm: the multiplexer
 * @server: the server channel
 *
 * Return: TRUE when rfcomm_serve() named it.
 */
BOOL rfcomm_serves(const struct Rfcomm *rfcomm, UBYTE server)
{
    for (ULONG index = 0; index < RFCOMM_SERVERS; index++)
    {
        if (server != 0 && rfcomm->servers[index] == server)
        {
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * rfcomm_serve() - Take the ports devices open to a server channel of ours.
 * @rfcomm: the multiplexer
 * @server: the server channel, 1 to RFCOMM_SERVER_MAX
 *
 * Return: FALSE for a number out of range, or when RFCOMM_SERVERS are served already.
 */
BOOL rfcomm_serve(struct Rfcomm *rfcomm, UBYTE server)
{
    if (server == 0 || server > RFCOMM_SERVER_MAX)
    {
        return FALSE;
    }
    if (rfcomm_serves(rfcomm, server))
    {
        return TRUE;
    }
    for (ULONG index = 0; index < RFCOMM_SERVERS; index++)
    {
        if (rfcomm->servers[index] == 0)
        {
            rfcomm->servers[index] = server;
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * rfcomm_frame_size() - The largest frame size a session's channel carries.
 * @session: the session
 *
 * Return: N1: RFCOMM_FRAME_SIZE, or less on a channel with a small MTU.
 */
ULONG rfcomm_frame_size(const struct RfcommSession *session)
{
    ULONG carried = session->mtu > RFCOMM_FRAME_OVERHEAD ? session->mtu - RFCOMM_FRAME_OVERHEAD : 0;

    return carried < RFCOMM_FRAME_SIZE ? carried : RFCOMM_FRAME_SIZE;
}

/**
 * rfcomm_port_new() - Take a free port slot.
 * @rfcomm: the multiplexer
 * @device: the device
 * @server: the server channel
 * @initiator: we open it
 *
 * Return: the port, waiting; NULL when every slot is in use.
 */
struct RfcommPort *rfcomm_port_new(struct Rfcomm *rfcomm, ULONG device, UBYTE server, BOOL initiator)
{
    for (ULONG index = 0; index < RFCOMM_PORTS; index++)
    {
        struct RfcommPort *port = &rfcomm->ports[index];

        if (!port->used)
        {
            port->used = TRUE;
            port->device = device;
            port->server = server;
            port->initiator = initiator;
            port->state = RFCOMM_PORT_WAITING;
            port->frameSize = RFCOMM_FRAME_SIZE_DEFAULT;
            port->dlci = 0;
            port->credits = 0;
            port->granted = 0;
            port->outLength = 0;
            port->timed = FALSE;
            port->session = RFCOMM_SESSION_NONE;
            return port;
        }
    }

    return NULL;
}

/**
 * rfcomm_port_of() - The port of a session on a DLCI.
 * @rfcomm: the multiplexer
 * @session: the session
 * @dlci: the DLCI
 *
 * Return: the port, NULL for none.
 */
struct RfcommPort *rfcomm_port_of(struct Rfcomm *rfcomm, const struct RfcommSession *session, UBYTE dlci)
{
    UBYTE index = rfcomm_session_index(rfcomm, session);

    for (ULONG slot = 0; slot < RFCOMM_PORTS; slot++)
    {
        struct RfcommPort *port = &rfcomm->ports[slot];

        if (port->used && port->session == index && port->dlci == dlci && dlci != 0)
        {
            return port;
        }
    }

    return NULL;
}

/**
 * rfcomm_port_end() - A port is gone: tell the platform and free its slot.
 * @rfcomm: the multiplexer
 * @port: the port
 *
 * An open port is told closed, one that never opened failed.
 */
void rfcomm_port_end(struct Rfcomm *rfcomm, struct RfcommPort *port)
{
    UBYTE notice = port->state == RFCOMM_PORT_OPEN ? RFCOMM_NOTICE_CLOSED : RFCOMM_NOTICE_FAILED;

    port->used = FALSE;
    rfcomm->ops->notify(rfcomm->context, port->device, rfcomm_port_number(rfcomm, port), port->server, notice);
}

/**
 * rfcomm_port_opened() - A port is open: tell the platform and send our modem status.
 * @rfcomm: the multiplexer
 * @port: the port
 */
void rfcomm_port_opened(struct Rfcomm *rfcomm, struct RfcommPort *port)
{
    const UBYTE values[RFCOMM_MSC_SIZE] = {(UBYTE)(RFCOMM_EA | RFCOMM_CR | (UBYTE)(port->dlci << RFCOMM_DLCI_SHIFT)),
                                           RFCOMM_SIGNALS_READY};
    struct RfcommSession *session = &rfcomm->sessions[port->session];

    port->state = RFCOMM_PORT_OPEN;
    port->timed = FALSE;
    rfcomm->ops->notify(rfcomm->context, port->device, rfcomm_port_number(rfcomm, port), port->server, RFCOMM_NOTICE_OPEN);
    if (port->used)
    {
        rfcomm_send_message(rfcomm, session, RFCOMM_TYPE_MSC, TRUE, values, sizeof(values));
        rfcomm_flush(rfcomm, port);
    }
}

/**
 * rfcomm_port_negotiate() - Start a port of ours on an open session: send PN.
 * @rfcomm: the multiplexer
 * @session: the session
 * @port: the port
 *
 * The DLCI is the device's server channel with the inverse of our
 * direction bit (RFCOMM 5.4).
 */
void rfcomm_port_negotiate(struct Rfcomm *rfcomm, struct RfcommSession *session, struct RfcommPort *port)
{
    UBYTE dlci = (UBYTE)(((ULONG)port->server << RFCOMM_SERVER_SHIFT) | (session->initiator ? 0u : RFCOMM_DIRECTION));
    ULONG size = rfcomm_frame_size(session);
    UBYTE priority = (UBYTE)(dlci | RFCOMM_PRIORITY_STEP);
    const UBYTE values[RFCOMM_PN_SIZE] = {
        dlci, (UBYTE)(RFCOMM_CL_CREDITS << RFCOMM_CL_SHIFT),
        priority < RFCOMM_PRIORITY_MAX ? priority : (UBYTE)RFCOMM_PRIORITY_MAX, 0,
        (UBYTE)size, (UBYTE)(size >> RFCOMM_OCTET_BITS), 0, RFCOMM_CREDITS_INITIAL};

    port->dlci = dlci;
    port->granted = RFCOMM_CREDITS_INITIAL;
    port->state = RFCOMM_PORT_NEGOTIATING;
    rfcomm_arm(rfcomm, &port->deadline, &port->timed, RFCOMM_T2_MS);
    rfcomm_send_message(rfcomm, session, RFCOMM_TYPE_PN, TRUE, values, sizeof(values));
}

/**
 * rfcomm_session_up() - The multiplexer runs: the ports that waited for it are negotiated.
 * @rfcomm: the multiplexer
 * @session: the session
 */
void rfcomm_session_up(struct Rfcomm *rfcomm, struct RfcommSession *session)
{
    UBYTE index = rfcomm_session_index(rfcomm, session);

    session->state = RFCOMM_SESSION_OPEN;
    session->timed = FALSE;
    for (ULONG slot = 0; slot < RFCOMM_PORTS; slot++)
    {
        struct RfcommPort *port = &rfcomm->ports[slot];

        if (port->used && port->session == index && port->state == RFCOMM_PORT_WAITING)
        {
            rfcomm_port_negotiate(rfcomm, session, port);
        }
    }
}

/**
 * rfcomm_session_end() - A session is gone: its ports end, its slot is freed.
 * @rfcomm: the multiplexer
 * @session: the session
 * @closeChannel: its L2CAP channel is still there and is to be closed
 */
void rfcomm_session_end(struct Rfcomm *rfcomm, struct RfcommSession *session, BOOL closeChannel)
{
    UBYTE index = rfcomm_session_index(rfcomm, session);
    ULONG channel = session->channel;

    session->state = RFCOMM_SESSION_FREE;
    if (closeChannel && channel != RFCOMM_CHANNEL_NONE)
    {
        rfcomm->ops->close(rfcomm->context, channel);
    }
    for (ULONG slot = 0; slot < RFCOMM_PORTS; slot++)
    {
        if (rfcomm->ports[slot].used && rfcomm->ports[slot].session == index)
        {
            rfcomm_port_end(rfcomm, &rfcomm->ports[slot]);
        }
    }
}

/**
 * rfcomm_stop() - End every session; nothing is served any more.
 * @rfcomm: the multiplexer
 */
void rfcomm_stop(struct Rfcomm *rfcomm)
{
    for (ULONG index = 0; index < RFCOMM_SESSIONS; index++)
    {
        if (rfcomm->sessions[index].state != RFCOMM_SESSION_FREE)
        {
            rfcomm_session_end(rfcomm, &rfcomm->sessions[index], TRUE);
        }
    }
    for (ULONG index = 0; index < RFCOMM_SERVERS; index++)
    {
        rfcomm->servers[index] = 0;
    }
}

/**
 * connect_session() - The session a new port of ours goes on: the device's, or a new one whose channel is opened.
 * @rfcomm: the multiplexer
 * @device: the device
 *
 * Return: the session, NULL when there is no slot or the channel cannot be opened.
 */
static struct RfcommSession *connect_session(struct Rfcomm *rfcomm, ULONG device)
{
    struct RfcommSession *session = session_of_device(rfcomm, device);

    if (session != NULL)
    {
        return session;
    }
    session = session_new(rfcomm, device, TRUE);
    if (session == NULL)
    {
        return NULL;
    }
    session->state = RFCOMM_SESSION_CONNECTING;
    session->channel = rfcomm->ops->open(rfcomm->context, device, RFCOMM_PSM, RFCOMM_SECURITY);
    if (session->channel == RFCOMM_CHANNEL_NONE)
    {
        session->state = RFCOMM_SESSION_FREE;
        return NULL;
    }

    return session;
}

/**
 * rfcomm_connect() - Open a port to a device's server channel, on its session or on a new one.
 * @rfcomm: the multiplexer
 * @device: the device
 * @server: its server channel, 1 to RFCOMM_SERVER_MAX
 *
 * Return: the port, opening: RFCOMM_NOTICE_OPEN or RFCOMM_NOTICE_FAILED follows; RFCOMM_PORT_NONE when it
 * cannot be opened.
 */
ULONG rfcomm_connect(struct Rfcomm *rfcomm, ULONG device, UBYTE server)
{
    if (server == 0 || server > RFCOMM_SERVER_MAX)
    {
        return RFCOMM_PORT_NONE;
    }

    struct RfcommPort *port = rfcomm_port_new(rfcomm, device, server, TRUE);

    if (port == NULL)
    {
        return RFCOMM_PORT_NONE;
    }

    struct RfcommSession *session = connect_session(rfcomm, device);

    if (session == NULL)
    {
        port->used = FALSE;
        return RFCOMM_PORT_NONE;
    }
    port->session = rfcomm_session_index(rfcomm, session);
    if (session->state == RFCOMM_SESSION_OPEN)
    {
        rfcomm_port_negotiate(rfcomm, session, port);
    }

    return rfcomm_port_number(rfcomm, port);
}

/**
 * rfcomm_disconnect() - Close a port: DISC when it is open; the last port of a session closes its channel.
 * @rfcomm: the multiplexer
 * @number: the port
 */
void rfcomm_disconnect(struct Rfcomm *rfcomm, ULONG number)
{
    struct RfcommPort *port = port_find(rfcomm, number);

    if (port == NULL)
    {
        return;
    }

    struct RfcommSession *session = &rfcomm->sessions[port->session];

    if (port->state == RFCOMM_PORT_OPEN || port->state == RFCOMM_PORT_CONNECTING)
    {
        rfcomm_send_frame(rfcomm, session, port->dlci, RFCOMM_DISC, TRUE);
    }
    rfcomm_port_end(rfcomm, port);
    if (!session_has_ports(rfcomm, session))
    {
        rfcomm_session_end(rfcomm, session, TRUE);
    }
}

/**
 * rfcomm_write() - Send data on an open port, now or as credits and room come.
 * @rfcomm: the multiplexer
 * @number: the port
 * @data: the data
 * @length: its length
 *
 * Return: FALSE when the port is not open, or what waits already leaves no room for it.
 */
BOOL rfcomm_write(struct Rfcomm *rfcomm, ULONG number, const UBYTE *data, ULONG length)
{
    struct RfcommPort *port = port_find(rfcomm, number);

    if (port == NULL || port->state != RFCOMM_PORT_OPEN || length > RFCOMM_OUTBOX - port->outLength)
    {
        return FALSE;
    }
    for (ULONG index = 0; index < length; index++)
    {
        port->outbox[port->outLength + index] = data[index];
    }
    port->outLength += length;
    rfcomm_flush(rfcomm, port);

    return TRUE;
}

/**
 * rfcomm_session() - Whether a device has a session, up or coming up.
 * @rfcomm: the multiplexer
 * @device: the device
 *
 * Return: TRUE when it has.
 */
BOOL rfcomm_session(const struct Rfcomm *rfcomm, ULONG device)
{
    return (BOOL)(session_of_device((struct Rfcomm *)rfcomm, device) != NULL);
}

/**
 * rfcomm_gone() - A device is no longer connected: its session ends.
 * @rfcomm: the multiplexer
 * @device: the device
 */
void rfcomm_gone(struct Rfcomm *rfcomm, ULONG device)
{
    struct RfcommSession *session = session_of_device(rfcomm, device);

    if (session != NULL)
    {
        rfcomm_session_end(rfcomm, session, TRUE);
    }
}

/**
 * rfcomm_channel_opened() - A channel we opened is open: start the multiplexer with SABM on DLCI 0.
 * @rfcomm: the multiplexer
 * @channel: the channel
 * @mtu: the largest packet to send on it
 */
void rfcomm_channel_opened(struct Rfcomm *rfcomm, ULONG channel, ULONG mtu)
{
    struct RfcommSession *session = session_of_channel(rfcomm, channel);

    if (session == NULL || session->state != RFCOMM_SESSION_CONNECTING)
    {
        return;
    }
    session->mtu = mtu;
    session->state = RFCOMM_SESSION_STARTING;
    rfcomm_arm(rfcomm, &session->deadline, &session->timed, RFCOMM_T1_MS);
    rfcomm_send_frame(rfcomm, session, 0, RFCOMM_SABM, TRUE);
}

/**
 * rfcomm_channel_incoming() - A device opened a channel: a session it starts, unless one is there already.
 * @rfcomm: the multiplexer
 * @device: the device
 * @psm: the channel's PSM
 * @channel: the channel
 * @mtu: the largest packet to send on it
 *
 * A channel of another PSM, a second session of the device (ours being
 * opened, RFCOMM 5.2.1) and one beyond RFCOMM_SESSIONS are closed.
 */
void rfcomm_channel_incoming(struct Rfcomm *rfcomm, ULONG device, UWORD psm, ULONG channel, ULONG mtu)
{
    struct RfcommSession *session = NULL;

    if (psm == RFCOMM_PSM && session_of_device(rfcomm, device) == NULL)
    {
        session = session_new(rfcomm, device, FALSE);
    }
    if (session == NULL)
    {
        rfcomm->ops->close(rfcomm->context, channel);
        return;
    }
    session->channel = channel;
    session->mtu = mtu;
    session->state = RFCOMM_SESSION_ACCEPTING;
}

/**
 * rfcomm_channel_closed() - A channel closed: its session ends.
 * @rfcomm: the multiplexer
 * @channel: the channel
 */
void rfcomm_channel_closed(struct Rfcomm *rfcomm, ULONG channel)
{
    struct RfcommSession *session = session_of_channel(rfcomm, channel);

    if (session != NULL)
    {
        rfcomm_session_end(rfcomm, session, FALSE);
    }
}

/**
 * rfcomm_channel_data() - A frame arrived on a session's channel.
 * @rfcomm: the multiplexer
 * @channel: the channel
 * @data: the frame
 * @length: its length
 *
 * A frame that does not read, or arrives before the channel is open, is dropped.
 */
void rfcomm_channel_data(struct Rfcomm *rfcomm, ULONG channel, const UBYTE *data, ULONG length)
{
    struct RfcommSession *session = session_of_channel(rfcomm, channel);
    struct RfcommFrame frame;

    if (session == NULL || session->state == RFCOMM_SESSION_CONNECTING ||
        !rfcomm_frame_read(data, length, session->creditBased, &frame))
    {
        return;
    }
    rfcomm_link_frame(rfcomm, session, &frame);
}

/**
 * rfcomm_channel_writable() - A channel has room again: what waits on its ports goes out.
 * @rfcomm: the multiplexer
 * @channel: the channel
 */
void rfcomm_channel_writable(struct Rfcomm *rfcomm, ULONG channel)
{
    struct RfcommSession *session = session_of_channel(rfcomm, channel);

    if (session == NULL)
    {
        return;
    }
    session->full = FALSE;

    UBYTE index = rfcomm_session_index(rfcomm, session);

    for (ULONG slot = 0; slot < RFCOMM_PORTS; slot++)
    {
        if (rfcomm->ports[slot].used && rfcomm->ports[slot].session == index)
        {
            rfcomm_flush(rfcomm, &rfcomm->ports[slot]);
        }
    }
}

/**
 * expired() - Whether a timer has run out.
 * @rfcomm: the multiplexer
 * @deadline: its deadline
 * @timed: whether it is set
 *
 * Return: TRUE when it is set and its time has come.
 */
static BOOL expired(const struct Rfcomm *rfcomm, ULONG deadline, BOOL timed)
{
    return (BOOL)(timed && (LONG)(rfcomm->now - deadline) >= 0);
}

/**
 * rfcomm_time() - The time moved on: a session or a port whose timer ran out ends its session (RFCOMM 5.3).
 * @rfcomm: the multiplexer
 * @now: the time, in milliseconds
 */
void rfcomm_time(struct Rfcomm *rfcomm, ULONG now)
{
    rfcomm->now = now;
    for (ULONG index = 0; index < RFCOMM_SESSIONS; index++)
    {
        struct RfcommSession *session = &rfcomm->sessions[index];

        if (session->state != RFCOMM_SESSION_FREE && expired(rfcomm, session->deadline, session->timed))
        {
            rfcomm_session_end(rfcomm, session, TRUE);
        }
    }
    for (ULONG slot = 0; slot < RFCOMM_PORTS; slot++)
    {
        struct RfcommPort *port = &rfcomm->ports[slot];

        if (port->used && expired(rfcomm, port->deadline, port->timed))
        {
            rfcomm_session_end(rfcomm, &rfcomm->sessions[port->session], TRUE);
        }
    }
}

/**
 * shorter() - The shorter of a wait and the time left on a timer.
 * @rfcomm: the multiplexer
 * @wait: the wait so far
 * @deadline: the timer's deadline
 * @timed: whether it is set
 *
 * Return: the wait, in milliseconds.
 */
static ULONG shorter(const struct Rfcomm *rfcomm, ULONG wait, ULONG deadline, BOOL timed)
{
    if (!timed)
    {
        return wait;
    }

    LONG left = (LONG)(deadline - rfcomm->now);
    ULONG time = left > 0 ? (ULONG)left : 0;

    return time < wait ? time : wait;
}

/**
 * rfcomm_wait() - How long until the next timer runs out.
 * @rfcomm: the multiplexer
 *
 * Return: milliseconds, RFCOMM_WAIT_FOREVER when nothing is timed.
 */
ULONG rfcomm_wait(const struct Rfcomm *rfcomm)
{
    ULONG wait = RFCOMM_WAIT_FOREVER;

    for (ULONG index = 0; index < RFCOMM_SESSIONS; index++)
    {
        const struct RfcommSession *session = &rfcomm->sessions[index];

        if (session->state != RFCOMM_SESSION_FREE)
        {
            wait = shorter(rfcomm, wait, session->deadline, session->timed);
        }
    }
    for (ULONG slot = 0; slot < RFCOMM_PORTS; slot++)
    {
        const struct RfcommPort *port = &rfcomm->ports[slot];

        if (port->used)
        {
            wait = shorter(rfcomm, wait, port->deadline, port->timed);
        }
    }

    return wait;
}

/**
 * rfcomm_port() - Describe a port in use.
 * @rfcomm: the multiplexer
 * @index: the port's place among those in use, from 0
 * @info: where its description goes
 *
 * Return: FALSE when fewer ports are in use.
 */
BOOL rfcomm_port(const struct Rfcomm *rfcomm, ULONG index, struct RfcommPortInfo *info)
{
    for (ULONG slot = 0; slot < RFCOMM_PORTS; slot++)
    {
        const struct RfcommPort *port = &rfcomm->ports[slot];

        if (!port->used || index-- != 0)
        {
            continue;
        }

        const struct RfcommSession *session = port->session != RFCOMM_SESSION_NONE ? &rfcomm->sessions[port->session] : NULL;

        *info = (struct RfcommPortInfo){.port = slot + 1u, .device = port->device, .frameSize = port->frameSize,
                                        .state = port->state, .dlci = port->dlci, .server = port->server,
                                        .credits = port->credits, .granted = port->granted,
                                        .initiator = port->initiator,
                                        .creditBased = session != NULL && session->creditBased};
        return TRUE;
    }

    return FALSE;
}
