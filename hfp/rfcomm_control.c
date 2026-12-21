/* SPDX-License-Identifier: MPL-2.0 */
/*
 * rfcomm_control.c - the control messages on DLCI 0 (RFCOMM 4.3, 5.5, 6.5;
 * TS 07.10 5.4.6): a type octet with EA and C/R, a length field, the
 * values; one message a frame. The C/R bit of the type says command or
 * response, whoever sends it.
 *
 * PN (TS 07.10 5.4.6.3.1, RFCOMM 5.5.3), eight values: the DLCI; the frame
 * type (0) and the convergence layer field (0xF offers credit-based flow
 * control, 0xE takes it); the priority; T1 (0); N1, little-endian; N2 (0);
 * K, the initial credits.
 */

#include "hfp/rfcomm_private.h"

/* The values of PN, at their offsets. */
enum RfcommPnValue : UBYTE
{
    PN_DLCI = 0,     /* the DLCI */
    PN_CL = 1,       /* frame type and convergence layer */
    PN_PRIORITY = 2, /* the priority */
    PN_N1 = 4,       /* the frame size, two octets */
    PN_K = 7,        /* the initial credits */
};

/* A message taken apart. */
struct RfcommMessage
{
    const UBYTE *values; /* its values */
    ULONG length;        /* how many */
    UBYTE type;          /* the type octet as it came */
    BOOL  command;       /* it is a command */
};

/* What a kind of message does. */
struct RfcommHandler
{
    UBYTE type; /* enum RfcommType */
    void (*take)(struct Rfcomm *rfcomm, struct RfcommSession *session, const struct RfcommMessage *message); /* the action */
};

/**
 * answer() - Answer a command with a response of the same type.
 * @rfcomm: the multiplexer
 * @session: the session
 * @message: the command
 * @values: the response's values
 * @length: their length
 */
static void answer(struct Rfcomm *rfcomm, struct RfcommSession *session, const struct RfcommMessage *message,
                   const UBYTE *values, ULONG length)
{
    rfcomm_send_message(rfcomm, session, (UBYTE)(message->type & RFCOMM_TYPE_MASK), FALSE, values, length);
}

/**
 * take_echo() - A command answered with its own values: MSC, RLS, Test, FCon, FCoff (TS 07.10 5.4.6.3.4-7, 10).
 * @rfcomm: the multiplexer
 * @session: the session
 * @message: the message; a response changes nothing
 */
static void take_echo(struct Rfcomm *rfcomm, struct RfcommSession *session, const struct RfcommMessage *message)
{
    if (message->command)
    {
        answer(rfcomm, session, message, message->values, message->length);
    }
}

/**
 * take_rpn() - RPN (TS 07.10 5.4.6.3.9, RFCOMM 5.5.1): a request is answered with the default settings, a setting
 * with its own values, all taken.
 * @rfcomm: the multiplexer
 * @session: the session
 * @message: the message
 */
static void take_rpn(struct Rfcomm *rfcomm, struct RfcommSession *session, const struct RfcommMessage *message)
{
    if (!message->command || message->length == 0)
    {
        return;
    }
    if (message->length >= RFCOMM_RPN_SIZE)
    {
        answer(rfcomm, session, message, message->values, RFCOMM_RPN_SIZE);
        return;
    }

    const UBYTE values[RFCOMM_RPN_SIZE] = {message->values[0], RFCOMM_RPN_BAUD_9600, RFCOMM_RPN_FORMAT_8N1,
                                           RFCOMM_RPN_FLOW_NONE, RFCOMM_RPN_XON, RFCOMM_RPN_XOFF,
                                           RFCOMM_RPN_MASK_ALL, RFCOMM_RPN_MASK_ALL};

    answer(rfcomm, session, message, values, sizeof(values));
}

/**
 * pn_size() - The frame size a PN asks for, bounded by what the session carries.
 * @session: the session
 * @values: the PN's values
 *
 * Return: N1, never 0.
 */
static ULONG pn_size(const struct RfcommSession *session, const UBYTE *values)
{
    ULONG asked = (ULONG)values[PN_N1] | ((ULONG)values[PN_N1 + 1] << RFCOMM_OCTET_BITS);
    ULONG most = rfcomm_frame_size(session);

    if (asked == 0)
    {
        asked = RFCOMM_FRAME_SIZE_DEFAULT;
    }

    return asked < most ? asked : most;
}

/**
 * pn_port() - The port a device's PN is about: one there is, or a new one to a server channel of ours.
 * @rfcomm: the multiplexer
 * @session: the session
 * @dlci: the DLCI
 *
 * Return: the port, NULL for a DLCI nobody serves.
 */
static struct RfcommPort *pn_port(struct Rfcomm *rfcomm, struct RfcommSession *session, UBYTE dlci)
{
    struct RfcommPort *port = rfcomm_port_of(rfcomm, session, dlci);
    UBYTE server = (UBYTE)(dlci >> RFCOMM_SERVER_SHIFT);

    if (port != NULL || dlci == 0 || !rfcomm_serves(rfcomm, server))
    {
        return port;
    }
    port = rfcomm_port_new(rfcomm, session->device, server, FALSE);
    if (port != NULL)
    {
        port->session = rfcomm_session_index(rfcomm, session);
        port->dlci = dlci;
        port->state = RFCOMM_PORT_CONNECTING;
    }

    return port;
}

/**
 * pn_command() - The device's PN: answer with our parameters, or DM for a DLCI nobody serves.
 * @rfcomm: the multiplexer
 * @session: the session
 * @values: its values
 *
 * Credits are agreed when the device offers them, and only before the port opens (RFCOMM 5.5.3).
 */
static void pn_command(struct Rfcomm *rfcomm, struct RfcommSession *session, const UBYTE *values)
{
    UBYTE dlci = (UBYTE)(values[PN_DLCI] & RFCOMM_DLCI_MASK);
    struct RfcommPort *port = pn_port(rfcomm, session, dlci);

    if (port == NULL)
    {
        rfcomm_send_frame(rfcomm, session, dlci, RFCOMM_DM, FALSE);
        return;
    }

    BOOL fresh = (BOOL)(port->state != RFCOMM_PORT_OPEN);
    BOOL offered = (BOOL)((values[PN_CL] >> RFCOMM_CL_SHIFT) == RFCOMM_CL_CREDITS);

    if (fresh)
    {
        session->creditBased = offered;
        port->frameSize = pn_size(session, values);
        port->credits = offered ? (UBYTE)(values[PN_K] & RFCOMM_K_MASK) : 0;
        port->granted = offered ? (UBYTE)RFCOMM_CREDITS_INITIAL : 0;
    }

    const UBYTE reply[RFCOMM_PN_SIZE] = {
        dlci, fresh && offered ? (UBYTE)(RFCOMM_CL_CREDITS_TAKEN << RFCOMM_CL_SHIFT) : 0, values[PN_PRIORITY], 0,
        (UBYTE)port->frameSize, (UBYTE)(port->frameSize >> RFCOMM_OCTET_BITS), 0,
        fresh && offered ? (UBYTE)RFCOMM_CREDITS_INITIAL : 0};

    rfcomm_send_message(rfcomm, session, RFCOMM_TYPE_PN, FALSE, reply, sizeof(reply));
}

/**
 * pn_response() - The device answered our PN: take its parameters and open the port with SABM.
 * @rfcomm: the multiplexer
 * @session: the session
 * @values: its values
 */
static void pn_response(struct Rfcomm *rfcomm, struct RfcommSession *session, const UBYTE *values)
{
    struct RfcommPort *port = rfcomm_port_of(rfcomm, session, (UBYTE)(values[PN_DLCI] & RFCOMM_DLCI_MASK));

    if (port == NULL || port->state != RFCOMM_PORT_NEGOTIATING)
    {
        return;
    }
    session->creditBased = (BOOL)((values[PN_CL] >> RFCOMM_CL_SHIFT) == RFCOMM_CL_CREDITS_TAKEN);
    port->frameSize = pn_size(session, values);
    port->credits = session->creditBased ? (UBYTE)(values[PN_K] & RFCOMM_K_MASK) : 0;
    if (!session->creditBased)
    {
        port->granted = 0;
    }
    port->state = RFCOMM_PORT_CONNECTING;
    rfcomm_arm(rfcomm, &port->deadline, &port->timed, RFCOMM_T1_DLC_MS);
    rfcomm_send_frame(rfcomm, session, port->dlci, RFCOMM_SABM, TRUE);
}

/**
 * take_pn() - PN, either way.
 * @rfcomm: the multiplexer
 * @session: the session
 * @message: the message; one with too few values is dropped
 */
static void take_pn(struct Rfcomm *rfcomm, struct RfcommSession *session, const struct RfcommMessage *message)
{
    if (message->length < RFCOMM_PN_SIZE)
    {
        return;
    }
    if (message->command)
    {
        pn_command(rfcomm, session, message->values);
    }
    else
    {
        pn_response(rfcomm, session, message->values);
    }
}

/**
 * take_nothing() - A message that asks for nothing: the device's NSC.
 * @rfcomm: the multiplexer, unused
 * @session: the session, unused
 * @message: the message, unused
 */
static void take_nothing(struct Rfcomm *rfcomm, struct RfcommSession *session, const struct RfcommMessage *message)
{
    (void)rfcomm;
    (void)session;
    (void)message;
}

static const struct RfcommHandler handlers[] = {
    {RFCOMM_TYPE_PN, take_pn},       {RFCOMM_TYPE_MSC, take_echo},   {RFCOMM_TYPE_RPN, take_rpn},
    {RFCOMM_TYPE_RLS, take_echo},    {RFCOMM_TYPE_TEST, take_echo},  {RFCOMM_TYPE_FCON, take_echo},
    {RFCOMM_TYPE_FCOFF, take_echo},  {RFCOMM_TYPE_NSC, take_nothing},
};

/**
 * rfcomm_control() - Take a message on DLCI 0: answer it, or NSC for a command of a kind not supported.
 * @rfcomm: the multiplexer
 * @session: the session
 * @data: the message
 * @length: its length
 *
 * A message that is cut short is dropped.
 */
void rfcomm_control(struct Rfcomm *rfcomm, struct RfcommSession *session, const UBYTE *data, ULONG length)
{
    struct Reader reader;
    struct RfcommMessage message;

    reader_init(&reader, data, length);
    message.type = reader_u8(&reader);

    UBYTE first = reader_u8(&reader);

    message.length = (ULONG)first >> RFCOMM_LENGTH_SHIFT;
    if ((first & RFCOMM_EA) == 0)
    {
        message.length |= (ULONG)reader_u8(&reader) << RFCOMM_LENGTH_HIGH_SHIFT;
    }
    message.values = reader_bytes(&reader, message.length);
    message.command = (BOOL)((message.type & RFCOMM_CR) != 0);
    if (reader_failed(&reader))
    {
        return;
    }
    for (ULONG index = 0; index < sizeof(handlers) / sizeof(handlers[0]); index++)
    {
        if (handlers[index].type == (message.type & RFCOMM_TYPE_MASK))
        {
            handlers[index].take(rfcomm, session, &message);
            return;
        }
    }
    if (message.command)
    {
        rfcomm_send_message(rfcomm, session, RFCOMM_TYPE_NSC, FALSE, &message.type, 1);
    }
}
