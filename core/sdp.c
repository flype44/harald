/* SPDX-License-Identifier: MPL-2.0 */
/*
 * sdp.c - the service discovery client.
 *
 * One search at a time: a channel to the device's service database, one
 * Service Search Attribute request for a UUID and every attribute, and as
 * many more as the device's continuation state asks for. The answers'
 * attribute lists are put together into one result; the channel is closed
 * when the search ends. Each wait for the device has a timeout.
 */

#include "core/core_private.h"
#include "core/sdp.h"

#define SDP_REQUEST_MAX 48u          /* a request, continuation state included: fits the smallest MTU */
#define SDP_ALL_ATTRIBUTES 0x0000FFFFu /* an attribute ID range: first ID 0x0000, last 0xFFFF */
#define SDP_BYTES_WANTED 0xFFFFu     /* MaximumAttributeByteCount: whatever the device can send */
#define SDP_SEQUENCE_8 0x35u         /* header octet: a sequence whose size follows in one octet */
#define SDP_UUID_16 0x19u            /* header octet: a 16-bit UUID */
#define SDP_UNSIGNED_32 0x0Au        /* header octet: a 32-bit unsigned integer */
#define OCTET_BITS 8u                /* bits in an octet */

static void sdp_closed(struct Core *core, struct Channel *channel, UBYTE reason);

/**
 * sdp_finish() - End the search and tell the platform.
 * @core: the core
 * @status: an enum CoreSdpStatus
 *
 * The channel is closed; its closing is not the search's business any more.
 */
static void sdp_finish(struct Core *core, UBYTE status)
{
    struct SdpClient *sdp = &core->sdp;
    struct Channel *channel = sdp->channel;
    UWORD link = link_number(sdp->link);

    timer_cancel(&core->timers, &sdp->timer);
    sdp->channel = NULL;
    if (status != CORE_SDP_OK)
    {
        sdp->length = 0;
    }
    if (channel != NULL && channel->state != CHANNEL_FREE)
    {
        l2cap_close(core, channel);
    }
    core_post(core, CORE_EVENT_SDP_DONE, status, link);
}

/**
 * sdp_timed_out() - The device did not answer a request.
 * @context: the core
 */
static void sdp_timed_out(APTR context)
{
    sdp_finish(context, CORE_SDP_TIMEOUT);
}

/**
 * sdp_request() - Send a Service Search Attribute request, with the continuation state the device gave.
 * @core: the core
 *
 * The pattern is the one UUID searched for; the attributes wanted are all
 * of them. Each request has a transaction ID of its own.
 */
static void sdp_request(struct Core *core)
{
    struct SdpClient *sdp = &core->sdp;
    UBYTE request[SDP_REQUEST_MAX];
    struct SdpHeader *header = (struct SdpHeader *)request;
    UBYTE *parameters = request + sizeof(*header);
    ULONG length = 0;

    parameters[length++] = SDP_SEQUENCE_8;
    parameters[length++] = 1 + sizeof(UWORD);
    parameters[length++] = SDP_UUID_16;
    parameters[length++] = (UBYTE)(sdp->uuid >> OCTET_BITS);
    parameters[length++] = (UBYTE)sdp->uuid;
    parameters[length++] = (UBYTE)(SDP_BYTES_WANTED >> OCTET_BITS);
    parameters[length++] = (UBYTE)SDP_BYTES_WANTED;
    parameters[length++] = SDP_SEQUENCE_8;
    parameters[length++] = 1 + sizeof(ULONG);
    parameters[length++] = SDP_UNSIGNED_32;
    for (ULONG shift = sizeof(ULONG); shift > 0; shift--)
    {
        parameters[length++] = (UBYTE)(SDP_ALL_ATTRIBUTES >> ((shift - 1) * OCTET_BITS));
    }
    parameters[length++] = sdp->continuationLength;
    core_copy(parameters + length, sdp->continuation, sdp->continuationLength);
    length += sdp->continuationLength;

    sdp->transaction++;
    header->pdu = SDP_SERVICE_SEARCH_ATTRIBUTE_REQUEST;
    header->transaction = be16(sdp->transaction);
    header->length = be16((UWORD)length);
    if (!l2cap_send(core, sdp->channel, request, (ULONG)sizeof(*header) + length))
    {
        sdp_finish(core, CORE_SDP_CHANNEL);
        return;
    }
    timer_arm(&core->timers, &sdp->timer, CORE_SDP_RESPONSE_TIME, sdp_timed_out, core);
}

/**
 * sdp_opened() - The channel to the device's database is open: ask.
 * @core: the core
 * @channel: the channel
 */
static void sdp_opened(struct Core *core, struct Channel *channel)
{
    (void)channel;
    sdp_request(core);
}

/**
 * sdp_closed() - The channel is gone: a search still under way has failed.
 * @core: the core
 * @channel: the channel
 * @reason: an enum CoreChannelReason
 */
static void sdp_closed(struct Core *core, struct Channel *channel, UBYTE reason)
{
    (void)reason;
    if (core->sdp.channel == channel)
    {
        sdp_finish(core, CORE_SDP_CHANNEL);
    }
}

/**
 * sdp_take() - Take one response's attribute data and continuation state.
 * @core: the core
 * @reader: the response's parameters
 *
 * The parameters are a byte count, that many octets, and a continuation
 * state of a length octet and at most 16 octets; nothing may be left over.
 * A response that brings nothing and asks to be continued is malformed: a
 * device could keep a search going for ever with it.
 *
 * Return: an enum CoreSdpStatus.
 */
static UBYTE sdp_take(struct Core *core, struct Reader *reader)
{
    struct SdpClient *sdp = &core->sdp;
    ULONG count = reader_be16(reader);
    const UBYTE *data = reader_bytes(reader, count);
    ULONG stateLength = reader_u8(reader);
    const UBYTE *state = reader_bytes(reader, stateLength);

    if (reader_failed(reader) || reader_left(reader) != 0 || stateLength > SDP_CONTINUATION_MAX)
    {
        return CORE_SDP_MALFORMED;
    }
    if (count == 0 && stateLength != 0)
    {
        return CORE_SDP_MALFORMED;
    }
    if (count > sizeof(sdp->result) - sdp->length)
    {
        return CORE_SDP_TOO_LARGE;
    }
    core_copy(sdp->result + sdp->length, data, count);
    sdp->length += count;
    sdp->continuationLength = (UBYTE)stateLength;
    core_copy(sdp->continuation, state, stateLength);

    return CORE_SDP_OK;
}

/**
 * sdp_received() - A PDU from the device's database.
 * @core: the core
 * @channel: the channel
 * @data: the PDU
 * @length: its length in octets
 *
 * A PDU that is not the answer to the request under way is ignored. An
 * answer with a continuation state is followed by another request.
 */
static void sdp_received(struct Core *core, struct Channel *channel, const UBYTE *data, ULONG length)
{
    const struct SdpHeader *header = (const struct SdpHeader *)data;
    struct SdpClient *sdp = &core->sdp;
    struct Reader reader;

    if (sdp->channel != channel || length < sizeof(*header) || be16(header->transaction) != sdp->transaction)
    {
        return;
    }
    if (header->pdu != SDP_SERVICE_SEARCH_ATTRIBUTE_RESPONSE)
    {
        sdp_finish(core, header->pdu == SDP_ERROR_RESPONSE ? CORE_SDP_ERROR : CORE_SDP_MALFORMED);
        return;
    }
    if (be16(header->length) != length - sizeof(*header))
    {
        sdp_finish(core, CORE_SDP_MALFORMED);
        return;
    }
    reader_init(&reader, data + sizeof(*header), length - (ULONG)sizeof(*header));

    UBYTE status = sdp_take(core, &reader);

    if (status != CORE_SDP_OK || sdp->continuationLength == 0)
    {
        sdp_finish(core, status);
    }
    else
    {
        sdp_request(core);
    }
}

static const struct ChannelOwner sdpOwner = {sdp_opened, sdp_closed, sdp_received};

/**
 * core_sdp_search() - Ask a connected device for the records of the services with a UUID.
 * @core: the core
 * @link: the link's number
 * @uuid: the 16-bit UUID of a service class or a protocol
 *
 * CORE_EVENT_SDP_DONE follows; core_sdp_result() then has every attribute
 * of every matching record. The result of the search before is gone.
 *
 * Return: an enum CoreResult; CORE_ERROR_BUSY while a search runs.
 */
LONG core_sdp_search(struct Core *core, ULONG link, UWORD uuid)
{
    struct SdpClient *sdp = &core->sdp;

    if (link >= CORE_LINKS_MAX || core->links[link].state != CORE_LINK_UP)
    {
        return CORE_ERROR_UNKNOWN;
    }
    if (sdp->channel != NULL)
    {
        return CORE_ERROR_BUSY;
    }
    sdp->link = &core->links[link];
    sdp->uuid = uuid;
    sdp->length = 0;
    sdp->continuationLength = 0;
    sdp->channel = l2cap_open(core, sdp->link, SDP_PSM, CORE_SECURITY_NONE, &sdpOwner);

    return sdp->channel != NULL ? CORE_OK : CORE_ERROR_FULL;
}

/**
 * core_sdp_result() - The attribute lists the last search returned.
 * @core: the core
 * @data: set to them: a data element sequence of one attribute list a record; see core/sdp.h
 *
 * Valid until the next search starts.
 *
 * Return: their length in octets, 0 when the last search failed or none was made.
 */
ULONG core_sdp_result(const struct Core *core, const UBYTE **data)
{
    *data = core->sdp.result;

    return core->sdp.length;
}
