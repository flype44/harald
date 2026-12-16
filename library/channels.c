/* SPDX-License-Identifier: MPL-2.0 */
/*
 * channels.c - the clients' channels and listeners.
 *
 * The protocol is the core's. A channel here is a session's: it has a
 * handle, its events go to its session, and what it receives is handed
 * over as messages, a few at a time; the rest waits in the core until the
 * client replies.
 *
 * HaraldOpenChannel() on a device that is not connected asks for the
 * connection and opens the channel when it is up. A channel a client
 * closed keeps its slot until the core reports it gone, so that the
 * core's number cannot name two channels at once.
 */

#include <proto/exec.h>

#include <string.h>

#include "library/harald_private.h"

/**
 * channel_handle() - The handle of a channel.
 * @stack: the stack
 * @slot: the channel's slot
 *
 * Return: the handle.
 */
static HaraldHandle channel_handle(const struct Stack *stack, ULONG slot)
{
    return handle_of(&stack->channelHandles, slot);
}

/**
 * channel_event() - Tell a channel's session what happened to it.
 * @stack: the stack
 * @slot: the channel's slot
 * @kind: an enum HaraldEventKind
 * @status: the event's status
 * @value: the event's value
 * @listener: the listener's handle for a channel the device opened, or HARALD_HANDLE_NONE
 *
 * A channel whose session is gone, or closed it, tells nobody.
 */
static void channel_event(struct Stack *stack, ULONG slot, ULONG kind, ULONG status, ULONG value,
                          HaraldHandle listener)
{
    const struct StackChannel *channel = &stack->channels[slot];
    struct HaraldEvent event;

    if (channel->session == STACK_NO_SESSION || channel->closing)
    {
        return;
    }
    memset(&event, 0, sizeof(event));
    event.kind = kind;
    event.adapter = handle_of(&stack->adapterHandles, channel->adapter);
    event.device = handle_of(&stack->deviceHandles, (ULONG)channel->device);
    event.status = status;
    event.value = value;
    event.channel = channel_handle(stack, slot);
    event.listener = listener;
    session_send(stack, (ULONG)channel->session, &event);
}

/**
 * channel_end() - A channel is gone: tell its session and free its handle.
 * @stack: the stack
 * @slot: the channel's slot
 * @reason: an enum HaraldChannelReason
 */
static void channel_end(struct Stack *stack, ULONG slot, ULONG reason)
{
    channel_event(stack, slot, HARALD_EVENT_CHANNEL_CLOSED, reason, 0, HARALD_HANDLE_NONE);
    handle_free(&stack->channelHandles, slot);
}

/**
 * channel_start() - Open a channel on its device's connection, which is up.
 * @stack: the stack
 * @slot: the channel's slot
 *
 * Return: HARALD_OK, or a HaraldError when the core refuses.
 */
static LONG channel_start(struct Stack *stack, ULONG slot)
{
    struct StackChannel *channel = &stack->channels[slot];
    LONG link = stack->devices[channel->device].link;
    LONG number = core_channel_open(stack->adapters[channel->adapter].core, (ULONG)link, channel->psm,
                                    channel->security);

    if (number < 0)
    {
        return pairing_core_result(-number);
    }
    channel->number = number;

    return HARALD_OK;
}

/**
 * channel_new() - Take a slot for a channel.
 * @stack: the stack
 * @session: its session's slot
 * @device: its device's slot
 * @psm: the PSM
 * @security: an enum CoreSecurity
 *
 * Return: the slot, HANDLE_NO_SLOT when every one is in use.
 */
static LONG channel_new(struct Stack *stack, LONG session, LONG device, UWORD psm, UBYTE security)
{
    LONG slot = handle_take(&stack->channelHandles);

    if (slot != HANDLE_NO_SLOT)
    {
        struct StackChannel *channel = &stack->channels[slot];

        channel->session = session;
        channel->device = device;
        channel->number = STACK_NO_CHANNEL;
        channel->psm = psm;
        channel->security = security;
        channel->adapter = stack->devices[device].adapter;
        channel->outstanding = 0;
        channel->closing = FALSE;
    }

    return slot;
}

/**
 * channel_open() - HaraldOpenChannel(): open a channel to a device, connecting to it first if need be.
 * @stack: the stack
 * @session: the session
 * @handle: the device
 * @spec: which channel
 *
 * Return: the channel's handle, or a HaraldError.
 */
static LONG channel_open(struct Stack *stack, ULONG session, ULONG handle, const struct HaraldChannelSpec *spec)
{
    LONG owner = session_slot(stack, session);
    LONG device = pairing_device(stack, handle);

    if (owner == HANDLE_NO_SLOT || device == STACK_NO_DEVICE)
    {
        return HARALD_ERROR_HANDLE;
    }
    if (spec == NULL || spec->psm == 0 || spec->security > HARALD_SECURITY_HIGH)
    {
        return HARALD_ERROR_ARGUMENT;
    }

    LONG slot = channel_new(stack, owner, device, spec->psm, spec->security);

    if (slot == HANDLE_NO_SLOT)
    {
        return HARALD_ERROR_MEMORY;
    }

    LONG result = stack->devices[device].link != STACK_NO_LINK ? channel_start(stack, (ULONG)slot)
                                                               : pairing_connect(stack, device);

    if (result != HARALD_OK)
    {
        handle_free(&stack->channelHandles, (ULONG)slot);
        return result;
    }

    return (LONG)channel_handle(stack, (ULONG)slot);
}

/**
 * channel_listener() - Find the listener on a PSM.
 * @stack: the stack
 * @psm: the PSM
 *
 * Return: its slot, HANDLE_NO_SLOT when nobody listens on it.
 */
static LONG channel_listener(const struct Stack *stack, UWORD psm)
{
    for (ULONG slot = 0; slot < STACK_LISTENERS_MAX; slot++)
    {
        if (stack->listenerSlots[slot].used && stack->listeners[slot].psm == psm)
        {
            return (LONG)slot;
        }
    }

    return HANDLE_NO_SLOT;
}

/**
 * channel_listen() - HaraldListen(): take the channels devices open on a PSM.
 * @stack: the stack
 * @session: the session
 * @spec: which channels
 *
 * Every adapter listens, also one that appears later.
 *
 * Return: the listener's handle, HARALD_ERROR_BUSY when the PSM is listened on, or a HaraldError.
 */
static LONG channel_listen(struct Stack *stack, ULONG session, const struct HaraldChannelSpec *spec)
{
    LONG owner = session_slot(stack, session);

    if (owner == HANDLE_NO_SLOT)
    {
        return HARALD_ERROR_HANDLE;
    }
    if (spec == NULL || spec->psm == 0 || spec->security > HARALD_SECURITY_HIGH)
    {
        return HARALD_ERROR_ARGUMENT;
    }
    if (channel_listener(stack, spec->psm) != HANDLE_NO_SLOT)
    {
        return HARALD_ERROR_BUSY;
    }

    LONG slot = handle_take(&stack->listenerHandles);

    if (slot == HANDLE_NO_SLOT)
    {
        return HARALD_ERROR_MEMORY;
    }
    stack->listeners[slot].session = owner;
    stack->listeners[slot].psm = spec->psm;
    stack->listeners[slot].security = spec->security;
    for (ULONG index = 0; index < STACK_ADAPTERS_MAX; index++)
    {
        if (stack->adapters[index].open)
        {
            (void)core_listen(stack->adapters[index].core, spec->psm, spec->security);
        }
    }

    return (LONG)handle_of(&stack->listenerHandles, (ULONG)slot);
}

/**
 * channel_unlisten() - End a listener.
 * @stack: the stack
 * @slot: its slot
 *
 * The channels it took stay.
 */
static void channel_unlisten(struct Stack *stack, ULONG slot)
{
    for (ULONG index = 0; index < STACK_ADAPTERS_MAX; index++)
    {
        if (stack->adapters[index].open)
        {
            (void)core_unlisten(stack->adapters[index].core, stack->listeners[slot].psm);
        }
    }
    handle_free(&stack->listenerHandles, slot);
}

/**
 * channel_drop() - Close a channel for its client: its handle names nothing from now on.
 * @stack: the stack
 * @slot: the channel's slot
 *
 * A channel the core knows keeps its slot until the core reports it gone.
 */
static void channel_drop(struct Stack *stack, ULONG slot)
{
    struct StackChannel *channel = &stack->channels[slot];

    if (channel->number == STACK_NO_CHANNEL ||
        core_channel_close(stack->adapters[channel->adapter].core, (ULONG)channel->number) != CORE_OK)
    {
        handle_free(&stack->channelHandles, slot);
        return;
    }
    channel->closing = TRUE;
}

/**
 * channel_slot() - Find the channel a handle names.
 * @stack: the stack
 * @handle: the handle a client gave
 *
 * Return: its slot, HANDLE_NO_SLOT for anything but a channel that is not closed.
 */
static LONG channel_slot(const struct Stack *stack, ULONG handle)
{
    LONG slot = handle_slot(&stack->channelHandles, handle);

    return slot != HANDLE_NO_SLOT && !stack->channels[slot].closing ? slot : HANDLE_NO_SLOT;
}

/**
 * channel_close() - HaraldCloseChannel(): close a channel, or end a listener.
 * @stack: the stack
 * @handle: the channel or the listener
 *
 * Return: HARALD_OK or HARALD_ERROR_HANDLE.
 */
static LONG channel_close(struct Stack *stack, ULONG handle)
{
    LONG slot = channel_slot(stack, handle);
    LONG listener = handle_slot(&stack->listenerHandles, handle);

    if (slot != HANDLE_NO_SLOT)
    {
        channel_drop(stack, (ULONG)slot);
        return HARALD_OK;
    }
    if (listener != HANDLE_NO_SLOT)
    {
        channel_unlisten(stack, (ULONG)listener);
        return HARALD_OK;
    }

    return HARALD_ERROR_HANDLE;
}

/**
 * channel_send() - HaraldSend(): send a payload on an open channel.
 * @stack: the stack
 * @handle: the channel
 * @data: the payload
 * @length: its length in octets
 *
 * Return: HARALD_OK, HARALD_ERROR_FULL when there is no room now, or a HaraldError.
 */
static LONG channel_send(struct Stack *stack, ULONG handle, const UBYTE *data, ULONG length)
{
    LONG slot = channel_slot(stack, handle);

    if (slot == HANDLE_NO_SLOT)
    {
        return HARALD_ERROR_HANDLE;
    }

    const struct StackChannel *channel = &stack->channels[slot];

    if (data == NULL || channel->number == STACK_NO_CHANNEL)
    {
        return HARALD_ERROR_ARGUMENT;
    }

    LONG result = core_channel_send(stack->adapters[channel->adapter].core, (ULONG)channel->number, data, length);

    return result == CORE_ERROR_FULL ? HARALD_ERROR_FULL : pairing_core_result(result);
}

/**
 * channels_call() - Do the work of one of the channel calls.
 * @stack: the stack
 * @call: the call
 *
 * Return: the call's result; what is no channel call is passed on.
 */
LONG channels_call(struct Stack *stack, struct StackCall *call)
{
    const ULONG *arguments = call->arguments;

    switch (call->function)
    {
    case STACK_OPEN_CHANNEL:
        return channel_open(stack, arguments[0], arguments[1], (const struct HaraldChannelSpec *)arguments[2]);
    case STACK_LISTEN:
        return channel_listen(stack, arguments[0], (const struct HaraldChannelSpec *)arguments[1]);
    case STACK_SEND:
        return channel_send(stack, arguments[0], (const UBYTE *)arguments[1], arguments[2]);
    case STACK_CLOSE_CHANNEL:
        return channel_close(stack, arguments[0]);
    default:
        return services_call(stack, call);
    }
}

/**
 * channel_by_number() - Find the channel with a number of the core's.
 * @adapter: the adapter
 * @number: the core's channel number
 *
 * Return: its slot, HANDLE_NO_SLOT when no session has it.
 */
static LONG channel_by_number(const struct StackAdapter *adapter, ULONG number)
{
    const struct Stack *stack = adapter->stack;
    ULONG index = (ULONG)(adapter - stack->adapters);

    for (ULONG slot = 0; slot < STACK_CHANNELS_MAX; slot++)
    {
        const struct StackChannel *channel = &stack->channels[slot];

        if (stack->channelSlots[slot].used && channel->adapter == index && channel->number == (LONG)number)
        {
            return (LONG)slot;
        }
    }

    return HANDLE_NO_SLOT;
}

/**
 * channel_drain() - Hand a channel's received payloads to its session, as many as it may hold.
 * @stack: the stack
 * @slot: the channel's slot
 *
 * What is over stays in the core until the client replies some.
 */
static void channel_drain(struct Stack *stack, ULONG slot)
{
    struct StackChannel *channel = &stack->channels[slot];
    struct Core *core = stack->adapters[channel->adapter].core;

    while (channel->session != STACK_NO_SESSION && !channel->closing && channel->outstanding < STACK_CHANNEL_EVENTS)
    {
        struct StackEvent *event = session_event_new(stack, CORE_L2CAP_MTU);

        if (event == NULL)
        {
            return;
        }

        UBYTE *payload = (UBYTE *)(event + 1);
        ULONG length = core_channel_receive(core, (ULONG)channel->number, payload, CORE_L2CAP_MTU);

        if (length == 0)
        {
            session_event_free(stack, event);
            return;
        }
        event->event.kind = HARALD_EVENT_CHANNEL_DATA;
        event->event.adapter = handle_of(&stack->adapterHandles, channel->adapter);
        event->event.device = handle_of(&stack->deviceHandles, (ULONG)channel->device);
        event->event.channel = channel_handle(stack, slot);
        event->event.data = payload;
        event->event.length = length;
        channel->outstanding++;
        session_event_put(stack, (ULONG)channel->session, event);
    }
}

/**
 * channels_data_replied() - A client replied a payload: its channel may hand over another.
 * @stack: the stack
 * @handle: the channel the payload came on; it may be gone
 */
void channels_data_replied(struct Stack *stack, HaraldHandle handle)
{
    LONG slot = handle_slot(&stack->channelHandles, handle);

    if (slot != HANDLE_NO_SLOT && stack->channels[slot].outstanding > 0)
    {
        stack->channels[slot].outstanding--;
        channel_drain(stack, (ULONG)slot);
    }
}

/**
 * channel_incoming() - A device opened a channel on a PSM listened on: give it to the listener's session.
 * @adapter: the adapter
 * @number: the core's channel number
 *
 * A channel nobody can take is closed.
 */
static void channel_incoming(struct StackAdapter *adapter, ULONG number)
{
    struct Stack *stack = adapter->stack;
    struct CoreChannel info;
    LONG slot = HANDLE_NO_SLOT;

    if (core_channel(adapter->core, number, &info) && info.link < CORE_LINKS_MAX)
    {
        LONG listener = channel_listener(stack, info.psm);
        LONG device = adapter->linkDevices[info.link];

        if (listener != HANDLE_NO_SLOT && device != STACK_NO_DEVICE)
        {
            slot = channel_new(stack, stack->listeners[listener].session, device, info.psm,
                               stack->listeners[listener].security);
        }
        if (slot != HANDLE_NO_SLOT)
        {
            stack->channels[slot].number = (LONG)number;
            channel_event(stack, (ULONG)slot, HARALD_EVENT_CHANNEL_OPEN, 0, info.mtu,
                          handle_of(&stack->listenerHandles, (ULONG)listener));
            return;
        }
    }
    (void)core_channel_close(adapter->core, number);
}

/**
 * channel_opened() - The core reports a channel open.
 * @adapter: the adapter
 * @number: the core's channel number
 */
static void channel_opened(struct StackAdapter *adapter, ULONG number)
{
    struct Stack *stack = adapter->stack;
    LONG slot = channel_by_number(adapter, number);
    struct CoreChannel info;

    if (slot == HANDLE_NO_SLOT)
    {
        channel_incoming(adapter, number);
    }
    else if (core_channel(adapter->core, number, &info))
    {
        channel_event(stack, (ULONG)slot, HARALD_EVENT_CHANNEL_OPEN, 0, info.mtu, HARALD_HANDLE_NONE);
    }
}

/**
 * channels_core_event() - Take the core's events about channels; a service search's end is passed on.
 * @adapter: the adapter
 * @event: the core's event
 */
void channels_core_event(struct StackAdapter *adapter, const struct CoreEvent *event)
{
    struct Stack *stack = adapter->stack;
    LONG slot = channel_by_number(adapter, event->subject);

    switch (event->kind)
    {
    case CORE_EVENT_CHANNEL_OPEN:
        channel_opened(adapter, event->subject);
        break;
    case CORE_EVENT_CHANNEL_CLOSED:
        if (slot != HANDLE_NO_SLOT)
        {
            channel_end(stack, (ULONG)slot, event->status);
        }
        break;
    case CORE_EVENT_CHANNEL_DATA:
        if (slot != HANDLE_NO_SLOT)
        {
            channel_drain(stack, (ULONG)slot);
        }
        break;
    case CORE_EVENT_CHANNEL_WRITABLE:
        if (slot != HANDLE_NO_SLOT)
        {
            channel_event(stack, (ULONG)slot, HARALD_EVENT_CHANNEL_WRITABLE, 0, 0, HARALD_HANDLE_NONE);
        }
        break;
    case CORE_EVENT_SDP_DONE:
        services_done(adapter, event->status);
        break;
    default:
        gatt_core_event(adapter, event);
        break;
    }
}

/**
 * channels_link_up() - A device is connected: open the channels that waited for it.
 * @adapter: the adapter
 * @device: the device's slot
 */
void channels_link_up(struct StackAdapter *adapter, LONG device)
{
    struct Stack *stack = adapter->stack;

    for (ULONG slot = 0; slot < STACK_CHANNELS_MAX; slot++)
    {
        const struct StackChannel *channel = &stack->channels[slot];

        if (stack->channelSlots[slot].used && channel->device == device && channel->number == STACK_NO_CHANNEL &&
            channel_start(stack, slot) != HARALD_OK)
        {
            channel_end(stack, slot, HARALD_CHANNEL_REFUSED);
        }
    }
}

/**
 * channels_link_down() - A device's connection is gone or never came up: the channels that waited for it are closed.
 * @adapter: the adapter
 * @device: the device's slot
 *
 * The core reports the channels it knew itself.
 */
void channels_link_down(struct StackAdapter *adapter, LONG device)
{
    struct Stack *stack = adapter->stack;

    for (ULONG slot = 0; slot < STACK_CHANNELS_MAX; slot++)
    {
        const struct StackChannel *channel = &stack->channels[slot];

        if (stack->channelSlots[slot].used && channel->device == device && channel->number == STACK_NO_CHANNEL)
        {
            channel_end(stack, slot, HARALD_CHANNEL_LINK_LOST);
        }
    }
}

/**
 * channels_adapter_running() - An adapter came up: it listens on what is listened on.
 * @adapter: the adapter
 */
void channels_adapter_running(struct StackAdapter *adapter)
{
    const struct Stack *stack = adapter->stack;

    for (ULONG slot = 0; slot < STACK_LISTENERS_MAX; slot++)
    {
        if (stack->listenerSlots[slot].used)
        {
            (void)core_listen(adapter->core, stack->listeners[slot].psm, stack->listeners[slot].security);
        }
    }
}

/**
 * channels_adapter_removed() - An adapter's controller is gone, and every channel on it.
 * @adapter: the adapter, about to be closed
 */
void channels_adapter_removed(struct StackAdapter *adapter)
{
    struct Stack *stack = adapter->stack;
    ULONG index = (ULONG)(adapter - stack->adapters);

    for (ULONG slot = 0; slot < STACK_CHANNELS_MAX; slot++)
    {
        if (stack->channelSlots[slot].used && stack->channels[slot].adapter == index)
        {
            channel_end(stack, slot, HARALD_CHANNEL_LINK_LOST);
        }
    }
}

/**
 * channels_session_closed() - A session closes: its channels are closed and its listeners ended.
 * @stack: the stack
 * @session: the session's slot
 */
void channels_session_closed(struct Stack *stack, LONG session)
{
    for (ULONG slot = 0; slot < STACK_CHANNELS_MAX; slot++)
    {
        struct StackChannel *channel = &stack->channels[slot];

        if (stack->channelSlots[slot].used && channel->session == session)
        {
            channel->session = STACK_NO_SESSION;
            if (!channel->closing)
            {
                channel_drop(stack, slot);
            }
        }
    }
    for (ULONG slot = 0; slot < STACK_LISTENERS_MAX; slot++)
    {
        if (stack->listenerSlots[slot].used && stack->listeners[slot].session == session)
        {
            channel_unlisten(stack, slot);
        }
    }
}
