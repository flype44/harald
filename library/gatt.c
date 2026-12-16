/* SPDX-License-Identifier: MPL-2.0 */
/*
 * gatt.c - the clients' requests to LE devices' attribute servers, and the
 * values those devices send on their own.
 *
 * The core runs one request per connection; the requests wait here in the
 * order they were made, so no client sees "busy". A request to a device
 * that is not connected connects first. One to a paired device waits until
 * the connection is encrypted, as such a device shows little without.
 *
 * A session that wants a device's notifications names the attribute
 * handles they come from. While any session does, the device's connection
 * is kept although it carries no channel.
 *
 * The stack itself asks through here whether a paired LE device has a
 * watched service (services.c).
 */

#include <proto/exec.h>

#include <string.h>

#include "library/harald_private.h"

_Static_assert(sizeof(struct HaraldGattService) == sizeof(struct CoreGattService), "HaraldGattService");
_Static_assert(sizeof(struct HaraldGattCharacteristic) == sizeof(struct CoreGattCharacteristic),
               "HaraldGattCharacteristic");
_Static_assert(sizeof(struct HaraldGattDescriptor) == sizeof(struct CoreGattDescriptor), "HaraldGattDescriptor");
_Static_assert(HARALD_GATT_COMMAND == (ULONG)CORE_GATT_COMMAND, "HaraldGattKind");
_Static_assert(HARALD_GATT_LINK_LOST == (ULONG)CORE_GATT_LINK_LOST, "HaraldGattStatus");

#define UUID16_AT 2u        /* where the 16 bits sit in the UUID of a 16-bit identifier */
#define HANDLE_LAST 0xFFFFu /* the last attribute handle there can be */

/* The Bluetooth base UUID; a 16-bit identifier replaces its third and fourth octet. */
static const UBYTE gattBase[HARALD_UUID_SIZE] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
                                                 0x80, 0x00, 0x00, 0x80, 0x5F, 0x9B, 0x34, 0xFB};

/**
 * gatt_free() - Free a request's slot and the value it carried.
 * @stack: the stack
 * @request: the request
 */
static void gatt_free(struct Stack *stack, struct StackGatt *request)
{
    struct ExecBase *SysBase = stack->base->sysBase;

    if (request->value != NULL)
    {
        FreeMem(request->value, request->what.length);
    }
    memset(request, 0, sizeof(*request));
}

/**
 * gatt_finish() - A request ended: tell who asked, and free it.
 * @stack: the stack
 * @request: the request
 * @status: an enum CoreGattStatus
 * @error: the attribute protocol's error code, with CORE_GATT_ERROR
 * @data: the result, with CORE_GATT_OK
 * @length: its length in octets
 *
 * A session gets the result with the event that completes its request.
 * The stack's own question, whether a device has a service, goes to
 * services.c when the device answered it.
 */
static void gatt_finish(struct Stack *stack, struct StackGatt *request, UBYTE status, UBYTE error, const UBYTE *data,
                        ULONG length)
{
    LONG session = request->session;
    LONG device = request->device;
    LONG number = request->request;
    UWORD probe = request->probe;

    gatt_free(stack, request);
    if (session == STACK_NO_SESSION)
    {
        if (probe != 0 && status == CORE_GATT_OK)
        {
            services_probed(stack, device, probe, (BOOL)(length != 0));
        }
        return;
    }

    struct StackEvent *event = session_event_new(stack, status == CORE_GATT_OK ? length : 0);

    if (event == NULL)
    {
        return;
    }
    event->event.kind = HARALD_EVENT_REQUEST_COMPLETE;
    event->event.adapter = handle_of(&stack->adapterHandles, stack->devices[device].adapter);
    event->event.device = handle_of(&stack->deviceHandles, (ULONG)device);
    event->event.request = number;
    event->event.error = status == CORE_GATT_OK ? HARALD_OK : HARALD_ERROR_DEVICE;
    event->event.status = status;
    event->event.value = error;
    if (status == CORE_GATT_OK && length != 0)
    {
        event->event.data = (UBYTE *)(event + 1);
        event->event.length = length;
        memcpy(event + 1, data, length);
    }
    session_event_put(stack, (ULONG)session, event);
}

/**
 * gatt_ready() - Tell whether a device's connection can take a request now.
 * @stack: the stack
 * @device: the device's slot
 *
 * Return: TRUE when it is up and, for a paired device, encrypted.
 */
static BOOL gatt_ready(struct Stack *stack, LONG device)
{
    const struct StackDevice *entry = &stack->devices[device];
    struct CoreLink info;

    if (entry->link == STACK_NO_LINK || !core_link(stack->adapters[entry->adapter].core, (ULONG)entry->link, &info))
    {
        return FALSE;
    }

    return (BOOL)(info.state == CORE_LINK_UP && (!entry->bonded || info.encrypted));
}

/**
 * gatt_next() - Find the oldest request that can start.
 * @stack: the stack
 * @adapter: the adapter's slot
 *
 * Return: the request, NULL when none can: a device's requests run one
 * at a time, on a connection that is ready for them.
 */
static struct StackGatt *gatt_next(struct Stack *stack, ULONG adapter)
{
    struct StackGatt *next = NULL;

    for (ULONG slot = 0; slot < STACK_GATT_MAX; slot++)
    {
        struct StackGatt *request = &stack->gatt[slot];
        BOOL waiting = (BOOL)(request->used && !request->running && stack->devices[request->device].adapter == adapter);

        if (waiting && !stack->devices[request->device].gattBusy && gatt_ready(stack, request->device) &&
            (next == NULL || request->order < next->order))
        {
            next = request;
        }
    }

    return next;
}

/**
 * gatt_run() - Start every request of an adapter that can start.
 * @adapter: the adapter
 */
void gatt_run(struct StackAdapter *adapter)
{
    struct Stack *stack = adapter->stack;
    struct StackGatt *request;

    while ((request = gatt_next(stack, (ULONG)(adapter - stack->adapters))) != NULL)
    {
        struct StackDevice *device = &stack->devices[request->device];

        if (core_gatt_request(adapter->core, (ULONG)device->link, &request->what) == CORE_OK)
        {
            request->running = TRUE;
            device->gattBusy = TRUE;
        }
        else
        {
            gatt_finish(stack, request, CORE_GATT_LINK_LOST, 0, NULL, 0);
        }
    }
}

/**
 * gatt_queue() - Queue a request.
 * @stack: the stack
 * @session: who asks, STACK_NO_SESSION for the stack itself
 * @device: the device's slot
 * @what: the request; its value is copied
 *
 * Return: the request, NULL when the queue is full or there is no memory for the value.
 */
static struct StackGatt *gatt_queue(struct Stack *stack, LONG session, LONG device, const struct CoreGattRequest *what)
{
    struct ExecBase *SysBase = stack->base->sysBase;

    for (ULONG slot = 0; slot < STACK_GATT_MAX; slot++)
    {
        struct StackGatt *request = &stack->gatt[slot];

        if (request->used)
        {
            continue;
        }
        memset(request, 0, sizeof(*request));
        request->what = *what;
        if (what->length != 0)
        {
            request->value = AllocMem(what->length, MEMF_PUBLIC);
            if (request->value == NULL)
            {
                return NULL;
            }
            memcpy(request->value, what->data, what->length);
        }
        request->what.data = request->value;
        request->session = session;
        request->device = device;
        request->order = ++stack->searchOrder;
        request->used = TRUE;
        return request;
    }

    return NULL;
}

/**
 * gatt_probe() - Ask a paired LE device whether it has a service, for the watchers.
 * @stack: the stack
 * @device: the device's slot, connected
 * @uuid: the service's 16-bit UUID
 *
 * services_probed() follows when the device has answered. A question
 * already waiting is not asked twice.
 */
void gatt_probe(struct Stack *stack, LONG device, UWORD uuid)
{
    struct CoreGattRequest what;

    for (ULONG slot = 0; slot < STACK_GATT_MAX; slot++)
    {
        const struct StackGatt *request = &stack->gatt[slot];

        if (request->used && request->device == device && request->probe == uuid)
        {
            return;
        }
    }
    memset(&what, 0, sizeof(what));
    what.kind = CORE_GATT_SERVICES;
    what.filtered = TRUE;
    what.first = 1;
    what.last = HANDLE_LAST;
    memcpy(what.uuid, gattBase, sizeof(what.uuid));
    what.uuid[UUID16_AT] = (UBYTE)(uuid >> 8);
    what.uuid[UUID16_AT + 1] = (UBYTE)uuid;

    struct StackGatt *request = gatt_queue(stack, STACK_NO_SESSION, device, &what);

    if (request != NULL)
    {
        request->probe = uuid;
        gatt_run(&stack->adapters[stack->devices[device].adapter]);
    }
}

/**
 * gatt_value_usable() - Check the value a client wants written.
 * @from: the client's request
 *
 * Return: TRUE when there is one of a length an attribute can have.
 */
static BOOL gatt_value_usable(const struct HaraldGattRequest *from)
{
    return (BOOL)(from->data != NULL && from->length != 0 && from->length <= HARALD_GATT_VALUE_SIZE);
}

/**
 * gatt_check() - Check a client's request and turn it into the core's.
 * @from: the client's request
 * @what: where the core's goes
 *
 * Return: FALSE for a request that makes no sense.
 */
static BOOL gatt_check(const struct HaraldGattRequest *from, struct CoreGattRequest *what)
{
    BOOL write = (BOOL)(from->kind == HARALD_GATT_WRITE || from->kind == HARALD_GATT_COMMAND);
    BOOL ranged = (BOOL)(from->kind <= HARALD_GATT_DESCRIPTORS);

    if (from->kind > HARALD_GATT_COMMAND || from->first == 0 || (ranged && from->last < from->first))
    {
        return FALSE;
    }
    if (write && !gatt_value_usable(from))
    {
        return FALSE;
    }
    memset(what, 0, sizeof(*what));
    what->kind = from->kind;
    what->filtered = (BOOL)(from->filtered != 0);
    what->first = from->first;
    what->last = from->last;
    memcpy(what->uuid, from->uuid.octets, sizeof(what->uuid));
    what->data = write ? from->data : NULL;
    what->length = write ? from->length : 0;

    return TRUE;
}

/**
 * gatt_request() - HaraldGattRequest(): ask an LE device's attribute server for something.
 * @stack: the stack
 * @handle: the session
 * @target: the device
 * @from: the request
 *
 * The device is connected to first when it is not.
 *
 * Return: the request number, or a HaraldError.
 */
static LONG gatt_request(struct Stack *stack, ULONG handle, ULONG target, const struct HaraldGattRequest *from)
{
    LONG session = session_slot(stack, handle);
    LONG device = pairing_device(stack, target);
    struct CoreGattRequest what;

    if (session == HANDLE_NO_SLOT || device == STACK_NO_DEVICE)
    {
        return HARALD_ERROR_HANDLE;
    }
    if (from == NULL || stack->devices[device].device.kind == CORE_ADDRESS_CLASSIC || !gatt_check(from, &what))
    {
        return HARALD_ERROR_ARGUMENT;
    }

    LONG result = pairing_connect(stack, device);
    struct StackGatt *request = result == HARALD_OK ? gatt_queue(stack, session, device, &what) : NULL;

    if (result != HARALD_OK)
    {
        return result;
    }
    if (request == NULL)
    {
        return HARALD_ERROR_MEMORY;
    }
    request->request = stack->nextRequest;
    stack->nextRequest = stack->nextRequest == 0x7FFFFFFF ? 1 : stack->nextRequest + 1;
    result = request->request;
    gatt_run(&stack->adapters[stack->devices[device].adapter]);

    return result;
}

/**
 * gatt_hold() - Keep a device's connection while a session takes its notifications, and let it go after.
 * @stack: the stack
 * @device: the device's slot
 */
static void gatt_hold(struct Stack *stack, LONG device)
{
    const struct StackDevice *entry = &stack->devices[device];
    BOOL held = FALSE;

    for (ULONG slot = 0; slot < STACK_NOTIFIES_MAX; slot++)
    {
        held = (BOOL)(held || (stack->notifies[slot].used && stack->notifies[slot].device == device));
    }
    if (entry->link != STACK_NO_LINK)
    {
        (void)core_link_hold(stack->adapters[entry->adapter].core, (ULONG)entry->link, held);
    }
}

/**
 * gatt_notify_slot() - Find a session's wish for a device's notifications, or a free slot for one.
 * @stack: the stack
 * @session: the session's slot
 * @device: the device's slot
 *
 * Return: the slot, in use when the session has a wish for the device; NULL when every slot is in use.
 */
static struct StackNotify *gatt_notify_slot(struct Stack *stack, LONG session, LONG device)
{
    struct StackNotify *free = NULL;

    for (ULONG slot = 0; slot < STACK_NOTIFIES_MAX; slot++)
    {
        struct StackNotify *notify = &stack->notifies[slot];

        if (notify->used && notify->session == session && notify->device == device)
        {
            return notify;
        }
        if (!notify->used && free == NULL)
        {
            free = notify;
        }
    }

    return free;
}

/**
 * gatt_notify() - HaraldGattNotify(): take the values a device sends from a range of attribute handles.
 * @stack: the stack
 * @arguments: the session, the device, the first handle, the last handle
 *
 * A session has one range per device; a new one replaces it, and a first
 * handle of 0 ends it.
 *
 * Return: HARALD_OK or a HaraldError.
 */
static LONG gatt_notify(struct Stack *stack, const ULONG *arguments)
{
    LONG session = session_slot(stack, arguments[0]);
    LONG device = pairing_device(stack, arguments[1]);
    ULONG first = arguments[2];
    ULONG last = arguments[3];

    if (session == HANDLE_NO_SLOT || device == STACK_NO_DEVICE)
    {
        return HARALD_ERROR_HANDLE;
    }
    if (stack->devices[device].device.kind == CORE_ADDRESS_CLASSIC || last > HANDLE_LAST || (first != 0 && last < first))
    {
        return HARALD_ERROR_ARGUMENT;
    }

    struct StackNotify *notify = gatt_notify_slot(stack, session, device);

    if (notify == NULL)
    {
        return first != 0 ? HARALD_ERROR_MEMORY : HARALD_OK;
    }
    notify->session = session;
    notify->device = device;
    notify->first = (UWORD)first;
    notify->last = (UWORD)last;
    notify->used = (BOOL)(first != 0);
    gatt_hold(stack, device);

    return HARALD_OK;
}

/**
 * gatt_call() - Do the work of one of the attribute calls.
 * @stack: the stack
 * @call: the call
 *
 * Return: the call's result; what is no attribute call is passed on.
 */
LONG gatt_call(struct Stack *stack, struct StackCall *call)
{
    const ULONG *arguments = call->arguments;

    switch (call->function)
    {
    case STACK_GATT_REQUEST:
        return gatt_request(stack, arguments[0], arguments[1], (const struct HaraldGattRequest *)arguments[2]);
    case STACK_GATT_NOTIFY:
        return gatt_notify(stack, arguments);
    default:
        return records_call(stack, call);
    }
}

/**
 * gatt_done() - The core's request on a connection ended: finish it and start what waited.
 * @adapter: the adapter
 * @link: the link's number
 * @status: an enum CoreGattStatus
 */
static void gatt_done(struct StackAdapter *adapter, ULONG link, UBYTE status)
{
    struct Stack *stack = adapter->stack;
    LONG device = link < CORE_LINKS_MAX ? adapter->linkDevices[link] : STACK_NO_DEVICE;
    const UBYTE *data = NULL;
    ULONG length = core_gatt_result(adapter->core, link, &data);
    UBYTE error = core_gatt_error(adapter->core, link);

    if (device == STACK_NO_DEVICE)
    {
        return;
    }
    stack->devices[device].gattBusy = FALSE;
    for (ULONG slot = 0; slot < STACK_GATT_MAX; slot++)
    {
        struct StackGatt *request = &stack->gatt[slot];

        if (request->used && request->running && request->device == device)
        {
            gatt_finish(stack, request, status, error, data, length);
        }
    }
    gatt_run(adapter);
}

/**
 * gatt_value() - A device sent a value on its own: hand it to the sessions that take it.
 * @adapter: the adapter
 * @link: the link's number
 */
static void gatt_value(struct StackAdapter *adapter, ULONG link)
{
    struct Stack *stack = adapter->stack;
    LONG device = link < CORE_LINKS_MAX ? adapter->linkDevices[link] : STACK_NO_DEVICE;
    UBYTE value[HARALD_GATT_VALUE_SIZE];
    UWORD handle = 0;
    ULONG length = core_gatt_receive(adapter->core, link, &handle, value, sizeof(value));

    for (ULONG slot = 0; slot < STACK_NOTIFIES_MAX && handle != 0 && device != STACK_NO_DEVICE; slot++)
    {
        const struct StackNotify *notify = &stack->notifies[slot];
        BOOL wanted = (BOOL)(notify->used && notify->device == device && handle >= notify->first && handle <= notify->last);
        struct StackEvent *event = wanted ? session_event_new(stack, length) : NULL;

        if (event != NULL)
        {
            event->event.kind = HARALD_EVENT_GATT_VALUE;
            event->event.adapter = handle_of(&stack->adapterHandles, (ULONG)(adapter - stack->adapters));
            event->event.device = handle_of(&stack->deviceHandles, (ULONG)device);
            event->event.value = handle;
            event->event.data = (UBYTE *)(event + 1);
            event->event.length = length;
            memcpy(event + 1, value, length);
            session_event_put(stack, (ULONG)notify->session, event);
        }
    }
}

/**
 * gatt_core_event() - Take the core's events about attribute requests and values.
 * @adapter: the adapter
 * @event: the core's event
 */
void gatt_core_event(struct StackAdapter *adapter, const struct CoreEvent *event)
{
    if (event->kind == CORE_EVENT_GATT_DONE)
    {
        gatt_done(adapter, event->subject, event->status);
    }
    else if (event->kind == CORE_EVENT_GATT_VALUE)
    {
        gatt_value(adapter, event->subject);
    }
}

/**
 * gatt_link_up() - A device is connected: keep its connection when a session takes its notifications.
 * @adapter: the adapter
 * @device: the device's slot
 */
void gatt_link_up(struct StackAdapter *adapter, LONG device)
{
    struct Stack *stack = adapter->stack;

    stack->devices[device].gattBusy = FALSE;
    gatt_hold(stack, device);
    gatt_run(adapter);
}

/**
 * gatt_fail() - End every request that matches.
 * @stack: the stack
 * @adapter: the adapter's slot the requests' devices must be on
 * @device: the device's slot, STACK_NO_DEVICE for every device
 */
static void gatt_fail(struct Stack *stack, ULONG adapter, LONG device)
{
    for (ULONG slot = 0; slot < STACK_GATT_MAX; slot++)
    {
        struct StackGatt *request = &stack->gatt[slot];

        if (request->used && stack->devices[request->device].adapter == adapter &&
            (device == STACK_NO_DEVICE || request->device == device))
        {
            gatt_finish(stack, request, CORE_GATT_LINK_LOST, 0, NULL, 0);
        }
    }
}

/**
 * gatt_link_down() - A device's connection is gone or never came up: its requests have failed.
 * @adapter: the adapter
 * @device: the device's slot
 */
void gatt_link_down(struct StackAdapter *adapter, LONG device)
{
    struct Stack *stack = adapter->stack;

    stack->devices[device].gattBusy = FALSE;
    gatt_fail(stack, (ULONG)(adapter - stack->adapters), device);
}

/**
 * gatt_adapter_removed() - An adapter's controller is gone: so are the requests to its devices.
 * @adapter: the adapter, about to be closed
 */
void gatt_adapter_removed(struct StackAdapter *adapter)
{
    struct Stack *stack = adapter->stack;

    gatt_fail(stack, (ULONG)(adapter - stack->adapters), STACK_NO_DEVICE);
}

/**
 * gatt_session_closed() - A session closes: its requests are nobody's and its notifications end.
 * @stack: the stack
 * @session: the session's slot
 *
 * A request under way runs on, as the core cannot take it back; its
 * result is thrown away.
 */
void gatt_session_closed(struct Stack *stack, LONG session)
{
    for (ULONG slot = 0; slot < STACK_GATT_MAX; slot++)
    {
        struct StackGatt *request = &stack->gatt[slot];

        if (request->used && request->session == session)
        {
            if (request->running)
            {
                request->session = STACK_NO_SESSION;
            }
            else
            {
                gatt_free(stack, request);
            }
        }
    }
    for (ULONG slot = 0; slot < STACK_NOTIFIES_MAX; slot++)
    {
        struct StackNotify *notify = &stack->notifies[slot];

        if (notify->used && notify->session == session)
        {
            notify->used = FALSE;
            gatt_hold(stack, notify->device);
        }
    }
}
