/* SPDX-License-Identifier: MPL-2.0 */
/*
 * sdp_server.c - the service discovery server (Volume 3 Part B): the
 * records the platform publishes, and the answers to the devices that ask
 * for them.
 *
 * A device opens a channel to the SDP PSM, without any security; as many
 * devices at once as there are channels. Each request gets one response:
 * the answer, a part of it, or an error (4.4). The requests answered are
 * Service Search, Service Attribute and Service Search Attribute.
 *
 * The server keeps nothing of a channel. The answer to a request is made
 * anew, in full, for every request, and a response carries the part of it
 * asked for. The continuation state (4.3) is where the next part starts
 * and a tag of the request, of the database's state and of that place:
 * one with another tag, or with a place outside the answer, is refused,
 * stale or forged.
 *
 * The server's own record (5.2) has handle 0: the ServiceDiscoveryServer
 * class, the public browse group, and the one version of SDP there is. A
 * published record gets a handle from 0x00010000 up, a new one each time,
 * so that no handle names two records while the core runs (2.2). Records
 * are offered in the order of their handles.
 */

#include "core/core_private.h"
#include "core/l2cap.h"
#include "core/sdp.h"

#define HANDLE_SERVER 0x00000000u                   /* the server's own record (5.2.1) */
#define HANDLE_FIRST 0x00010000u                    /* a published record's first; those below are reserved (5.1.1) */
#define HANDLES (0xFFFFFFFFu - HANDLE_FIRST + 1u)   /* how many handles there are from HANDLE_FIRST up */
#define PATTERN_MAX 12u                             /* UUIDs in a search pattern (4.5.1) */
#define COUNT_LEAST 1u                              /* the smallest MaximumServiceRecordCount (4.5.1) */
#define BYTES_LEAST 7u                              /* the smallest MaximumAttributeByteCount (4.6.1) */
#define PART_LEAST 2u                               /* the smallest AttributeListByteCount (4.6.2, 4.7.2) */
#define STATE_LENGTH_SIZE 1u                        /* the continuation state's length octet */
#define HANDLE_SIZE 4u                              /* a handle in a ServiceRecordHandleList */
#define SEQUENCE_8_MAX 0xFFu                        /* the longest sequence whose size fits in one octet */
#define SEQUENCE_8_SIZE 2u                          /* the header of a sequence up to that long */
#define SEQUENCE_16_SIZE 3u                         /* of a longer one */
#define ELEMENT_16_SIZE 3u                          /* an element of a 16-bit value: header and value */
#define OFFSET_MAX 0xFFFFu                          /* the farthest place a continuation state names */
#define ID_RANGE_SHIFT 16u                          /* an attribute ID range's first ID sits above its last */
#define ID_MASK 0xFFFFu                             /* an attribute ID */
#define TAG_BASIS 0x811C9DC5u                       /* a tag's start: FNV-1a's offset basis */
#define TAG_PRIME 0x01000193u                       /* what a tag is multiplied by for each octet: FNV-1a's prime */
#define OCTET_BITS 8u                               /* bits in an octet */
#define NO_ERROR 0u                                 /* no enum SdpErrorCode: the request is answered */

#define UNSIGNED_16 ((SDP_UNSIGNED << SDP_TYPE_SHIFT) | SDP_SIZE_2)   /* header octet: a 16-bit unsigned integer */
#define UNSIGNED_32 ((SDP_UNSIGNED << SDP_TYPE_SHIFT) | SDP_SIZE_4)   /* a 32-bit one */
#define UUID_16 ((SDP_UUID << SDP_TYPE_SHIFT) | SDP_SIZE_2)           /* a 16-bit UUID */
#define SEQUENCE_8 ((SDP_SEQUENCE << SDP_TYPE_SHIFT) | SDP_SIZE_IN_8)   /* a sequence, its size in one octet */
#define SEQUENCE_16 ((SDP_SEQUENCE << SDP_TYPE_SHIFT) | SDP_SIZE_IN_16) /* in two */
#define HIGH(value) ((UBYTE)((value) >> OCTET_BITS)) /* a 16-bit value's first octet */
#define LOW(value) ((UBYTE)(value))                  /* its second */

/* The continuation state this server gives: its own format (4.3). */
struct SdpContinuation
{
    __be16 offset; /* where the next part starts: octets of the answer sent before */
    __be32 tag;    /* names the request, the database's state it was answered from, and the offset */
} SDP_PACKED;

/* The ServiceRecordHandle attribute, which leads every attribute list. */
struct SdpHandleAttribute
{
    UBYTE  idHeader;     /* UNSIGNED_16 */
    __be16 id;           /* SDP_ATTRIBUTE_RECORD_HANDLE */
    UBYTE  handleHeader; /* UNSIGNED_32 */
    __be32 handle;       /* the record's handle */
} SDP_PACKED;

/* The counts that lead a Service Search Response's parameters (4.5.2). */
struct SdpSearchCounts
{
    __be16 total;   /* TotalServiceRecordCount */
    __be16 current; /* CurrentServiceRecordCount */
} SDP_PACKED;

/* The count that leads an attribute response's parameters (4.6.2, 4.7.2). */
struct SdpByteCount
{
    __be16 count; /* AttributeListByteCount or AttributeListsByteCount */
} SDP_PACKED;

/* A record as the answers read it: the server's own or a published one. */
struct RecordView
{
    const UBYTE *data;   /* its attributes but the handle: ID and value in turn, ascending */
    ULONG        length; /* their length in octets */
    ULONG        handle; /* its ServiceRecordHandle */
};

/* A request as read. */
struct Query
{
    struct SdpElement pattern;     /* the ServiceSearchPattern; not read in a Service Attribute request */
    struct SdpElement ids;         /* the AttributeIDList; not read in a Service Search request */
    ULONG             handle;      /* a Service Attribute request's ServiceRecordHandle */
    ULONG             maximum;     /* the most handles in all, or octets of attribute data in one response */
    ULONG             offset;      /* where the answer goes on: 0 at its start */
    ULONG             tag;         /* names the request and the database's state; server_seal() adds a place */
    UWORD             transaction; /* the request's TransactionID */
    UBYTE             pdu;         /* enum SdpPdu */
};

/* What of an answer being made a response keeps. */
struct Window
{
    UBYTE *output;   /* where the part kept goes */
    ULONG  first;    /* the first octet of the answer kept */
    ULONG  size;     /* how many are kept at most */
    ULONG  position; /* octets of the answer made so far: in the end, its length */
};

/* The part of an answer a response carries. */
struct Part
{
    ULONG total;  /* octets of the whole answer */
    ULONG length; /* octets in this response */
    BOOL  more;   /* the answer goes on: a continuation state follows */
};

#define ANSWER_MAX                                                                                                     \
    (SEQUENCE_16_SIZE +                                                                                                \
     (CORE_SDP_RECORDS_MAX + 1u) * (SEQUENCE_16_SIZE + sizeof(struct SdpHandleAttribute) + CORE_SDP_RECORD_MAX))

_Static_assert(ANSWER_MAX <= OFFSET_MAX, "a continuation state names any place of an answer");
_Static_assert(sizeof(struct SdpContinuation) <= SDP_CONTINUATION_MAX, "a continuation state is short enough");

/* The server's own record (5.2) but its handle: what it is, its browse group, the versions of SDP it speaks. */
static const UBYTE serverRecord[] = {
    UNSIGNED_16, HIGH(SDP_ATTRIBUTE_CLASS_LIST),   LOW(SDP_ATTRIBUTE_CLASS_LIST),
    SEQUENCE_8,  ELEMENT_16_SIZE,                  UUID_16,
    HIGH(SDP_CLASS_SERVER),                        LOW(SDP_CLASS_SERVER),
    UNSIGNED_16, HIGH(SDP_ATTRIBUTE_BROWSE_LIST),  LOW(SDP_ATTRIBUTE_BROWSE_LIST),
    SEQUENCE_8,  ELEMENT_16_SIZE,                  UUID_16,
    HIGH(SDP_PUBLIC_BROWSE_ROOT),                  LOW(SDP_PUBLIC_BROWSE_ROOT),
    UNSIGNED_16, HIGH(SDP_ATTRIBUTE_VERSION_LIST), LOW(SDP_ATTRIBUTE_VERSION_LIST),
    SEQUENCE_8,  ELEMENT_16_SIZE,                  UNSIGNED_16,
    HIGH(SDP_VERSION_1_0),                         LOW(SDP_VERSION_1_0),
};

/**
 * server_put() - Add octets to the answer being made; those inside the window are kept.
 * @window: the answer being made
 * @data: the octets
 * @length: how many
 */
static void server_put(struct Window *window, const UBYTE *data, ULONG length)
{
    for (ULONG index = 0; index < length; index++)
    {
        ULONG at = window->position + index;

        if (at >= window->first && at - window->first < window->size)
        {
            window->output[at - window->first] = data[index];
        }
    }
    window->position += length;
}

/**
 * server_sequence_size() - The size of a sequence's header.
 * @length: the octets the sequence holds, at most OFFSET_MAX
 *
 * Return: the header's size in octets: the size in one octet when it fits.
 */
static ULONG server_sequence_size(ULONG length)
{
    return length <= SEQUENCE_8_MAX ? SEQUENCE_8_SIZE : SEQUENCE_16_SIZE;
}

/**
 * server_sequence() - Add a sequence's header to the answer being made.
 * @window: the answer being made
 * @length: the octets the sequence holds, at most OFFSET_MAX
 */
static void server_sequence(struct Window *window, ULONG length)
{
    const UBYTE shorter[SEQUENCE_8_SIZE] = {SEQUENCE_8, (UBYTE)length};
    const UBYTE longer[SEQUENCE_16_SIZE] = {SEQUENCE_16, HIGH(length), LOW(length)};

    if (server_sequence_size(length) == SEQUENCE_8_SIZE)
    {
        server_put(window, shorter, sizeof(shorter));
    }
    else
    {
        server_put(window, longer, sizeof(longer));
    }
}

/**
 * server_next() - The next record in the order of handles.
 * @core: the core
 * @view: the record before it, or anything when @first; set to the next one
 * @first: start with the first record, the server's own
 *
 * Return: FALSE when there is none after the one before.
 */
static BOOL server_next(const struct Core *core, struct RecordView *view, BOOL first)
{
    const struct SdpRecord *next = NULL;

    if (first)
    {
        view->data = serverRecord;
        view->length = sizeof(serverRecord);
        view->handle = HANDLE_SERVER;
        return TRUE;
    }
    for (ULONG index = 0; index < CORE_SDP_RECORDS_MAX; index++)
    {
        const struct SdpRecord *record = &core->sdpServer.records[index];

        if (record->handle > view->handle && (next == NULL || record->handle < next->handle))
        {
            next = record;
        }
    }
    if (next == NULL)
    {
        return FALSE;
    }
    view->data = next->attributes;
    view->length = next->length;
    view->handle = next->handle;

    return TRUE;
}

/**
 * server_find() - Find a record by its handle.
 * @core: the core
 * @handle: the ServiceRecordHandle
 * @view: set to the record
 *
 * Return: FALSE when no record has the handle.
 */
static BOOL server_find(const struct Core *core, ULONG handle, struct RecordView *view)
{
    for (BOOL more = server_next(core, view, TRUE); more; more = server_next(core, view, FALSE))
    {
        if (view->handle == handle)
        {
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * server_has() - Tell whether a UUID is anywhere in a record's attributes.
 * @view: the record, well formed
 * @uuid: the UUID in its 128-bit form
 *
 * Every element is looked at, at any depth, in one walk: a sequence's or
 * an alternative's elements follow its header, so the walk steps into it
 * instead of over it.
 *
 * Return: TRUE when one of its elements is the UUID, in any of its forms.
 */
static BOOL server_has(const struct RecordView *view, const UBYTE *uuid)
{
    const UBYTE *end = view->data + view->length;
    struct Reader reader;
    struct SdpElement element;
    UBYTE found[SDP_UUID_SIZE];

    reader_init(&reader, view->data, view->length);
    while (reader_left(&reader) > 0 && sdp_element(&reader, &element))
    {
        if (element.type == SDP_SEQUENCE || element.type == SDP_ALTERNATIVE)
        {
            reader_init(&reader, element.value, (ULONG)(end - element.value));
        }
        else if (sdp_uuid128(&element, found) && core_same_octets(found, uuid, SDP_UUID_SIZE))
        {
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * server_matches() - Tell whether a record matches a search pattern (2.5.2).
 * @view: the record
 * @pattern: the pattern's UUIDs, valid; not moved
 *
 * Return: TRUE when every UUID of the pattern is in the record.
 */
static BOOL server_matches(const struct RecordView *view, const struct Reader *pattern)
{
    struct Reader reader = *pattern;
    struct SdpElement element;
    UBYTE uuid[SDP_UUID_SIZE];

    while (reader_left(&reader) > 0)
    {
        if (!sdp_element(&reader, &element) || !sdp_uuid128(&element, uuid) || !server_has(view, uuid))
        {
            return FALSE;
        }
    }

    return TRUE;
}

/**
 * server_wanted() - Tell whether an attribute ID list asks for an attribute.
 * @ids: the list's elements, valid; not moved
 * @id: the attribute ID
 *
 * Return: TRUE when one of its IDs is @id, or one of its ranges holds it.
 */
static BOOL server_wanted(const struct Reader *ids, ULONG id)
{
    struct Reader reader = *ids;
    struct SdpElement element;

    while (reader_left(&reader) > 0 && sdp_element(&reader, &element))
    {
        ULONG value = sdp_number(&element);
        ULONG first = element.index == SDP_SIZE_2 ? value : value >> ID_RANGE_SHIFT;

        if (id >= first && id <= (value & ID_MASK))
        {
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * server_list() - Add the attributes of a record an attribute ID list asks for: an attribute list's content.
 * @window: the answer being made
 * @view: the record
 * @ids: the list's elements, valid
 *
 * The handle comes first, then the record's attributes as they were
 * published: in ascending order.
 */
static void server_list(struct Window *window, const struct RecordView *view, const struct Reader *ids)
{
    const struct SdpHandleAttribute handle = {UNSIGNED_16, be16(SDP_ATTRIBUTE_RECORD_HANDLE), UNSIGNED_32,
                                              be32(view->handle)};
    struct Reader reader;

    if (server_wanted(ids, SDP_ATTRIBUTE_RECORD_HANDLE))
    {
        server_put(window, (const UBYTE *)&handle, sizeof(handle));
    }
    reader_init(&reader, view->data, view->length);
    while (reader_left(&reader) > 0)
    {
        ULONG start = view->length - reader_left(&reader);
        struct SdpElement id;
        struct SdpElement value;

        (void)sdp_element(&reader, &id);
        (void)sdp_element(&reader, &value);
        if (!reader_failed(&reader) && server_wanted(ids, sdp_number(&id)))
        {
            server_put(window, view->data + start, view->length - reader_left(&reader) - start);
        }
    }
}

/**
 * server_list_size() - The size of the attributes of a record an attribute ID list asks for.
 * @view: the record
 * @ids: the list's elements, valid
 *
 * Return: the size of the attribute list's content, in octets.
 */
static ULONG server_list_size(const struct RecordView *view, const struct Reader *ids)
{
    struct Window measure = {NULL, 0, 0, 0};

    server_list(&measure, view, ids);

    return measure.position;
}

/**
 * server_handles() - Make a Service Search's answer: the handles of the records that match, as many as asked for.
 * @core: the core
 * @query: the request
 * @window: the answer being made
 */
static void server_handles(const struct Core *core, const struct Query *query, struct Window *window)
{
    struct Reader pattern;
    struct RecordView view;
    ULONG count = 0;

    (void)sdp_enter(&query->pattern, &pattern);
    for (BOOL more = server_next(core, &view, TRUE); more && count < query->maximum;
         more = server_next(core, &view, FALSE))
    {
        if (server_matches(&view, &pattern))
        {
            const __be32 handle = be32(view.handle);

            server_put(window, (const UBYTE *)&handle, sizeof(handle));
            count++;
        }
    }
}

/**
 * server_attributes() - Make a Service Attribute's answer: the attribute list of the record asked for.
 * @core: the core
 * @query: the request, for a record there is
 * @window: the answer being made
 */
static void server_attributes(const struct Core *core, const struct Query *query, struct Window *window)
{
    struct Reader ids;
    struct RecordView view;

    (void)server_find(core, query->handle, &view);
    (void)sdp_enter(&query->ids, &ids);
    server_sequence(window, server_list_size(&view, &ids));
    server_list(window, &view, &ids);
}

/**
 * server_lists() - Make a Service Search Attribute's answer: an attribute list for each record that matches.
 * @core: the core
 * @query: the request
 * @window: the answer being made
 *
 * A record none of whose attributes is asked for adds nothing, not an
 * empty list. With no record, the answer is an empty sequence.
 */
static void server_lists(const struct Core *core, const struct Query *query, struct Window *window)
{
    struct Reader pattern;
    struct Reader ids;
    struct RecordView view;
    ULONG total = 0;

    (void)sdp_enter(&query->pattern, &pattern);
    (void)sdp_enter(&query->ids, &ids);
    for (BOOL more = server_next(core, &view, TRUE); more; more = server_next(core, &view, FALSE))
    {
        ULONG size = server_matches(&view, &pattern) ? server_list_size(&view, &ids) : 0;

        total += size != 0 ? server_sequence_size(size) + size : 0;
    }
    server_sequence(window, total);
    for (BOOL more = server_next(core, &view, TRUE); more; more = server_next(core, &view, FALSE))
    {
        ULONG size = server_matches(&view, &pattern) ? server_list_size(&view, &ids) : 0;

        if (size != 0)
        {
            server_sequence(window, size);
            server_list(window, &view, &ids);
        }
    }
}

/**
 * server_produce() - Make the answer to a request, keeping what the window holds.
 * @core: the core
 * @query: the request, valid
 * @window: the answer being made; its position is the answer's length after
 */
static void server_produce(const struct Core *core, const struct Query *query, struct Window *window)
{
    switch (query->pdu)
    {
    case SDP_SERVICE_SEARCH_REQUEST:
        server_handles(core, query, window);
        break;
    case SDP_SERVICE_ATTRIBUTE_REQUEST:
        server_attributes(core, query, window);
        break;
    default:
        server_lists(core, query, window);
        break;
    }
}

/**
 * server_unit() - What an answer is made of.
 * @query: the request
 *
 * Return: the size of a handle for a Service Search, of an octet for the others: a part is a whole number of them.
 */
static ULONG server_unit(const struct Query *query)
{
    return query->pdu == SDP_SERVICE_SEARCH_REQUEST ? HANDLE_SIZE : 1u;
}

/**
 * server_room() - How much of an answer fits into a response.
 * @query: the request
 * @room: the octets the response has for it
 *
 * Return: for handles, whole handles that fit; for attributes, what fits but no more than the client takes.
 */
static ULONG server_room(const struct Query *query, ULONG room)
{
    if (query->pdu == SDP_SERVICE_SEARCH_REQUEST)
    {
        return room - room % server_unit(query);
    }

    return room < query->maximum ? room : query->maximum;
}

/**
 * server_prefix() - The size of what comes before the answer's part in a response.
 * @query: the request
 *
 * Return: the size of the counts, in octets.
 */
static ULONG server_prefix(const struct Query *query)
{
    return query->pdu == SDP_SERVICE_SEARCH_REQUEST ? (ULONG)sizeof(struct SdpSearchCounts)
                                                    : (ULONG)sizeof(struct SdpByteCount);
}

/**
 * server_mtu() - The largest response a channel carries.
 * @channel: the channel
 *
 * L2CAP takes no MTU below the minimum and keeps none above ours; the
 * bounds are kept here too, as the response buffer's size depends on them.
 *
 * Return: the device's MTU, within those bounds.
 */
static ULONG server_mtu(const struct Channel *channel)
{
    if (channel->remoteMtu < L2CAP_MTU_MINIMUM)
    {
        return L2CAP_MTU_MINIMUM;
    }

    return channel->remoteMtu < CORE_L2CAP_MTU ? channel->remoteMtu : CORE_L2CAP_MTU;
}

/**
 * server_mix() - Add octets to a tag (FNV-1a).
 * @tag: the tag so far
 * @data: the octets
 * @length: how many
 *
 * Return: the tag.
 */
static ULONG server_mix(ULONG tag, const UBYTE *data, ULONG length)
{
    for (ULONG index = 0; index < length; index++)
    {
        tag = (tag ^ data[index]) * TAG_PRIME;
    }

    return tag;
}

/**
 * server_tag() - The tag of a request and the database's state.
 * @core: the core
 * @pdu: the request's PDU ID
 * @parameters: its parameters
 * @length: their length up to the continuation state
 *
 * Return: the tag; server_seal() makes of it the one a continuation state carries.
 */
static ULONG server_tag(const struct Core *core, UBYTE pdu, const UBYTE *parameters, ULONG length)
{
    const __be32 changes = be32(core->sdpServer.changes);
    ULONG tag = server_mix(TAG_BASIS, &pdu, sizeof(pdu));

    tag = server_mix(tag, parameters, length);

    return server_mix(tag, (const UBYTE *)&changes, sizeof(changes));
}

/**
 * server_seal() - Add the place a continuation state names to a request's tag.
 * @tag: the request's tag
 * @offset: the place
 *
 * Return: the tag the continuation state carries: a state changed in any octet does not match it.
 */
static ULONG server_seal(ULONG tag, ULONG offset)
{
    const __be16 place = be16((UWORD)offset);

    return server_mix(tag, (const UBYTE *)&place, sizeof(place));
}

/**
 * server_respond() - Send a response with its part of the answer, which is in place in the response buffer.
 * @core: the core
 * @channel: the channel
 * @query: the request
 * @part: the part
 *
 * Without a free buffer the response is not sent; the client's timeout covers it.
 */
static void server_respond(struct Core *core, struct Channel *channel, const struct Query *query,
                           const struct Part *part)
{
    static const UBYTE responses[] = {[SDP_SERVICE_SEARCH_REQUEST] = SDP_SERVICE_SEARCH_RESPONSE,
                                      [SDP_SERVICE_ATTRIBUTE_REQUEST] = SDP_SERVICE_ATTRIBUTE_RESPONSE,
                                      [SDP_SERVICE_SEARCH_ATTRIBUTE_REQUEST] = SDP_SERVICE_SEARCH_ATTRIBUTE_RESPONSE};
    UBYTE *response = core->sdpServer.response;
    struct SdpHeader *header = (struct SdpHeader *)response;
    UBYTE *counts = response + sizeof(*header);
    UBYTE *state = counts + server_prefix(query) + part->length;
    ULONG length = server_prefix(query) + part->length + STATE_LENGTH_SIZE;

    if (query->pdu == SDP_SERVICE_SEARCH_REQUEST)
    {
        struct SdpSearchCounts *search = (struct SdpSearchCounts *)counts;

        search->total = be16((UWORD)(part->total / server_unit(query)));
        search->current = be16((UWORD)(part->length / server_unit(query)));
    }
    else
    {
        ((struct SdpByteCount *)counts)->count = be16((UWORD)part->length);
    }
    state[0] = part->more ? (UBYTE)sizeof(struct SdpContinuation) : 0;
    if (part->more)
    {
        struct SdpContinuation *continuation = (struct SdpContinuation *)(state + STATE_LENGTH_SIZE);

        continuation->offset = be16((UWORD)(query->offset + part->length));
        continuation->tag = be32(server_seal(query->tag, query->offset + part->length));
        length += (ULONG)sizeof(*continuation);
    }
    header->pdu = responses[query->pdu];
    header->transaction = be16(query->transaction);
    header->length = be16((UWORD)length);
    (void)l2cap_send(core, channel, response, (ULONG)sizeof(*header) + length);
}

/**
 * server_answer() - Answer a valid request: make the answer and send the part asked for.
 * @core: the core
 * @channel: the channel
 * @query: the request
 *
 * A response carries as much as the device's MTU and its maximum allow;
 * when that is not all, the room for the continuation state is taken off,
 * and an octet more when one alone would be left for the last part: no
 * part of attributes is shorter than two octets.
 *
 * Return: NO_ERROR, or SDP_ERROR_CONTINUATION for a continuation state that names no place of the answer.
 */
static UWORD server_answer(struct Core *core, struct Channel *channel, const struct Query *query)
{
    ULONG room = server_mtu(channel) - (ULONG)sizeof(struct SdpHeader) - server_prefix(query) - STATE_LENGTH_SIZE;
    struct Window window = {core->sdpServer.response + sizeof(struct SdpHeader) + server_prefix(query),
                            query->offset, server_room(query, room), 0};
    struct Part part;

    server_produce(core, query, &window);
    if (query->offset != 0 && (query->offset >= window.position || query->offset % server_unit(query) != 0))
    {
        return SDP_ERROR_CONTINUATION;
    }
    part.total = window.position;
    part.length = window.position - query->offset;
    part.more = (BOOL)(part.length > window.size);
    if (part.more)
    {
        ULONG left = part.length;

        part.length = server_room(query, room - (ULONG)sizeof(struct SdpContinuation));
        if (left - part.length < PART_LEAST)
        {
            part.length -= PART_LEAST - (left - part.length);
        }
    }
    server_respond(core, channel, query, &part);

    return NO_ERROR;
}

/**
 * server_pattern_valid() - Tell whether a ServiceSearchPattern is one (4.5.1).
 * @pattern: the element read for it
 *
 * Return: TRUE for a sequence of 1 to 12 UUIDs, each of a size UUIDs have.
 */
static BOOL server_pattern_valid(const struct SdpElement *pattern)
{
    struct Reader reader;
    struct SdpElement element;
    UBYTE uuid[SDP_UUID_SIZE];
    ULONG count = 0;

    if (pattern->type != SDP_SEQUENCE || !sdp_proper(pattern) || !sdp_enter(pattern, &reader))
    {
        return FALSE;
    }
    while (reader_left(&reader) > 0)
    {
        count++;
        if (!sdp_element(&reader, &element) || !sdp_uuid128(&element, uuid) || count > PATTERN_MAX)
        {
            return FALSE;
        }
    }

    return (BOOL)(count > 0);
}

/**
 * server_id_valid() - Tell whether an element of an AttributeIDList is an ID or a range (4.6.1).
 * @element: the element
 *
 * Return: TRUE for a 16-bit unsigned integer, or a 32-bit one whose first ID is not above its last.
 */
static BOOL server_id_valid(const struct SdpElement *element)
{
    ULONG value = sdp_number(element);

    if (element->type != SDP_UNSIGNED)
    {
        return FALSE;
    }
    if (element->index == SDP_SIZE_2)
    {
        return TRUE;
    }

    return (BOOL)(element->index == SDP_SIZE_4 && (value >> ID_RANGE_SHIFT) <= (value & ID_MASK));
}

/**
 * server_ids_valid() - Tell whether an AttributeIDList is one (4.6.1).
 * @ids: the element read for it
 *
 * The IDs need not be in order: a client that lists them otherwise gets
 * them in order all the same.
 *
 * Return: TRUE for a sequence of at least one ID or range.
 */
static BOOL server_ids_valid(const struct SdpElement *ids)
{
    struct Reader reader;
    struct SdpElement element;
    ULONG count = 0;

    if (ids->type != SDP_SEQUENCE || !sdp_proper(ids) || !sdp_enter(ids, &reader))
    {
        return FALSE;
    }
    while (reader_left(&reader) > 0)
    {
        if (!sdp_element(&reader, &element) || !server_id_valid(&element))
        {
            return FALSE;
        }
        count++;
    }

    return (BOOL)(count > 0);
}

/**
 * server_syntax_valid() - Tell whether a request's parameters are what its kind needs.
 * @query: the request, read
 *
 * Return: TRUE when they are.
 */
static BOOL server_syntax_valid(const struct Query *query)
{
    switch (query->pdu)
    {
    case SDP_SERVICE_SEARCH_REQUEST:
        return (BOOL)(server_pattern_valid(&query->pattern) && query->maximum >= COUNT_LEAST);
    case SDP_SERVICE_ATTRIBUTE_REQUEST:
        return (BOOL)(server_ids_valid(&query->ids) && query->maximum >= BYTES_LEAST);
    default:
        return (BOOL)(server_pattern_valid(&query->pattern) && server_ids_valid(&query->ids) &&
                      query->maximum >= BYTES_LEAST);
    }
}

/**
 * server_parameters() - Read a request's parameters up to its continuation state.
 * @reader: the parameters
 * @query: the request; what its kind has is set
 *
 * What does not fit leaves the reader failed.
 */
static void server_parameters(struct Reader *reader, struct Query *query)
{
    if (query->pdu == SDP_SERVICE_ATTRIBUTE_REQUEST)
    {
        query->handle = reader_be32(reader);
    }
    else
    {
        (void)sdp_element(reader, &query->pattern);
    }
    query->maximum = reader_be16(reader);
    if (query->pdu != SDP_SERVICE_SEARCH_REQUEST)
    {
        (void)sdp_element(reader, &query->ids);
    }
}

/**
 * server_state() - Take a request's continuation state.
 * @query: the request, its tag set; its offset is set
 * @state: the state's octets
 * @length: how many
 *
 * Return: NO_ERROR, or SDP_ERROR_CONTINUATION for a state this server did not give for this request and database.
 */
static UWORD server_state(struct Query *query, const UBYTE *state, ULONG length)
{
    const struct SdpContinuation *continuation = (const struct SdpContinuation *)state;

    if (length == 0)
    {
        return NO_ERROR;
    }
    if (length != sizeof(*continuation) || be16(continuation->offset) == 0 ||
        be32(continuation->tag) != server_seal(query->tag, be16(continuation->offset)))
    {
        return SDP_ERROR_CONTINUATION;
    }
    query->offset = be16(continuation->offset);

    return NO_ERROR;
}

/**
 * server_request() - Tell whether a PDU ID is a request the server answers.
 * @pdu: the PDU ID
 *
 * Return: TRUE for the three requests.
 */
static BOOL server_request(UBYTE pdu)
{
    return (BOOL)(pdu == SDP_SERVICE_SEARCH_REQUEST || pdu == SDP_SERVICE_ATTRIBUTE_REQUEST ||
                  pdu == SDP_SERVICE_SEARCH_ATTRIBUTE_REQUEST);
}

/**
 * server_read() - Read and judge a request.
 * @core: the core
 * @data: the PDU, at least its header long
 * @length: its length in octets
 * @query: the request, cleared; set
 *
 * In this order: a length that does not add up is a bad PDU size; an
 * unknown PDU, or parameters that are not what the kind needs, bad
 * syntax; a record that is not there, a bad handle; a continuation state
 * that is not for this request and database, a bad continuation state.
 *
 * Return: NO_ERROR, or the enum SdpErrorCode to answer with.
 */
static UWORD server_read(const struct Core *core, const UBYTE *data, ULONG length, struct Query *query)
{
    const struct SdpHeader *header = (const struct SdpHeader *)data;
    ULONG size = length - (ULONG)sizeof(*header);
    struct RecordView view;
    struct Reader reader;

    query->pdu = header->pdu;
    query->transaction = be16(header->transaction);
    if (be16(header->length) != size)
    {
        return SDP_ERROR_PDU_SIZE;
    }
    if (!server_request(query->pdu))
    {
        return SDP_ERROR_SYNTAX;
    }
    reader_init(&reader, data + sizeof(*header), size);
    server_parameters(&reader, query);

    ULONG before = size - reader_left(&reader);
    ULONG stateLength = reader_u8(&reader);
    const UBYTE *state = reader_bytes(&reader, stateLength);

    if (reader_failed(&reader) || reader_left(&reader) != 0)
    {
        return SDP_ERROR_PDU_SIZE;
    }
    if (!server_syntax_valid(query))
    {
        return SDP_ERROR_SYNTAX;
    }
    if (query->pdu == SDP_SERVICE_ATTRIBUTE_REQUEST && !server_find(core, query->handle, &view))
    {
        return SDP_ERROR_HANDLE;
    }
    query->tag = server_tag(core, query->pdu, data + sizeof(*header), before);

    return server_state(query, state, stateLength);
}

/**
 * server_error() - Send an SDP_ErrorResponse.
 * @core: the core
 * @channel: the channel
 * @transaction: the request's TransactionID
 * @code: an enum SdpErrorCode
 */
static void server_error(struct Core *core, struct Channel *channel, UWORD transaction, UWORD code)
{
    const struct
    {
        struct SdpHeader header; /* the PDU */
        __be16           code;   /* ErrorCode */
    } SDP_PACKED error = {{SDP_ERROR_RESPONSE, be16(transaction), be16((UWORD)sizeof(__be16))}, be16(code)};

    (void)l2cap_send(core, channel, (const UBYTE *)&error, sizeof(error));
}

/**
 * server_transaction() - The TransactionID of a PDU shorter than its header.
 * @data: the PDU
 * @length: its length in octets, less than a header's
 *
 * Return: the ID, 0 when the PDU is too short to have one.
 */
static UWORD server_transaction(const UBYTE *data, ULONG length)
{
    struct Reader reader;

    reader_init(&reader, data, length);
    reader_skip(&reader, sizeof(UBYTE));

    return reader_be16(&reader);
}

/**
 * server_received() - A request from a device: answer it.
 * @core: the core
 * @channel: the channel
 * @data: the PDU
 * @length: its length in octets
 *
 * An empty payload is not answered; anything else is, so that no client
 * waits for ever.
 */
static void server_received(struct Core *core, struct Channel *channel, const UBYTE *data, ULONG length)
{
    struct Query query;
    UWORD error = SDP_ERROR_PDU_SIZE;

    if (length == 0)
    {
        return;
    }
    core_clear(&query, sizeof(query));
    if (length >= sizeof(struct SdpHeader))
    {
        error = server_read(core, data, length, &query);
    }
    else
    {
        query.transaction = server_transaction(data, length);
    }
    if (error == NO_ERROR)
    {
        error = server_answer(core, channel, &query);
    }
    if (error != NO_ERROR)
    {
        server_error(core, channel, query.transaction, error);
    }
}

/**
 * server_opened() - A device opened a channel to the server: nothing to do until it asks.
 * @core: the core
 * @channel: the channel
 */
static void server_opened(struct Core *core, struct Channel *channel)
{
    (void)core;
    (void)channel;
}

/**
 * server_closed() - A channel to the server is gone: the server kept nothing of it.
 * @core: the core
 * @channel: the channel
 * @reason: an enum CoreChannelReason
 */
static void server_closed(struct Core *core, struct Channel *channel, UBYTE reason)
{
    (void)core;
    (void)channel;
    (void)reason;
}

static const struct ChannelOwner serverOwner = {server_opened, server_closed, server_received};

/* Who takes the channels devices open to the SDP PSM: the server, with no security (Volume 3 Part B, 6). */
const struct Listener sdpServerListener = {&serverOwner, SDP_PSM, CORE_SECURITY_NONE};

/**
 * server_classes_valid() - Tell whether a record's first attribute is its ServiceClassIDList (5.1.2).
 * @id: the attribute's ID
 * @value: its value
 *
 * Return: TRUE for a sequence of one UUID or more.
 */
static BOOL server_classes_valid(const struct SdpElement *id, const struct SdpElement *value)
{
    struct Reader reader;
    struct SdpElement uuid;
    UBYTE full[SDP_UUID_SIZE];

    if (sdp_number(id) != SDP_ATTRIBUTE_CLASS_LIST || value->type != SDP_SEQUENCE || !sdp_enter(value, &reader) ||
        reader_left(&reader) == 0)
    {
        return FALSE;
    }
    while (reader_left(&reader) > 0)
    {
        if (!sdp_element(&reader, &uuid) || !sdp_uuid128(&uuid, full))
        {
            return FALSE;
        }
    }

    return TRUE;
}

/**
 * server_id() - Tell whether an element is an attribute ID: a 16-bit unsigned integer.
 * @element: the element
 *
 * Return: TRUE when it is.
 */
static BOOL server_id(const struct SdpElement *element)
{
    return (BOOL)(element->type == SDP_UNSIGNED && element->index == SDP_SIZE_2);
}

/**
 * server_pairs_valid() - Tell whether an attribute list's content is attribute ID and value in turn, as published.
 * @list: the attribute list, well formed
 *
 * Return: TRUE for IDs in ascending order, without the ServiceRecordHandle,
 * the first of them the ServiceClassIDList.
 */
static BOOL server_pairs_valid(const struct SdpElement *list)
{
    struct Reader reader;
    struct SdpElement id;
    struct SdpElement value;
    ULONG last = SDP_ATTRIBUTE_RECORD_HANDLE;

    (void)sdp_enter(list, &reader);
    while (reader_left(&reader) > 0)
    {
        if (!sdp_element(&reader, &id) || !sdp_element(&reader, &value) || !server_id(&id) || sdp_number(&id) <= last)
        {
            return FALSE;
        }
        if (last == SDP_ATTRIBUTE_RECORD_HANDLE && !server_classes_valid(&id, &value))
        {
            return FALSE;
        }
        last = sdp_number(&id);
    }

    return (BOOL)(last != SDP_ATTRIBUTE_RECORD_HANDLE);
}

/**
 * server_valid() - Tell whether a record can be published, and find its attribute list.
 * @record: the record, or NULL
 * @length: its length in octets
 * @list: set to the record's attribute list
 *
 * Return: TRUE for one data element sequence of length octets, at most
 * CORE_SDP_RECORD_MAX, that is well formed and holds attribute ID and
 * value in turn as server_pairs_valid() wants them.
 */
static BOOL server_valid(const UBYTE *record, ULONG length, struct SdpElement *list)
{
    struct Reader reader;

    if (record == NULL || length > CORE_SDP_RECORD_MAX)
    {
        return FALSE;
    }
    reader_init(&reader, record, length);
    if (!sdp_element(&reader, list) || reader_left(&reader) != 0 || list->type != SDP_SEQUENCE || !sdp_proper(list))
    {
        return FALSE;
    }

    return (BOOL)(sdp_well_formed(list->value, list->length) && server_pairs_valid(list));
}

/**
 * sdp_server_reset() - The controller is reset: the records published are gone.
 * @core: the core
 */
void sdp_server_reset(struct Core *core)
{
    for (ULONG index = 0; index < CORE_SDP_RECORDS_MAX; index++)
    {
        core->sdpServer.records[index].handle = 0;
    }
    core->sdpServer.changes++;
}

/**
 * core_sdp_valid() - Tell whether a service record can be published.
 * @record: the record: its attribute list, as for core_sdp_publish()
 * @length: its length in octets
 *
 * Needs no core: a platform can judge a record before any controller runs.
 *
 * Return: TRUE when core_sdp_publish() takes it, given room.
 */
BOOL core_sdp_valid(const UBYTE *record, ULONG length)
{
    struct SdpElement list;

    return server_valid(record, length, &list);
}

/**
 * core_sdp_publish() - Offer a service record to the devices that ask.
 * @core: the core
 * @record: the record: its attribute list, one data element sequence of attribute ID (a 16-bit unsigned
 *          integer) and value in turn, the IDs ascending, the ServiceClassIDList first, without the
 *          ServiceRecordHandle; copied by the call
 * @length: its length in octets, at most CORE_SDP_RECORD_MAX
 *
 * The server gives the record a handle of its own and serves it as the
 * record's attribute 0x0000. The record is the controller's until it is
 * withdrawn or the controller is reset (core.h).
 *
 * Return: the record's number, 0 or more, or a negated enum CoreResult: CORE_ERROR_NOT_RUNNING,
 * CORE_ERROR_ARGUMENT for a record core_sdp_valid() refuses, CORE_ERROR_FULL.
 */
LONG core_sdp_publish(struct Core *core, const UBYTE *record, ULONG length)
{
    struct SdpServer *server = &core->sdpServer;
    struct SdpElement list;

    if (core->adapter.state != CORE_STATE_RUNNING)
    {
        return -CORE_ERROR_NOT_RUNNING;
    }
    if (!server_valid(record, length, &list))
    {
        return -CORE_ERROR_ARGUMENT;
    }
    for (ULONG index = 0; index < CORE_SDP_RECORDS_MAX; index++)
    {
        struct SdpRecord *slot = &server->records[index];

        if (slot->handle == 0)
        {
            server->changes++;
            slot->handle = HANDLE_FIRST + server->changes % HANDLES;
            slot->length = (UWORD)list.length;
            core_copy(slot->attributes, list.value, list.length);
            return (LONG)index;
        }
    }

    return -CORE_ERROR_FULL;
}

/**
 * core_sdp_withdraw() - Offer a published record no more.
 * @core: the core
 * @record: the record's number
 *
 * Its handle is not given to another record while the core runs.
 *
 * Return: an enum CoreResult; CORE_ERROR_UNKNOWN when no record has the number.
 */
LONG core_sdp_withdraw(struct Core *core, ULONG record)
{
    struct SdpServer *server = &core->sdpServer;

    if (record >= CORE_SDP_RECORDS_MAX || server->records[record].handle == 0)
    {
        return CORE_ERROR_UNKNOWN;
    }
    server->records[record].handle = 0;
    server->changes++;

    return CORE_OK;
}
