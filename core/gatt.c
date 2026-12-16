/* SPDX-License-Identifier: MPL-2.0 */
/*
 * gatt.c - the GATT client procedures (Volume 3 Part G, 4) over the
 * attribute protocol (att.c): primary services, characteristics and
 * descriptors found, a value read (a long one in parts) or written.
 *
 * A search repeats its request from the first handle it has not covered
 * until the range is done or the device has nothing more for it (Attribute
 * Not Found). Each entry of a response must lie ahead of the one before
 * and inside the range, so no device can keep a search going round. What
 * the device answers goes into the link's result as the structs of core.h.
 */

#include "core/att_wire.h"
#include "core/core_private.h"
#include "core/reader.h"

#define UUID_ALIAS_AT 2u  /* where a 16-bit UUID sits in its 128-bit form, most significant octet first */
#define UUID_ALIAS_END 4u /* where the base UUID's own octets begin after it */

/* One kind of request: how it asks, and how it takes a response. */
struct GattProcedure
{
    ULONG (*ask)(struct AttLink *att);                          /* writes the next request into att->request; returns its length */
    UBYTE (*take)(struct AttLink *att, struct Reader *reader); /* takes a response's parameters: an enum CoreGattStatus or GATT_AGAIN */
    BOOL  ranged;                                               /* it searches first to last: Attribute Not Found ends it */
    BOOL  writes;                                               /* it carries a value */
};

/* The Bluetooth base UUID, most significant octet first (Volume 3 Part B, 2.5.1). */
static const UBYTE baseUuid[CORE_UUID_SIZE] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
                                               0x80, 0x00, 0x00, 0x80, 0x5F, 0x9B, 0x34, 0xFB};

/**
 * gatt_uuid_expand() - A UUID as ATT carries it, as core.h keeps it.
 * @uuid: 16 octets, most significant first
 * @wire: the UUID, least significant octet first
 * @size: ATT_UUID16_SIZE, put on the base UUID, or ATT_UUID128_SIZE
 */
static void gatt_uuid_expand(UBYTE *uuid, const UBYTE *wire, ULONG size)
{
    ULONG at = size == ATT_UUID16_SIZE ? UUID_ALIAS_AT : 0;

    core_copy(uuid, baseUuid, CORE_UUID_SIZE);
    for (ULONG index = 0; index < size; index++)
    {
        uuid[at + index] = wire[size - 1 - index];
    }
}

/**
 * gatt_uuid_wire() - A UUID as ATT carries it: as 2 octets when it is a 16-bit one on the base UUID.
 * @wire: room for 16 octets
 * @uuid: 16 octets, most significant first
 *
 * Return: the octets written, ATT_UUID16_SIZE or ATT_UUID128_SIZE.
 */
static ULONG gatt_uuid_wire(UBYTE *wire, const UBYTE *uuid)
{
    BOOL alias = (BOOL)(uuid[0] == 0 && uuid[1] == 0 &&
                        core_same_octets(uuid + UUID_ALIAS_END, baseUuid + UUID_ALIAS_END,
                                         CORE_UUID_SIZE - UUID_ALIAS_END));
    ULONG size = alias ? ATT_UUID16_SIZE : ATT_UUID128_SIZE;
    ULONG at = alias ? UUID_ALIAS_AT : 0;

    for (ULONG index = 0; index < size; index++)
    {
        wire[index] = uuid[at + size - 1 - index];
    }

    return size;
}

/**
 * gatt_ask_range() - Write a Find Information Request for the rest of the range.
 * @att: the link's attribute state
 *
 * Return: its length.
 */
static ULONG gatt_ask_range(struct AttLink *att)
{
    struct AttRange *request = (struct AttRange *)att->request;

    request->opcode = ATT_FIND_INFORMATION_REQUEST;
    request->first = le16((UWORD)att->next);
    request->last = le16(att->last);

    return sizeof(*request);
}

/**
 * gatt_ask_typed() - Write a search with a 16-bit attribute type for the rest of the range.
 * @att: the link's attribute state
 * @opcode: Read By Type, Read By Group Type or Find By Type Value
 * @type: an enum GattType
 *
 * Return: its length, before the value a Find By Type Value Request adds.
 */
static ULONG gatt_ask_typed(struct AttLink *att, UBYTE opcode, UWORD type)
{
    struct AttTypedRange *request = (struct AttTypedRange *)att->request;

    request->opcode = opcode;
    request->first = le16((UWORD)att->next);
    request->last = le16(att->last);
    request->type = le16(type);

    return sizeof(*request);
}

/**
 * gatt_ask_services() - Write the next request for primary services: by group, or by the service's UUID.
 * @att: the link's attribute state
 *
 * Return: its length.
 */
static ULONG gatt_ask_services(struct AttLink *att)
{
    if (!att->filtered)
    {
        return gatt_ask_typed(att, ATT_READ_BY_GROUP_TYPE_REQUEST, GATT_PRIMARY_SERVICE);
    }

    ULONG length = gatt_ask_typed(att, ATT_FIND_BY_TYPE_VALUE_REQUEST, GATT_PRIMARY_SERVICE);

    return length + gatt_uuid_wire(att->request + length, att->uuid);
}

/**
 * gatt_ask_characteristics() - Write the next Read By Type Request for «Characteristic».
 * @att: the link's attribute state
 *
 * Return: its length.
 */
static ULONG gatt_ask_characteristics(struct AttLink *att)
{
    return gatt_ask_typed(att, ATT_READ_BY_TYPE_REQUEST, GATT_CHARACTERISTIC);
}

/**
 * gatt_ask_read() - Write a Read Request, or the Read Blob Request for the next part.
 * @att: the link's attribute state
 *
 * Return: its length.
 */
static ULONG gatt_ask_read(struct AttLink *att)
{
    if (att->resultLength == 0)
    {
        struct AttHandle *request = (struct AttHandle *)att->request;

        request->opcode = ATT_READ_REQUEST;
        request->handle = le16(att->first);
        return sizeof(*request);
    }

    struct AttReadBlob *blob = (struct AttReadBlob *)att->request;

    blob->opcode = ATT_READ_BLOB_REQUEST;
    blob->handle = le16(att->first);
    blob->offset = le16(att->resultLength);

    return sizeof(*blob);
}

/**
 * gatt_ask_write() - Write a Write Request around the value that waits in the request.
 * @att: the link's attribute state
 *
 * Return: its length.
 */
static ULONG gatt_ask_write(struct AttLink *att)
{
    struct AttHandle *request = (struct AttHandle *)att->request;

    request->opcode = ATT_WRITE_REQUEST;
    request->handle = le16(att->first);

    return sizeof(*request) + att->length;
}

/**
 * gatt_ask_command() - Write a Write Command around the value that waits in the request.
 * @att: the link's attribute state
 *
 * Return: its length.
 */
static ULONG gatt_ask_command(struct AttLink *att)
{
    struct AttHandle *request = (struct AttHandle *)att->request;

    request->opcode = ATT_WRITE_COMMAND;
    request->handle = le16(att->first);

    return sizeof(*request) + att->length;
}

/**
 * gatt_check() - The outcome of a response's shape.
 * @whole: it holds together
 *
 * Return: GATT_AGAIN to go on taking it, CORE_GATT_MALFORMED.
 */
static UBYTE gatt_check(BOOL whole)
{
    return whole ? (UBYTE)GATT_AGAIN : (UBYTE)CORE_GATT_MALFORMED;
}

/**
 * gatt_list() - Tell whether the rest of a response is a list of entries of one size.
 * @reader: the response, at the list
 * @size: an entry's size
 *
 * Return: TRUE for one entry or more, and no part of one.
 */
static BOOL gatt_list(const struct Reader *reader, ULONG size)
{
    ULONG left = reader_left(reader);

    return (BOOL)(size != 0 && left != 0 && left % size == 0);
}

/**
 * gatt_uuid_size() - The size of the UUID that ends a list entry.
 * @size: the entry's size, as the response states it
 * @fixed: the entry's octets before the UUID
 *
 * Return: ATT_UUID16_SIZE or ATT_UUID128_SIZE, 0 for an entry of another size.
 */
static ULONG gatt_uuid_size(ULONG size, ULONG fixed)
{
    ULONG rest = size > fixed ? size - fixed : 0;

    return rest == ATT_UUID16_SIZE || rest == ATT_UUID128_SIZE ? rest : 0;
}

/**
 * gatt_ahead() - Tell whether an entry's handle moves the search on and stays in its range.
 * @att: the link's attribute state
 * @handle: the entry's handle
 *
 * Return: TRUE when it does.
 */
static BOOL gatt_ahead(const struct AttLink *att, UWORD handle)
{
    return (BOOL)(handle >= att->next && handle <= att->last);
}

/**
 * gatt_add() - Add an entry to the result.
 * @att: the link's attribute state
 * @entry: the entry
 * @size: its size
 *
 * Return: FALSE when it does not fit.
 */
static BOOL gatt_add(struct AttLink *att, CONST_APTR entry, ULONG size)
{
    if (size > CORE_GATT_RESULT_MAX - att->resultLength)
    {
        return FALSE;
    }
    core_copy(att->result + att->resultLength, entry, size);
    att->resultLength = (UWORD)(att->resultLength + size);

    return TRUE;
}

/**
 * gatt_more() - Where a search is once a response is taken.
 * @att: the link's attribute state
 *
 * Return: CORE_GATT_OK when its range is covered, else GATT_AGAIN.
 */
static UBYTE gatt_more(const struct AttLink *att)
{
    if (att->next > att->last)
    {
        return CORE_GATT_OK;
    }

    return GATT_AGAIN;
}

/**
 * gatt_add_service() - Add a primary service to the result.
 * @att: the link's attribute state
 * @handle: its declaration's handle
 * @end: its last handle
 * @uuid: its UUID, most significant octet first
 *
 * Return: GATT_AGAIN when it is added, CORE_GATT_MALFORMED or CORE_GATT_TOO_LARGE.
 */
static UBYTE gatt_add_service(struct AttLink *att, UWORD handle, UWORD end, const UBYTE *uuid)
{
    struct CoreGattService service;

    if (!gatt_ahead(att, handle) || end < handle)
    {
        return CORE_GATT_MALFORMED;
    }
    service.first = handle;
    service.last = end;
    core_copy(service.uuid, uuid, CORE_UUID_SIZE);
    if (!gatt_add(att, &service, sizeof(service)))
    {
        return CORE_GATT_TOO_LARGE;
    }
    att->next = (ULONG)end + 1;

    return GATT_AGAIN;
}

/**
 * gatt_take_groups() - Take a Read By Group Type Response: services, each with its range and UUID.
 * @att: the link's attribute state
 * @reader: its parameters
 *
 * Return: an enum CoreGattStatus, or GATT_AGAIN.
 */
static UBYTE gatt_take_groups(struct AttLink *att, struct Reader *reader)
{
    ULONG size = reader_u8(reader);
    ULONG uuidSize = gatt_uuid_size(size, sizeof(struct AttGroup));
    UBYTE status = gatt_check((BOOL)(uuidSize != 0 && gatt_list(reader, size)));

    while (status == GATT_AGAIN && reader_left(reader) > 0)
    {
        const struct AttGroup *group = (const struct AttGroup *)reader_bytes(reader, size);
        UBYTE uuid[CORE_UUID_SIZE];

        gatt_uuid_expand(uuid, (const UBYTE *)(group + 1), uuidSize);
        status = gatt_add_service(att, le16(group->handle), le16(group->end), uuid);
    }

    return status == GATT_AGAIN ? gatt_more(att) : status;
}

/**
 * gatt_take_found() - Take a Find By Type Value Response: the ranges of the services with the UUID asked for.
 * @att: the link's attribute state
 * @reader: its parameters
 *
 * Return: an enum CoreGattStatus, or GATT_AGAIN.
 */
static UBYTE gatt_take_found(struct AttLink *att, struct Reader *reader)
{
    UBYTE status = gatt_check(gatt_list(reader, sizeof(struct AttGroup)));

    while (status == GATT_AGAIN && reader_left(reader) > 0)
    {
        const struct AttGroup *group = (const struct AttGroup *)reader_bytes(reader, sizeof(struct AttGroup));

        status = gatt_add_service(att, le16(group->handle), le16(group->end), att->uuid);
    }

    return status == GATT_AGAIN ? gatt_more(att) : status;
}

/**
 * gatt_take_services() - Take a response to a search for primary services.
 * @att: the link's attribute state
 * @reader: its parameters
 *
 * Return: an enum CoreGattStatus, or GATT_AGAIN.
 */
static UBYTE gatt_take_services(struct AttLink *att, struct Reader *reader)
{
    return att->filtered ? gatt_take_found(att, reader) : gatt_take_groups(att, reader);
}

/**
 * gatt_add_characteristic() - Add a characteristic to the result.
 * @att: the link's attribute state
 * @declaration: its declaration in the response, its UUID after it
 * @uuidSize: the UUID's size
 *
 * Return: GATT_AGAIN when it is added, CORE_GATT_MALFORMED or CORE_GATT_TOO_LARGE.
 */
static UBYTE gatt_add_characteristic(struct AttLink *att, const struct AttCharacteristic *declaration,
                                     ULONG uuidSize)
{
    struct CoreGattCharacteristic characteristic;
    UWORD handle = le16(declaration->handle);

    if (!gatt_ahead(att, handle))
    {
        return CORE_GATT_MALFORMED;
    }
    characteristic.handle = handle;
    characteristic.value = le16(declaration->value);
    characteristic.properties = declaration->properties;
    characteristic.reserved = 0;
    gatt_uuid_expand(characteristic.uuid, (const UBYTE *)(declaration + 1), uuidSize);
    if (!gatt_add(att, &characteristic, sizeof(characteristic)))
    {
        return CORE_GATT_TOO_LARGE;
    }
    att->next = (ULONG)handle + 1;

    return GATT_AGAIN;
}

/**
 * gatt_take_characteristics() - Take a Read By Type Response: characteristic declarations.
 * @att: the link's attribute state
 * @reader: its parameters
 *
 * Return: an enum CoreGattStatus, or GATT_AGAIN.
 */
static UBYTE gatt_take_characteristics(struct AttLink *att, struct Reader *reader)
{
    ULONG size = reader_u8(reader);
    ULONG uuidSize = gatt_uuid_size(size, sizeof(struct AttCharacteristic));
    UBYTE status = gatt_check((BOOL)(uuidSize != 0 && gatt_list(reader, size)));

    while (status == GATT_AGAIN && reader_left(reader) > 0)
    {
        status = gatt_add_characteristic(att, (const struct AttCharacteristic *)reader_bytes(reader, size), uuidSize);
    }

    return status == GATT_AGAIN ? gatt_more(att) : status;
}

/**
 * gatt_add_descriptor() - Add an attribute found by its handle to the result.
 * @att: the link's attribute state
 * @handle: its handle
 * @wire: its type, least significant octet first
 * @uuidSize: the type's size
 *
 * Return: GATT_AGAIN when it is added, CORE_GATT_MALFORMED or CORE_GATT_TOO_LARGE.
 */
static UBYTE gatt_add_descriptor(struct AttLink *att, UWORD handle, const UBYTE *wire, ULONG uuidSize)
{
    struct CoreGattDescriptor descriptor;

    if (!gatt_ahead(att, handle))
    {
        return CORE_GATT_MALFORMED;
    }
    descriptor.handle = handle;
    gatt_uuid_expand(descriptor.uuid, wire, uuidSize);
    if (!gatt_add(att, &descriptor, sizeof(descriptor)))
    {
        return CORE_GATT_TOO_LARGE;
    }
    att->next = (ULONG)handle + 1;

    return GATT_AGAIN;
}

/**
 * gatt_take_descriptors() - Take a Find Information Response: handles and their types.
 * @att: the link's attribute state
 * @reader: its parameters
 *
 * Return: an enum CoreGattStatus, or GATT_AGAIN.
 */
static UBYTE gatt_take_descriptors(struct AttLink *att, struct Reader *reader)
{
    UBYTE format = reader_u8(reader);
    ULONG uuidSize = format == ATT_FORMAT_UUID16 ? ATT_UUID16_SIZE : 0;

    if (format == ATT_FORMAT_UUID128)
    {
        uuidSize = ATT_UUID128_SIZE;
    }

    UBYTE status = gatt_check((BOOL)(uuidSize != 0 && gatt_list(reader, sizeof(__le16) + uuidSize)));

    while (status == GATT_AGAIN && reader_left(reader) > 0)
    {
        UWORD handle = reader_le16(reader);

        status = gatt_add_descriptor(att, handle, reader_bytes(reader, uuidSize), uuidSize);
    }

    return status == GATT_AGAIN ? gatt_more(att) : status;
}

/**
 * gatt_take_value() - Take a Read Response or Read Blob Response: a part of the value.
 * @att: the link's attribute state
 * @reader: its parameters
 *
 * A part that fills the PDU may have more behind it. What does not fit the
 * result is cut off.
 *
 * Return: GATT_AGAIN for a full part, CORE_GATT_OK for a short one, or CORE_GATT_TOO_LARGE.
 */
static UBYTE gatt_take_value(struct AttLink *att, struct Reader *reader)
{
    ULONG part = reader_left(reader);
    ULONG room = CORE_GATT_RESULT_MAX - (ULONG)att->resultLength;
    ULONG taken = part < room ? part : room;

    core_copy(att->result + att->resultLength, reader_bytes(reader, part), taken);
    att->resultLength = (UWORD)(att->resultLength + taken);
    if (part > room)
    {
        return CORE_GATT_TOO_LARGE;
    }
    if (part >= (ULONG)att->mtu - 1u)
    {
        return GATT_AGAIN;
    }

    return CORE_GATT_OK;
}

/**
 * gatt_take_written() - Take a Write Response: the value is written.
 * @att: the link's attribute state, unused
 * @reader: its parameters, none
 *
 * Return: CORE_GATT_OK.
 */
static UBYTE gatt_take_written(struct AttLink *att, struct Reader *reader)
{
    (void)att;
    (void)reader;

    return CORE_GATT_OK;
}

/* The procedures, by enum CoreGattKind. A command is never answered. */
static const struct GattProcedure gattProcedures[] = {
    [CORE_GATT_SERVICES] = {gatt_ask_services, gatt_take_services, TRUE, FALSE},
    [CORE_GATT_CHARACTERISTICS] = {gatt_ask_characteristics, gatt_take_characteristics, TRUE, FALSE},
    [CORE_GATT_DESCRIPTORS] = {gatt_ask_range, gatt_take_descriptors, TRUE, FALSE},
    [CORE_GATT_READ] = {gatt_ask_read, gatt_take_value, FALSE, FALSE},
    [CORE_GATT_WRITE] = {gatt_ask_write, gatt_take_written, FALSE, TRUE},
    [CORE_GATT_COMMAND] = {gatt_ask_command, gatt_take_written, FALSE, TRUE},
};

/**
 * gatt_ask() - Send the procedure's next request.
 * @core: the core
 * @link: the link
 */
static void gatt_ask(struct Core *core, struct Link *link)
{
    struct AttLink *att = &link->att;

    att_send_request(core, link, gattProcedures[att->kind].ask(att));
}

/**
 * gatt_start() - Start the procedure a core_gatt_request() asked for.
 * @core: the core
 * @link: the link, its MTU exchange over
 */
void gatt_start(struct Core *core, struct Link *link)
{
    link->att.next = link->att.first;
    gatt_ask(core, link);
}

/**
 * gatt_response() - The device answered the procedure's request.
 * @core: the core
 * @link: the link
 * @data: the response, the one the request asks for
 * @length: its length in octets, at least 1
 */
void gatt_response(struct Core *core, struct Link *link, const UBYTE *data, ULONG length)
{
    struct AttLink *att = &link->att;
    struct Reader reader;

    reader_init(&reader, data + 1, length - 1);

    UBYTE status = gattProcedures[att->kind].take(att, &reader);

    if (status == GATT_AGAIN)
    {
        gatt_ask(core, link);
    }
    else
    {
        att_finish(core, link, status);
    }
}

/**
 * gatt_error() - The device refused the procedure's request.
 * @core: the core
 * @link: the link
 * @code: the Error Response's enum AttError
 *
 * Attribute Not Found ends a search that has found all there is. A Read
 * Blob Request refused as Attribute Not Long or Invalid Offset ends a read:
 * the value was whole.
 */
void gatt_error(struct Core *core, struct Link *link, UBYTE code)
{
    struct AttLink *att = &link->att;
    BOOL searched = (BOOL)(code == ATT_ATTRIBUTE_NOT_FOUND && gattProcedures[att->kind].ranged);
    BOOL whole = (BOOL)(att->request[0] == ATT_READ_BLOB_REQUEST &&
                        (code == ATT_ATTRIBUTE_NOT_LONG || code == ATT_INVALID_OFFSET));

    if (searched || whole)
    {
        att_finish(core, link, CORE_GATT_OK);
        return;
    }
    att->error = code;
    att_finish(core, link, CORE_GATT_ERROR);
}

/**
 * gatt_link() - The LE link a request may go to.
 * @core: the core
 * @link: the link's number
 *
 * Return: the link, up and with a bearer that has not timed out; NULL when there is none.
 */
static struct Link *gatt_link(struct Core *core, ULONG link)
{
    struct Link *found = link < CORE_LINKS_MAX ? &core->links[link] : NULL;

    if (found == NULL || found->state != CORE_LINK_UP || found->kind == CORE_ADDRESS_CLASSIC || found->att.dead)
    {
        return NULL;
    }

    return found;
}

/**
 * gatt_usable() - Check a request.
 * @att: the link's attribute state
 * @request: the request
 *
 * Return: TRUE for a known kind and a handle other than 0; a range in
 * order; a value that fits one PDU of the link's MTU.
 */
static BOOL gatt_usable(const struct AttLink *att, const struct CoreGattRequest *request)
{
    if (request->kind > CORE_GATT_COMMAND || request->first == 0)
    {
        return FALSE;
    }

    const struct GattProcedure *procedure = &gattProcedures[request->kind];

    if (procedure->ranged)
    {
        return (BOOL)(request->first <= request->last);
    }

    return (BOOL)(!procedure->writes || (request->length <= (ULONG)att->mtu - sizeof(struct AttHandle) &&
                                         (request->data != NULL || request->length == 0)));
}

/**
 * gatt_take_request() - Keep what a request asks for; a write's value goes behind its PDU's header.
 * @att: the link's attribute state
 * @request: the request, usable
 */
static void gatt_take_request(struct AttLink *att, const struct CoreGattRequest *request)
{
    att->kind = request->kind;
    att->filtered = (BOOL)(request->filtered != FALSE);
    att->first = request->first;
    att->last = request->last;
    att->length = gattProcedures[request->kind].writes ? (UWORD)request->length : 0;
    core_copy(att->uuid, request->uuid, CORE_UUID_SIZE);
    core_copy(att->request + sizeof(struct AttHandle), request->data, att->length);
    att->resultLength = 0;
    att->error = 0;
}

/**
 * core_gatt_request() - Ask a device's attribute server for something.
 * @core: the core
 * @link: the link's number
 * @request: what to do; a value is copied
 *
 * A request made while the link's MTU exchange runs starts after it.
 * CORE_EVENT_GATT_DONE follows.
 *
 * Return: an enum CoreResult; CORE_ERROR_BUSY while a request runs on the
 * link, CORE_ERROR_UNKNOWN for a link that is not an LE link that is up.
 */
LONG core_gatt_request(struct Core *core, ULONG link, const struct CoreGattRequest *request)
{
    struct Link *found = gatt_link(core, link);

    if (found == NULL)
    {
        return CORE_ERROR_UNKNOWN;
    }
    if (att_busy(found))
    {
        return CORE_ERROR_BUSY;
    }
    if (!gatt_usable(&found->att, request))
    {
        return CORE_ERROR_ARGUMENT;
    }
    gatt_take_request(&found->att, request);
    if (found->att.exchanging)
    {
        found->att.state = ATT_QUEUED;
        return CORE_OK;
    }
    found->att.state = ATT_RUNNING;
    gatt_start(core, found);

    return CORE_OK;
}

/**
 * core_gatt_result() - What the last request on a link returned.
 * @core: the core
 * @link: the link's number
 * @data: set to the result, valid until the next request on the link
 *
 * By the request's kind: struct CoreGattService, CoreGattCharacteristic or
 * CoreGattDescriptor each, or the value read. A failed request returns
 * nothing, except one that ended CORE_GATT_TOO_LARGE: it keeps what fitted.
 *
 * Return: its length in octets.
 */
ULONG core_gatt_result(const struct Core *core, ULONG link, const UBYTE **data)
{
    if (link >= CORE_LINKS_MAX)
    {
        *data = NULL;
        return 0;
    }
    *data = core->links[link].att.result;

    return core->links[link].att.resultLength;
}

/**
 * core_gatt_error() - The error the device answered the last request on a link with.
 * @core: the core
 * @link: the link's number
 *
 * Return: the attribute protocol's error code when the request ended
 * CORE_GATT_ERROR, else 0.
 */
UBYTE core_gatt_error(const struct Core *core, ULONG link)
{
    return link < CORE_LINKS_MAX ? core->links[link].att.error : 0;
}
