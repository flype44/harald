/* SPDX-License-Identifier: MPL-2.0 */
/*
 * services.c - what devices offer: the clients' service queries, the
 * services they watch, and what a service keeps with a paired device.
 *
 * The core runs one service search at a time; the queries wait here in
 * the order they were made, so no client sees "busy". A query's answer is
 * kept for its session until the next one.
 *
 * A watch is a session's interest in a service. When a paired device is
 * connected, each watcher of a service it has is told. Whether a device
 * has a service is asked of it once and remembered with its bond, so a
 * device that comes back is offered at once.
 */

#include <proto/exec.h>

#include <string.h>

#include "core/reader.h"
#include "core/sdp.h"
#include "library/harald_private.h"

#define UUID16_AT 2u /* where the 16 bits sit in the UUID of a 16-bit identifier */

/* The Bluetooth base UUID; a 16-bit identifier replaces its third and fourth octet. */
static const UBYTE servicesBase[HARALD_UUID_SIZE] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
                                                     0x80, 0x00, 0x00, 0x80, 0x5F, 0x9B, 0x34, 0xFB};

/**
 * service_uuid16() - The 16-bit identifier a UUID stands for.
 * @uuid: the UUID, or NULL
 *
 * Return: the identifier, -1 for a UUID that is none of the Bluetooth base's 16-bit ones.
 */
static LONG service_uuid16(const struct HaraldUUID *uuid)
{
    if (uuid == NULL)
    {
        return -1;
    }
    for (ULONG index = 0; index < HARALD_UUID_SIZE; index++)
    {
        BOOL variable = (BOOL)(index == UUID16_AT || index == UUID16_AT + 1);

        if (!variable && uuid->octets[index] != servicesBase[index])
        {
            return -1;
        }
    }

    return (LONG)((uuid->octets[UUID16_AT] << 8) | uuid->octets[UUID16_AT + 1]);
}

/**
 * service_tell() - Tell the watchers of a service that a device with it is connected.
 * @stack: the stack
 * @device: the device's slot
 * @uuid: the service
 * @session: the one session to tell, STACK_NO_SESSION for every watcher
 */
static void service_tell(struct Stack *stack, LONG device, UWORD uuid, LONG session)
{
    struct HaraldEvent event;

    memset(&event, 0, sizeof(event));
    event.kind = HARALD_EVENT_SERVICE_PRESENT;
    event.adapter = handle_of(&stack->adapterHandles, stack->devices[device].adapter);
    event.device = handle_of(&stack->deviceHandles, (ULONG)device);
    event.value = uuid;
    for (ULONG index = 0; index < STACK_WATCHES_MAX; index++)
    {
        const struct StackWatch *watch = &stack->watches[index];

        if (watch->used && watch->uuid == uuid && (session == STACK_NO_SESSION || session == watch->session))
        {
            session_send(stack, (ULONG)watch->session, &event);
        }
    }
}

static void service_run(struct StackAdapter *adapter);

/**
 * service_remember() - Note with a device's bond whether it has the service a query asked for.
 * @stack: the stack
 * @search: the query
 * @present: the device answered with a record
 *
 * Return: TRUE when the device is paired, so that its services are of interest to the watchers.
 */
static BOOL service_remember(struct Stack *stack, const struct StackSearch *search, BOOL present)
{
    struct Bond *bond = pairing_device_bond(stack, search->device);
    struct BondService *known = bond != NULL ? bonds_service(bond, search->uuid, TRUE) : NULL;

    if (known != NULL && known->present != present)
    {
        known->present = present;
        bondfile_save(stack);
    }

    return (BOOL)(bond != NULL);
}

/**
 * service_keep() - Keep a query's answer for its session.
 * @stack: the stack
 * @session: the session
 * @search: the query
 * @data: the device's answer, NULL when the query failed
 * @length: its length in octets
 *
 * The answer to the session's query before is freed.
 *
 * Return: FALSE when there is no memory for the answer.
 */
static BOOL service_keep(struct Stack *stack, struct StackSession *session, const struct StackSearch *search,
                         const UBYTE *data, ULONG length)
{
    struct ExecBase *SysBase = stack->base->sysBase;

    if (session->services != NULL)
    {
        FreeMem(session->services, session->servicesLength);
    }
    session->services = data != NULL && length != 0 ? AllocMem(length, MEMF_PUBLIC) : NULL;
    session->servicesLength = session->services != NULL ? length : 0;
    session->servicesRequest = search->request;
    if (session->services != NULL)
    {
        memcpy(session->services, data, length);
    }

    return (BOOL)(session->services != NULL || data == NULL || length == 0);
}

/**
 * service_finish() - A query ended: keep what it found and tell who asked.
 * @stack: the stack
 * @search: the query
 * @status: an enum CoreSdpStatus
 * @data: the device's answer, when the status is CORE_SDP_OK
 * @length: its length in octets
 */
static void service_finish(struct Stack *stack, struct StackSearch *search, UBYTE status, const UBYTE *data,
                           ULONG length)
{
    const struct StackDevice *device = &stack->devices[search->device];
    struct Reader record;
    BOOL answered = (BOOL)(status == CORE_SDP_OK);
    BOOL present = (BOOL)(answered && sdp_record(data, length, 0, &record));
    BOOL paired = (BOOL)(answered && service_remember(stack, search, present));

    search->used = FALSE;
    if (search->session == STACK_NO_SESSION)
    {
        if (present && paired)
        {
            service_tell(stack, search->device, search->uuid, STACK_NO_SESSION);
        }
        return;
    }
    if (!service_keep(stack, &stack->sessions[search->session], search, answered ? data : NULL, length))
    {
        status = CORE_SDP_TOO_LARGE;
    }
    session_notify(stack, search->session, HARALD_EVENT_REQUEST_COMPLETE, &stack->adapters[device->adapter],
                   handle_of(&stack->deviceHandles, (ULONG)search->device), search->request,
                   status == CORE_SDP_OK ? HARALD_OK : HARALD_ERROR_DEVICE, status);
}

/**
 * service_next() - Find an adapter's oldest query whose device is connected.
 * @adapter: the adapter
 *
 * Return: the query, NULL when none can start or one runs.
 */
static struct StackSearch *service_next(struct StackAdapter *adapter)
{
    struct Stack *stack = adapter->stack;
    ULONG index = (ULONG)(adapter - stack->adapters);
    struct StackSearch *next = NULL;

    for (ULONG slot = 0; slot < STACK_SEARCHES_MAX; slot++)
    {
        struct StackSearch *search = &stack->searches[slot];

        if (!search->used || stack->devices[search->device].adapter != index)
        {
            continue;
        }
        if (search->running)
        {
            return NULL;
        }
        if (stack->devices[search->device].link != STACK_NO_LINK && (next == NULL || search->order < next->order))
        {
            next = search;
        }
    }

    return next;
}

/**
 * service_run() - Start an adapter's next service query, when none runs.
 * @adapter: the adapter
 *
 * The oldest query whose device is connected is next; one whose device is
 * still being connected to waits.
 */
static void service_run(struct StackAdapter *adapter)
{
    struct Stack *stack = adapter->stack;
    struct StackSearch *search;

    while ((search = service_next(adapter)) != NULL)
    {
        LONG link = stack->devices[search->device].link;

        if (core_sdp_search(adapter->core, (ULONG)link, search->uuid) == CORE_OK)
        {
            search->running = TRUE;
            return;
        }
        service_finish(stack, search, CORE_SDP_CHANNEL, NULL, 0);
    }
}

/**
 * service_queue() - Queue a service query.
 * @stack: the stack
 * @session: who asks, STACK_NO_SESSION for the stack itself
 * @device: the device's slot
 * @uuid: the service
 *
 * Return: the query, NULL when the queue is full.
 */
static struct StackSearch *service_queue(struct Stack *stack, LONG session, LONG device, UWORD uuid)
{
    for (ULONG slot = 0; slot < STACK_SEARCHES_MAX; slot++)
    {
        struct StackSearch *search = &stack->searches[slot];

        if (!search->used)
        {
            search->session = session;
            search->device = device;
            search->request = 0;
            search->order = ++stack->searchOrder;
            search->uuid = uuid;
            search->used = TRUE;
            search->running = FALSE;
            return search;
        }
    }

    return NULL;
}

/**
 * service_queued() - Tell whether the stack itself already asks a device for a service.
 * @stack: the stack
 * @device: the device's slot
 * @uuid: the service
 *
 * Return: TRUE when such a query waits or runs.
 */
static BOOL service_queued(const struct Stack *stack, LONG device, UWORD uuid)
{
    for (ULONG slot = 0; slot < STACK_SEARCHES_MAX; slot++)
    {
        const struct StackSearch *search = &stack->searches[slot];

        if (search->used && search->session == STACK_NO_SESSION && search->device == device && search->uuid == uuid)
        {
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * service_offer() - Offer a connected, paired device to the watchers of one service.
 * @stack: the stack
 * @device: the device's slot
 * @uuid: the service
 * @session: the one session to tell, STACK_NO_SESSION for every watcher
 *
 * What the bond remembers decides; a device never asked is asked: a
 * BR/EDR device's service database, an LE device's attribute server. A
 * device paired for this connection only has no bond and is asked each time.
 */
static void service_offer(struct Stack *stack, LONG device, UWORD uuid, LONG session)
{
    struct Bond *bond = pairing_device_bond(stack, device);
    const struct BondService *known = bond != NULL ? bonds_service(bond, uuid, FALSE) : NULL;

    if (bond == NULL && !stack->devices[device].sessionPaired)
    {
        return;
    }
    if (known != NULL)
    {
        if (known->present)
        {
            service_tell(stack, device, uuid, session);
        }
        return;
    }
    if (stack->devices[device].device.kind != CORE_ADDRESS_CLASSIC)
    {
        gatt_probe(stack, device, uuid);
        return;
    }
    if (!service_queued(stack, device, uuid))
    {
        (void)service_queue(stack, STACK_NO_SESSION, device, uuid);
    }
}

/**
 * services_probed() - A paired LE device said whether it has a watched service.
 * @stack: the stack
 * @device: the device's slot
 * @uuid: the service
 * @present: the device has it
 *
 * The answer is remembered with the bond, if the device has one, and the
 * watchers are told of a device that has the service.
 */
void services_probed(struct Stack *stack, LONG device, UWORD uuid, BOOL present)
{
    struct Bond *bond = pairing_device_bond(stack, device);
    struct BondService *known = bond != NULL ? bonds_service(bond, uuid, TRUE) : NULL;

    if (known != NULL)
    {
        known->present = present;
        bondfile_save(stack);
    }
    else if (bond != NULL || !stack->devices[device].sessionPaired)
    {
        return;
    }
    if (present && stack->devices[device].link != STACK_NO_LINK)
    {
        service_tell(stack, device, uuid, STACK_NO_SESSION);
    }
    services_reconnect(stack);
}

/**
 * service_wanted() - Tell whether a watcher may want the device of a bond.
 * @stack: the stack
 * @bond: the bond
 *
 * Return: TRUE when a watched service is one the device has, or one it was never asked for.
 */
static BOOL service_wanted(struct Stack *stack, struct Bond *bond)
{
    for (ULONG index = 0; index < STACK_WATCHES_MAX; index++)
    {
        const struct StackWatch *watch = &stack->watches[index];
        const struct BondService *known = watch->used ? bonds_service(bond, watch->uuid, FALSE) : NULL;

        if (watch->used && (known == NULL || known->present))
        {
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * services_reconnect() - Tell the cores which paired LE devices to connect to when they show up.
 * @stack: the stack
 *
 * Those a watcher may want: an LE device is only reached while it
 * advertises, so somebody has to wait for it. A device a client
 * disconnected is not waited for.
 */
void services_reconnect(struct Stack *stack)
{
    for (ULONG index = 0; index < CORE_BONDS_MAX; index++)
    {
        struct Bond *bond = &stack->bonds[index];

        if (!bond->used || bond->key.kind == CORE_ADDRESS_CLASSIC)
        {
            continue;
        }

        for (ULONG adapter = 0; adapter < STACK_ADAPTERS_MAX; adapter++)
        {
            if (stack->adapters[adapter].open && stack->adapters[adapter].core != NULL)
            {
                LONG device = session_device_known(stack, adapter, &bond->key.address, bond->key.kind);
                BOOL wanted = (BOOL)(service_wanted(stack, bond) &&
                                     (device == STACK_NO_DEVICE || !stack->devices[device].apart));

                (void)core_bond_reconnect(stack->adapters[adapter].core, &bond->key.address, bond->key.kind, wanted);
            }
        }
    }
}

/**
 * services_device_ready() - A paired device is connected: offer it to the watchers.
 * @stack: the stack
 * @device: the device's slot
 */
void services_device_ready(struct Stack *stack, LONG device)
{
    for (ULONG index = 0; index < STACK_WATCHES_MAX; index++)
    {
        const struct StackWatch *watch = &stack->watches[index];

        if (watch->used)
        {
            service_offer(stack, device, watch->uuid, watch->session);
        }
    }
    service_run(&stack->adapters[stack->devices[device].adapter]);
}

/**
 * service_watch_slot() - Find a session's watch of a service, or a free slot for it.
 * @stack: the stack
 * @session: the session's slot
 * @uuid: the service
 *
 * Return: the watch, in use when the session watches the service already; NULL when every slot is in use.
 */
static struct StackWatch *service_watch_slot(struct Stack *stack, LONG session, UWORD uuid)
{
    struct StackWatch *free = NULL;

    for (ULONG index = 0; index < STACK_WATCHES_MAX; index++)
    {
        struct StackWatch *watch = &stack->watches[index];

        if (watch->used && watch->session == session && watch->uuid == uuid)
        {
            return watch;
        }
        if (!watch->used && free == NULL)
        {
            free = watch;
        }
    }

    return free;
}

/**
 * service_watch() - HaraldWatchService(): tell a session of the paired devices with a service.
 * @stack: the stack
 * @handle: the session
 * @uuid: the service
 *
 * The devices connected now are offered at once.
 *
 * Return: HARALD_OK or a HaraldError.
 */
static LONG service_watch(struct Stack *stack, ULONG handle, const struct HaraldUUID *uuid)
{
    LONG session = session_slot(stack, handle);
    LONG service = service_uuid16(uuid);

    if (session == HANDLE_NO_SLOT)
    {
        return HARALD_ERROR_HANDLE;
    }
    if (service < 0)
    {
        return HARALD_ERROR_ARGUMENT;
    }

    struct StackWatch *watch = service_watch_slot(stack, session, (UWORD)service);

    if (watch == NULL)
    {
        return HARALD_ERROR_MEMORY;
    }
    if (watch->used)
    {
        return HARALD_OK;
    }
    watch->session = session;
    watch->uuid = (UWORD)service;
    watch->used = TRUE;
    services_reconnect(stack);
    for (ULONG slot = 0; slot < STACK_DEVICES_MAX; slot++)
    {
        const struct StackDevice *device = &stack->devices[slot];

        if (stack->deviceSlots[slot].used && (device->bonded || device->sessionPaired) && device->link != STACK_NO_LINK)
        {
            service_offer(stack, (LONG)slot, (UWORD)service, session);
            service_run(&stack->adapters[device->adapter]);
        }
    }

    return HARALD_OK;
}

/**
 * service_query() - HaraldQueryServices(): ask a device for the records of a service.
 * @stack: the stack
 * @handle: the session
 * @target: the device
 * @uuid: the service
 *
 * The device is connected to first when it is not.
 *
 * Return: the request number, or a HaraldError.
 */
static LONG service_query(struct Stack *stack, ULONG handle, ULONG target, const struct HaraldUUID *uuid)
{
    LONG session = session_slot(stack, handle);
    LONG device = pairing_device(stack, target);
    LONG service = service_uuid16(uuid);

    if (session == HANDLE_NO_SLOT || device == STACK_NO_DEVICE)
    {
        return HARALD_ERROR_HANDLE;
    }
    if (service < 0 || stack->devices[device].device.kind != CORE_ADDRESS_CLASSIC)
    {
        return HARALD_ERROR_ARGUMENT;
    }

    LONG result = pairing_connect(stack, device);
    struct StackSearch *search = result == HARALD_OK ? service_queue(stack, session, device, (UWORD)service) : NULL;

    if (result != HARALD_OK)
    {
        return result;
    }
    if (search == NULL)
    {
        return HARALD_ERROR_MEMORY;
    }
    search->request = stack->nextRequest;
    stack->nextRequest = stack->nextRequest == 0x7FFFFFFF ? 1 : stack->nextRequest + 1;
    service_run(&stack->adapters[stack->devices[device].adapter]);

    return search->request;
}

/**
 * service_get() - HaraldGetServices(): copy out the answer to a session's last query.
 * @stack: the stack
 * @arguments: the session, the request, where to, how much fits
 *
 * Return: the answer's whole length in octets, or a HaraldError; HARALD_ERROR_ARGUMENT when the
 * request is not the session's last query.
 */
static LONG service_get(struct Stack *stack, const ULONG *arguments)
{
    struct ExecBase *SysBase = stack->base->sysBase;
    LONG slot = session_slot(stack, arguments[0]);
    UBYTE *to = (UBYTE *)arguments[2];

    if (slot == HANDLE_NO_SLOT)
    {
        return HARALD_ERROR_HANDLE;
    }

    const struct StackSession *session = &stack->sessions[slot];

    if (session->servicesRequest != (LONG)arguments[1] || session->servicesRequest == 0)
    {
        return HARALD_ERROR_ARGUMENT;
    }
    if (to != NULL && session->services != NULL)
    {
        CopyMem(session->services, to, arguments[3] < session->servicesLength ? arguments[3] : session->servicesLength);
    }

    return (LONG)session->servicesLength;
}

/**
 * service_bond() - Find the bond of the device a data call names.
 * @stack: the stack
 * @arguments: the session, the device
 * @bond: set to the bond
 *
 * Return: HARALD_OK, or a HaraldError; HARALD_ERROR_NOT_PAIRED for a device without a bond.
 */
static LONG service_bond(struct Stack *stack, const ULONG *arguments, struct Bond **bond)
{
    LONG device = pairing_device(stack, arguments[1]);

    if (session_slot(stack, arguments[0]) == HANDLE_NO_SLOT || device == STACK_NO_DEVICE)
    {
        return HARALD_ERROR_HANDLE;
    }
    *bond = pairing_device_bond(stack, device);

    return *bond != NULL ? HARALD_OK : HARALD_ERROR_NOT_PAIRED;
}

/**
 * service_set_data() - HaraldSetDeviceData(): keep a block of data with a paired device.
 * @stack: the stack
 * @arguments: the session, the device, the tag, the data, its length
 *
 * Return: HARALD_OK or a HaraldError; HARALD_ERROR_MEMORY when the device holds as many blocks as it can.
 */
static LONG service_set_data(struct Stack *stack, const ULONG *arguments)
{
    struct Bond *bond;
    LONG result = service_bond(stack, arguments, &bond);
    const UBYTE *from = (const UBYTE *)arguments[3];
    ULONG length = arguments[4];

    if (result != HARALD_OK)
    {
        return result;
    }
    if (length > BOND_DATA_SIZE || (length != 0 && from == NULL))
    {
        return HARALD_ERROR_ARGUMENT;
    }

    struct BondData *data = bonds_data(bond, (UWORD)arguments[2], (BOOL)(length != 0));

    if (data == NULL)
    {
        return length != 0 ? HARALD_ERROR_MEMORY : HARALD_OK;
    }
    data->length = (UWORD)length;
    memcpy(data->octets, from, length);
    bondfile_save(stack);

    return HARALD_OK;
}

/**
 * service_get_data() - HaraldGetDeviceData(): copy out a block of data kept with a paired device.
 * @stack: the stack
 * @arguments: the session, the device, the tag, where to, how much fits
 *
 * Return: the block's whole length in octets, 0 when there is none, or a HaraldError.
 */
static LONG service_get_data(struct Stack *stack, const ULONG *arguments)
{
    struct Bond *bond;
    LONG result = service_bond(stack, arguments, &bond);
    UBYTE *to = (UBYTE *)arguments[3];

    if (result != HARALD_OK)
    {
        return result;
    }

    const struct BondData *data = bonds_data(bond, (UWORD)arguments[2], FALSE);

    if (data == NULL)
    {
        return 0;
    }
    if (to != NULL)
    {
        memcpy(to, data->octets, arguments[4] < data->length ? arguments[4] : data->length);
    }

    return data->length;
}

/**
 * services_call() - Do the work of one of the service calls.
 * @stack: the stack
 * @call: the call
 *
 * Return: the call's result; HARALD_ERROR_ARGUMENT for a function that is none.
 */
LONG services_call(struct Stack *stack, struct StackCall *call)
{
    const ULONG *arguments = call->arguments;

    switch (call->function)
    {
    case STACK_WATCH_SERVICE:
        return service_watch(stack, arguments[0], (const struct HaraldUUID *)arguments[1]);
    case STACK_QUERY_SERVICES:
        return service_query(stack, arguments[0], arguments[1], (const struct HaraldUUID *)arguments[2]);
    case STACK_GET_SERVICES:
        return service_get(stack, arguments);
    case STACK_SET_DEVICE_DATA:
        return service_set_data(stack, arguments);
    case STACK_GET_DEVICE_DATA:
        return service_get_data(stack, arguments);
    default:
        return gatt_call(stack, call);
    }
}

/**
 * services_done() - The core's service search ended: finish the query that ran and start the next.
 * @adapter: the adapter
 * @status: an enum CoreSdpStatus
 */
void services_done(struct StackAdapter *adapter, UBYTE status)
{
    struct Stack *stack = adapter->stack;
    ULONG index = (ULONG)(adapter - stack->adapters);
    const UBYTE *data = NULL;
    ULONG length = core_sdp_result(adapter->core, &data);

    for (ULONG slot = 0; slot < STACK_SEARCHES_MAX; slot++)
    {
        struct StackSearch *search = &stack->searches[slot];

        if (search->used && search->running && stack->devices[search->device].adapter == index)
        {
            service_finish(stack, search, status, data, length);
        }
    }
    service_run(adapter);
}

/**
 * services_link_up() - A connection came up: a query that waited for it can start.
 * @adapter: the adapter
 */
void services_link_up(struct StackAdapter *adapter)
{
    service_run(adapter);
}

/**
 * services_link_down() - A device's connection is gone or never came up: its waiting queries have failed.
 * @adapter: the adapter
 * @device: the device's slot
 *
 * The core ends the query that runs itself.
 */
void services_link_down(struct StackAdapter *adapter, LONG device)
{
    struct Stack *stack = adapter->stack;

    for (ULONG slot = 0; slot < STACK_SEARCHES_MAX; slot++)
    {
        struct StackSearch *search = &stack->searches[slot];

        if (search->used && !search->running && search->device == device)
        {
            service_finish(stack, search, CORE_SDP_CHANNEL, NULL, 0);
        }
    }
}

/**
 * services_adapter_removed() - An adapter's controller is gone: so are the queries of its devices.
 * @adapter: the adapter, about to be closed
 */
void services_adapter_removed(struct StackAdapter *adapter)
{
    struct Stack *stack = adapter->stack;
    ULONG index = (ULONG)(adapter - stack->adapters);

    for (ULONG slot = 0; slot < STACK_SEARCHES_MAX; slot++)
    {
        struct StackSearch *search = &stack->searches[slot];

        if (search->used && stack->devices[search->device].adapter == index)
        {
            search->running = FALSE;
            service_finish(stack, search, CORE_SDP_CHANNEL, NULL, 0);
        }
    }
}

/**
 * services_session_closed() - A session closes: its watches end, its queries are nobody's, its answer is freed.
 * @stack: the stack
 * @session: the session's slot
 *
 * A query under way runs on for what the bond can remember of it.
 */
void services_session_closed(struct Stack *stack, LONG session)
{
    struct ExecBase *SysBase = stack->base->sysBase;
    struct StackSession *closing = &stack->sessions[session];

    for (ULONG index = 0; index < STACK_WATCHES_MAX; index++)
    {
        if (stack->watches[index].session == session)
        {
            stack->watches[index].used = FALSE;
        }
    }
    for (ULONG slot = 0; slot < STACK_SEARCHES_MAX; slot++)
    {
        if (stack->searches[slot].used && stack->searches[slot].session == session)
        {
            stack->searches[slot].session = STACK_NO_SESSION;
        }
    }
    if (closing->services != NULL)
    {
        FreeMem(closing->services, closing->servicesLength);
        closing->services = NULL;
    }
    services_reconnect(stack);
}
