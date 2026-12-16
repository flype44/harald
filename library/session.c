/* SPDX-License-Identifier: MPL-2.0 */
/*
 * session.c - sessions, the work of the clients' calls, the events sent to
 * clients, and the table of devices.
 *
 * Everything here runs in the stack process. A session owns what its
 * client started; closing it ends that. An event is a message the client
 * replies; a closed session is kept until its events are back.
 */

#include <exec/memory.h>
#include <proto/exec.h>

#include <string.h>

#include "library/harald_private.h"

#define MILLISECONDS 1000u /* in a second */

/**
 * session_any() - Whether a session is open, or a closed one still has events out.
 * @stack: the stack
 *
 * Return: TRUE when the stack cannot end yet.
 */
BOOL session_any(const struct Stack *stack)
{
    for (ULONG slot = 0; slot < STACK_SESSIONS_MAX; slot++)
    {
        if (stack->sessionSlots[slot].used)
        {
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * session_event_new() - Allocate an event, with room for a payload after it.
 * @stack: the stack
 * @extra: the payload's room in octets
 *
 * Return: the event, cleared; NULL without memory.
 */
struct StackEvent *session_event_new(struct Stack *stack, ULONG extra)
{
    struct ExecBase *SysBase = stack->base->sysBase;
    struct StackEvent *event = AllocMem(sizeof(*event) + extra, MEMF_PUBLIC | MEMF_CLEAR);

    if (event != NULL)
    {
        event->size = sizeof(*event) + extra;
    }

    return event;
}

/**
 * session_event_free() - Free an event.
 * @stack: the stack
 * @event: the event
 */
void session_event_free(struct Stack *stack, struct StackEvent *event)
{
    struct ExecBase *SysBase = stack->base->sysBase;

    FreeMem(event, event->size);
}

/**
 * session_event_put() - Send an event to a session.
 * @stack: the stack
 * @slot: the session's slot, open
 * @event: the event, filled in but for its message
 */
void session_event_put(struct Stack *stack, ULONG slot, struct StackEvent *event)
{
    struct ExecBase *SysBase = stack->base->sysBase;
    struct StackSession *session = &stack->sessions[slot];

    event->event.message.mn_Node.ln_Type = NT_MESSAGE;
    event->event.message.mn_ReplyPort = stack->eventPort;
    event->event.message.mn_Length = sizeof(struct HaraldEvent);
    event->session = (UWORD)slot;
    session->outstanding++;
    PutMsg(session->port, &event->event.message);
}

/**
 * session_send() - Send one event to one session.
 * @stack: the stack
 * @slot: the session's slot, open
 * @template: the event, without its message
 *
 * An event that there is no memory for is lost.
 */
void session_send(struct Stack *stack, ULONG slot, const struct HaraldEvent *template)
{
    struct StackEvent *event = session_event_new(stack, 0);

    if (event == NULL)
    {
        return;
    }
    event->event = *template;
    session_event_put(stack, slot, event);
}

/**
 * session_notify() - Tell one session, or all of them, that something happened.
 * @stack: the stack
 * @session: the session's slot, STACK_NO_SESSION for every open session
 * @kind: an enum HaraldEventKind
 * @adapter: the adapter it is about, or NULL
 * @device: the device it is about, or HARALD_HANDLE_NONE
 * @request: the request it completes, or 0
 * @error: HARALD_OK or an enum HaraldError
 * @status: the controller's status code with HARALD_ERROR_CONTROLLER
 */
void session_notify(struct Stack *stack, LONG session, ULONG kind, const struct StackAdapter *adapter,
                    HaraldHandle device, LONG request, LONG error, ULONG status)
{
    struct HaraldEvent event;

    memset(&event, 0, sizeof(event));
    event.kind = kind;
    event.adapter = adapter != NULL ? handle_of(&stack->adapterHandles, (ULONG)(adapter - stack->adapters))
                                    : HARALD_HANDLE_NONE;
    event.device = device;
    event.request = request;
    event.error = error;
    event.status = status;
    event.value = 0;

    for (ULONG slot = 0; slot < STACK_SESSIONS_MAX; slot++)
    {
        if (stack->sessionSlots[slot].used && !stack->sessions[slot].closed &&
            (session == STACK_NO_SESSION || session == (LONG)slot))
        {
            session_send(stack, slot, &event);
        }
    }
}

/**
 * session_question() - Send a pairing question to the agent, or withdraw the one it shows.
 * @stack: the stack
 * @adapter: the adapter
 * @device: the device the pairing is with
 * @kind: an enum HaraldQuestion
 * @number: the number to compare or to show
 */
void session_question(struct Stack *stack, const struct StackAdapter *adapter, HaraldHandle device, ULONG kind,
                      ULONG number)
{
    struct HaraldEvent event;

    if (stack->agentSession == STACK_NO_SESSION)
    {
        return;
    }
    memset(&event, 0, sizeof(event));
    event.kind = HARALD_EVENT_PAIRING_QUESTION;
    event.adapter = handle_of(&stack->adapterHandles, (ULONG)(adapter - stack->adapters));
    event.device = device;
    event.request = 0;
    event.error = HARALD_OK;
    event.status = kind;
    event.value = number;
    session_send(stack, (ULONG)stack->agentSession, &event);
}

/**
 * session_event_replied() - A client replied an event: free it.
 * @stack: the stack
 * @event: the event
 *
 * The last event of a closed session frees the session's slot.
 */
void session_event_replied(struct Stack *stack, struct StackEvent *event)
{
    ULONG slot = event->session;
    struct StackSession *session = &stack->sessions[slot];

    if (event->event.kind == HARALD_EVENT_CHANNEL_DATA)
    {
        channels_data_replied(stack, event->event.channel);
    }
    session_event_free(stack, event);
    session->outstanding--;
    if (session->closed && session->outstanding == 0)
    {
        handle_free(&stack->sessionHandles, slot);
    }
}

/**
 * session_slot() - Find the open session a handle names.
 * @stack: the stack
 * @handle: the handle a client gave
 *
 * Return: the session's slot, HANDLE_NO_SLOT for anything but an open session.
 */
LONG session_slot(const struct Stack *stack, ULONG handle)
{
    LONG slot = handle_slot(&stack->sessionHandles, handle);

    return slot != HANDLE_NO_SLOT && !stack->sessions[slot].closed ? slot : HANDLE_NO_SLOT;
}

/**
 * session_adapter() - Find the adapter a handle names.
 * @stack: the stack
 * @handle: the handle a client gave
 *
 * Return: the adapter, NULL for anything but an adapter.
 */
struct StackAdapter *session_adapter(struct Stack *stack, ULONG handle)
{
    LONG slot = handle_slot(&stack->adapterHandles, handle);

    return slot != HANDLE_NO_SLOT ? &stack->adapters[slot] : NULL;
}

/**
 * session_open() - HaraldOpenSession(): make a session and tell it of every adapter.
 * @stack: the stack
 * @port: the client's port for events
 *
 * Return: the session's handle, or a HaraldError.
 */
static LONG session_open(struct Stack *stack, struct MsgPort *port)
{
    LONG slot = port != NULL ? handle_take(&stack->sessionHandles) : HANDLE_NO_SLOT;

    if (port == NULL)
    {
        return HARALD_ERROR_ARGUMENT;
    }
    if (slot == HANDLE_NO_SLOT)
    {
        return HARALD_ERROR_MEMORY;
    }
    stack->sessions[slot].port = port;
    stack->sessions[slot].outstanding = 0;
    stack->sessions[slot].closed = FALSE;
    stack->sessions[slot].services = NULL;
    stack->sessions[slot].servicesLength = 0;
    stack->sessions[slot].servicesRequest = 0;
    for (ULONG index = 0; index < STACK_ADAPTERS_MAX; index++)
    {
        if (stack->adapters[index].open)
        {
            session_notify(stack, slot, HARALD_EVENT_ADAPTER_ADDED, &stack->adapters[index], HARALD_HANDLE_NONE, 0,
                           HARALD_OK, 0);
        }
    }

    return (LONG)handle_of(&stack->sessionHandles, (ULONG)slot);
}

/**
 * session_close() - HaraldCloseSession(): end what the session started and close it.
 * @stack: the stack
 * @handle: the session
 *
 * Return: HARALD_OK or HARALD_ERROR_HANDLE.
 */
static LONG session_close(struct Stack *stack, ULONG handle)
{
    LONG slot = session_slot(stack, handle);

    if (slot == HANDLE_NO_SLOT)
    {
        return HARALD_ERROR_HANDLE;
    }
    for (ULONG index = 0; index < STACK_ADAPTERS_MAX; index++)
    {
        struct StackAdapter *adapter = &stack->adapters[index];

        if (adapter->open && adapter->discoverySession == slot)
        {
            adapter->discoverySession = STACK_NO_SESSION;
            (void)core_discover_stop(adapter->core);
        }
    }
    pairing_session_closed(stack, slot);
    channels_session_closed(stack, slot);
    services_session_closed(stack, slot);
    gatt_session_closed(stack, slot);
    records_session_closed(stack, slot);
    stack->sessions[slot].closed = TRUE;
    if (stack->sessions[slot].outstanding == 0)
    {
        handle_free(&stack->sessionHandles, (ULONG)slot);
    }

    return HARALD_OK;
}

/**
 * session_get_adapters() - HaraldGetAdapters(): list the adapters' handles.
 * @stack: the stack
 * @handle: the session
 * @adapters: where the handles go
 * @max: how many fit there
 *
 * Return: how many adapters there are, or HARALD_ERROR_HANDLE.
 */
static LONG session_get_adapters(struct Stack *stack, ULONG handle, HaraldHandle *adapters, ULONG max)
{
    LONG count = 0;

    if (session_slot(stack, handle) == HANDLE_NO_SLOT)
    {
        return HARALD_ERROR_HANDLE;
    }
    for (ULONG index = 0; index < STACK_ADAPTERS_MAX; index++)
    {
        if (stack->adapters[index].open)
        {
            if ((ULONG)count < max && adapters != NULL)
            {
                adapters[count] = handle_of(&stack->adapterHandles, index);
            }
            count++;
        }
    }

    return count;
}

/**
 * session_reverse() - Copy octets in the opposite order: wire order to the order people read.
 * @to: where to
 * @from: where from
 * @length: how many
 */
static void session_reverse(UBYTE *to, const UBYTE *from, ULONG length)
{
    for (ULONG index = 0; index < length; index++)
    {
        to[index] = from[length - 1 - index];
    }
}

/**
 * session_copy_text() - Copy a string into a fixed field, always terminated.
 * @to: the field
 * @size: its size in octets
 * @from: the string, or NULL for none
 */
static void session_copy_text(char *to, ULONG size, const char *from)
{
    ULONG index = 0;

    while (from != NULL && index < size - 1 && from[index] != '\0')
    {
        to[index] = from[index];
        index++;
    }
    to[index] = '\0';
}

/**
 * session_copy_out() - Copy a structure to a client: as much as the client's version holds.
 * @stack: the stack
 * @to: the client's structure
 * @size: its size as the client knows it
 * @from: the structure as this library knows it
 * @fromSize: its size
 *
 * Return: HARALD_OK, HARALD_ERROR_ARGUMENT without a structure.
 */
static LONG session_copy_out(struct Stack *stack, APTR to, ULONG size, CONST_APTR from, ULONG fromSize)
{
    struct ExecBase *SysBase = stack->base->sysBase;

    if (to == NULL || size == 0)
    {
        return HARALD_ERROR_ARGUMENT;
    }
    CopyMem((APTR)from, to, size < fromSize ? size : fromSize);

    return HARALD_OK;
}

/**
 * session_get_adapter_info() - HaraldGetAdapterInfo().
 * @stack: the stack
 * @handle: the adapter
 * @to: the client's structure
 * @size: its size as the client knows it
 *
 * Return: HARALD_OK or a HaraldError.
 */
static LONG session_get_adapter_info(struct Stack *stack, ULONG handle, struct HaraldAdapterInfo *to, ULONG size)
{
    struct StackAdapter *adapter = session_adapter(stack, handle);
    struct HaraldAdapterInfo info;
    struct CoreInfo core;

    if (adapter == NULL)
    {
        return HARALD_ERROR_HANDLE;
    }
    core_info(adapter->core, &core);
    info.state = core.state;
    info.flags = core.degraded;
    session_reverse(info.address, core.address.octets, HARALD_ADDRESS_SIZE);
    info.hciVersion = core.hciVersion;
    info.lmpVersion = core.lmpVersion;
    info.hciRevision = core.hciRevision;
    info.lmpSubversion = core.lmpSubversion;
    info.manufacturer = core.manufacturer;
    info.usbVendor = adapter->query.usbVendor;
    info.usbProduct = adapter->query.usbProduct;
    info.unit = adapter->name.unit;
    session_copy_text(info.transport, sizeof(info.transport), adapter->name.device);
    session_copy_text(info.setup, sizeof(info.setup), core.setup);

    return session_copy_out(stack, to, size, &info, sizeof(info));
}

/**
 * session_pairing_flags() - What a device's flags say of its pairing.
 * @stack: the stack
 * @slot: the device's slot
 *
 * Return: HARALD_DEVICE_BONDED for a paired device, with HARALD_DEVICE_KEY_REFUSED when it refused its key.
 */
static UBYTE session_pairing_flags(struct Stack *stack, LONG slot)
{
    const struct Bond *bond = stack->devices[slot].bonded ? pairing_device_bond(stack, slot) : NULL;

    if (!stack->devices[slot].bonded)
    {
        return 0;
    }

    return (UBYTE)(HARALD_DEVICE_BONDED |
                   ((bond != NULL && (bond->key.flags & CORE_BOND_REFUSED)) ? HARALD_DEVICE_KEY_REFUSED : 0));
}

/**
 * session_level() - A signal level from a figure and the two figures that bound "good".
 * @value: the figure
 * @strong: from here on the signal is strong
 * @good: from here on it is good
 *
 * Return: an enum HaraldSignal.
 */
static UBYTE session_level(LONG value, LONG strong, LONG good)
{
    if (value >= strong)
    {
        return HARALD_SIGNAL_STRONG;
    }

    return value >= good ? HARALD_SIGNAL_GOOD : HARALD_SIGNAL_WEAK;
}

/**
 * session_signal() - Say how well a device is received.
 * @device: the device
 * @info: what the client gets; its flags and rssi set from the last search
 *
 * A connected device's signal is the controller's reading of its
 * connection: in dBm for an LE device, which replaces the search's figure;
 * for a BR/EDR device against the range the controller aims for, which
 * gives a level and no figure.
 */
static void session_signal(const struct StackDevice *device, struct HaraldDeviceInfo *info)
{
    BOOL connected = (BOOL)(device->link != STACK_NO_LINK && device->measured);

    if (connected && device->device.kind == CORE_ADDRESS_CLASSIC)
    {
        info->flags &= (UBYTE)~HARALD_DEVICE_RSSI;
        info->signal = session_level(device->linkRssi, 0, STACK_SIGNAL_NEAR);
        return;
    }
    if (connected)
    {
        info->flags |= HARALD_DEVICE_RSSI;
        info->rssi = device->linkRssi;
    }
    if (info->flags & HARALD_DEVICE_RSSI)
    {
        info->signal = session_level(info->rssi, STACK_SIGNAL_STRONG, STACK_SIGNAL_GOOD);
    }
}

/**
 * session_bond_info() - Say what a paired device's bond tells of it: its key and the services it has.
 * @stack: the stack
 * @slot: the device's slot
 * @info: what the client gets, cleared
 */
static void session_bond_info(struct Stack *stack, LONG slot, struct HaraldDeviceInfo *info)
{
    const struct Bond *bond = stack->devices[slot].bonded ? pairing_device_bond(stack, slot) : NULL;

    if (bond == NULL)
    {
        return;
    }
    info->key = core_bond_authenticated(&bond->key) ? HARALD_KEY_AUTHENTICATED : HARALD_KEY_UNAUTHENTICATED;
    for (ULONG index = 0; index < BOND_SERVICES_MAX && info->serviceCount < HARALD_DEVICE_SERVICES; index++)
    {
        if (bond->services[index].used && bond->services[index].present)
        {
            info->services[info->serviceCount++] = bond->services[index].uuid;
        }
    }
}

/**
 * session_get_device_info() - HaraldGetDeviceInfo().
 * @stack: the stack
 * @handle: the device
 * @to: the client's structure
 * @size: its size as the client knows it
 *
 * Return: HARALD_OK or a HaraldError.
 */
static LONG session_get_device_info(struct Stack *stack, ULONG handle, struct HaraldDeviceInfo *to, ULONG size)
{
    LONG slot = handle_slot(&stack->deviceHandles, handle);
    struct HaraldDeviceInfo info;

    if (slot == HANDLE_NO_SLOT)
    {
        return HARALD_ERROR_HANDLE;
    }

    const struct StackDevice *device = &stack->devices[slot];

    memset(&info, 0, sizeof(info));
    info.adapter = handle_of(&stack->adapterHandles, device->adapter);
    session_reverse(info.address, device->device.address.octets, HARALD_ADDRESS_SIZE);
    session_reverse(info.classOfDevice, device->device.classOfDevice, HARALD_CLASS_SIZE);
    info.flags = (UBYTE)((device->device.flags & (HARALD_DEVICE_RSSI | HARALD_DEVICE_NAME | HARALD_DEVICE_NAME_COMPLETE)) |
                         session_pairing_flags(stack, slot) |
                         (device->device.kind != CORE_ADDRESS_CLASSIC ? HARALD_DEVICE_LE : 0) |
                         (device->device.kind == CORE_ADDRESS_LE_RANDOM ? HARALD_DEVICE_RANDOM : 0) |
                         (device->link != STACK_NO_LINK ? HARALD_DEVICE_CONNECTED : 0));
    info.rssi = device->device.rssi;
    session_copy_text(info.name, sizeof(info.name), device->device.name);
    info.appearance = (device->device.flags & CORE_DEVICE_APPEARANCE) ? device->device.appearance : 0;
    info.connecting = (UBYTE)(device->connecting && device->link == STACK_NO_LINK);
    info.apart = (UBYTE)device->apart;
    session_signal(device, &info);
    info.heard = device->heard ? (stack_now(stack) - device->heardAt) / MILLISECONDS : HARALD_NOT_HEARD;
    session_bond_info(stack, slot, &info);

    return session_copy_out(stack, to, size, &info, sizeof(info));
}

/**
 * session_core_result() - Turn a core's refusal into the library's error.
 * @result: an enum CoreResult
 *
 * Return: an enum HaraldError.
 */
static LONG session_core_result(LONG result)
{
    switch (result)
    {
    case CORE_OK:
        return HARALD_OK;
    case CORE_ERROR_NOT_RUNNING:
        return HARALD_ERROR_ADAPTER;
    case CORE_ERROR_BUSY:
        return HARALD_ERROR_BUSY;
    case CORE_ERROR_FULL:
        return HARALD_ERROR_MEMORY;
    default:
        return HARALD_ERROR_ARGUMENT;
    }
}

/**
 * session_start_discovery() - HaraldStartDiscovery().
 * @stack: the stack
 * @session: the session
 * @handle: the adapter
 * @kinds: enum HaraldDiscover flags
 *
 * Return: the request number, or a HaraldError.
 */
static LONG session_start_discovery(struct Stack *stack, ULONG session, ULONG handle, ULONG kinds)
{
    LONG slot = session_slot(stack, session);
    struct StackAdapter *adapter = session_adapter(stack, handle);

    if (slot == HANDLE_NO_SLOT || adapter == NULL)
    {
        return HARALD_ERROR_HANDLE;
    }
    if (kinds == 0 || (kinds & ~(ULONG)(HARALD_DISCOVER_CLASSIC | HARALD_DISCOVER_LE)) != 0)
    {
        return HARALD_ERROR_ARGUMENT;
    }

    LONG result = session_core_result(core_discover(adapter->core, (UBYTE)kinds));

    if (result != HARALD_OK)
    {
        return result;
    }
    adapter->discoverySession = slot;
    adapter->discoveryRequest = stack->nextRequest;
    stack->nextRequest = stack->nextRequest == 0x7FFFFFFF ? 1 : stack->nextRequest + 1;

    return adapter->discoveryRequest;
}

/**
 * session_stop_discovery() - HaraldStopDiscovery().
 * @stack: the stack
 * @session: the session
 * @handle: the adapter
 *
 * Return: HARALD_OK or a HaraldError; HARALD_ERROR_BUSY when the session has no discovery running there.
 */
static LONG session_stop_discovery(struct Stack *stack, ULONG session, ULONG handle)
{
    LONG slot = session_slot(stack, session);
    struct StackAdapter *adapter = session_adapter(stack, handle);

    if (slot == HANDLE_NO_SLOT || adapter == NULL)
    {
        return HARALD_ERROR_HANDLE;
    }
    if (adapter->discoverySession != slot)
    {
        return HARALD_ERROR_BUSY;
    }

    return session_core_result(core_discover_stop(adapter->core));
}

/**
 * session_set_trace() - HaraldSetTrace().
 * @stack: the stack
 * @name: the trace file's name with its full path, NULL to stop tracing
 *
 * Return: HARALD_OK or HARALD_ERROR_FILE.
 */
static LONG session_set_trace(struct Stack *stack, CONST_STRPTR name)
{
    if (name == NULL)
    {
        trace_close(stack);
        return HARALD_OK;
    }

    return trace_open(stack, name);
}

/**
 * session_stop() - The STACK_STOP call: end the stack, or ask the open sessions to close.
 * @stack: the stack
 * @stopper: the task to tell when the stack has ended
 * @signals: the signals to tell it with
 *
 * Return: HARALD_OK, HARALD_ERROR_BUSY.
 */
static LONG session_stop(struct Stack *stack, struct Task *stopper, ULONG signals)
{
    if (session_any(stack))
    {
        session_notify(stack, STACK_NO_SESSION, HARALD_EVENT_STACK_STOPPING, NULL, HARALD_HANDLE_NONE, 0, HARALD_OK,
                       0);
        return HARALD_ERROR_BUSY;
    }
    stack->stopper = stopper;
    stack->stopperSignals = signals;
    stack->quit = TRUE;

    return HARALD_OK;
}

/**
 * session_call() - Do the work of one client call.
 * @stack: the stack
 * @call: the call; its result is set
 */
void session_call(struct Stack *stack, struct StackCall *call)
{
    const ULONG *arguments = call->arguments;

    switch (call->function)
    {
    case STACK_OPEN_SESSION:
        call->result = session_open(stack, (struct MsgPort *)arguments[0]);
        break;
    case STACK_CLOSE_SESSION:
        call->result = session_close(stack, arguments[0]);
        break;
    case STACK_GET_ADAPTERS:
        call->result = session_get_adapters(stack, arguments[0], (HaraldHandle *)arguments[1], arguments[2]);
        break;
    case STACK_GET_ADAPTER_INFO:
        call->result = session_get_adapter_info(stack, arguments[0], (APTR)arguments[1], arguments[2]);
        break;
    case STACK_START_DISCOVERY:
        call->result = session_start_discovery(stack, arguments[0], arguments[1], arguments[2]);
        break;
    case STACK_STOP_DISCOVERY:
        call->result = session_stop_discovery(stack, arguments[0], arguments[1]);
        break;
    case STACK_GET_DEVICE_INFO:
        call->result = session_get_device_info(stack, arguments[0], (APTR)arguments[1], arguments[2]);
        break;
    case STACK_SET_TRACE:
        call->result = session_set_trace(stack, (CONST_STRPTR)arguments[0]);
        break;
    case STACK_STOP:
        call->result = session_stop(stack, (struct Task *)arguments[0], arguments[1]);
        break;
    default:
        call->result = pairing_call(stack, call);
        break;
    }
}

/**
 * session_same_address() - Compare two device addresses.
 * @left: one address
 * @right: the other
 *
 * Return: TRUE when they are equal.
 */
static BOOL session_same_address(const struct CoreAddress *left, const struct CoreAddress *right)
{
    for (ULONG index = 0; index < CORE_ADDRESS_SIZE; index++)
    {
        if (left->octets[index] != right->octets[index])
        {
            return FALSE;
        }
    }

    return TRUE;
}

/**
 * session_device_idle() - Tell whether a device may give way to a new one.
 * @device: the device
 *
 * Return: TRUE when it is neither paired nor connected nor being connected to.
 */
static BOOL session_device_idle(const struct StackDevice *device)
{
    return (BOOL)(!device->bonded && !device->connecting && device->link == STACK_NO_LINK);
}

/**
 * session_device_find() - Find a device's slot, and the device that would give way to a new one.
 * @stack: the stack
 * @adapter: the adapter's slot
 * @address: the device's address
 * @kind: its enum CoreAddressKind
 * @oldest: set to the slot of the device heard of longest ago that is neither paired nor connected, or STACK_NO_DEVICE
 *
 * Return: the device's slot, STACK_NO_DEVICE when it is not in the table.
 */
static LONG session_device_find(const struct Stack *stack, ULONG adapter, const struct CoreAddress *address,
                                UBYTE kind, LONG *oldest)
{
    *oldest = STACK_NO_DEVICE;
    for (ULONG slot = 0; slot < STACK_DEVICES_MAX; slot++)
    {
        const struct StackDevice *device = &stack->devices[slot];

        if (!stack->deviceSlots[slot].used)
        {
            continue;
        }
        if (device->adapter == adapter && device->device.kind == kind &&
            session_same_address(&device->device.address, address))
        {
            return (LONG)slot;
        }
        if (session_device_idle(device) &&
            (*oldest == STACK_NO_DEVICE || device->lastSeen < stack->devices[*oldest].lastSeen))
        {
            *oldest = (LONG)slot;
        }
    }

    return STACK_NO_DEVICE;
}

/**
 * session_device_known() - Find a device's slot without making room for it.
 * @stack: the stack
 * @adapter: the adapter's slot
 * @address: the device's address
 * @kind: its enum CoreAddressKind
 *
 * Return: the device's slot, STACK_NO_DEVICE when it is not in the table.
 */
LONG session_device_known(const struct Stack *stack, ULONG adapter, const struct CoreAddress *address, UBYTE kind)
{
    LONG oldest;

    return session_device_find(stack, adapter, address, kind, &oldest);
}

/**
 * session_device() - Find a device's slot, or make room for it.
 * @stack: the stack
 * @adapter: the adapter's slot
 * @address: the device's address
 * @kind: its enum CoreAddressKind
 *
 * When the table is full, the device heard of longest ago gives way,
 * unless it is paired or connected; its handle is stale from then on.
 *
 * Return: the device's slot, STACK_NO_DEVICE when no slot can be had.
 */
LONG session_device(struct Stack *stack, ULONG adapter, const struct CoreAddress *address, UBYTE kind)
{
    LONG oldest;
    LONG slot = session_device_find(stack, adapter, address, kind, &oldest);

    if (slot != STACK_NO_DEVICE)
    {
        return slot;
    }
    slot = handle_take(&stack->deviceHandles);
    if (slot == HANDLE_NO_SLOT && oldest != STACK_NO_DEVICE)
    {
        handle_free(&stack->deviceHandles, (ULONG)oldest);
        slot = handle_take(&stack->deviceHandles);
    }
    if (slot == HANDLE_NO_SLOT)
    {
        return STACK_NO_DEVICE;
    }

    struct StackDevice *device = &stack->devices[slot];

    memset(device, 0, sizeof(*device));
    device->device.address = *address;
    device->device.kind = kind;
    device->adapter = (UBYTE)adapter;
    device->link = STACK_NO_LINK;
    device->lastSeen = ++stack->clock;

    return slot;
}

/**
 * session_device_changed() - Tell every session that more is known about a device.
 * @stack: the stack
 * @slot: the device's slot
 */
void session_device_changed(struct Stack *stack, ULONG slot)
{
    session_notify(stack, STACK_NO_SESSION, HARALD_EVENT_DEVICE_CHANGED, &stack->adapters[stack->devices[slot].adapter],
                   handle_of(&stack->deviceHandles, slot), 0, HARALD_OK, 0);
}

/**
 * session_device_event() - A core found a device or learned more about one.
 * @adapter: the adapter
 * @event: the core's event
 */
static void session_device_event(struct StackAdapter *adapter, const struct CoreEvent *event)
{
    struct Stack *stack = adapter->stack;
    struct CoreDevice found;

    if (!core_device(adapter->core, event->subject, &found))
    {
        return;
    }

    LONG slot = session_device(stack, (ULONG)(adapter - stack->adapters), &found.address, found.kind);

    if (slot == STACK_NO_DEVICE)
    {
        return;
    }

    struct StackDevice *device = &stack->devices[slot];

    device->device = found;
    device->lastSeen = ++stack->clock;
    device->heard = TRUE;
    device->heardAt = stack_now(stack);
    session_notify(stack, STACK_NO_SESSION,
                   event->kind == CORE_EVENT_DEVICE_FOUND ? HARALD_EVENT_DEVICE_FOUND : HARALD_EVENT_DEVICE_CHANGED,
                   adapter, handle_of(&stack->deviceHandles, (ULONG)slot), 0, HARALD_OK, 0);
}

/**
 * session_core_event() - Pass on what a core reports.
 * @adapter: the adapter
 * @event: the core's event
 */
void session_core_event(struct StackAdapter *adapter, const struct CoreEvent *event)
{
    struct Stack *stack = adapter->stack;

    switch (event->kind)
    {
    case CORE_EVENT_STATE:
        if (event->status == CORE_STATE_RUNNING)
        {
            pairing_adapter_running(adapter);
            channels_adapter_running(adapter);
        }
        records_adapter_state(adapter, event->status);
        session_notify(stack, STACK_NO_SESSION, HARALD_EVENT_ADAPTER_CHANGED, adapter, HARALD_HANDLE_NONE, 0,
                       HARALD_OK, 0);
        break;
    case CORE_EVENT_DEVICE_FOUND:
    case CORE_EVENT_DEVICE_CHANGED:
        session_device_event(adapter, event);
        break;
    case CORE_EVENT_DISCOVERY_DONE:
        if (adapter->discoverySession != STACK_NO_SESSION)
        {
            session_notify(stack, adapter->discoverySession, HARALD_EVENT_REQUEST_COMPLETE, adapter,
                           HARALD_HANDLE_NONE, adapter->discoveryRequest,
                           event->status != 0 ? HARALD_ERROR_CONTROLLER : HARALD_OK, event->status);
            adapter->discoverySession = STACK_NO_SESSION;
        }
        break;
    default:
        pairing_core_event(adapter, event);
        break;
    }
}

/**
 * session_adapter_removed() - An adapter's controller is gone: tell the clients and forget its devices.
 * @adapter: the adapter, about to be closed
 */
void session_adapter_removed(struct StackAdapter *adapter)
{
    struct Stack *stack = adapter->stack;
    ULONG index = (ULONG)(adapter - stack->adapters);

    if (adapter->discoverySession != STACK_NO_SESSION)
    {
        session_notify(stack, adapter->discoverySession, HARALD_EVENT_REQUEST_COMPLETE, adapter, HARALD_HANDLE_NONE,
                       adapter->discoveryRequest, HARALD_ERROR_ADAPTER, 0);
        adapter->discoverySession = STACK_NO_SESSION;
    }
    channels_adapter_removed(adapter);
    services_adapter_removed(adapter);
    gatt_adapter_removed(adapter);
    records_adapter_removed(adapter);
    for (ULONG slot = 0; slot < STACK_DEVICES_MAX; slot++)
    {
        if (stack->deviceSlots[slot].used && stack->devices[slot].adapter == index)
        {
            handle_free(&stack->deviceHandles, slot);
        }
    }
    session_notify(stack, STACK_NO_SESSION, HARALD_EVENT_ADAPTER_REMOVED, adapter, HARALD_HANDLE_NONE, 0, HARALD_OK,
                   0);
}
