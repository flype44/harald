/* SPDX-License-Identifier: MPL-2.0 */
/*
 * pairing.c - pairing with devices: the clients' requests, the agent that
 * answers the user's questions, and the bonds.
 *
 * The protocol is the core's. Here a pairing is a request of a session:
 * the device is connected to when it is not and paired with; the request
 * completes with the outcome. The link ends by itself when nothing uses it. Questions go to
 * the one session that registered as the agent. A key the core reports is
 * put into the bond table with what is known of the device, and the bond
 * file is written.
 */

#include <proto/exec.h>

#include <string.h>

#include <strutil.h>

#include "library/harald_private.h"

/**
 * pairing_device() - Find the device a handle names.
 * @stack: the stack
 * @handle: the handle a client gave
 *
 * Return: the device's slot, STACK_NO_DEVICE for anything but a device.
 */
LONG pairing_device(const struct Stack *stack, ULONG handle)
{
    LONG slot = handle_slot(&stack->deviceHandles, handle);

    return slot != HANDLE_NO_SLOT ? slot : STACK_NO_DEVICE;
}

/**
 * pairing_bond() - Find the bond a device has with an adapter.
 * @adapter: the adapter the device is reached through
 * @address: the device's address
 * @kind: its enum CoreAddressKind
 *
 * A bond is a key shared by one device and one adapter. A device paired
 * through two adapters has two bonds, and forgetting it on one leaves
 * the other's alone.
 *
 * Return: the bond, NULL when the device is not bonded with this adapter.
 */
struct Bond *pairing_bond(struct StackAdapter *adapter, const struct CoreAddress *address, UBYTE kind)
{
    struct Stack *stack = adapter->stack;
    struct CoreInfo info;

    if (adapter->core == NULL)
    {
        return NULL;
    }
    core_info(adapter->core, &info);
    for (ULONG index = 0; index < CORE_BONDS_MAX; index++)
    {
        struct Bond *bond = &stack->bonds[index];

        if (bond->used && bond->key.kind == kind &&
            memcmp(bond->key.address.octets, address->octets, CORE_ADDRESS_SIZE) == 0 &&
            memcmp(bond->adapter.octets, info.address.octets, CORE_ADDRESS_SIZE) == 0)
        {
            return bond;
        }
    }

    return NULL;
}

/**
 * pairing_device_bond() - Find the bond of a device in the table: the one with the device's adapter.
 * @stack: the stack
 * @device: the device's slot
 *
 * Return: the bond, NULL when the device is not bonded.
 */
struct Bond *pairing_device_bond(struct Stack *stack, LONG device)
{
    const struct CoreDevice *known = &stack->devices[device].device;

    return pairing_bond(&stack->adapters[stack->devices[device].adapter], &known->address, known->kind);
}

/**
 * pairing_finish() - End an adapter's pairing request and tell its session.
 * @adapter: the adapter
 * @status: the controller's status, 0 when the pairing succeeded
 *
 * The link made for the pairing is left to whoever uses it next; unused, it ends by itself.
 */
static void pairing_finish(struct StackAdapter *adapter, UBYTE status)
{
    struct Stack *stack = adapter->stack;
    LONG device = adapter->pairDevice;

    if (device == STACK_NO_DEVICE)
    {
        return;
    }
    adapter->pairDevice = STACK_NO_DEVICE;
    if (adapter->pairSession != STACK_NO_SESSION)
    {
        session_notify(stack, adapter->pairSession, HARALD_EVENT_REQUEST_COMPLETE, adapter,
                       handle_of(&stack->deviceHandles, (ULONG)device), adapter->pairRequest,
                       status != 0 ? HARALD_ERROR_CONTROLLER : HARALD_OK, status);
    }
    adapter->pairSession = STACK_NO_SESSION;
}

/**
 * pairing_core_result() - Turn a core's refusal into the library's error.
 * @result: an enum CoreResult
 *
 * Return: an enum HaraldError.
 */
LONG pairing_core_result(LONG result)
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
 * pairing_connect() - See to it that a device is connected, or on its way to be.
 * @stack: the stack
 * @device: the device's slot
 *
 * Return: HARALD_OK when its link is up or being made, or a HaraldError.
 */
LONG pairing_connect(struct Stack *stack, LONG device)
{
    struct StackDevice *entry = &stack->devices[device];

    if (entry->link != STACK_NO_LINK || entry->connecting)
    {
        return HARALD_OK;
    }

    LONG result = core_connect(stack->adapters[entry->adapter].core, &entry->device.address, entry->device.kind);

    if (result < 0)
    {
        return pairing_core_result(-result);
    }
    entry->connecting = TRUE;

    return HARALD_OK;
}

/**
 * pairing_pair() - HaraldPair(): connect to a device if need be, then pair with it.
 * @stack: the stack
 * @session: the session
 * @handle: the device
 *
 * Return: the request number, or a HaraldError.
 */
static LONG pairing_pair(struct Stack *stack, ULONG session, ULONG handle)
{
    LONG slot = session_slot(stack, session);
    LONG device = pairing_device(stack, handle);

    if (slot == HANDLE_NO_SLOT || device == STACK_NO_DEVICE)
    {
        return HARALD_ERROR_HANDLE;
    }

    struct StackAdapter *adapter = &stack->adapters[stack->devices[device].adapter];
    LONG link = stack->devices[device].link;
    LONG result;

    if (adapter->pairDevice != STACK_NO_DEVICE)
    {
        return HARALD_ERROR_BUSY;
    }
    if (link != STACK_NO_LINK)
    {
        result = pairing_core_result(core_pair(adapter->core, (ULONG)link));
    }
    else
    {
        result = pairing_connect(stack, device);
    }
    if (result != HARALD_OK)
    {
        return result;
    }
    adapter->pairDevice = device;
    adapter->pairSession = slot;
    adapter->pairRequest = stack->nextRequest;
    stack->nextRequest = stack->nextRequest == 0x7FFFFFFF ? 1 : stack->nextRequest + 1;

    return adapter->pairRequest;
}

/**
 * pairing_set_agent() - Tell every adapter's core whether somebody answers questions.
 * @stack: the stack
 */
static void pairing_set_agent(struct Stack *stack)
{
    for (ULONG index = 0; index < STACK_ADAPTERS_MAX; index++)
    {
        if (stack->adapters[index].open)
        {
            core_set_agent(stack->adapters[index].core, (BOOL)(stack->agentSession != STACK_NO_SESSION));
        }
    }
}

/**
 * pairing_register_agent() - HaraldRegisterAgent().
 * @stack: the stack
 * @session: the session
 *
 * Return: HARALD_OK, HARALD_ERROR_HANDLE, or HARALD_ERROR_BUSY when another session is the agent.
 */
static LONG pairing_register_agent(struct Stack *stack, ULONG session)
{
    LONG slot = session_slot(stack, session);

    if (slot == HANDLE_NO_SLOT)
    {
        return HARALD_ERROR_HANDLE;
    }
    if (stack->agentSession != STACK_NO_SESSION && stack->agentSession != slot)
    {
        return HARALD_ERROR_BUSY;
    }
    stack->agentSession = slot;
    pairing_set_agent(stack);

    return HARALD_OK;
}

/**
 * pairing_answer() - HaraldAnswerPairing().
 * @stack: the stack
 * @arguments: the session, the device, accept, the number, the PIN
 *
 * Return: HARALD_OK or a HaraldError; only the agent may answer.
 */
static LONG pairing_answer(struct Stack *stack, const ULONG *arguments)
{
    LONG slot = session_slot(stack, arguments[0]);
    LONG device = pairing_device(stack, arguments[1]);

    if (slot == HANDLE_NO_SLOT || device == STACK_NO_DEVICE || slot != stack->agentSession)
    {
        return HARALD_ERROR_HANDLE;
    }
    if (stack->devices[device].link == STACK_NO_LINK)
    {
        return HARALD_ERROR_BUSY;
    }

    return pairing_core_result(core_answer(stack->adapters[stack->devices[device].adapter].core,
                                           (ULONG)stack->devices[device].link, (BOOL)(arguments[2] != 0),
                                           arguments[3], (const char *)arguments[4]));
}

/**
 * pairing_forget() - HaraldForget(): remove a device's bond and end its connection.
 * @stack: the stack
 * @session: the session
 * @handle: the device
 *
 * Return: HARALD_OK or HARALD_ERROR_HANDLE.
 */
static LONG pairing_forget(struct Stack *stack, ULONG session, ULONG handle)
{
    LONG device = pairing_device(stack, handle);

    if (session_slot(stack, session) == HANDLE_NO_SLOT || device == STACK_NO_DEVICE)
    {
        return HARALD_ERROR_HANDLE;
    }

    struct StackDevice *entry = &stack->devices[device];
    struct StackAdapter *adapter = &stack->adapters[entry->adapter];
    struct Bond *bond = pairing_device_bond(stack, device);

    (void)core_bond_remove(adapter->core, &entry->device.address, entry->device.kind);
    if (bond != NULL)
    {
        memset(bond, 0, sizeof(*bond));
        bondfile_save(stack);
    }
    if (entry->link != STACK_NO_LINK)
    {
        (void)core_disconnect(adapter->core, (ULONG)entry->link);
    }
    entry->bonded = FALSE;
    session_device_changed(stack, (ULONG)device);

    return HARALD_OK;
}

/**
 * pairing_reach() - HaraldConnect() and HaraldDisconnect(): connect to a paired device, or end its connection.
 * @stack: the stack
 * @session: the session
 * @handle: the device
 * @connect: TRUE to connect, FALSE to disconnect and keep the device apart
 *
 * Return: HARALD_OK or a HaraldError.
 */
static LONG pairing_reach(struct Stack *stack, ULONG session, ULONG handle, BOOL connect)
{
    LONG device = pairing_device(stack, handle);

    if (session_slot(stack, session) == HANDLE_NO_SLOT || device == STACK_NO_DEVICE)
    {
        return HARALD_ERROR_HANDLE;
    }

    struct StackDevice *entry = &stack->devices[device];
    LONG result = HARALD_OK;

    if (connect && !entry->bonded)
    {
        return HARALD_ERROR_NOT_PAIRED;
    }
    entry->apart = (BOOL)!connect;
    services_reconnect(stack);
    if (connect)
    {
        result = pairing_connect(stack, device);
    }
    else if (entry->link != STACK_NO_LINK)
    {
        (void)core_disconnect(stack->adapters[entry->adapter].core, (ULONG)entry->link);
    }
    session_device_changed(stack, (ULONG)device);

    return result;
}

/**
 * pairing_get_devices() - HaraldGetDevices(): list the devices' handles.
 * @stack: the stack
 * @session: the session
 * @devices: where the handles go
 * @max: how many fit there
 *
 * Return: how many devices there are, or HARALD_ERROR_HANDLE.
 */
static LONG pairing_get_devices(struct Stack *stack, ULONG session, HaraldHandle *devices, ULONG max)
{
    LONG count = 0;

    if (session_slot(stack, session) == HANDLE_NO_SLOT)
    {
        return HARALD_ERROR_HANDLE;
    }
    for (ULONG slot = 0; slot < STACK_DEVICES_MAX; slot++)
    {
        if (stack->deviceSlots[slot].used)
        {
            if ((ULONG)count < max && devices != NULL)
            {
                devices[count] = handle_of(&stack->deviceHandles, slot);
            }
            count++;
        }
    }

    return count;
}

/**
 * pairing_known() - Find a device the stack knows by its address alone.
 * @stack: the stack
 * @adapter: the adapter's slot
 * @address: the address
 *
 * Return: the device's slot, a BR/EDR device before an LE one; STACK_NO_DEVICE when there is none.
 */
static LONG pairing_known(const struct Stack *stack, ULONG adapter, const struct CoreAddress *address)
{
    static const UBYTE kinds[] = {CORE_ADDRESS_CLASSIC, CORE_ADDRESS_LE_PUBLIC, CORE_ADDRESS_LE_RANDOM};

    for (ULONG index = 0; index < sizeof(kinds); index++)
    {
        LONG device = session_device_known(stack, adapter, address, kinds[index]);

        if (device != STACK_NO_DEVICE)
        {
            return device;
        }
    }

    return STACK_NO_DEVICE;
}

/**
 * pairing_find_device() - HaraldFindDevice(): the handle of the device with an address.
 * @stack: the stack
 * @session: the session
 * @handle: the adapter
 * @address: the address, most significant octet first
 *
 * A device the stack knows is found whatever its kind. One it does not
 * know is taken to be a BR/EDR device: an LE device has to be discovered
 * first, as its address alone does not say how to reach it.
 *
 * Return: the device's handle, or a HaraldError.
 */
static LONG pairing_find_device(struct Stack *stack, ULONG session, ULONG handle, const UBYTE *address)
{
    struct StackAdapter *adapter = session_adapter(stack, handle);
    struct CoreAddress wire;

    if (session_slot(stack, session) == HANDLE_NO_SLOT || adapter == NULL)
    {
        return HARALD_ERROR_HANDLE;
    }
    if (address == NULL)
    {
        return HARALD_ERROR_ARGUMENT;
    }
    for (ULONG index = 0; index < CORE_ADDRESS_SIZE; index++)
    {
        wire.octets[index] = address[CORE_ADDRESS_SIZE - 1 - index];
    }

    LONG device = pairing_known(stack, (ULONG)(adapter - stack->adapters), &wire);

    if (device == STACK_NO_DEVICE)
    {
        device = session_device(stack, (ULONG)(adapter - stack->adapters), &wire, CORE_ADDRESS_CLASSIC);
    }

    return device != STACK_NO_DEVICE ? (LONG)handle_of(&stack->deviceHandles, (ULONG)device) : HARALD_ERROR_MEMORY;
}

/**
 * pairing_call() - Do the work of one of the pairing calls.
 * @stack: the stack
 * @call: the call
 *
 * Return: the call's result; what is no pairing call is passed on.
 */
LONG pairing_call(struct Stack *stack, struct StackCall *call)
{
    const ULONG *arguments = call->arguments;

    switch (call->function)
    {
    case STACK_GET_DEVICES:
        return pairing_get_devices(stack, arguments[0], (HaraldHandle *)arguments[1], arguments[2]);
    case STACK_FIND_DEVICE:
        return pairing_find_device(stack, arguments[0], arguments[1], (const UBYTE *)arguments[2]);
    case STACK_REGISTER_AGENT:
        return pairing_register_agent(stack, arguments[0]);
    case STACK_PAIR:
        return pairing_pair(stack, arguments[0], arguments[1]);
    case STACK_ANSWER_PAIRING:
        return pairing_answer(stack, arguments);
    case STACK_FORGET:
        return pairing_forget(stack, arguments[0], arguments[1]);
    case STACK_CONNECT:
        return pairing_reach(stack, arguments[0], arguments[1], TRUE);
    case STACK_DISCONNECT:
        return pairing_reach(stack, arguments[0], arguments[1], FALSE);
    default:
        return channels_call(stack, call);
    }
}

/**
 * pairing_session_closed() - A session closes: it is the agent no more, and its pairing is nobody's.
 * @stack: the stack
 * @session: the session's slot
 *
 * A pairing under way runs on; nobody is told how it ends.
 */
void pairing_session_closed(struct Stack *stack, LONG session)
{
    if (stack->agentSession == session)
    {
        stack->agentSession = STACK_NO_SESSION;
        pairing_set_agent(stack);
    }
    for (ULONG index = 0; index < STACK_ADAPTERS_MAX; index++)
    {
        if (stack->adapters[index].pairSession == session)
        {
            stack->adapters[index].pairSession = STACK_NO_SESSION;
        }
    }
}

/**
 * pairing_adapter_open() - An adapter's slot was taken: nothing is paired or connected on it.
 * @adapter: the adapter
 */
void pairing_adapter_open(struct StackAdapter *adapter)
{
    adapter->pairSession = STACK_NO_SESSION;
    adapter->pairDevice = STACK_NO_DEVICE;
    for (ULONG link = 0; link < CORE_LINKS_MAX; link++)
    {
        adapter->linkDevices[link] = STACK_NO_DEVICE;
    }
}

/**
 * pairing_adapter_running() - An adapter came up: give its core the bonds made with it.
 * @adapter: the adapter
 *
 * Each bonded device gets its place in the device table, and the sessions
 * open by now are told of it. A bond made with another adapter is of no
 * use to this one.
 */
void pairing_adapter_running(struct StackAdapter *adapter)
{
    struct Stack *stack = adapter->stack;
    struct CoreInfo info;

    core_info(adapter->core, &info);
    core_set_agent(adapter->core, (BOOL)(stack->agentSession != STACK_NO_SESSION));
    for (ULONG index = 0; index < CORE_BONDS_MAX; index++)
    {
        const struct Bond *bond = &stack->bonds[index];

        if (!bond->used || memcmp(bond->adapter.octets, info.address.octets, CORE_ADDRESS_SIZE) != 0)
        {
            continue;
        }
        (void)core_bond_add(adapter->core, &bond->key);

        LONG slot = session_device(stack, (ULONG)(adapter - stack->adapters), &bond->key.address, bond->key.kind);

        if (slot != STACK_NO_DEVICE)
        {
            struct StackDevice *device = &stack->devices[slot];

            device->bonded = TRUE;
            memcpy(device->device.classOfDevice, bond->classOfDevice, CORE_CLASS_SIZE);
            if (bond->appearance != 0)
            {
                device->device.appearance = bond->appearance;
                device->device.flags |= CORE_DEVICE_APPEARANCE;
            }
            if (bond->name[0] != '\0' && !(device->device.flags & CORE_DEVICE_NAME))
            {
                (void)strlcpy(device->device.name, bond->name, sizeof(device->device.name));
                device->device.flags |= CORE_DEVICE_NAME | CORE_DEVICE_NAME_COMPLETE;
            }
            session_device_changed(stack, (ULONG)slot);
        }
    }
    services_reconnect(stack);
}

/**
 * pairing_refile() - File the connected devices under the addresses their links have now.
 * @adapter: the adapter
 *
 * An LE device that pairs from behind a private address is known by its
 * identity address from then on; the core has renamed its link.
 */
static void pairing_refile(struct StackAdapter *adapter)
{
    struct Stack *stack = adapter->stack;
    struct CoreLink info;

    for (ULONG link = 0; link < CORE_LINKS_MAX; link++)
    {
        LONG device = adapter->linkDevices[link];

        if (device == STACK_NO_DEVICE || !core_link(adapter->core, link, &info) || info.state != CORE_LINK_UP)
        {
            continue;
        }

        struct CoreDevice *known = &stack->devices[device].device;

        if (known->kind != info.kind || memcmp(known->address.octets, info.address.octets, CORE_ADDRESS_SIZE) != 0)
        {
            known->address = info.address;
            known->kind = info.kind;
            session_device_changed(stack, (ULONG)device);
        }
    }
}

/**
 * pairing_bond_free() - Find a place for a new bond.
 * @stack: the stack
 *
 * Return: a bond not in use, NULL when the table is full.
 */
static struct Bond *pairing_bond_free(struct Stack *stack)
{
    for (ULONG index = 0; index < CORE_BONDS_MAX; index++)
    {
        if (!stack->bonds[index].used)
        {
            return &stack->bonds[index];
        }
    }

    return NULL;
}

/**
 * pairing_bond_marked() - Take a change of a bond's flags: the device refused its key, or took it again.
 * @stack: the stack
 * @bond: the device's bond as the table has it, or NULL
 * @key: the bond as the core has it now
 * @device: the device's slot, or STACK_NO_DEVICE
 *
 * What the services keep with the bond stays.
 *
 * Return: TRUE when the key is the one the table has, so that only its flags can have changed.
 */
static BOOL pairing_bond_marked(struct Stack *stack, struct Bond *bond, const struct CoreBond *key, LONG device)
{
    if (bond == NULL || memcmp(bond->key.key, key->key, CORE_KEY_SIZE) != 0)
    {
        return FALSE;
    }
    bond->key.flags = key->flags;
    bondfile_save(stack);
    if (device != STACK_NO_DEVICE)
    {
        session_device_changed(stack, (ULONG)device);
    }

    return TRUE;
}

/**
 * pairing_bond_changed() - The core made a link key: put it into the bond table and write the file.
 * @adapter: the adapter
 * @slot: the core's bond slot
 *
 * A slot the core emptied is a bond this side removed already.
 */
static void pairing_bond_changed(struct StackAdapter *adapter, ULONG slot)
{
    struct Stack *stack = adapter->stack;
    struct CoreBond key;
    struct CoreInfo info;

    if (!core_bond(adapter->core, slot, &key))
    {
        return;
    }

    pairing_refile(adapter);

    struct Bond *bond = pairing_bond(adapter, &key.address, key.kind);
    LONG device = session_device(stack, (ULONG)(adapter - stack->adapters), &key.address, key.kind);

    if (pairing_bond_marked(stack, bond, &key, device))
    {
        return;
    }
    bond = bond != NULL ? bond : pairing_bond_free(stack);
    if (bond == NULL)
    {
        return;
    }
    core_info(adapter->core, &info);
    memset(bond, 0, sizeof(*bond));
    bond->used = TRUE;
    bond->key = key;
    bond->adapter = info.address;
    if (device != STACK_NO_DEVICE)
    {
        struct StackDevice *entry = &stack->devices[device];

        memcpy(bond->classOfDevice, entry->device.classOfDevice, CORE_CLASS_SIZE);
        bond->appearance = (entry->device.flags & CORE_DEVICE_APPEARANCE) ? entry->device.appearance : 0;
        (void)strlcpy(bond->name, entry->device.name, sizeof(bond->name));
        entry->bonded = TRUE;
        entry->apart = FALSE;
        session_device_changed(stack, (ULONG)device);
    }
    bondfile_save(stack);
    if (device != STACK_NO_DEVICE && stack->devices[device].link != STACK_NO_LINK)
    {
        services_device_ready(stack, device);
    }
}

/**
 * pairing_link_up() - A connection came up: note whose it is, and pair when that is why it was made.
 * @adapter: the adapter
 * @link: the link's number
 */
static void pairing_link_up(struct StackAdapter *adapter, ULONG link)
{
    struct Stack *stack = adapter->stack;
    struct CoreLink info;

    if (link >= CORE_LINKS_MAX || !core_link(adapter->core, link, &info))
    {
        return;
    }

    LONG device = session_device(stack, (ULONG)(adapter - stack->adapters), &info.address, info.kind);

    adapter->linkDevices[link] = device;
    if (device == STACK_NO_DEVICE)
    {
        return;
    }
    stack->devices[device].link = (LONG)link;
    stack->devices[device].connecting = FALSE;
    session_device_changed(stack, (ULONG)device);
    if (adapter->pairDevice == device && core_pair(adapter->core, link) != CORE_OK)
    {
        pairing_finish(adapter, 0x1F);
    }
    channels_link_up(adapter, device);
    gatt_link_up(adapter, device);
    if (stack->devices[device].bonded)
    {
        services_device_ready(stack, device);
    }
    services_link_up(adapter);
}

/**
 * pairing_link_down() - A connection is gone, or never came up.
 * @adapter: the adapter
 * @link: the link's number
 * @reason: the controller's reason
 *
 * A pairing that waited for the connection has failed.
 */
static void pairing_link_down(struct StackAdapter *adapter, ULONG link, UBYTE reason)
{
    struct Stack *stack = adapter->stack;
    struct CoreLink info;
    LONG device = link < CORE_LINKS_MAX ? adapter->linkDevices[link] : STACK_NO_DEVICE;

    if (device == STACK_NO_DEVICE && link < CORE_LINKS_MAX && core_link(adapter->core, link, &info))
    {
        device = session_device_known(stack, (ULONG)(adapter - stack->adapters), &info.address, info.kind);
    }
    if (device == STACK_NO_DEVICE)
    {
        return;
    }
    adapter->linkDevices[link] = STACK_NO_DEVICE;
    stack->devices[device].link = STACK_NO_LINK;
    stack->devices[device].connecting = FALSE;
    stack->devices[device].sessionPaired = FALSE;
    stack->devices[device].measured = FALSE;
    session_device_changed(stack, (ULONG)device);
    channels_link_down(adapter, device);
    services_link_down(adapter, device);
    gatt_link_down(adapter, device);
    if (adapter->pairDevice == device)
    {
        pairing_finish(adapter, reason != 0 ? reason : 0x1F);
    }
}

/**
 * pairing_paired() - A pairing ended, or encryption with a stored key failed.
 * @adapter: the adapter
 * @link: the link's number
 * @status: the controller's status, 0 when the pairing succeeded
 *
 * An LE device paired with that has no bond gave no key to store: it is
 * paired while the connection lasts, and offered to the watchers as such.
 */
static void pairing_paired(struct StackAdapter *adapter, ULONG link, UBYTE status)
{
    struct Stack *stack = adapter->stack;
    LONG device = link < CORE_LINKS_MAX ? adapter->linkDevices[link] : STACK_NO_DEVICE;

    if (device == STACK_NO_DEVICE)
    {
        return;
    }
    if (device == adapter->pairDevice)
    {
        pairing_finish(adapter, status);
    }

    struct StackDevice *entry = &stack->devices[device];

    if (status == 0 && !entry->bonded && entry->device.kind != CORE_ADDRESS_CLASSIC)
    {
        entry->sessionPaired = TRUE;
        services_device_ready(stack, device);
    }
}

/**
 * pairing_signal() - A link changed: take its signal, and tell the sessions when it is news.
 * @adapter: the adapter
 * @link: the link's number
 */
static void pairing_signal(struct StackAdapter *adapter, ULONG link)
{
    struct Stack *stack = adapter->stack;
    LONG device = link < CORE_LINKS_MAX ? adapter->linkDevices[link] : STACK_NO_DEVICE;
    struct CoreLink info;

    if (device == STACK_NO_DEVICE || !core_link(adapter->core, link, &info) || !info.measured)
    {
        return;
    }

    struct StackDevice *entry = &stack->devices[device];

    if (!entry->measured || entry->linkRssi != info.rssi)
    {
        entry->measured = TRUE;
        entry->linkRssi = info.rssi;
        session_device_changed(stack, (ULONG)device);
    }
}

/**
 * pairing_connected() - Tell whether any device is connected.
 * @stack: the stack
 *
 * Return: TRUE when one is: its signal is worth reading.
 */
BOOL pairing_connected(const struct Stack *stack)
{
    for (ULONG slot = 0; slot < STACK_DEVICES_MAX; slot++)
    {
        if (stack->deviceSlots[slot].used && stack->devices[slot].link != STACK_NO_LINK)
        {
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * pairing_measure() - Ask every controller how well each connected device is received.
 * @stack: the stack
 *
 * The answers come as link changes (pairing_signal()).
 */
void pairing_measure(struct Stack *stack)
{
    for (ULONG slot = 0; slot < STACK_DEVICES_MAX; slot++)
    {
        const struct StackDevice *device = &stack->devices[slot];

        if (stack->deviceSlots[slot].used && device->link != STACK_NO_LINK)
        {
            (void)core_link_measure(stack->adapters[device->adapter].core, (ULONG)device->link);
        }
    }
}

/**
 * pairing_question() - The core asks the user something, or takes a question back: tell the agent.
 * @adapter: the adapter
 * @link: the link's number
 */
static void pairing_question(struct StackAdapter *adapter, ULONG link)
{
    struct Stack *stack = adapter->stack;
    struct CoreQuestion question;
    LONG device = link < CORE_LINKS_MAX ? adapter->linkDevices[link] : STACK_NO_DEVICE;

    if (device != STACK_NO_DEVICE && core_question(adapter->core, link, &question))
    {
        session_question(stack, adapter, handle_of(&stack->deviceHandles, (ULONG)device), question.kind,
                         question.number);
    }
}

/**
 * pairing_core_event() - Take the core's events about connections, pairing and keys.
 * @adapter: the adapter
 * @event: the core's event
 */
void pairing_core_event(struct StackAdapter *adapter, const struct CoreEvent *event)
{
    switch (event->kind)
    {
    case CORE_EVENT_LINK_UP:
        pairing_link_up(adapter, event->subject);
        break;
    case CORE_EVENT_LINK_DOWN:
        pairing_link_down(adapter, event->subject, event->status);
        break;
    case CORE_EVENT_PAIRING_QUESTION:
        pairing_question(adapter, event->subject);
        break;
    case CORE_EVENT_PAIRED:
        pairing_paired(adapter, event->subject, event->status);
        break;
    case CORE_EVENT_BOND_CHANGED:
        pairing_bond_changed(adapter, event->subject);
        break;
    case CORE_EVENT_LINK_CHANGED:
        pairing_refile(adapter);
        pairing_signal(adapter, event->subject);
        gatt_run(adapter);
        break;
    default:
        channels_core_event(adapter, event);
        break;
    }
}
