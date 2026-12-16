/* SPDX-License-Identifier: MPL-2.0 */
/*
 * l2cap_le.c - the signalling channel of an LE link (Volume 3 Part A, 4).
 *
 * The core is the central and offers no channels of its own on an LE
 * link, so there are three things to do: accept or reject the connection
 * parameters a device asks for, refuse the credit-based channels it may
 * try to open, and reject what is not understood. An LE signalling PDU
 * carries one command.
 */

#include "core/core_private.h"
#include "core/l2cap.h"

#define SUPERVISION_UNIT 8u /* a supervision timeout unit (10 ms) in connection interval units (1.25 ms) */

/**
 * le_signal() - Send one signalling command on an LE link.
 * @core: the core
 * @link: the link
 * @code: an enum L2capCode
 * @identifier: the command's identifier
 * @data: its data
 * @length: the data's length in octets, at most what a signalling PDU holds
 *
 * Without a free buffer the command is not sent; the device's timeout covers it.
 */
static void le_signal(struct Core *core, struct Link *link, UBYTE code, UBYTE identifier, CONST_APTR data, ULONG length)
{
    UBYTE pdu[sizeof(struct L2capCommand) + sizeof(struct L2capLeConnectionResponse)];
    struct L2capCommand *command = (struct L2capCommand *)pdu;

    command->code = code;
    command->identifier = identifier;
    command->length = le16((UWORD)length);
    core_copy(command + 1, data, length);
    (void)l2cap_fixed_send(core, link, L2CAP_CID_LE_SIGNALLING, pdu, sizeof(*command) + length);
}

/**
 * le_parameters_usable() - Check the connection parameters a device asks for.
 * @update: the request
 *
 * Return: TRUE when each is in its range, the interval range is in order
 * and the supervision timeout is longer than the device may stay silent:
 * (1 + latency) * interval * 2.
 */
static BOOL le_parameters_usable(const struct L2capParameterUpdate *update)
{
    ULONG minimum = le16(update->intervalMinimum);
    ULONG maximum = le16(update->intervalMaximum);
    ULONG latency = le16(update->latency);
    ULONG supervision = le16(update->supervision);

    if (minimum < L2CAP_INTERVAL_MINIMUM || maximum > L2CAP_INTERVAL_MAXIMUM || minimum > maximum)
    {
        return FALSE;
    }
    if (latency > L2CAP_LATENCY_MAXIMUM || supervision < L2CAP_SUPERVISION_MINIMUM ||
        supervision > L2CAP_SUPERVISION_MAXIMUM)
    {
        return FALSE;
    }

    return (BOOL)(supervision * SUPERVISION_UNIT > (1u + latency) * maximum * 2u);
}

/**
 * le_parameter_update() - Connection Parameter Update Request: use the parameters when they are in order.
 * @core: the core
 * @link: the link
 * @identifier: the request's identifier
 * @data: struct L2capParameterUpdate
 * @length: the data's length in octets
 */
static void le_parameter_update(struct Core *core, struct Link *link, UBYTE identifier, const UBYTE *data,
                                ULONG length)
{
    const struct L2capParameterUpdate *update = (const struct L2capParameterUpdate *)data;
    BOOL accepted = (BOOL)(length >= sizeof(*update) && le_parameters_usable(update));

    if (accepted)
    {
        accepted = le_connection_update(core, link, le16(update->intervalMinimum), le16(update->intervalMaximum),
                                        le16(update->latency), le16(update->supervision));
    }

    __le16 result = le16(accepted ? L2CAP_PARAMETERS_ACCEPTED : L2CAP_PARAMETERS_REJECTED);

    le_signal(core, link, L2CAP_PARAMETER_UPDATE_RESPONSE, identifier, &result, sizeof(result));
}

/**
 * le_connection_refuse() - LE Credit Based Connection Request: no service takes such channels.
 * @core: the core
 * @link: the link
 * @identifier: the request's identifier
 */
static void le_connection_refuse(struct Core *core, struct Link *link, UBYTE identifier)
{
    struct L2capLeConnectionResponse response;

    core_clear(&response, sizeof(response));
    response.result = le16(L2CAP_LE_PSM_NOT_SUPPORTED);
    le_signal(core, link, L2CAP_LE_CONNECTION_RESPONSE, identifier, &response, sizeof(response));
}

/**
 * l2cap_le_signalling() - Take a PDU of an LE link's signalling channel.
 * @core: the core
 * @link: the link
 * @data: the PDU's payload: one command
 * @length: its length in octets
 *
 * A request that is not understood is rejected; a response nobody waits
 * for, a command with identifier 0 and a PDU that does not hold together
 * are ignored.
 */
void l2cap_le_signalling(struct Core *core, struct Link *link, const UBYTE *data, ULONG length)
{
    const struct L2capCommand *command = (const struct L2capCommand *)data;

    if (length < sizeof(*command) || le16(command->length) > length - sizeof(*command) || command->identifier == 0)
    {
        return;
    }

    const UBYTE *parameters = data + sizeof(*command);

    if (command->code == L2CAP_PARAMETER_UPDATE_REQUEST)
    {
        le_parameter_update(core, link, command->identifier, parameters, le16(command->length));
    }
    else if (command->code == L2CAP_LE_CONNECTION_REQUEST)
    {
        le_connection_refuse(core, link, command->identifier);
    }
    else if (!(command->code & L2CAP_CODE_RESPONSE))
    {
        struct L2capReject reject;

        reject.reason = le16(L2CAP_REJECT_NOT_UNDERSTOOD);
        le_signal(core, link, L2CAP_COMMAND_REJECT, command->identifier, &reject, sizeof(reject));
    }
}
