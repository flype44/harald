/* SPDX-License-Identifier: MPL-2.0 */
/*
 * l2cap.c - L2CAP on a BR/EDR link: the signalling channel, channels in
 * basic mode, and their data.
 *
 * A channel of ours:    WAIT_LINK -> WAIT_CONNECTION -> CONFIGURING -> OPEN
 * A channel of theirs:  [WAIT_SECURITY ->] CONFIGURING -> OPEN
 * Either:               -> WAIT_DISCONNECT -> free, or straight to free
 *
 * Every state that waits has a timeout. Each side configures its own
 * direction; the channel is open when the device accepted our request and
 * we accepted the device's. Every signalling request is answered, also
 * for what is not offered; every command of a signalling packet is
 * handled; an unknown option is refused unless it is a hint; identifier 0
 * matches nothing.
 *
 * A channel belongs to an owner inside the core (the SDP client, the SDP
 * server), or to the platform, which is told by events and takes payloads
 * with core_channel_receive(). The SDP PSM is always the server's.
 */

#include "core/core_private.h"
#include "core/l2cap.h"
#include "core/reader.h"
#include "core/sdp.h"

#define IDENTIFIER_LAST 128u     /* identifiers run from 1 to this, then start again */
#define RESPONSE_OPTIONS_MAX 32u /* octets of options one Configuration Response of ours carries */
#define OCTET_BITS 8u            /* bits in an octet */
#define MTU_OPTION_SIZE 4u       /* an MTU option: header and value */
#define MODE_OPTION_SIZE (sizeof(struct L2capOption) + L2CAP_OPTION_MODE_SIZE)

/* What a Configuration Request of the device's comes to. */
struct Verdict
{
    UWORD result;                        /* enum L2capConfigurationResult */
    UWORD length;                        /* octets of options in the response */
    UBYTE options[RESPONSE_OPTIONS_MAX]; /* the response's options */
};

static void l2cap_free(struct Core *core, struct Channel *channel, UBYTE reason);
static void l2cap_slot_free(struct Core *core, struct Channel *channel);

/**
 * l2cap_number() - A channel's number as events carry it.
 * @core: the core
 * @channel: the channel
 *
 * Return: its index in the core's table.
 */
static UWORD l2cap_number(const struct Core *core, const struct Channel *channel)
{
    return (UWORD)(channel - core->channels);
}

/**
 * l2cap_signal() - Send one signalling command.
 * @core: the core
 * @link: the link
 * @code: an enum L2capCode
 * @identifier: the command's identifier
 * @data: its data
 * @length: the data's length in octets
 *
 * Without a free buffer the command is not sent; the waiting side's
 * timeout covers it.
 */
static void l2cap_signal(struct Core *core, struct Link *link, UBYTE code, UBYTE identifier, CONST_APTR data,
                         ULONG length)
{
    struct Buffer *buffer = acl_buffer(core);

    if (buffer == NULL)
    {
        return;
    }

    struct L2capHeader *header = (struct L2capHeader *)buffer->data;
    struct L2capCommand *command = (struct L2capCommand *)(header + 1);

    header->length = le16((UWORD)(sizeof(*command) + length));
    header->cid = le16(L2CAP_CID_SIGNALLING);
    command->code = code;
    command->identifier = identifier;
    command->length = le16((UWORD)length);
    core_copy(command + 1, data, length);
    buffer->length = (UWORD)(sizeof(*header) + sizeof(*command) + length);
    acl_send(core, link, buffer);
}

/**
 * l2cap_identifier() - Take the next signalling identifier of a link.
 * @link: the link
 *
 * Return: the identifier, never 0.
 */
static UBYTE l2cap_identifier(struct Link *link)
{
    link->identifier = (UBYTE)(link->identifier % IDENTIFIER_LAST + 1u);

    return link->identifier;
}

/**
 * l2cap_reject() - Send a Command Reject.
 * @core: the core
 * @link: the link
 * @identifier: the rejected command's identifier
 * @reason: an enum L2capRejectReason
 * @localCid: with L2CAP_REJECT_INVALID_CID: our end as the command named it
 * @remoteCid: and the device's end
 */
static void l2cap_reject(struct Core *core, struct Link *link, UBYTE identifier, UWORD reason, UWORD localCid,
                         UWORD remoteCid)
{
    struct
    {
        struct L2capReject reject; /* the reason */
        __le16             data[2]; /* by reason */
    } L2CAP_PACKED message;
    ULONG length = sizeof(message.reject);

    message.reject.reason = le16(reason);
    if (reason == L2CAP_REJECT_MTU_EXCEEDED)
    {
        message.data[0] = le16(L2CAP_SIGNALLING_MTU);
        length += sizeof(message.data[0]);
    }
    else if (reason == L2CAP_REJECT_INVALID_CID)
    {
        message.data[0] = le16(localCid);
        message.data[1] = le16(remoteCid);
        length += sizeof(message.data);
    }
    l2cap_signal(core, link, L2CAP_COMMAND_REJECT, identifier, &message, length);
}

/**
 * l2cap_by_local() - Find a link's channel by our end's identifier.
 * @core: the core
 * @link: the link
 * @cid: the channel identifier
 *
 * Return: the channel, NULL when the link has none with it.
 */
static struct Channel *l2cap_by_local(struct Core *core, const struct Link *link, UWORD cid)
{
    for (ULONG index = 0; index < CORE_CHANNELS_MAX; index++)
    {
        struct Channel *channel = &core->channels[index];

        if (channel->state != CHANNEL_FREE && channel->link == link && channel->localCid == cid)
        {
            return channel;
        }
    }

    return NULL;
}

/**
 * l2cap_by_remote() - Find a link's channel by the device's end's identifier.
 * @core: the core
 * @link: the link
 * @cid: the channel identifier, not 0
 *
 * Return: the channel, NULL when the link has none with it.
 */
static struct Channel *l2cap_by_remote(struct Core *core, const struct Link *link, UWORD cid)
{
    for (ULONG index = 0; index < CORE_CHANNELS_MAX; index++)
    {
        struct Channel *channel = &core->channels[index];

        if (channel->state != CHANNEL_FREE && channel->link == link && channel->remoteCid == cid)
        {
            return channel;
        }
    }

    return NULL;
}

/**
 * l2cap_by_identifier() - Find the channel whose request a response answers.
 * @core: the core
 * @link: the link
 * @identifier: the response's identifier
 * @state: the state the channel must be in
 *
 * Return: the channel, NULL when no request of that state has the identifier.
 */
static struct Channel *l2cap_by_identifier(struct Core *core, const struct Link *link, UBYTE identifier,
                                           UBYTE state)
{
    for (ULONG index = 0; index < CORE_CHANNELS_MAX; index++)
    {
        struct Channel *channel = &core->channels[index];

        if (channel->state == state && channel->link == link && channel->identifier == identifier)
        {
            return channel;
        }
    }

    return NULL;
}

/**
 * l2cap_new() - Take a free channel slot.
 * @core: the core
 * @link: the channel's link
 * @psm: its PSM
 * @security: an enum CoreSecurity
 * @owner: who uses it inside the core, NULL for the platform
 *
 * Return: the channel, its timeout armed; NULL when every slot is in use.
 */
static struct Channel *l2cap_new(struct Core *core, struct Link *link, UWORD psm, UBYTE security,
                                 const struct ChannelOwner *owner)
{
    for (ULONG index = 0; index < CORE_CHANNELS_MAX; index++)
    {
        struct Channel *channel = &core->channels[index];

        if (channel->state == CHANNEL_FREE)
        {
            core_clear(channel, sizeof(*channel));
            channel->link = link;
            channel->owner = owner;
            channel->localCid = (UWORD)(L2CAP_CID_DYNAMIC_FIRST + index);
            channel->psm = psm;
            channel->security = security;
            channel->remoteMtu = L2CAP_MTU_DEFAULT;
            return channel;
        }
    }

    return NULL;
}

/**
 * l2cap_timed_out() - A channel's waiting state timed out: give the channel up.
 * @context: the channel
 *
 * A channel the device knows of is disconnected; nobody waits for the
 * answer. A channel that waited for the answer to its closing is freed
 * without a word: its owner was told when it closed.
 */
static void l2cap_timed_out(APTR context)
{
    struct Channel *channel = context;
    struct Core *core = channel->link->core;

    if (channel->state == CHANNEL_WAIT_DISCONNECT)
    {
        l2cap_slot_free(core, channel);
        return;
    }
    if (channel->remoteCid != 0)
    {
        struct L2capDisconnection request = {le16(channel->remoteCid), le16(channel->localCid)};

        l2cap_signal(core, channel->link, L2CAP_DISCONNECTION_REQUEST, l2cap_identifier(channel->link), &request,
                     sizeof(request));
    }
    l2cap_free(core, channel, CORE_CHANNEL_TIMEOUT);
}

/**
 * l2cap_slot_free() - Free a channel's slot; its link's idle time counts from now.
 * @core: the core
 * @channel: the channel
 */
static void l2cap_slot_free(struct Core *core, struct Channel *channel)
{
    timer_cancel(&core->timers, &channel->timer);
    channel->state = CHANNEL_FREE;
    link_used(core, channel->link);
}

/**
 * l2cap_link_used() - Tell whether a link carries a channel, open or on its way.
 * @core: the core
 * @link: the link
 *
 * Return: TRUE when it does.
 */
BOOL l2cap_link_used(const struct Core *core, const struct Link *link)
{
    for (ULONG index = 0; index < CORE_CHANNELS_MAX; index++)
    {
        if (core->channels[index].state != CHANNEL_FREE && core->channels[index].link == link)
        {
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * l2cap_free() - A channel is gone: tell its owner and free the slot.
 * @core: the core
 * @channel: the channel
 * @reason: an enum CoreChannelReason
 */
static void l2cap_free(struct Core *core, struct Channel *channel, UBYTE reason)
{
    timer_cancel(&core->timers, &channel->timer);
    while (channel->received.first != NULL)
    {
        struct Buffer *buffer = channel->received.first;

        channel->received.first = buffer->next;
        acl_release(core, buffer);
    }
    l2cap_slot_free(core, channel);
    if (channel->owner != NULL)
    {
        channel->owner->closed(core, channel, reason);
    }
    else
    {
        core_post(core, CORE_EVENT_CHANNEL_CLOSED, reason, l2cap_number(core, channel));
    }
}

/**
 * l2cap_disconnect() - Close a channel the device knows of: ask the device, then wait for its answer.
 * @core: the core
 * @channel: the channel
 * @reason: an enum CoreChannelReason, told to the owner now
 *
 * The owner is done with the channel at once; the slot stays taken until
 * the device answered or the wait timed out.
 */
static void l2cap_disconnect(struct Core *core, struct Channel *channel, UBYTE reason)
{
    struct L2capDisconnection request = {le16(channel->remoteCid), le16(channel->localCid)};
    const struct ChannelOwner *owner = channel->owner;

    channel->identifier = l2cap_identifier(channel->link);
    l2cap_signal(core, channel->link, L2CAP_DISCONNECTION_REQUEST, channel->identifier, &request, sizeof(request));
    channel->state = CHANNEL_WAIT_DISCONNECT;
    channel->owner = NULL;
    timer_arm(&core->timers, &channel->timer, CORE_CHANNEL_CLOSE_TIME, l2cap_timed_out, channel);
    if (owner != NULL)
    {
        owner->closed(core, channel, reason);
    }
    else
    {
        core_post(core, CORE_EVENT_CHANNEL_CLOSED, reason, l2cap_number(core, channel));
    }
}

/**
 * l2cap_configure() - Send our Configuration Request: nothing but the defaults.
 * @core: the core
 * @channel: the channel
 *
 * Our receive MTU is the default and the mode is basic, so the request
 * carries no option.
 */
static void l2cap_configure(struct Core *core, struct Channel *channel)
{
    struct L2capConfigurationRequest request = {le16(channel->remoteCid), 0};

    channel->identifier = l2cap_identifier(channel->link);
    l2cap_signal(core, channel->link, L2CAP_CONFIGURATION_REQUEST, channel->identifier, &request, sizeof(request));
}

/**
 * l2cap_configured() - One direction's configuration is done: open the channel when both are.
 * @core: the core
 * @channel: the channel
 */
static void l2cap_configured(struct Core *core, struct Channel *channel)
{
    if (channel->state != CHANNEL_CONFIGURING || !channel->localDone || !channel->remoteDone)
    {
        return;
    }
    timer_cancel(&core->timers, &channel->timer);
    channel->state = CHANNEL_OPEN;
    if (channel->owner != NULL)
    {
        channel->owner->opened(core, channel);
    }
    else
    {
        core_post(core, CORE_EVENT_CHANNEL_OPEN, 0, l2cap_number(core, channel));
    }
}

/**
 * l2cap_request_connection() - Send the Connection Request of a channel of ours, when its link allows.
 * @core: the core
 * @channel: the channel, in CHANNEL_WAIT_LINK
 *
 * The link's features must be known and its security raised first.
 */
static void l2cap_request_connection(struct Core *core, struct Channel *channel)
{
    struct L2capConnectionRequest request = {le16(channel->psm), le16(channel->localCid)};

    if (!channel->link->ready)
    {
        return;
    }

    UBYTE answer = security_request(core, channel->link, channel->security);

    if (answer == SECURITY_REFUSED)
    {
        l2cap_free(core, channel, CORE_CHANNEL_SECURITY);
    }
    else if (answer == SECURITY_READY)
    {
        channel->identifier = l2cap_identifier(channel->link);
        channel->state = CHANNEL_WAIT_CONNECTION;
        l2cap_signal(core, channel->link, L2CAP_CONNECTION_REQUEST, channel->identifier, &request, sizeof(request));
    }
}

/**
 * l2cap_respond_connection() - Answer a Connection Request.
 * @core: the core
 * @link: the link
 * @identifier: the request's identifier
 * @localCid: our end, 0 in a refusal
 * @remoteCid: the device's end, as the request named it
 * @result: an enum L2capConnectionResult
 */
static void l2cap_respond_connection(struct Core *core, struct Link *link, UBYTE identifier, UWORD localCid,
                                     UWORD remoteCid, UWORD result)
{
    struct L2capConnectionResponse response = {
        le16(localCid), le16(remoteCid), le16(result),
        le16(result == L2CAP_CONNECTION_PENDING ? L2CAP_STATUS_AUTHENTICATION : L2CAP_STATUS_NONE)};

    l2cap_signal(core, link, L2CAP_CONNECTION_RESPONSE, identifier, &response, sizeof(response));
}

/**
 * l2cap_accept() - The link's security allows a channel of the device's: say so and start configuring.
 * @core: the core
 * @channel: the channel
 * @identifier: the Connection Request's identifier
 */
static void l2cap_accept(struct Core *core, struct Channel *channel, UBYTE identifier)
{
    channel->state = CHANNEL_CONFIGURING;
    l2cap_respond_connection(core, channel->link, identifier, channel->localCid, channel->remoteCid,
                             L2CAP_CONNECTION_SUCCESS);
    l2cap_configure(core, channel);
}

/**
 * l2cap_listener() - Find who listens on a PSM.
 * @core: the core
 * @psm: the PSM
 *
 * The SDP server listens on the SDP PSM, with no security, outside the
 * table: nobody else can take it.
 *
 * Return: the listener, NULL when nobody listens on it.
 */
static const struct Listener *l2cap_listener(const struct Core *core, UWORD psm)
{
    if (psm == SDP_PSM)
    {
        return &sdpServerListener;
    }
    for (ULONG index = 0; index < CORE_LISTENERS_MAX; index++)
    {
        if (core->listeners[index].psm == psm && psm != 0)
        {
            return &core->listeners[index];
        }
    }

    return NULL;
}

/**
 * l2cap_refusal() - Why a Connection Request cannot become a channel.
 * @core: the core
 * @link: the link
 * @psm: the PSM asked for
 * @remoteCid: the device's end
 *
 * Return: an enum L2capConnectionResult; L2CAP_CONNECTION_SUCCESS when nothing speaks against it.
 */
static UWORD l2cap_refusal(struct Core *core, const struct Link *link, UWORD psm, UWORD remoteCid)
{
    if (l2cap_listener(core, psm) == NULL)
    {
        return L2CAP_CONNECTION_BAD_PSM;
    }
    if (remoteCid < L2CAP_CID_DYNAMIC_FIRST)
    {
        return L2CAP_CONNECTION_INVALID_CID;
    }
    if (l2cap_by_remote(core, link, remoteCid) != NULL)
    {
        return L2CAP_CONNECTION_CID_IN_USE;
    }

    return L2CAP_CONNECTION_SUCCESS;
}

/**
 * l2cap_connection_request() - Connection Request.
 * @core: the core
 * @link: the link
 * @identifier: the command's identifier
 * @data: struct L2capConnectionRequest
 *
 * The device gets its answer at once: success, a refusal, or "pending"
 * while the link's security is raised.
 */
static void l2cap_connection_request(struct Core *core, struct Link *link, UBYTE identifier, const UBYTE *data)
{
    const struct L2capConnectionRequest *request = (const struct L2capConnectionRequest *)data;
    UWORD psm = le16(request->psm);
    UWORD remoteCid = le16(request->sourceCid);
    UWORD result = l2cap_refusal(core, link, psm, remoteCid);
    const struct Listener *listener = l2cap_listener(core, psm);
    struct Channel *channel = NULL;

    if (result == L2CAP_CONNECTION_SUCCESS)
    {
        channel = l2cap_new(core, link, psm, listener->security, listener->owner);
        result = channel != NULL ? L2CAP_CONNECTION_SUCCESS : L2CAP_CONNECTION_NO_RESOURCES;
    }
    if (channel == NULL)
    {
        l2cap_respond_connection(core, link, identifier, 0, remoteCid, result);
        return;
    }
    channel->remoteCid = remoteCid;
    channel->incoming = TRUE;
    channel->state = CHANNEL_WAIT_SECURITY;
    timer_arm(&core->timers, &channel->timer, CORE_CHANNEL_OPEN_TIME, l2cap_timed_out, channel);

    UBYTE answer = security_request(core, link, channel->security);

    if (answer == SECURITY_READY)
    {
        l2cap_accept(core, channel, identifier);
    }
    else if (answer == SECURITY_PENDING)
    {
        channel->pendingIdentifier = identifier;
        l2cap_respond_connection(core, link, identifier, channel->localCid, remoteCid, L2CAP_CONNECTION_PENDING);
    }
    else
    {
        l2cap_respond_connection(core, link, identifier, 0, remoteCid, L2CAP_CONNECTION_SECURITY);
        l2cap_free(core, channel, CORE_CHANNEL_SECURITY);
    }
}

/**
 * l2cap_connection_response() - Connection Response.
 * @core: the core
 * @link: the link
 * @identifier: the command's identifier
 * @data: struct L2capConnectionResponse
 *
 * "Pending" keeps the channel waiting. A success that names an end which
 * is out of range or in use is malformed and ignored.
 */
static void l2cap_connection_response(struct Core *core, struct Link *link, UBYTE identifier, const UBYTE *data)
{
    const struct L2capConnectionResponse *response = (const struct L2capConnectionResponse *)data;
    struct Channel *channel = l2cap_by_identifier(core, link, identifier, CHANNEL_WAIT_CONNECTION);
    UWORD result = le16(response->result);
    UWORD remoteCid = le16(response->destinationCid);

    if (channel == NULL || le16(response->sourceCid) != channel->localCid || result == L2CAP_CONNECTION_PENDING)
    {
        return;
    }
    if (result != L2CAP_CONNECTION_SUCCESS)
    {
        l2cap_free(core, channel,
                   result == L2CAP_CONNECTION_SECURITY ? CORE_CHANNEL_SECURITY : CORE_CHANNEL_REFUSED);
        return;
    }
    if (remoteCid < L2CAP_CID_DYNAMIC_FIRST || l2cap_by_remote(core, link, remoteCid) != NULL)
    {
        return;
    }
    channel->remoteCid = remoteCid;
    channel->state = CHANNEL_CONFIGURING;
    l2cap_configure(core, channel);
}

/**
 * l2cap_verdict_add() - Add an option to a Configuration Response of ours.
 * @verdict: the response being put together
 * @type: the option's type
 * @value: its value
 * @length: the value's length in octets
 *
 * An option the response has no room for is left out.
 */
static void l2cap_verdict_add(struct Verdict *verdict, UBYTE type, const UBYTE *value, ULONG length)
{
    if (verdict->length + sizeof(struct L2capOption) + length > sizeof(verdict->options))
    {
        return;
    }
    verdict->options[verdict->length++] = type;
    verdict->options[verdict->length++] = (UBYTE)length;
    core_copy(&verdict->options[verdict->length], value, length);
    verdict->length = (UWORD)(verdict->length + length);
}

/**
 * l2cap_verdict_refuse() - Turn a response into a refusal of one kind, with the one option at fault.
 * @verdict: the response being put together
 * @result: L2CAP_CONFIGURATION_UNACCEPTABLE or L2CAP_CONFIGURATION_UNKNOWN
 * @type: the option's type
 * @value: the value that would do, or the option as it came
 * @length: the value's length in octets
 *
 * A refusal lists only what is at fault: what an earlier option added to
 * a response that was a success so far is dropped. A refusal of another
 * kind is left as it is.
 */
static void l2cap_verdict_refuse(struct Verdict *verdict, UWORD result, UBYTE type, const UBYTE *value, ULONG length)
{
    if (verdict->result == L2CAP_CONFIGURATION_SUCCESS)
    {
        verdict->result = result;
        verdict->length = 0;
    }
    if (verdict->result == result)
    {
        l2cap_verdict_add(verdict, type, value, length);
    }
}

/**
 * l2cap_option_mtu() - The device's MTU option: the largest payload it takes.
 * @channel: the channel
 * @value: the option's value, or NULL when its length is wrong
 * @verdict: the response being put together
 *
 * A value below the protocol's minimum is refused with the minimum. A
 * success names what we will really send: no more than our own largest.
 */
static void l2cap_option_mtu(struct Channel *channel, const UBYTE *value, struct Verdict *verdict)
{
    static const UBYTE minimum[] = {L2CAP_MTU_MINIMUM, 0};

    if (value == NULL)
    {
        return;
    }

    UWORD mtu = (UWORD)(value[0] | (value[1] << OCTET_BITS));

    if (mtu < L2CAP_MTU_MINIMUM)
    {
        l2cap_verdict_refuse(verdict, L2CAP_CONFIGURATION_UNACCEPTABLE, L2CAP_OPTION_MTU, minimum, sizeof(minimum));
        return;
    }
    channel->remoteMtu = mtu < CORE_L2CAP_MTU ? mtu : CORE_L2CAP_MTU;
    if (verdict->result == L2CAP_CONFIGURATION_SUCCESS)
    {
        const UBYTE agreed[] = {(UBYTE)channel->remoteMtu, (UBYTE)(channel->remoteMtu >> OCTET_BITS)};

        l2cap_verdict_add(verdict, L2CAP_OPTION_MTU, agreed, sizeof(agreed));
    }
}

/**
 * l2cap_option_mode() - The device's retransmission and flow control option.
 * @channel: the channel
 * @value: the option's value, or NULL when its length is wrong
 * @verdict: the response being put together
 *
 * Only basic mode is taken. Another mode is refused with basic mode, once;
 * the caller closes the channel when the device asks again.
 */
static void l2cap_option_mode(struct Channel *channel, const UBYTE *value, struct Verdict *verdict)
{
    static const UBYTE basic[L2CAP_OPTION_MODE_SIZE] = {L2CAP_MODE_BASIC};

    if (value != NULL && value[0] != L2CAP_MODE_BASIC)
    {
        l2cap_verdict_refuse(verdict, channel->modeRefused ? L2CAP_CONFIGURATION_REJECTED
                                                           : L2CAP_CONFIGURATION_UNACCEPTABLE,
                             L2CAP_OPTION_MODE, basic, sizeof(basic));
        channel->modeRefused = TRUE;
    }
}

/**
 * l2cap_option() - Judge one option of the device's Configuration Request.
 * @channel: the channel
 * @option: the option, header first
 * @verdict: the response being put together
 *
 * A known option of the wrong length is passed over as if it were absent.
 * Flush timeout, quality of service and the options of other modes are
 * taken as they come. An unknown option is refused, with the option as it
 * came, unless it is a hint.
 */
static void l2cap_option(struct Channel *channel, const UBYTE *option, struct Verdict *verdict)
{
    UBYTE type = option[0];
    ULONG length = option[1];
    const UBYTE *value = option + sizeof(struct L2capOption);

    if (type == L2CAP_OPTION_MTU)
    {
        l2cap_option_mtu(channel, length == sizeof(UWORD) ? value : NULL, verdict);
    }
    else if (type == L2CAP_OPTION_MODE)
    {
        l2cap_option_mode(channel, length == L2CAP_OPTION_MODE_SIZE ? value : NULL, verdict);
    }
    else if ((type == 0 || type > L2CAP_OPTION_WINDOW) && !(type & L2CAP_OPTION_HINT))
    {
        l2cap_verdict_refuse(verdict, L2CAP_CONFIGURATION_UNKNOWN, type, value, length);
    }
}

/**
 * l2cap_configuration_request() - Configuration Request.
 * @core: the core
 * @link: the link
 * @identifier: the command's identifier
 * @data: struct L2capConfigurationRequest, then the options
 * @length: their length in octets
 *
 * Every part of a request sent in parts is answered; the device's
 * direction is configured with the last part. A channel that is open
 * already is configured anew. An option cut short makes the whole request
 * a rejected one.
 */
static void l2cap_configuration_request(struct Core *core, struct Link *link, UBYTE identifier, const UBYTE *data,
                                        ULONG length)
{
    const struct L2capConfigurationRequest *request = (const struct L2capConfigurationRequest *)data;
    struct Channel *channel = l2cap_by_local(core, link, le16(request->destinationCid));
    UWORD continues = (UWORD)(le16(request->flags) & L2CAP_CONFIGURATION_CONTINUES);
    /* Copied from a constant: a constant initializer of the local's own puts its template in .data. */
    static const struct Verdict success = {L2CAP_CONFIGURATION_SUCCESS, 0, {0}};
    struct Verdict verdict = success;
    struct Reader reader;

    if (channel == NULL || (channel->state != CHANNEL_CONFIGURING && channel->state != CHANNEL_OPEN))
    {
        l2cap_reject(core, link, identifier, L2CAP_REJECT_INVALID_CID, le16(request->destinationCid), 0);
        return;
    }
    reader_init(&reader, data + sizeof(*request), length - (ULONG)sizeof(*request));
    while (reader_left(&reader) > 0)
    {
        const UBYTE *option = reader_bytes(&reader, sizeof(struct L2capOption));

        if (option == NULL || reader_bytes(&reader, option[1]) == NULL)
        {
            verdict.result = L2CAP_CONFIGURATION_REJECTED;
            verdict.length = 0;
            break;
        }
        l2cap_option(channel, option, &verdict);
    }

    struct
    {
        struct L2capConfigurationResponse response;                       /* the result */
        UBYTE                             options[RESPONSE_OPTIONS_MAX]; /* what would do, or what was agreed */
    } L2CAP_PACKED message = {{le16(channel->remoteCid), le16(continues), le16(verdict.result)}, {0}};

    core_copy(message.options, verdict.options, verdict.length);
    l2cap_signal(core, link, L2CAP_CONFIGURATION_RESPONSE, identifier, &message,
                 sizeof(message.response) + verdict.length);
    if (verdict.result == L2CAP_CONFIGURATION_REJECTED)
    {
        l2cap_disconnect(core, channel, CORE_CHANNEL_CONFIGURATION);
    }
    else if (verdict.result == L2CAP_CONFIGURATION_SUCCESS && !continues)
    {
        channel->remoteDone = TRUE;
        l2cap_configured(core, channel);
    }
}

/**
 * l2cap_configuration_response() - Configuration Response.
 * @core: the core
 * @link: the link
 * @identifier: the command's identifier
 * @data: struct L2capConfigurationResponse, then the options
 *
 * Our request has nothing to give way on, so a refusal is asked again as
 * it was, a few times, and then the channel is closed. A response in
 * parts is followed by another empty request.
 */
static void l2cap_configuration_response(struct Core *core, struct Link *link, UBYTE identifier, const UBYTE *data)
{
    const struct L2capConfigurationResponse *response = (const struct L2capConfigurationResponse *)data;
    struct Channel *channel = l2cap_by_identifier(core, link, identifier, CHANNEL_CONFIGURING);
    UWORD result = le16(response->result);
    BOOL continues = (BOOL)((le16(response->flags) & L2CAP_CONFIGURATION_CONTINUES) != 0);

    if (channel == NULL || le16(response->sourceCid) != channel->localCid || channel->localDone ||
        result == L2CAP_CONFIGURATION_PENDING)
    {
        return;
    }
    if (result == L2CAP_CONFIGURATION_SUCCESS)
    {
        if (continues)
        {
            l2cap_configure(core, channel);
            return;
        }
        channel->localDone = TRUE;
        l2cap_configured(core, channel);
    }
    else if ((result == L2CAP_CONFIGURATION_UNACCEPTABLE || result == L2CAP_CONFIGURATION_UNKNOWN) &&
             channel->rounds < CORE_CONFIGURATION_ROUNDS)
    {
        channel->rounds++;
        l2cap_configure(core, channel);
    }
    else
    {
        l2cap_disconnect(core, channel, CORE_CHANNEL_CONFIGURATION);
    }
}

/**
 * l2cap_disconnection_request() - Disconnection Request.
 * @core: the core
 * @link: the link
 * @identifier: the command's identifier
 * @data: struct L2capDisconnection
 *
 * A known channel is answered and closed at once, whatever its state. A
 * request for our end that names another end than the channel has is
 * ignored; one for no channel is rejected.
 */
static void l2cap_disconnection_request(struct Core *core, struct Link *link, UBYTE identifier, const UBYTE *data)
{
    const struct L2capDisconnection *request = (const struct L2capDisconnection *)data;
    struct Channel *channel = l2cap_by_local(core, link, le16(request->destinationCid));

    if (channel == NULL)
    {
        l2cap_reject(core, link, identifier, L2CAP_REJECT_INVALID_CID, le16(request->destinationCid),
                     le16(request->sourceCid));
        return;
    }
    if (channel->remoteCid != le16(request->sourceCid))
    {
        return;
    }
    l2cap_signal(core, link, L2CAP_DISCONNECTION_RESPONSE, identifier, request, sizeof(*request));
    if (channel->state == CHANNEL_WAIT_DISCONNECT)
    {
        l2cap_slot_free(core, channel);
    }
    else
    {
        l2cap_free(core, channel, CORE_CHANNEL_CLOSED_REMOTE);
    }
}

/**
 * l2cap_disconnection_response() - Disconnection Response: the slot of a channel we closed is free.
 * @core: the core
 * @link: the link
 * @identifier: the command's identifier
 * @data: struct L2capDisconnection
 */
static void l2cap_disconnection_response(struct Core *core, struct Link *link, UBYTE identifier, const UBYTE *data)
{
    const struct L2capDisconnection *response = (const struct L2capDisconnection *)data;
    struct Channel *channel = l2cap_by_identifier(core, link, identifier, CHANNEL_WAIT_DISCONNECT);

    if (channel != NULL && le16(response->sourceCid) == channel->localCid)
    {
        l2cap_slot_free(core, channel);
    }
}

/**
 * l2cap_information_request() - Information Request: say what this end offers.
 * @core: the core
 * @link: the link
 * @identifier: the command's identifier
 * @data: the information type, 16 bits
 *
 * Fixed channels, of which the signalling channel is the only one;
 * nothing connectionless.
 */
static void l2cap_information_request(struct Core *core, struct Link *link, UBYTE identifier, const UBYTE *data)
{
    UWORD type = (UWORD)(data[0] | (data[1] << OCTET_BITS));
    struct
    {
        struct L2capInformationResponse response;                        /* the type and the result */
        UBYTE                           data[L2CAP_FIXED_CHANNELS_SIZE]; /* by type */
    } L2CAP_PACKED message = {{le16(type), 0}, {0}};
    ULONG length = sizeof(message.response);

    if (type == L2CAP_INFORMATION_FEATURES)
    {
        message.data[0] = L2CAP_FEATURE_FIXED_CHANNELS;
        length += L2CAP_FEATURES_SIZE;
    }
    else if (type == L2CAP_INFORMATION_FIXED_CHANNELS)
    {
        message.data[0] = L2CAP_FIXED_SIGNALLING;
        length += L2CAP_FIXED_CHANNELS_SIZE;
    }
    else
    {
        message.response.result = le16(L2CAP_INFORMATION_NOT_SUPPORTED);
    }
    l2cap_signal(core, link, L2CAP_INFORMATION_RESPONSE, identifier, &message, length);
}

/**
 * l2cap_command_reject() - Command Reject: the device did not take a request of ours.
 * @core: the core
 * @link: the link
 * @identifier: the rejected request's identifier
 *
 * A Connection Request that is rejected ends its channel; old devices
 * answer a bad channel identifier this way.
 */
static void l2cap_command_reject(struct Core *core, struct Link *link, UBYTE identifier)
{
    struct Channel *channel = l2cap_by_identifier(core, link, identifier, CHANNEL_WAIT_CONNECTION);

    if (channel != NULL)
    {
        l2cap_free(core, channel, CORE_CHANNEL_REFUSED);
    }
}

/**
 * l2cap_command_size() - The fewest data octets a signalling command has.
 * @code: an enum L2capCode
 *
 * Return: the size; 0 for a command of any size or an unknown one.
 */
static ULONG l2cap_command_size(UBYTE code)
{
    static const UBYTE sizes[] = {
        [L2CAP_COMMAND_REJECT] = sizeof(struct L2capReject),
        [L2CAP_CONNECTION_REQUEST] = sizeof(struct L2capConnectionRequest),
        [L2CAP_CONNECTION_RESPONSE] = sizeof(struct L2capConnectionResponse),
        [L2CAP_CONFIGURATION_REQUEST] = sizeof(struct L2capConfigurationRequest),
        [L2CAP_CONFIGURATION_RESPONSE] = sizeof(struct L2capConfigurationResponse),
        [L2CAP_DISCONNECTION_REQUEST] = sizeof(struct L2capDisconnection),
        [L2CAP_DISCONNECTION_RESPONSE] = sizeof(struct L2capDisconnection),
        [L2CAP_INFORMATION_REQUEST] = sizeof(UWORD),
        [L2CAP_INFORMATION_RESPONSE] = sizeof(struct L2capInformationResponse),
    };

    return code < sizeof(sizes) ? sizes[code] : 0;
}

/**
 * l2cap_command_fits() - Check that a command has the data its kind needs.
 * @core: the core
 * @link: the link
 * @command: the command's header
 * @length: its data's length in octets
 *
 * Return: FALSE for one that is too short: a request is then rejected as
 * not understood, a response ignored.
 */
static BOOL l2cap_command_fits(struct Core *core, struct Link *link, const struct L2capCommand *command, ULONG length)
{
    if (length >= l2cap_command_size(command->code))
    {
        return TRUE;
    }
    if (!(command->code & L2CAP_CODE_RESPONSE))
    {
        l2cap_reject(core, link, command->identifier, L2CAP_REJECT_NOT_UNDERSTOOD, 0, 0);
    }

    return FALSE;
}

/**
 * l2cap_command() - Handle one signalling command.
 * @core: the core
 * @link: the link
 * @command: the command's header
 * @data: its data
 * @length: the data's length in octets
 *
 * A request shorter than its kind needs, or a command of an unknown kind,
 * is rejected as not understood. A response that is too short, or answers
 * nothing, is ignored: a response is never rejected.
 */
static void l2cap_command(struct Core *core, struct Link *link, const struct L2capCommand *command,
                          const UBYTE *data, ULONG length)
{
    UBYTE identifier = command->identifier;

    if (!l2cap_command_fits(core, link, command, length))
    {
        return;
    }
    switch (command->code)
    {
    case L2CAP_COMMAND_REJECT:
        l2cap_command_reject(core, link, identifier);
        break;
    case L2CAP_CONNECTION_REQUEST:
        l2cap_connection_request(core, link, identifier, data);
        break;
    case L2CAP_CONNECTION_RESPONSE:
        l2cap_connection_response(core, link, identifier, data);
        break;
    case L2CAP_CONFIGURATION_REQUEST:
        l2cap_configuration_request(core, link, identifier, data, length);
        break;
    case L2CAP_CONFIGURATION_RESPONSE:
        l2cap_configuration_response(core, link, identifier, data);
        break;
    case L2CAP_DISCONNECTION_REQUEST:
        l2cap_disconnection_request(core, link, identifier, data);
        break;
    case L2CAP_DISCONNECTION_RESPONSE:
        l2cap_disconnection_response(core, link, identifier, data);
        break;
    case L2CAP_ECHO_REQUEST:
        l2cap_signal(core, link, L2CAP_ECHO_RESPONSE, identifier, data, length);
        break;
    case L2CAP_ECHO_RESPONSE:
    case L2CAP_INFORMATION_RESPONSE:
        break;
    case L2CAP_INFORMATION_REQUEST:
        l2cap_information_request(core, link, identifier, data);
        break;
    default:
        l2cap_reject(core, link, identifier, L2CAP_REJECT_NOT_UNDERSTOOD, 0, 0);
        break;
    }
}

/**
 * l2cap_signalling() - Handle a packet of the signalling channel: every command in it.
 * @core: the core
 * @link: the link
 * @data: the packet's payload
 * @length: its length in octets
 *
 * A packet longer than the signalling MTU is rejected whole, once. A
 * command with identifier 0, or one that runs past the packet, is rejected
 * as not understood, and what follows it is not looked at.
 */
static void l2cap_signalling(struct Core *core, struct Link *link, const UBYTE *data, ULONG length)
{
    struct Reader reader;

    reader_init(&reader, data, length);
    if (length > L2CAP_SIGNALLING_MTU)
    {
        l2cap_reject(core, link, length >= sizeof(struct L2capCommand) ? data[1] : 0, L2CAP_REJECT_MTU_EXCEEDED, 0,
                     0);
        return;
    }
    while (reader_left(&reader) > 0)
    {
        const struct L2capCommand *command = (const struct L2capCommand *)reader_bytes(&reader, sizeof(*command));
        ULONG size = command != NULL ? le16(command->length) : 0;
        const UBYTE *payload = command != NULL ? reader_bytes(&reader, size) : NULL;

        if (payload == NULL || command->identifier == 0)
        {
            l2cap_reject(core, link, command != NULL ? command->identifier : 0, L2CAP_REJECT_NOT_UNDERSTOOD, 0, 0);
            return;
        }
        l2cap_command(core, link, command, payload, size);
    }
}

/**
 * l2cap_data() - Take a payload for a channel.
 * @core: the core
 * @channel: the channel, or NULL when the PDU names none
 * @pdu: the PDU
 *
 * Return: TRUE when the channel keeps the buffer for the platform. A
 * payload for a channel that is not open, or one more than a channel
 * holds, is dropped.
 */
static BOOL l2cap_data(struct Core *core, struct Channel *channel, struct Buffer *pdu)
{
    if (channel == NULL || channel->state != CHANNEL_OPEN)
    {
        return FALSE;
    }
    if (channel->owner != NULL)
    {
        channel->owner->received(core, channel, pdu->data + sizeof(struct L2capHeader),
                                 (ULONG)pdu->length - (ULONG)sizeof(struct L2capHeader));
        return FALSE;
    }
    if (channel->queued == CORE_CHANNEL_QUEUE)
    {
        return FALSE;
    }
    pdu->next = NULL;
    if (channel->received.first == NULL)
    {
        channel->received.first = pdu;
    }
    else
    {
        channel->received.last->next = pdu;
    }
    channel->received.last = pdu;
    channel->queued++;
    core_post(core, CORE_EVENT_CHANNEL_DATA, 0, l2cap_number(core, channel));

    return TRUE;
}

/**
 * l2cap_receive_fixed() - Take a PDU of an LE link's fixed channels.
 * @core: the core
 * @link: the link
 * @cid: the channel
 * @data: the payload
 * @length: its length in octets
 */
static void l2cap_receive_fixed(struct Core *core, struct Link *link, UWORD cid, const UBYTE *data, ULONG length)
{
    if (cid == L2CAP_CID_ATTRIBUTE)
    {
        att_receive(core, link, data, length);
    }
    else if (cid == L2CAP_CID_LE_SIGNALLING)
    {
        l2cap_le_signalling(core, link, data, length);
    }
    else if (cid == L2CAP_CID_SECURITY)
    {
        smp_receive(core, link, data, length);
    }
}

/**
 * l2cap_fixed_send() - Send a payload on a fixed channel of a link.
 * @core: the core
 * @link: the link, up
 * @cid: the channel
 * @data: the payload
 * @length: its length, at most CORE_L2CAP_MTU
 *
 * Return: FALSE when no buffer is free.
 */
BOOL l2cap_fixed_send(struct Core *core, struct Link *link, UWORD cid, const UBYTE *data, ULONG length)
{
    struct Buffer *buffer = length <= CORE_L2CAP_MTU ? acl_buffer(core) : NULL;

    if (buffer == NULL)
    {
        return FALSE;
    }

    struct L2capHeader *header = (struct L2capHeader *)buffer->data;

    header->length = le16((UWORD)length);
    header->cid = le16(cid);
    core_copy(header + 1, data, length);
    buffer->length = (UWORD)(sizeof(*header) + length);
    acl_send(core, link, buffer);

    return TRUE;
}

/**
 * l2cap_receive() - Take one whole PDU from a link.
 * @core: the core
 * @link: the link
 * @pdu: the PDU, its length as its header states; L2CAP owns the buffer
 *
 * A PDU for a channel that does not exist is ignored. An LE link has the
 * fixed channels only.
 */
void l2cap_receive(struct Core *core, struct Link *link, struct Buffer *pdu)
{
    const struct L2capHeader *header = (const struct L2capHeader *)pdu->data;
    UWORD cid = le16(header->cid);
    BOOL kept = FALSE;

    if (link->kind != CORE_ADDRESS_CLASSIC)
    {
        l2cap_receive_fixed(core, link, cid, pdu->data + sizeof(*header), le16(header->length));
    }
    else if (cid == L2CAP_CID_SIGNALLING)
    {
        l2cap_signalling(core, link, pdu->data + sizeof(*header), le16(header->length));
    }
    else if (cid >= L2CAP_CID_DYNAMIC_FIRST)
    {
        kept = l2cap_data(core, l2cap_by_local(core, link, cid), pdu);
    }
    if (!kept)
    {
        acl_release(core, pdu);
    }
}

/**
 * l2cap_link_ready() - A link's features are known: start the channels that waited for it.
 * @core: the core
 * @link: the link
 */
void l2cap_link_ready(struct Core *core, struct Link *link)
{
    for (ULONG index = 0; index < CORE_CHANNELS_MAX; index++)
    {
        struct Channel *channel = &core->channels[index];

        if (channel->state == CHANNEL_WAIT_LINK && channel->link == link)
        {
            l2cap_request_connection(core, channel);
        }
    }
}

/**
 * l2cap_security_done() - The raising of a link's security ended: go on with the channels that waited.
 * @core: the core
 * @link: the link
 * @granted: the link's security was raised
 *
 * Each waiting channel asks again for its own level, which may be more
 * than was reached.
 */
void l2cap_security_done(struct Core *core, struct Link *link, BOOL granted)
{
    for (ULONG index = 0; index < CORE_CHANNELS_MAX; index++)
    {
        struct Channel *channel = &core->channels[index];

        if (channel->link != link || (channel->state != CHANNEL_WAIT_LINK && channel->state != CHANNEL_WAIT_SECURITY))
        {
            continue;
        }
        if (channel->state == CHANNEL_WAIT_LINK)
        {
            if (granted)
            {
                l2cap_request_connection(core, channel);
            }
            else
            {
                l2cap_free(core, channel, CORE_CHANNEL_SECURITY);
            }
        }
        else if (granted && security_request(core, link, channel->security) == SECURITY_READY)
        {
            l2cap_accept(core, channel, channel->pendingIdentifier);
        }
        else
        {
            l2cap_respond_connection(core, link, channel->pendingIdentifier, 0, channel->remoteCid,
                                     L2CAP_CONNECTION_SECURITY);
            l2cap_free(core, channel, CORE_CHANNEL_SECURITY);
        }
    }
}

/**
 * l2cap_link_down() - A link is gone, and every channel on it.
 * @core: the core
 * @link: the link
 */
void l2cap_link_down(struct Core *core, struct Link *link)
{
    for (ULONG index = 0; index < CORE_CHANNELS_MAX; index++)
    {
        struct Channel *channel = &core->channels[index];

        if (channel->state == CHANNEL_WAIT_DISCONNECT && channel->link == link)
        {
            l2cap_slot_free(core, channel);
        }
        else if (channel->state != CHANNEL_FREE && channel->link == link)
        {
            l2cap_free(core, channel, CORE_CHANNEL_LINK_LOST);
        }
    }
}

/**
 * l2cap_room() - A buffer came free: tell the channels whose send was refused, and send what the LE links keep.
 * @core: the core
 */
void l2cap_room(struct Core *core)
{
    for (ULONG index = 0; index < CORE_CHANNELS_MAX; index++)
    {
        struct Channel *channel = &core->channels[index];

        if (channel->state == CHANNEL_OPEN && channel->wantWritable)
        {
            channel->wantWritable = FALSE;
            core_post(core, CORE_EVENT_CHANNEL_WRITABLE, 0, (UWORD)index);
        }
    }
    att_room(core);
}

/**
 * l2cap_listen() - Accept channels on a PSM.
 * @core: the core
 * @psm: the PSM
 * @security: an enum CoreSecurity the link must have before a channel opens
 * @owner: who gets the channels inside the core, NULL for the platform
 *
 * Return: FALSE when the PSM is listened on already, or no slot is free.
 */
BOOL l2cap_listen(struct Core *core, UWORD psm, UBYTE security, const struct ChannelOwner *owner)
{
    if (psm == 0 || l2cap_listener(core, psm) != NULL)
    {
        return FALSE;
    }
    for (ULONG index = 0; index < CORE_LISTENERS_MAX; index++)
    {
        struct Listener *listener = &core->listeners[index];

        if (listener->psm == 0)
        {
            listener->psm = psm;
            listener->security = security;
            listener->owner = owner;
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * l2cap_open() - Open a channel to a device.
 * @core: the core
 * @link: the link, up
 * @psm: the PSM
 * @security: an enum CoreSecurity to raise the link to first
 * @owner: who uses the channel inside the core, NULL for the platform
 *
 * Return: the channel, NULL when every slot is in use. Its owner hears of
 * it when it is open, or closed without having opened.
 */
struct Channel *l2cap_open(struct Core *core, struct Link *link, UWORD psm, UBYTE security,
                           const struct ChannelOwner *owner)
{
    struct Channel *channel = l2cap_new(core, link, psm, security, owner);

    if (channel != NULL)
    {
        channel->state = CHANNEL_WAIT_LINK;
        timer_arm(&core->timers, &channel->timer, CORE_CHANNEL_OPEN_TIME, l2cap_timed_out, channel);
        l2cap_request_connection(core, channel);
    }

    return channel;
}

/**
 * l2cap_send() - Send a payload on an open channel.
 * @core: the core
 * @channel: the channel, open
 * @data: the payload
 * @length: its length, at most the channel's MTU
 *
 * Return: FALSE when no buffer is free.
 */
BOOL l2cap_send(struct Core *core, struct Channel *channel, const UBYTE *data, ULONG length)
{
    struct Buffer *buffer = acl_buffer(core);

    if (buffer == NULL)
    {
        return FALSE;
    }

    struct L2capHeader *header = (struct L2capHeader *)buffer->data;

    header->length = le16((UWORD)length);
    header->cid = le16(channel->remoteCid);
    core_copy(header + 1, data, length);
    buffer->length = (UWORD)(sizeof(*header) + length);
    acl_send(core, channel->link, buffer);

    return TRUE;
}

/**
 * l2cap_close() - Close a channel.
 * @core: the core
 * @channel: the channel, not free
 *
 * Its owner is told at once.
 */
void l2cap_close(struct Core *core, struct Channel *channel)
{
    if (channel->state == CHANNEL_WAIT_DISCONNECT)
    {
        return;
    }
    if (channel->remoteCid != 0 && channel->state != CHANNEL_WAIT_SECURITY)
    {
        l2cap_disconnect(core, channel, CORE_CHANNEL_CLOSED_LOCAL);
    }
    else
    {
        l2cap_free(core, channel, CORE_CHANNEL_CLOSED_LOCAL);
    }
}

/**
 * l2cap_platform_channel() - Find a channel of the platform's by its number.
 * @core: the core
 * @number: the channel's number
 *
 * Return: the channel, NULL for a free slot, one being closed, or one an owner inside the core has.
 */
static struct Channel *l2cap_platform_channel(struct Core *core, ULONG number)
{
    struct Channel *channel = number < CORE_CHANNELS_MAX ? &core->channels[number] : NULL;

    if (channel == NULL || channel->state == CHANNEL_FREE || channel->state == CHANNEL_WAIT_DISCONNECT ||
        channel->owner != NULL)
    {
        return NULL;
    }

    return channel;
}

/**
 * core_listen() - Accept the channels devices open on a PSM.
 * @core: the core
 * @psm: the PSM
 * @security: an enum CoreSecurity the link must have before a channel opens
 *
 * CORE_EVENT_CHANNEL_OPEN tells of each channel.
 *
 * Return: an enum CoreResult; CORE_ERROR_BUSY when the PSM is listened on, CORE_ERROR_FULL without a free slot.
 */
LONG core_listen(struct Core *core, UWORD psm, UBYTE security)
{
    if (psm == 0)
    {
        return CORE_ERROR_ARGUMENT;
    }
    if (l2cap_listener(core, psm) != NULL)
    {
        return CORE_ERROR_BUSY;
    }

    return l2cap_listen(core, psm, security, NULL) ? CORE_OK : CORE_ERROR_FULL;
}

/**
 * core_unlisten() - Stop accepting channels on a PSM.
 * @core: the core
 * @psm: the PSM
 *
 * The channels opened on it stay.
 *
 * Return: an enum CoreResult; CORE_ERROR_UNKNOWN when the platform does not listen on it.
 */
LONG core_unlisten(struct Core *core, UWORD psm)
{
    for (ULONG index = 0; index < CORE_LISTENERS_MAX; index++)
    {
        struct Listener *listener = &core->listeners[index];

        if (listener->psm == psm && psm != 0 && listener->owner == NULL)
        {
            listener->psm = 0;
            return CORE_OK;
        }
    }

    return CORE_ERROR_UNKNOWN;
}

/**
 * core_channel_open() - Open a channel to a connected device.
 * @core: the core
 * @link: the link's number
 * @psm: the PSM
 * @security: an enum CoreSecurity to raise the link to first
 *
 * CORE_EVENT_CHANNEL_OPEN or CORE_EVENT_CHANNEL_CLOSED follows.
 *
 * Return: the channel's number, 0 or more, or a negated enum CoreResult.
 */
LONG core_channel_open(struct Core *core, ULONG link, UWORD psm, UBYTE security)
{
    if (link >= CORE_LINKS_MAX || core->links[link].state != CORE_LINK_UP)
    {
        return -CORE_ERROR_UNKNOWN;
    }
    if (core->links[link].kind != CORE_ADDRESS_CLASSIC)
    {
        return -CORE_ERROR_ARGUMENT;
    }

    struct Channel *channel = l2cap_open(core, &core->links[link], psm, security, NULL);

    return channel != NULL ? (LONG)l2cap_number(core, channel) : -CORE_ERROR_FULL;
}

/**
 * core_channel_send() - Send a payload on an open channel.
 * @core: the core
 * @number: the channel's number
 * @data: the payload
 * @length: its length in octets
 *
 * Return: an enum CoreResult. CORE_ERROR_FULL: no room now;
 * CORE_EVENT_CHANNEL_WRITABLE follows when there is.
 */
LONG core_channel_send(struct Core *core, ULONG number, const UBYTE *data, ULONG length)
{
    struct Channel *channel = l2cap_platform_channel(core, number);

    if (channel == NULL)
    {
        return CORE_ERROR_UNKNOWN;
    }
    if (channel->state != CHANNEL_OPEN)
    {
        return CORE_ERROR_BUSY;
    }
    if (length > channel->remoteMtu)
    {
        return CORE_ERROR_ARGUMENT;
    }
    if (!l2cap_send(core, channel, data, length))
    {
        channel->wantWritable = TRUE;
        return CORE_ERROR_FULL;
    }

    return CORE_OK;
}

/**
 * core_channel_receive() - Take the oldest payload a channel holds.
 * @core: the core
 * @number: the channel's number
 * @data: where the payload goes
 * @size: how much fits there
 *
 * A payload larger than @size is cut.
 *
 * Return: the payload's length; 0 when the channel holds none.
 */
ULONG core_channel_receive(struct Core *core, ULONG number, UBYTE *data, ULONG size)
{
    struct Channel *channel = l2cap_platform_channel(core, number);
    struct Buffer *buffer = channel != NULL ? channel->received.first : NULL;

    if (buffer == NULL)
    {
        return 0;
    }

    ULONG length = (ULONG)buffer->length - (ULONG)sizeof(struct L2capHeader);

    if (length > size)
    {
        length = size;
    }
    core_copy(data, buffer->data + sizeof(struct L2capHeader), length);
    channel->received.first = buffer->next;
    channel->queued--;
    acl_release(core, buffer);

    return length;
}

/**
 * core_channel_close() - Close a channel.
 * @core: the core
 * @number: the channel's number
 *
 * CORE_EVENT_CHANNEL_CLOSED follows.
 *
 * Return: an enum CoreResult.
 */
LONG core_channel_close(struct Core *core, ULONG number)
{
    struct Channel *channel = l2cap_platform_channel(core, number);

    if (channel == NULL)
    {
        return CORE_ERROR_UNKNOWN;
    }
    l2cap_close(core, channel);

    return CORE_OK;
}

/**
 * core_channel() - Copy out a channel.
 * @core: the core
 * @number: the channel's number
 * @info: where to
 *
 * What a slot held stays readable after its channel closed, until the slot is used anew.
 *
 * Return: FALSE when there is no such slot.
 */
BOOL core_channel(const struct Core *core, ULONG number, struct CoreChannel *info)
{
    if (number >= CORE_CHANNELS_MAX)
    {
        return FALSE;
    }

    const struct Channel *channel = &core->channels[number];

    info->psm = channel->psm;
    info->mtu = channel->remoteMtu;
    info->link = channel->link != NULL ? (UBYTE)(channel->link - core->links) : 0;
    info->incoming = channel->incoming;
    info->state = CORE_CHANNEL_OPENING;
    if (channel->state == CHANNEL_FREE)
    {
        info->state = CORE_CHANNEL_FREE;
    }
    else if (channel->state == CHANNEL_OPEN)
    {
        info->state = CORE_CHANNEL_OPEN;
    }
    else if (channel->state == CHANNEL_WAIT_DISCONNECT)
    {
        info->state = CORE_CHANNEL_CLOSING;
    }

    return TRUE;
}
