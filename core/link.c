/* SPDX-License-Identifier: MPL-2.0 */
/*
 * link.c - connections to devices.
 *
 *   FREE -> CONNECTING -> UP -> DISCONNECTING -> FREE     we page the device
 *   FREE -> ACCEPTING  -> UP                              the device pages us
 *
 * Every waiting state has a timeout. A link that goes down, or never comes
 * up, is reported once with CORE_EVENT_LINK_DOWN and its slot is free again;
 * what the slot held stays readable until it is used anew.
 */

#include "core/core_private.h"

#define PAGE_SCAN_REPETITION_UNKNOWN 2u /* R2: right for a device whose mode is not known */
#define LINK_EXTENDED_FEATURES_BIT 0x80u /* in the last octet of feature page 0: Extended features */
#define OCTET_BITS 8u                   /* bits in an octet */

/**
 * link_number() - A link's number as events carry it.
 * @link: the link
 *
 * Return: its index in the core's table.
 */
UWORD link_number(const struct Link *link)
{
    return (UWORD)(link - link->core->links);
}

/**
 * link_down() - A link is gone: tell the platform and free the slot.
 * @link: the link
 * @reason: the HCI status or reason
 */
void link_down(struct Link *link, UBYTE reason)
{
    struct Core *core = link->core;

    timer_cancel(&core->timers, &link->timer);
    timer_cancel(&core->timers, &link->idleTimer);
    link->state = CORE_LINK_FREE;
    security_link_down(core, link);
    l2cap_link_down(core, link);
    if (link->kind != CORE_ADDRESS_CLASSIC)
    {
        att_link_down(core, link);
        smp_link_down(core, link);
    }
    acl_link_down(core, link);
    core_post(core, CORE_EVENT_LINK_DOWN, reason, link_number(link));
    if (link->kind != CORE_ADDRESS_CLASSIC)
    {
        le_link_down(core, link);
    }
}

/**
 * link_reset() - The controller is torn down: every link is gone.
 * @core: the core
 */
void link_reset(struct Core *core)
{
    for (ULONG index = 0; index < CORE_LINKS_MAX; index++)
    {
        if (core->links[index].state != CORE_LINK_FREE)
        {
            link_down(&core->links[index], HCI_UNSPECIFIED_ERROR);
        }
    }
}

/**
 * link_send_disconnect() - Send Disconnect for a connection handle.
 * @core: the core
 * @handle: the Connection_Handle
 * @reason: the reason the device is given
 * @done: what runs when the command ends, or NULL
 * @context: its argument
 *
 * Return: FALSE when the command queue is full.
 */
BOOL link_send_disconnect(struct Core *core, UWORD handle, UBYTE reason, CommandDone done, APTR context)
{
    struct HciDisconnect *disconnect = command_new(core, HCI_DISCONNECT, sizeof(*disconnect));

    if (disconnect == NULL)
    {
        return FALSE;
    }
    disconnect->handle = le16(handle);
    disconnect->reason = reason;
    command_send(core, done, context);

    return TRUE;
}

/**
 * link_timed_out() - A waiting state's timeout: the link is given up.
 * @context: the link
 *
 * A page that is still under way is cancelled, so that the controller
 * does not bring up a connection nobody waits for.
 */
static void link_timed_out(APTR context)
{
    struct Link *link = context;
    UBYTE reason = HCI_LOCAL_HOST_TERMINATED;

    if (link->state == CORE_LINK_CONNECTING && link->kind != CORE_ADDRESS_CLASSIC)
    {
        le_link_timed_out(link->core, link);
        reason = HCI_PAGE_TIMEOUT;
    }
    else if (link->state == CORE_LINK_CONNECTING)
    {
        (void)command_send_address(link->core, HCI_CREATE_CONNECTION_CANCEL, link->address.octets);
        reason = HCI_PAGE_TIMEOUT;
    }
    else if (link->state == CORE_LINK_ACCEPTING)
    {
        reason = HCI_ACCEPT_TIMEOUT;
    }
    link_down(link, reason);
}

/**
 * link_by_identity() - Find the link to a device.
 * @core: the core
 * @address: the device's address
 * @kind: its enum CoreAddressKind
 *
 * Return: the link, NULL when there is none.
 */
struct Link *link_by_identity(struct Core *core, const UBYTE *address, UBYTE kind)
{
    for (ULONG index = 0; index < CORE_LINKS_MAX; index++)
    {
        struct Link *link = &core->links[index];

        if (link->state != CORE_LINK_FREE && link->kind == kind && core_same_address(link->address.octets, address))
        {
            return link;
        }
    }

    return NULL;
}

/**
 * link_by_address() - Find the BR/EDR link to a device.
 * @core: the core
 * @address: the device's address
 *
 * Return: the link, NULL when there is none.
 */
struct Link *link_by_address(struct Core *core, const UBYTE *address)
{
    return link_by_identity(core, address, CORE_ADDRESS_CLASSIC);
}

/**
 * link_by_handle() - Find the link with a connection handle.
 * @core: the core
 * @handle: the Connection_Handle
 *
 * Return: the link, NULL when no link that is up has it.
 */
struct Link *link_by_handle(struct Core *core, UWORD handle)
{
    for (ULONG index = 0; index < CORE_LINKS_MAX; index++)
    {
        struct Link *link = &core->links[index];

        if ((link->state == CORE_LINK_UP || link->state == CORE_LINK_DISCONNECTING) && link->handle == handle)
        {
            return link;
        }
    }

    return NULL;
}

/**
 * link_new() - Take a free slot for a link that is coming up.
 * @core: the core
 * @address: the device's address
 * @kind: its enum CoreAddressKind
 * @state: CORE_LINK_CONNECTING or CORE_LINK_ACCEPTING
 *
 * Return: the link with its timeout armed, NULL when every slot is in use.
 */
struct Link *link_new(struct Core *core, const UBYTE *address, UBYTE kind, UBYTE state)
{
    for (ULONG index = 0; index < CORE_LINKS_MAX; index++)
    {
        struct Link *link = &core->links[index];

        if (link->state == CORE_LINK_FREE)
        {
            core_clear(link, sizeof(*link));
            link->core = core;
            core_copy(link->address.octets, address, HCI_ADDRESS_SIZE);
            link->kind = kind;
            link->state = state;
            security_link_up(link);
            link->incoming = (BOOL)(state == CORE_LINK_ACCEPTING);
            timer_arm(&core->timers, &link->timer, CORE_CONNECT_TIMEOUT, link_timed_out, link);
            return link;
        }
    }

    return NULL;
}

/**
 * link_arm() - Give a link that is coming up a new time limit.
 * @link: the link
 * @delay: how long it has from now, in milliseconds
 */
void link_arm(struct Link *link, ULONG delay)
{
    timer_arm(&link->core->timers, &link->timer, delay, link_timed_out, link);
}

/**
 * link_up() - A link's connection is there: tell the platform.
 * @link: the link
 * @handle: its Connection_Handle
 */
void link_up(struct Link *link, UWORD handle)
{
    struct Core *core = link->core;

    timer_cancel(&core->timers, &link->timer);
    link->handle = handle;
    link->state = CORE_LINK_UP;
    link_used(core, link);
    core_post(core, CORE_EVENT_LINK_UP, 0, link_number(link));
}

/**
 * link_command_done() - A command that starts a link change ended.
 * @core: the core
 * @context: the link
 * @result: how it ended; on success an event follows
 *
 * A refusal ends a link that is coming up. A refused Disconnect leaves
 * the link to its timeout.
 */
static void link_command_done(struct Core *core, APTR context, const struct CommandResult *result)
{
    struct Link *link = context;

    (void)core;
    if (result->status != HCI_SUCCESS && (link->state == CORE_LINK_CONNECTING || link->state == CORE_LINK_ACCEPTING))
    {
        link_down(link, (UBYTE)(result->status == COMMAND_TIMEOUT ? HCI_UNSPECIFIED_ERROR : result->status));
    }
}

/**
 * link_ready() - The device's features are known, or given up on: the link can carry channels.
 * @context: the link
 */
static void link_ready(APTR context)
{
    struct Link *link = context;

    timer_cancel(&link->core->timers, &link->timer);
    link->ready = TRUE;
    l2cap_link_ready(link->core, link);
}

/**
 * link_features_sent() - A command that reads the device's features ended.
 * @core: the core
 * @context: the link
 * @result: how it ended; on success an event follows
 *
 * A refusal ends the reading: the link is used with what is known.
 */
static void link_features_sent(struct Core *core, APTR context, const struct CommandResult *result)
{
    struct Link *link = context;

    (void)core;
    if (result->status != HCI_SUCCESS && link->state == CORE_LINK_UP && !link->ready)
    {
        link_ready(link);
    }
}

/**
 * link_read_features() - A link came up: read the device's features.
 * @link: the link, up
 *
 * Page 0 first; link_event_remote_features() goes on from there. A device
 * that does not answer is used without.
 */
static void link_read_features(struct Link *link)
{
    struct Core *core = link->core;
    UBYTE *handle = command_new(core, HCI_READ_REMOTE_SUPPORTED_FEATURES, sizeof(UWORD));

    if (handle == NULL)
    {
        link_ready(link);
        return;
    }
    handle[0] = (UBYTE)link->handle;
    handle[1] = (UBYTE)(link->handle >> OCTET_BITS);
    command_send(core, link_features_sent, link);
    timer_arm(&core->timers, &link->timer, CORE_SETUP_TIMEOUT, link_ready, link);
}

/**
 * link_event_remote_features() - Read Remote Supported Features Complete event.
 * @core: the core
 * @parameters: struct HciRemoteFeaturesComplete
 * @length: its length in octets
 *
 * When the device and the controller both have feature pages past 0,
 * page 1 is read next: it says what the device's host supports.
 */
void link_event_remote_features(struct Core *core, const UBYTE *parameters, ULONG length)
{
    const struct HciRemoteFeaturesComplete *complete = (const struct HciRemoteFeaturesComplete *)parameters;
    struct Link *link = link_by_handle(core, le16(complete->handle));
    struct HciReadRemoteExtendedFeatures *read = NULL;

    (void)length;
    if (link == NULL || link->state != CORE_LINK_UP || link->ready)
    {
        return;
    }
    if (complete->status == HCI_SUCCESS)
    {
        core_copy(link->features[0], complete->features, HCI_FEATURES_SIZE);
        if (core_has_feature(core, HCI_FEATURE_EXTENDED_FEATURES) &&
            (complete->features[HCI_FEATURES_SIZE - 1] & LINK_EXTENDED_FEATURES_BIT))
        {
            read = command_new(core, HCI_READ_REMOTE_EXTENDED_FEATURES, sizeof(*read));
        }
    }
    if (read == NULL)
    {
        link_ready(link);
        return;
    }
    read->handle = le16(link->handle);
    read->page = 1;
    command_send(core, link_features_sent, link);
    timer_arm(&core->timers, &link->timer, CORE_SETUP_TIMEOUT, link_ready, link);
}

/**
 * link_event_remote_extended_features() - Read Remote Extended Features Complete event.
 * @core: the core
 * @parameters: struct HciRemoteExtendedFeaturesComplete
 * @length: its length in octets
 */
void link_event_remote_extended_features(struct Core *core, const UBYTE *parameters, ULONG length)
{
    const struct HciRemoteExtendedFeaturesComplete *complete =
        (const struct HciRemoteExtendedFeaturesComplete *)parameters;
    struct Link *link = link_by_handle(core, le16(complete->handle));

    (void)length;
    if (link == NULL || link->state != CORE_LINK_UP || link->ready)
    {
        return;
    }
    if (complete->status == HCI_SUCCESS && complete->page == 1)
    {
        core_copy(link->features[1], complete->features, HCI_FEATURES_SIZE);
    }
    link_ready(link);
}

/**
 * link_stray_connection() - A connection came up that no link waits for: end it.
 * @core: the core
 * @complete: the Connection Complete event
 *
 * A repeated event for a connection that is up is left alone.
 */
static void link_stray_connection(struct Core *core, const struct HciConnectionComplete *complete)
{
    UWORD handle = le16(complete->handle);

    if (complete->status == HCI_SUCCESS && handle <= HCI_HANDLE_MAX && link_by_handle(core, handle) == NULL)
    {
        (void)link_send_disconnect(core, handle, HCI_REMOTE_USER_TERMINATED, NULL, NULL);
    }
}

/**
 * link_event_connection_complete() - Connection Complete event.
 * @core: the core
 * @parameters: struct HciConnectionComplete
 * @length: its length in octets
 *
 * Only a link that is coming up takes it. A second one for a link that is
 * up is ignored. A connection nobody waits for, such as one that came up
 * after its page was given up, is disconnected.
 */
void link_event_connection_complete(struct Core *core, const UBYTE *parameters, ULONG length)
{
    const struct HciConnectionComplete *complete = (const struct HciConnectionComplete *)parameters;
    struct Link *link = link_by_address(core, complete->address);
    UWORD handle = le16(complete->handle);

    (void)length;
    if (complete->linkType != HCI_LINK_ACL)
    {
        return;
    }
    if (link == NULL || (link->state != CORE_LINK_CONNECTING && link->state != CORE_LINK_ACCEPTING))
    {
        link_stray_connection(core, complete);
        return;
    }
    if (complete->status != HCI_SUCCESS || handle > HCI_HANDLE_MAX)
    {
        link_down(link, complete->status != HCI_SUCCESS ? complete->status : HCI_UNSPECIFIED_ERROR);
        return;
    }
    link_up(link, handle);
    link_read_features(link);
}

/**
 * link_reject() - Refuse a connection request.
 * @core: the core
 * @address: the device that asks
 */
static void link_reject(struct Core *core, const UBYTE *address)
{
    struct HciRejectConnectionRequest *reject = command_new(core, HCI_REJECT_CONNECTION_REQUEST, sizeof(*reject));

    if (reject != NULL)
    {
        core_copy(reject->address, address, HCI_ADDRESS_SIZE);
        reject->reason = HCI_REJECTED_LIMITED_RESOURCES;
        command_send(core, NULL, NULL);
    }
}

/**
 * link_event_connection_request() - Connection Request event.
 * @core: the core
 * @parameters: struct HciConnectionRequest
 * @length: its length in octets
 *
 * A data connection is accepted while the controller is connectable and a
 * slot is free; everything else is refused.
 */
void link_event_connection_request(struct Core *core, const UBYTE *parameters, ULONG length)
{
    const struct HciConnectionRequest *request = (const struct HciConnectionRequest *)parameters;
    struct HciAcceptConnectionRequest *accept = NULL;
    struct Link *link = NULL;

    (void)length;
    if (request->linkType == HCI_LINK_ACL && (core->wanted.scan & HCI_SCAN_PAGE) &&
        link_by_address(core, request->address) == NULL)
    {
        accept = command_new(core, HCI_ACCEPT_CONNECTION_REQUEST, sizeof(*accept));
    }
    if (accept != NULL)
    {
        link = link_new(core, request->address, CORE_ADDRESS_CLASSIC, CORE_LINK_ACCEPTING);
    }
    if (link == NULL)
    {
        link_reject(core, request->address);
        return;
    }
    core_copy(accept->address, request->address, HCI_ADDRESS_SIZE);
    accept->role = HCI_ROLE_PERIPHERAL;
    command_send(core, link_command_done, link);
}

/**
 * link_event_disconnection_complete() - Disconnection Complete event.
 * @core: the core
 * @parameters: struct HciDisconnectionComplete
 * @length: its length in octets
 */
void link_event_disconnection_complete(struct Core *core, const UBYTE *parameters, ULONG length)
{
    const struct HciDisconnectionComplete *complete = (const struct HciDisconnectionComplete *)parameters;
    struct Link *link = link_by_handle(core, le16(complete->handle));

    (void)length;
    if (link != NULL && complete->status == HCI_SUCCESS)
    {
        link_down(link, complete->reason);
    }
}

/**
 * link_page_parameters() - Fill in what is known about how a device scans.
 * @core: the core
 * @connection: the Create Connection parameters, with the address set
 *
 * What the last discovery saw of the device is used; without it the
 * parameters that suit any device are.
 */
static void link_page_parameters(const struct Core *core, struct HciCreateConnection *connection)
{
    connection->pageScanRepetition = PAGE_SCAN_REPETITION_UNKNOWN;
    for (ULONG index = 0; index < core->discovery.count; index++)
    {
        const struct CoreDevice *device = &core->discovery.devices[index];

        if (core_same_address(device->address.octets, connection->address))
        {
            connection->pageScanRepetition = device->pageScanRepetition;
            connection->clockOffset = le16((UWORD)(device->clockOffset | HCI_CLOCK_OFFSET_VALID));
        }
    }
}

/**
 * core_connect() - Connect to a device.
 * @core: the core
 * @address: the device
 * @kind: its enum CoreAddressKind
 *
 * A discovery that runs is stopped first: many controllers refuse to page
 * while they inquire. An LE device is connected to when it next advertises.
 * CORE_EVENT_LINK_UP or CORE_EVENT_LINK_DOWN follows.
 *
 * Return: the link's number, 0 or more, or a negated enum CoreResult.
 */
LONG core_connect(struct Core *core, const struct CoreAddress *address, UBYTE kind)
{
    if (core->adapter.state != CORE_STATE_RUNNING)
    {
        return -CORE_ERROR_NOT_RUNNING;
    }
    if (kind != CORE_ADDRESS_CLASSIC)
    {
        return le_connect(core, address, kind);
    }
    if (link_by_address(core, address->octets) != NULL)
    {
        return -CORE_ERROR_BUSY;
    }
    (void)core_discover_stop(core);

    struct HciCreateConnection *connection = command_new(core, HCI_CREATE_CONNECTION, sizeof(*connection));
    struct Link *link = connection != NULL ? link_new(core, address->octets, CORE_ADDRESS_CLASSIC, CORE_LINK_CONNECTING) : NULL;

    if (link == NULL)
    {
        return -CORE_ERROR_FULL;
    }
    core_copy(connection->address, address->octets, HCI_ADDRESS_SIZE);
    connection->packetType = le16(HCI_PACKET_TYPE_ALL);
    connection->allowRoleSwitch = 1;
    link_page_parameters(core, connection);
    command_send(core, link_command_done, link);

    return link_number(link);
}

/**
 * link_disconnect() - Ask the controller to end a link that is up, and wait for it to be down.
 * @core: the core
 * @link: the link, up
 * @reason: the reason the device is given
 *
 * Return: FALSE when the command queue is full.
 */
static BOOL link_disconnect(struct Core *core, struct Link *link, UBYTE reason)
{
    if (!link_send_disconnect(core, link->handle, reason, link_command_done, link))
    {
        return FALSE;
    }
    link->state = CORE_LINK_DISCONNECTING;
    timer_arm(&core->timers, &link->timer, CORE_DISCONNECT_TIMEOUT + CORE_COMMAND_TIMEOUT, link_timed_out, link);

    return TRUE;
}

/**
 * link_drop() - End a link the core itself has no use for any more, such as one whose security failed.
 * @core: the core
 * @link: the link
 * @reason: the reason the device is given
 */
void link_drop(struct Core *core, struct Link *link, UBYTE reason)
{
    if (link->state == CORE_LINK_UP)
    {
        (void)link_disconnect(core, link, reason);
    }
}

/**
 * link_idle() - A link was not used for a while: end it, unless something uses it now.
 * @context: the link
 *
 * A connection costs the device's battery and one of the controller's few
 * slots, so none is kept without a channel, a pairing or a reading of the
 * device's features on it.
 */
static void link_idle(APTR context)
{
    struct Link *link = context;
    struct Core *core = link->core;
    BOOL used = (BOOL)(!link->ready || link->held || security_busy(link) || l2cap_link_used(core, link) ||
                       att_busy(link));

    if (used || !link_disconnect(core, link, HCI_REMOTE_USER_TERMINATED))
    {
        link_used(core, link);
    }
}

/**
 * link_used() - A link was used, or a use of it ended: its idle time counts from now.
 * @core: the core
 * @link: the link
 */
void link_used(struct Core *core, struct Link *link)
{
    if (link->state == CORE_LINK_UP)
    {
        timer_arm(&core->timers, &link->idleTimer, CORE_LINK_IDLE_TIME, link_idle, link);
    }
}

/**
 * core_disconnect() - End a connection that is up.
 * @core: the core
 * @number: the link's number
 *
 * CORE_EVENT_LINK_DOWN follows.
 *
 * Return: an enum CoreResult; CORE_ERROR_BUSY while the link is not up.
 */
LONG core_disconnect(struct Core *core, ULONG number)
{
    if (number >= CORE_LINKS_MAX || core->links[number].state == CORE_LINK_FREE)
    {
        return CORE_ERROR_UNKNOWN;
    }

    struct Link *link = &core->links[number];

    if (link->state != CORE_LINK_UP)
    {
        return CORE_ERROR_BUSY;
    }

    return link_disconnect(core, link, HCI_REMOTE_USER_TERMINATED) ? CORE_OK : CORE_ERROR_FULL;
}

/**
 * link_measured() - Read RSSI ended: keep the signal and tell the platform when it changed.
 * @core: the core
 * @context: the link
 * @result: how it ended; a success returns struct HciRssi
 */
static void link_measured(struct Core *core, APTR context, const struct CommandResult *result)
{
    struct Link *link = context;
    const struct HciRssi *answer = (const struct HciRssi *)result->parameters;

    link->measuring = FALSE;
    if (link->state != CORE_LINK_UP || result->status != HCI_SUCCESS || result->length < sizeof(*answer) ||
        le16(answer->handle) != link->handle)
    {
        return;
    }
    if (!link->measured || link->rssi != answer->rssi)
    {
        link->measured = TRUE;
        link->rssi = answer->rssi;
        core_post(core, CORE_EVENT_LINK_CHANGED, 0, link_number(link));
    }
}

/**
 * core_link_measure() - Ask the controller how well a link's device is received.
 * @core: the core
 * @number: the link's number
 *
 * CORE_EVENT_LINK_CHANGED follows when the answer differs from the last;
 * core_link() has it. The platform asks as often as it wants to know.
 *
 * Return: an enum CoreResult; CORE_ERROR_BUSY while the link is not up or an answer is still awaited.
 */
LONG core_link_measure(struct Core *core, ULONG number)
{
    if (number >= CORE_LINKS_MAX || core->links[number].state == CORE_LINK_FREE)
    {
        return CORE_ERROR_UNKNOWN;
    }

    struct Link *link = &core->links[number];

    if (link->state != CORE_LINK_UP || link->measuring)
    {
        return CORE_ERROR_BUSY;
    }
    if (!command_send_handle(core, HCI_READ_RSSI, link->handle, link_measured, link))
    {
        return CORE_ERROR_FULL;
    }
    link->measuring = TRUE;

    return CORE_OK;
}

/**
 * core_link_hold() - Keep a link that carries no channel, or let it go again.
 * @core: the core
 * @number: the link's number
 * @held: TRUE while the platform uses the link, as for an LE device's notifications
 *
 * Return: an enum CoreResult.
 */
LONG core_link_hold(struct Core *core, ULONG number, BOOL held)
{
    if (number >= CORE_LINKS_MAX || core->links[number].state == CORE_LINK_FREE)
    {
        return CORE_ERROR_UNKNOWN;
    }
    core->links[number].held = held;
    link_used(core, &core->links[number]);

    return CORE_OK;
}

/**
 * core_link() - Copy out a link.
 * @core: the core
 * @number: the link's number
 * @info: where to
 *
 * Return: FALSE when there is no such slot.
 */
BOOL core_link(const struct Core *core, ULONG number, struct CoreLink *info)
{
    if (number >= CORE_LINKS_MAX)
    {
        return FALSE;
    }

    const struct Link *link = &core->links[number];

    info->address = link->address;
    info->handle = link->handle;
    info->state = link->state;
    info->incoming = link->incoming;
    info->authenticated = link->authenticated;
    info->encrypted = link->encrypted;
    info->keyType = link->keyType;
    info->kind = link->kind;
    info->measured = link->measured;
    info->rssi = link->rssi;

    return TRUE;
}
