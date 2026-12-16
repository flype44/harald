/* SPDX-License-Identifier: MPL-2.0 */
/*
 * discovery.c - finding nearby devices: inquiry, then the names of the
 * devices that did not send one.
 *
 *   IDLE -> STARTING -> INQUIRY -> NAMING -> IDLE
 *              any state -> STOPPING -> IDLE
 *
 * Every waiting state has a timeout. Names are asked for one device at a
 * time, strongest signal first, within one budget for all of them.
 */

#include "core/core_private.h"
#include "core/reader.h"

#define OCTET_BITS 8u        /* bits in an octet */
#define RSSI_UNKNOWN (-128)  /* orders a device without a signal strength last */
#define FLAGS_DISCOVERABLE 0x03u /* the Flags data type: LE Limited or General Discoverable Mode */

/* What an inquiry result event's responses look like. */
struct ResultShape
{
    UBYTE reserved; /* reserved octets after Page_Scan_Repetition_Mode */
    BOOL  rssi;     /* an RSSI octet follows Clock_Offset */
    BOOL  extended; /* an extended inquiry response follows that */
};

/**
 * discovery_done() - A part of the discovery ended: tell the platform when it was the last.
 * @core: the core
 *
 * The parts are the inquiry with its names and the LE scan.
 */
void discovery_done(struct Core *core)
{
    if (core->discovery.state == DISCOVERY_IDLE && !core->le.discovering)
    {
        core_post(core, CORE_EVENT_DISCOVERY_DONE, core->discovery.status, 0);
        core->discovery.status = HCI_SUCCESS;
    }
}

/**
 * discovery_finish() - End the BR/EDR part of the discovery.
 * @core: the core
 * @status: an HCI status, 0 when it ran its course or was stopped
 */
static void discovery_finish(struct Core *core, UBYTE status)
{
    timer_cancel(&core->timers, &core->discovery.timer);
    core->discovery.state = DISCOVERY_IDLE;
    if (status != HCI_SUCCESS)
    {
        core->discovery.status = status;
    }
    discovery_done(core);
}

/**
 * discovery_reset() - The controller is torn down: end a running discovery.
 * @core: the core
 */
void discovery_reset(struct Core *core)
{
    if (core->discovery.state != DISCOVERY_IDLE)
    {
        discovery_finish(core, HCI_UNSPECIFIED_ERROR);
    }
}

/**
 * discovery_timed_out() - A waiting state's timeout: give the discovery up.
 * @context: the core
 *
 * An inquiry that may still run is cancelled; nobody waits for the answer.
 */
static void discovery_timed_out(APTR context)
{
    struct Core *core = context;

    if (core->discovery.state == DISCOVERY_INQUIRY && command_new(core, HCI_INQUIRY_CANCEL, 0) != NULL)
    {
        command_send(core, NULL, NULL);
    }
    discovery_finish(core, HCI_UNSPECIFIED_ERROR);
}

/**
 * discovery_find() - Find a device of this discovery, or make room for it.
 * @core: the core
 * @address: its address
 * @kind: its enum CoreAddressKind
 * @create: make room for a device that is not known
 * @isNew: set to TRUE when the device was not known
 *
 * Return: the device, NULL when it is new and not wanted or the table is full.
 */
static struct CoreDevice *discovery_find(struct Core *core, const UBYTE *address, UBYTE kind, BOOL create,
                                         BOOL *isNew)
{
    struct Discovery *discovery = &core->discovery;

    *isNew = FALSE;
    for (ULONG index = 0; index < discovery->count; index++)
    {
        const struct CoreDevice *known = &discovery->devices[index];

        if (known->kind == kind && core_same_address(known->address.octets, address))
        {
            return &discovery->devices[index];
        }
    }
    if (!create || discovery->count == CORE_DEVICES_MAX)
    {
        return NULL;
    }

    struct CoreDevice *device = &discovery->devices[discovery->count];

    core_clear(device, sizeof(*device));
    core_copy(device->address.octets, address, HCI_ADDRESS_SIZE);
    device->kind = kind;
    discovery->named[discovery->count] = (BOOL)(kind != CORE_ADDRESS_CLASSIC);
    discovery->count++;
    *isNew = TRUE;

    return device;
}

/**
 * discovery_set_name() - Give a device its name.
 * @device: the device
 * @name: the name, not terminated
 * @length: its length in octets
 * @complete: it is the whole name
 *
 * A shortened name does not replace the whole name.
 *
 * Return: TRUE when the device's name changed.
 */
static BOOL discovery_set_name(struct CoreDevice *device, const UBYTE *name, ULONG length, BOOL complete)
{
    ULONG index = 0;
    BOOL changed = (BOOL)!(device->flags & CORE_DEVICE_NAME);

    if (!complete && (device->flags & CORE_DEVICE_NAME_COMPLETE))
    {
        return FALSE;
    }

    while (index < length && index < CORE_NAME_SIZE - 1 && name[index] != '\0')
    {
        changed = (BOOL)(changed || device->name[index] != (char)name[index]);
        device->name[index] = (char)name[index];
        index++;
    }
    changed = (BOOL)(changed || device->name[index] != '\0');
    device->name[index] = '\0';
    device->flags |= CORE_DEVICE_NAME;
    if (complete)
    {
        device->flags |= CORE_DEVICE_NAME_COMPLETE;
    }

    return changed;
}

/**
 * discovery_read_field() - Take what one structure of a response or of advertising data tells.
 * @device: the device
 * @type: the structure's enum HciDataType
 * @data: its data
 * @length: their length in octets
 *
 * Return: TRUE when the device's name or appearance changed.
 */
static BOOL discovery_read_field(struct CoreDevice *device, UBYTE type, const UBYTE *data, ULONG length)
{
    if (type == HCI_DATA_COMPLETE_NAME || type == HCI_DATA_SHORTENED_NAME)
    {
        return discovery_set_name(device, data, length, (BOOL)(type == HCI_DATA_COMPLETE_NAME));
    }
    if (type == HCI_DATA_APPEARANCE && length >= sizeof(UWORD))
    {
        UWORD appearance = (UWORD)(data[0] | (data[1] << OCTET_BITS));
        BOOL changed = (BOOL)(!(device->flags & CORE_DEVICE_APPEARANCE) || device->appearance != appearance);

        device->appearance = appearance;
        device->flags |= CORE_DEVICE_APPEARANCE;
        return changed;
    }

    return FALSE;
}

/**
 * discovery_discoverable() - Tell whether advertising data says its device wants to be found.
 * @data: the advertising data
 * @length: their length in octets
 *
 * Return: TRUE when the Flags structure has a discoverable mode set.
 */
static BOOL discovery_discoverable(const UBYTE *data, ULONG length)
{
    struct Reader reader;

    reader_init(&reader, data, length);
    while (reader_left(&reader) > 0)
    {
        ULONG size = reader_u8(&reader);
        struct Reader field;

        if (size == 0)
        {
            break;
        }
        reader_sub(&reader, &field, size);

        UBYTE type = reader_u8(&field);
        UBYTE flags = reader_u8(&field);

        if (!reader_failed(&field) && type == HCI_DATA_FLAGS)
        {
            return (BOOL)((flags & FLAGS_DISCOVERABLE) != 0);
        }
    }

    return FALSE;
}

/**
 * discovery_read_response() - Take the name and the appearance from an extended inquiry response or from
 *                             advertising data.
 * @device: the device
 * @reader: the response: structures of a length, a type and data
 *
 * Return: TRUE when one of them changed.
 */
static BOOL discovery_read_response(struct CoreDevice *device, struct Reader *reader)
{
    BOOL changed = FALSE;

    while (reader_left(reader) > 0)
    {
        ULONG length = reader_u8(reader);
        struct Reader field;

        if (length == 0)
        {
            break;
        }
        reader_sub(reader, &field, length);

        UBYTE type = reader_u8(&field);
        ULONG nameLength = reader_left(&field);
        const UBYTE *name = reader_bytes(&field, nameLength);

        if (!reader_failed(&field) && discovery_read_field(device, type, name, nameLength))
        {
            changed = TRUE;
        }
    }

    return changed;
}

/**
 * discovery_read_result() - Take one response of an inquiry result event.
 * @core: the core
 * @reader: the response
 * @shape: what it looks like
 */
static void discovery_read_result(struct Core *core, struct Reader *reader, const struct ResultShape *shape)
{
    const UBYTE *address = reader_bytes(reader, HCI_ADDRESS_SIZE);
    UBYTE pageScanRepetition = reader_u8(reader);

    reader_skip(reader, shape->reserved);

    const UBYTE *classOfDevice = reader_bytes(reader, HCI_CLASS_SIZE);
    UWORD clockOffset = reader_le16(reader);
    BYTE rssi = shape->rssi ? (BYTE)reader_u8(reader) : 0;
    BOOL isNew;

    if (reader_failed(reader))
    {
        return;
    }

    struct CoreDevice *device = discovery_find(core, address, CORE_ADDRESS_CLASSIC, TRUE, &isNew);

    if (device == NULL)
    {
        return;
    }
    core_copy(device->classOfDevice, classOfDevice, HCI_CLASS_SIZE);
    device->pageScanRepetition = pageScanRepetition;
    device->clockOffset = clockOffset;
    if (shape->rssi)
    {
        device->rssi = rssi;
        device->flags |= CORE_DEVICE_RSSI;
    }

    BOOL changed = FALSE;

    if (shape->extended)
    {
        device->flags |= CORE_DEVICE_EXTENDED;
        changed = discovery_read_response(device, reader);
    }

    if (isNew || changed)
    {
        core_post(core, isNew ? CORE_EVENT_DEVICE_FOUND : CORE_EVENT_DEVICE_CHANGED, 0,
                  (UWORD)(device - core->discovery.devices));
    }
}

/**
 * discovery_read_results() - Take every response of an inquiry result event.
 * @core: the core
 * @parameters: the count, then the responses
 * @length: their length in octets
 * @shape: what a response looks like
 * @size: a response's length, 0 for the rest of the event
 */
static void discovery_read_results(struct Core *core, const UBYTE *parameters, ULONG length,
                                   const struct ResultShape *shape, ULONG size)
{
    struct Reader reader;

    if (core->discovery.state != DISCOVERY_INQUIRY && core->discovery.state != DISCOVERY_STARTING)
    {
        return;
    }
    reader_init(&reader, parameters, length);

    ULONG count = reader_u8(&reader);

    for (ULONG index = 0; index < count && !reader_failed(&reader); index++)
    {
        struct Reader response;

        reader_sub(&reader, &response, size != 0 ? size : reader_left(&reader));
        discovery_read_result(core, &response, shape);
    }
}

/**
 * discovery_event_inquiry_result() - Inquiry Result event.
 * @core: the core
 * @parameters: the count, then the responses
 * @length: their length in octets
 */
void discovery_event_inquiry_result(struct Core *core, const UBYTE *parameters, ULONG length)
{
    static const struct ResultShape shape = {2, FALSE, FALSE};

    discovery_read_results(core, parameters, length, &shape, HCI_INQUIRY_RESULT_SIZE);
}

/**
 * discovery_event_inquiry_result_rssi() - Inquiry Result with RSSI event.
 * @core: the core
 * @parameters: the count, then the responses
 * @length: their length in octets
 *
 * Old controllers send a response one octet longer; the event's length
 * over its count tells which form it is.
 */
void discovery_event_inquiry_result_rssi(struct Core *core, const UBYTE *parameters, ULONG length)
{
    static const struct ResultShape shape = {1, TRUE, FALSE};
    static const struct ResultShape oldShape = {2, TRUE, FALSE};
    ULONG count = parameters[0];

    if (count != 0 && (length - 1) / count == HCI_INQUIRY_RESULT_OLD_RSSI_SIZE)
    {
        discovery_read_results(core, parameters, length, &oldShape, HCI_INQUIRY_RESULT_OLD_RSSI_SIZE);
    }
    else
    {
        discovery_read_results(core, parameters, length, &shape, HCI_INQUIRY_RESULT_SIZE);
    }
}

/**
 * discovery_event_extended_inquiry_result() - Extended Inquiry Result event.
 * @core: the core
 * @parameters: a count of one, then the response
 * @length: their length in octets
 */
void discovery_event_extended_inquiry_result(struct Core *core, const UBYTE *parameters, ULONG length)
{
    static const struct ResultShape shape = {1, TRUE, TRUE};

    discovery_read_results(core, parameters, length, &shape, 0);
}

static void discovery_next_name(struct Core *core);

/**
 * discovery_name_timed_out() - A name request was not answered: cancel it and go on to the next device.
 * @context: the core
 */
static void discovery_name_timed_out(APTR context)
{
    struct Core *core = context;
    UBYTE *address = command_new(core, HCI_REMOTE_NAME_REQUEST_CANCEL, HCI_ADDRESS_SIZE);

    if (address != NULL)
    {
        core_copy(address, core->discovery.devices[core->discovery.naming].address.octets, HCI_ADDRESS_SIZE);
        command_send(core, NULL, NULL);
    }
    discovery_next_name(core);
}

/**
 * discovery_name_sent() - Remote Name Request ended.
 * @core: the core
 * @context: unused
 * @result: how it ended; on success the name follows in an event
 */
static void discovery_name_sent(struct Core *core, APTR context, const struct CommandResult *result)
{
    (void)context;
    if (result->status != HCI_SUCCESS && core->discovery.state == DISCOVERY_NAMING)
    {
        discovery_next_name(core);
    }
}

/**
 * discovery_pick() - Choose the next device to ask for its name.
 * @discovery: the discovery
 *
 * Return: the device without a name and not yet asked that has the
 * strongest signal, CORE_DEVICES_MAX when there is none.
 */
static ULONG discovery_pick(const struct Discovery *discovery)
{
    ULONG best = CORE_DEVICES_MAX;
    LONG bestRssi = RSSI_UNKNOWN - 1;

    for (ULONG index = 0; index < discovery->count; index++)
    {
        const struct CoreDevice *device = &discovery->devices[index];
        LONG rssi = (device->flags & CORE_DEVICE_RSSI) ? device->rssi : RSSI_UNKNOWN;

        if (!discovery->named[index] && !(device->flags & CORE_DEVICE_NAME_COMPLETE) && rssi > bestRssi)
        {
            best = index;
            bestRssi = rssi;
        }
    }

    return best;
}

/**
 * discovery_next_name() - Ask the next device for its name, or end the discovery.
 * @core: the core
 */
static void discovery_next_name(struct Core *core)
{
    struct Discovery *discovery = &core->discovery;
    ULONG index = discovery_pick(discovery);
    LONG budget = (LONG)(discovery->namesDeadline - core->timers.now);
    struct HciRemoteNameRequest *request = NULL;

    if (index != CORE_DEVICES_MAX && budget > 0)
    {
        request = command_new(core, HCI_REMOTE_NAME_REQUEST, sizeof(*request));
    }
    if (request == NULL)
    {
        discovery_finish(core, HCI_SUCCESS);
        return;
    }

    const struct CoreDevice *device = &discovery->devices[index];

    core_copy(request->address, device->address.octets, HCI_ADDRESS_SIZE);
    request->pageScanRepetition = device->pageScanRepetition;
    request->clockOffset = le16((UWORD)(device->clockOffset | HCI_CLOCK_OFFSET_VALID));
    command_send(core, discovery_name_sent, NULL);

    discovery->named[index] = TRUE;
    discovery->naming = (UBYTE)index;
    discovery->state = DISCOVERY_NAMING;
    timer_arm(&core->timers, &discovery->timer, (ULONG)budget < CORE_NAME_TIMEOUT ? (ULONG)budget : CORE_NAME_TIMEOUT,
              discovery_name_timed_out, core);
}

/**
 * discovery_event_remote_name() - Remote Name Request Complete event.
 * @core: the core
 * @parameters: struct HciRemoteNameRequestComplete, perhaps without the name
 * @length: its length in octets
 */
void discovery_event_remote_name(struct Core *core, const UBYTE *parameters, ULONG length)
{
    const struct HciRemoteNameRequestComplete *complete = (const struct HciRemoteNameRequestComplete *)parameters;
    struct Discovery *discovery = &core->discovery;

    if (discovery->state != DISCOVERY_NAMING)
    {
        return;
    }

    struct CoreDevice *device = &discovery->devices[discovery->naming];

    if (!core_same_address(device->address.octets, complete->address))
    {
        return;
    }
    if (complete->status == HCI_SUCCESS && length >= sizeof(*complete) &&
        discovery_set_name(device, complete->name, sizeof(complete->name), TRUE))
    {
        core_post(core, CORE_EVENT_DEVICE_CHANGED, 0, discovery->naming);
    }
    discovery_next_name(core);
}

/**
 * discovery_event_inquiry_complete() - Inquiry Complete event: go on to the names.
 * @core: the core
 * @parameters: the status
 * @length: its length in octets
 */
void discovery_event_inquiry_complete(struct Core *core, const UBYTE *parameters, ULONG length)
{
    struct Discovery *discovery = &core->discovery;

    (void)length;
    if (discovery->state != DISCOVERY_INQUIRY)
    {
        return;
    }
    if (parameters[0] != HCI_SUCCESS)
    {
        discovery_finish(core, parameters[0]);
        return;
    }
    discovery->namesDeadline = core->timers.now + CORE_NAMES_BUDGET;
    discovery_next_name(core);
}

/**
 * discovery_inquiry_sent() - Inquiry ended: the controller inquires, or refused.
 * @core: the core
 * @context: unused
 * @result: how it ended
 */
static void discovery_inquiry_sent(struct Core *core, APTR context, const struct CommandResult *result)
{
    struct Discovery *discovery = &core->discovery;

    (void)context;
    if (discovery->state != DISCOVERY_STARTING)
    {
        return;
    }
    if (result->status != HCI_SUCCESS)
    {
        discovery_finish(core, (UBYTE)(result->status == COMMAND_TIMEOUT ? HCI_UNSPECIFIED_ERROR : result->status));
        return;
    }
    discovery->state = DISCOVERY_INQUIRY;
    timer_arm(&core->timers, &discovery->timer, CORE_INQUIRY_LENGTH * CORE_INQUIRY_UNIT + CORE_INQUIRY_GRACE,
              discovery_timed_out, core);
}

/**
 * discovery_le_report() - Take what an LE device advertises during a discovery.
 * @core: the core
 * @address: the device's address, its identity address when it is known
 * @kind: its enum CoreAddressKind
 * @response: the data are a scan response
 * @data: the advertising data
 * @length: their length in octets
 * @rssi: the signal strength in dBm
 *
 * A device is taken up when it advertises that it wants to be found; its
 * scan response only adds to what is known of it.
 */
void discovery_le_report(struct Core *core, const UBYTE *address, UBYTE kind, BOOL response, const UBYTE *data,
                         ULONG length, BYTE rssi)
{
    BOOL create = (BOOL)(!response && discovery_discoverable(data, length));
    BOOL isNew;
    struct CoreDevice *device = discovery_find(core, address, kind, create, &isNew);
    struct Reader reader;

    if (device == NULL)
    {
        return;
    }
    device->rssi = rssi;
    device->flags |= CORE_DEVICE_RSSI;
    reader_init(&reader, data, length);

    BOOL changed = discovery_read_response(device, &reader);

    if (isNew || changed)
    {
        core_post(core, isNew ? CORE_EVENT_DEVICE_FOUND : CORE_EVENT_DEVICE_CHANGED, 0,
                  (UWORD)(device - core->discovery.devices));
    }
}

/**
 * discovery_inquire() - Queue the Inquiry of a discovery.
 * @core: the core
 *
 * Return: FALSE when the command queue is full.
 */
static BOOL discovery_inquire(struct Core *core)
{
    struct HciInquiry *inquiry = command_new(core, HCI_INQUIRY, sizeof(*inquiry));

    if (inquiry == NULL)
    {
        return FALSE;
    }
    for (ULONG index = 0; index < HCI_LAP_SIZE; index++)
    {
        inquiry->lap[index] = (UBYTE)(HCI_LAP_GENERAL >> (index * OCTET_BITS));
    }
    inquiry->length = CORE_INQUIRY_LENGTH;
    command_send(core, discovery_inquiry_sent, NULL);

    return TRUE;
}

/**
 * discovery_start() - Start the parts of a discovery.
 * @core: the core, running, no discovery under way
 * @classic: inquire for BR/EDR devices
 * @le: scan for LE devices
 *
 * Return: an enum CoreResult; CORE_ERROR_FULL when the command queue is full.
 */
static LONG discovery_start(struct Core *core, BOOL classic, BOOL le)
{
    struct Discovery *discovery = &core->discovery;

    if (classic && !discovery_inquire(core))
    {
        return CORE_ERROR_FULL;
    }
    discovery->count = 0;
    discovery->status = HCI_SUCCESS;
    if (classic)
    {
        discovery->state = DISCOVERY_STARTING;
        timer_arm(&core->timers, &discovery->timer, CORE_COMMAND_TIMEOUT + CORE_INQUIRY_GRACE, discovery_timed_out,
                  core);
    }
    if (le)
    {
        le_discover_start(core);
    }

    return CORE_OK;
}

/**
 * core_discover() - Look for nearby devices.
 * @core: the core
 * @kinds: enum CoreDiscover flags; LE is left out on a controller without it
 *
 * CORE_EVENT_DEVICE_FOUND and CORE_EVENT_DEVICE_CHANGED follow, then
 * CORE_EVENT_DISCOVERY_DONE. What an earlier discovery found is forgotten.
 *
 * Return: an enum CoreResult.
 */
LONG core_discover(struct Core *core, UBYTE kinds)
{
    struct Discovery *discovery = &core->discovery;
    BOOL classic = (BOOL)((kinds & CORE_DISCOVER_CLASSIC) != 0);
    BOOL le = (BOOL)((kinds & CORE_DISCOVER_LE) != 0 && core->adapter.le);

    if (core->adapter.state != CORE_STATE_RUNNING)
    {
        return CORE_ERROR_NOT_RUNNING;
    }
    if (!classic && !le)
    {
        return CORE_ERROR_ARGUMENT;
    }
    if (discovery->state != DISCOVERY_IDLE || core->le.discovering)
    {
        return CORE_ERROR_BUSY;
    }

    return discovery_start(core, classic, le);
}

/**
 * discovery_cancelled() - The cancel command ended: the discovery is over.
 * @core: the core
 * @context: unused
 * @result: how it ended; a refusal means there was nothing left to cancel
 */
static void discovery_cancelled(struct Core *core, APTR context, const struct CommandResult *result)
{
    (void)context;
    (void)result;
    if (core->discovery.state == DISCOVERY_STOPPING)
    {
        discovery_finish(core, HCI_SUCCESS);
    }
}

/**
 * discovery_cancel() - Stop the BR/EDR part of a discovery.
 * @core: the core, its inquiry or a name request under way
 *
 * Return: an enum CoreResult.
 */
static LONG discovery_cancel(struct Core *core)
{
    struct Discovery *discovery = &core->discovery;
    UBYTE *address = NULL;
    BOOL queued;

    if (discovery->state == DISCOVERY_NAMING)
    {
        address = command_new(core, HCI_REMOTE_NAME_REQUEST_CANCEL, HCI_ADDRESS_SIZE);
        queued = (BOOL)(address != NULL);
    }
    else
    {
        queued = (BOOL)(command_new(core, HCI_INQUIRY_CANCEL, 0) != NULL);
    }
    if (!queued)
    {
        return CORE_ERROR_FULL;
    }
    if (address != NULL)
    {
        core_copy(address, discovery->devices[discovery->naming].address.octets, HCI_ADDRESS_SIZE);
    }
    command_send(core, discovery_cancelled, NULL);

    discovery->state = DISCOVERY_STOPPING;
    timer_arm(&core->timers, &discovery->timer, CORE_COMMAND_TIMEOUT + CORE_INQUIRY_GRACE, discovery_timed_out,
              core);

    return CORE_OK;
}

/**
 * core_discover_stop() - Stop looking for devices.
 * @core: the core
 *
 * CORE_EVENT_DISCOVERY_DONE follows.
 *
 * Return: an enum CoreResult; CORE_ERROR_BUSY when no discovery runs or it is stopping.
 */
LONG core_discover_stop(struct Core *core)
{
    struct Discovery *discovery = &core->discovery;
    BOOL inquiring = (BOOL)(discovery->state != DISCOVERY_IDLE && discovery->state != DISCOVERY_STOPPING);

    if (!inquiring && !core->le.discovering)
    {
        return CORE_ERROR_BUSY;
    }
    if (inquiring)
    {
        LONG result = discovery_cancel(core);

        if (result != CORE_OK)
        {
            return result;
        }
    }
    if (core->le.discovering)
    {
        le_discover_end(core);
    }

    return CORE_OK;
}

/**
 * core_device() - Copy out a device the last discovery found.
 * @core: the core
 * @index: the device's index, from an event or counting from 0
 * @device: where to
 *
 * Return: FALSE when there is no such device.
 */
BOOL core_device(const struct Core *core, ULONG index, struct CoreDevice *device)
{
    if (index >= core->discovery.count)
    {
        return FALSE;
    }
    *device = core->discovery.devices[index];

    return TRUE;
}
