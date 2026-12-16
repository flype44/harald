/* SPDX-License-Identifier: MPL-2.0 */
/*
 * le.c - LE in the controller: the scanner and the connections it leads to.
 *
 * The core never asks the controller to connect to a device that may not
 * be there. A link to an LE device waits for the device to advertise, and
 * only then is LE Create Connection sent, to the address the device used
 * on the air. That serves a device with a private address, which can only
 * be recognised by what it advertises, and it keeps the controller's one
 * initiator free. The same scan finds the devices of a discovery and the
 * bonded devices that are to be connected whenever they show up
 * (core_bond_reconnect()).
 *
 * The scanner runs while a discovery, a waiting link or such a bond wants
 * it, and not while the controller initiates. The controller reports each
 * advertiser once per scan, so a new wish starts the scan afresh.
 */

#include "core/core_private.h"
#include "core/reader.h"
#include "core/smp_crypto.h"

#define ADDRESS_KIND_MASK 0xC0u       /* the two top bits of a random address */
#define ADDRESS_RESOLVABLE 0x40u      /* their value in a resolvable private address */
#define ADDRESS_TOP (HCI_ADDRESS_SIZE - 1u) /* the most significant octet of an address as HCI carries it */
#define ADDRESS_RANDOM_BIT 0x01u      /* in an HCI address type: random, or a random identity */
#define FILTER_DUPLICATES 1u          /* LE Set Scan Enable: report each advertiser once */

/* One subevent of the LE Meta event. */
struct MetaRow
{
    UBYTE        subevent; /* an enum HciLeSubevent */
    UBYTE        minimum;  /* the shortest it may be, subevent code included */
    EventHandler handler;  /* what takes it */
};

/**
 * le_kind() - The kind of an address by its HCI address type.
 * @type: an HciLeAddressType
 *
 * Return: an enum CoreAddressKind.
 */
static UBYTE le_kind(UBYTE type)
{
    return (type & ADDRESS_RANDOM_BIT) ? CORE_ADDRESS_LE_RANDOM : CORE_ADDRESS_LE_PUBLIC;
}

/**
 * le_type() - The HCI address type of a kind of address.
 * @kind: CORE_ADDRESS_LE_PUBLIC or CORE_ADDRESS_LE_RANDOM
 *
 * Return: an HciLeAddressType.
 */
static UBYTE le_type(UBYTE kind)
{
    return kind == CORE_ADDRESS_LE_RANDOM ? HCI_LE_ADDRESS_RANDOM : HCI_LE_ADDRESS_PUBLIC;
}

/**
 * le_bond_resolve() - Find the bond of the device behind an address seen on the air.
 * @core: the core
 * @address: the address
 * @kind: its enum CoreAddressKind
 *
 * Return: the bond filed under that address, or the one whose identity
 * resolving key made a resolvable private address; NULL when there is none.
 */
struct BondSlot *le_bond_resolve(struct Core *core, const UBYTE *address, UBYTE kind)
{
    struct BondSlot *slot = bond_find(core, address, kind);
    BOOL resolvable =
        (BOOL)(kind == CORE_ADDRESS_LE_RANDOM && (address[ADDRESS_TOP] & ADDRESS_KIND_MASK) == ADDRESS_RESOLVABLE);

    for (ULONG index = 0; index < CORE_BONDS_MAX && slot == NULL && resolvable; index++)
    {
        struct BondSlot *candidate = &core->bonds[index];
        UBYTE hash[SMP_HASH_SIZE];

        if (candidate->used && (candidate->bond.flags & CORE_BOND_IDENTITY))
        {
            smp_ah(candidate->bond.identity, address + SMP_HASH_SIZE, hash);
            if (core_same_octets(hash, address, SMP_HASH_SIZE))
            {
                slot = candidate;
            }
        }
    }

    return slot;
}

/**
 * le_link_waits() - Tell whether a link waits for its device to advertise.
 * @core: the core
 *
 * Return: TRUE when one does.
 */
static BOOL le_link_waits(const struct Core *core)
{
    for (ULONG index = 0; index < CORE_LINKS_MAX; index++)
    {
        const struct Link *link = &core->links[index];

        if (link->state == CORE_LINK_CONNECTING && link->kind != CORE_ADDRESS_CLASSIC)
        {
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * le_bond_wanted() - Tell whether a bond's device is to be connected whenever it advertises.
 * @slot: the bond
 *
 * Return: TRUE when that was asked for and the device has not refused its key.
 */
static BOOL le_bond_wanted(const struct BondSlot *slot)
{
    return (BOOL)((slot->bond.flags & (CORE_BOND_RECONNECT | CORE_BOND_REFUSED)) == CORE_BOND_RECONNECT);
}

/**
 * le_bond_waits() - Tell whether a bonded device is to be connected when it shows up.
 * @core: the core
 *
 * Return: TRUE when a bond asks for that and its device has no link.
 */
static BOOL le_bond_waits(struct Core *core)
{
    for (ULONG index = 0; index < CORE_BONDS_MAX; index++)
    {
        const struct BondSlot *slot = &core->bonds[index];

        if (slot->used && le_bond_wanted(slot) &&
            link_by_identity(core, slot->bond.address.octets, slot->bond.kind) == NULL)
        {
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * le_scan_wanted() - What the scanner should be doing now.
 * @core: the core
 *
 * Return: an enum LeScan.
 */
static UBYTE le_scan_wanted(struct Core *core)
{
    struct Le *le = &core->le;

    if (!core->adapter.le || core->adapter.state != CORE_STATE_RUNNING || le->initiating || le->broken)
    {
        return LE_SCAN_NONE;
    }
    if (le->discovering)
    {
        return LE_SCAN_ACTIVE;
    }

    return (le_link_waits(core) || le_bond_waits(core)) ? LE_SCAN_PASSIVE : LE_SCAN_NONE;
}

/**
 * le_scan_stopped() - LE Set Scan Enable (off) ended: the controller does not scan.
 * @core: the core
 * @context: unused
 * @result: how it ended; a refusal means it did not scan
 */
static void le_scan_stopped(struct Core *core, APTR context, const struct CommandResult *result)
{
    (void)context;
    (void)result;
    core->le.scanState = LE_SCAN_OFF;
    core->le.scanning = LE_SCAN_NONE;
    le_scan_update(core);
}

/**
 * le_scan_started() - LE Set Scan Enable (on) ended.
 * @core: the core
 * @context: unused
 * @result: how it ended
 *
 * A controller that refuses is not asked again until somebody wants
 * something new; a discovery's LE part ends with the failure.
 */
static void le_scan_started(struct Core *core, APTR context, const struct CommandResult *result)
{
    struct Le *le = &core->le;

    (void)context;
    if (result->status == HCI_SUCCESS)
    {
        le->scanState = LE_SCAN_ON;
        le_scan_update(core);
        return;
    }
    le->scanState = LE_SCAN_OFF;
    le->scanning = LE_SCAN_NONE;
    le->broken = TRUE;
    if (le->discovering)
    {
        core->discovery.status = (UBYTE)(result->status == COMMAND_TIMEOUT ? HCI_UNSPECIFIED_ERROR : result->status);
        le_discover_end(core);
    }
}

/**
 * le_scan_enable() - Queue LE Set Scan Enable.
 * @core: the core
 * @enable: on or off
 * @done: what runs when it ends
 *
 * Return: FALSE when the command queue is full.
 */
static BOOL le_scan_enable(struct Core *core, BOOL enable, CommandDone done)
{
    struct HciLeSetScanEnable *command = command_new(core, HCI_LE_SET_SCAN_ENABLE, sizeof(*command));

    if (command == NULL)
    {
        return FALSE;
    }
    command->enable = enable ? 1 : 0;
    command->filterDuplicates = enable ? FILTER_DUPLICATES : 0;
    command_send(core, done, NULL);

    return TRUE;
}

/**
 * le_scan_start() - Tell the controller how to scan, and to scan.
 * @core: the core
 * @wanted: LE_SCAN_PASSIVE or LE_SCAN_ACTIVE
 *
 * A discovery scans densely for its few seconds. The passive scan waits
 * for paired devices and may last for hours beside other traffic, so it
 * takes little of the radio's time (core/limits.h).
 *
 * With the command queue full nothing changes; the next wish tries again.
 */
static void le_scan_start(struct Core *core, UBYTE wanted)
{
    struct HciLeSetScanParameters *parameters = command_new(core, HCI_LE_SET_SCAN_PARAMETERS, sizeof(*parameters));

    if (parameters == NULL)
    {
        return;
    }
    parameters->type = wanted == LE_SCAN_ACTIVE ? HCI_LE_SCAN_ACTIVE : HCI_LE_SCAN_PASSIVE;
    parameters->interval = le16(wanted == LE_SCAN_ACTIVE ? CORE_LE_SCAN_INTERVAL : CORE_LE_WAIT_SCAN_INTERVAL);
    parameters->window = le16(wanted == LE_SCAN_ACTIVE ? CORE_LE_SCAN_WINDOW : CORE_LE_WAIT_SCAN_WINDOW);
    parameters->ownAddress = HCI_LE_ADDRESS_PUBLIC;
    command_send(core, NULL, NULL);
    if (le_scan_enable(core, TRUE, le_scan_started))
    {
        core->le.scanState = LE_SCAN_STARTING;
        core->le.scanning = wanted;
        core->le.rescan = FALSE;
    }
}

/**
 * le_scan_update() - Make the scanner do what is wanted of it now.
 * @core: the core
 *
 * Called whenever what is wanted may have changed. While a scan command
 * is under way nothing is done: its end calls here again.
 */
void le_scan_update(struct Core *core)
{
    struct Le *le = &core->le;
    UBYTE wanted = le_scan_wanted(core);

    if (le->scanState == LE_SCAN_ON && (wanted != le->scanning || le->rescan))
    {
        if (le_scan_enable(core, FALSE, le_scan_stopped))
        {
            le->scanState = LE_SCAN_STOPPING;
        }
    }
    else if (le->scanState == LE_SCAN_OFF && wanted != LE_SCAN_NONE)
    {
        le_scan_start(core, wanted);
    }
}

/**
 * le_reset() - The controller is torn down: nothing scans, nothing is being connected.
 * @core: the core
 *
 * Runs before the links and the discovery are reset, so that neither
 * sends the controller a scan command on its way down.
 */
void le_reset(struct Core *core)
{
    BOOL discovering = core->le.discovering;

    timer_cancel(&core->timers, &core->le.discoveryTimer);
    core_clear(&core->le, sizeof(core->le));
    core->adapter.le = FALSE;
    if (discovering)
    {
        core->discovery.status = HCI_UNSPECIFIED_ERROR;
        discovery_done(core);
    }
}

/**
 * le_discover_timed_out() - A discovery's LE scan has run its time.
 * @context: the core
 */
static void le_discover_timed_out(APTR context)
{
    le_discover_end(context);
}

/**
 * le_discover_start() - Scan for the LE devices of a discovery.
 * @core: the core, its controller doing LE
 */
void le_discover_start(struct Core *core)
{
    struct Le *le = &core->le;

    le->discovering = TRUE;
    le->broken = FALSE;
    le->rescan = TRUE;
    timer_arm(&core->timers, &le->discoveryTimer, CORE_LE_DISCOVERY_TIME, le_discover_timed_out, core);
    le_scan_update(core);
}

/**
 * le_discover_end() - End the LE part of a discovery.
 * @core: the core
 */
void le_discover_end(struct Core *core)
{
    timer_cancel(&core->timers, &core->le.discoveryTimer);
    core->le.discovering = FALSE;
    le_scan_update(core);
    discovery_done(core);
}

/**
 * le_connect() - Connect to an LE device when it next advertises.
 * @core: the core, running
 * @address: the device: its identity address when it has a bond
 * @kind: CORE_ADDRESS_LE_PUBLIC or CORE_ADDRESS_LE_RANDOM
 *
 * Return: the link's number, 0 or more, or a negated enum CoreResult.
 */
LONG le_connect(struct Core *core, const struct CoreAddress *address, UBYTE kind)
{
    if (!core->adapter.le)
    {
        return -CORE_ERROR_ARGUMENT;
    }
    if (link_by_identity(core, address->octets, kind) != NULL)
    {
        return -CORE_ERROR_BUSY;
    }

    struct Link *link = link_new(core, address->octets, kind, CORE_LINK_CONNECTING);

    if (link == NULL)
    {
        return -CORE_ERROR_FULL;
    }
    core->le.broken = FALSE;
    core->le.rescan = TRUE;
    le_scan_update(core);

    return link_number(link);
}

/**
 * le_initiate_done() - LE Create Connection ended: the controller initiates, or refused.
 * @core: the core
 * @context: unused
 * @result: how it ended; on success LE Connection Complete follows
 */
static void le_initiate_done(struct Core *core, APTR context, const struct CommandResult *result)
{
    struct Le *le = &core->le;
    struct Link *link = le->connecting;

    (void)context;
    if (result->status == HCI_SUCCESS)
    {
        return;
    }
    le->initiating = FALSE;
    le->connecting = NULL;
    if (link != NULL)
    {
        link_down(link, (UBYTE)(result->status == COMMAND_TIMEOUT ? HCI_UNSPECIFIED_ERROR : result->status));
    }
    le_scan_update(core);
}

/**
 * le_initiate() - Connect to a device that just advertised.
 * @core: the core, its controller not initiating
 * @link: the link that waits for the device
 * @peer: the address the device used
 * @peerKind: its enum CoreAddressKind
 *
 * The scan is stopped first, by the order of the commands.
 */
static void le_initiate(struct Core *core, struct Link *link, const UBYTE *peer, UBYTE peerKind)
{
    struct Le *le = &core->le;

    le->initiating = TRUE;
    le_scan_update(core);

    struct HciLeCreateConnection *command = command_new(core, HCI_LE_CREATE_CONNECTION, sizeof(*command));

    if (command == NULL)
    {
        le->initiating = FALSE;
        le_scan_update(core);
        return;
    }
    command->scanInterval = le16(CORE_LE_SCAN_INTERVAL);
    command->scanWindow = le16(CORE_LE_SCAN_WINDOW);
    command->peerType = le_type(peerKind);
    core_copy(command->peer, peer, HCI_ADDRESS_SIZE);
    command->ownAddress = HCI_LE_ADDRESS_PUBLIC;
    command->intervalMinimum = le16(CORE_LE_INTERVAL_MINIMUM);
    command->intervalMaximum = le16(CORE_LE_INTERVAL_MAXIMUM);
    command->supervision = le16(CORE_LE_SUPERVISION);
    command_send(core, le_initiate_done, NULL);
    le->connecting = link;
    core_copy(link->peer.octets, peer, HCI_ADDRESS_SIZE);
    link->peerKind = peerKind;
    link_arm(link, CORE_LE_INITIATE_TIME + CORE_COMMAND_TIMEOUT);
}

/**
 * le_link_timed_out() - A link that was coming up is given up.
 * @core: the core
 * @link: the link, waiting for its device or being connected
 *
 * A connection the controller still tries to make is cancelled; LE
 * Connection Complete follows and frees the initiator.
 */
void le_link_timed_out(struct Core *core, struct Link *link)
{
    if (core->le.connecting == link && command_new(core, HCI_LE_CREATE_CONNECTION_CANCEL, 0) != NULL)
    {
        command_send(core, NULL, NULL);
    }
}

/**
 * le_link_down() - An LE link is gone.
 * @core: the core
 * @link: the link
 */
void le_link_down(struct Core *core, struct Link *link)
{
    if (core->le.connecting == link)
    {
        core->le.connecting = NULL;
    }
    le_scan_update(core);
}

/**
 * le_connection_update() - Ask the controller for new connection parameters.
 * @core: the core
 * @link: the link, up
 * @minimum: the shortest connection interval, in 1.25 ms
 * @maximum: the longest
 * @latency: the connection events the device may skip
 * @supervision: the supervision timeout, in 10 ms
 *
 * Return: FALSE when the command queue is full.
 */
BOOL le_connection_update(struct Core *core, struct Link *link, UWORD minimum, UWORD maximum, UWORD latency,
                          UWORD supervision)
{
    struct HciLeConnectionUpdate *command = command_new(core, HCI_LE_CONNECTION_UPDATE, sizeof(*command));

    if (command == NULL)
    {
        return FALSE;
    }
    command->handle = le16(link->handle);
    command->intervalMinimum = le16(minimum);
    command->intervalMaximum = le16(maximum);
    command->latency = le16(latency);
    command->supervision = le16(supervision);
    command_send(core, NULL, NULL);

    return TRUE;
}

/**
 * le_event_connection_complete() - LE Connection Complete subevent.
 * @core: the core
 * @parameters: struct HciLeConnectionComplete
 * @length: its length in octets
 *
 * It ends the one LE Create Connection. A connection whose link was
 * given up meanwhile, or one that made us the peripheral, is ended.
 */
static void le_event_connection_complete(struct Core *core, const UBYTE *parameters, ULONG length)
{
    const struct HciLeConnectionComplete *complete = (const struct HciLeConnectionComplete *)parameters;
    struct Le *le = &core->le;
    struct Link *link = le->connecting;
    UWORD handle = le16(complete->handle);
    BOOL usable = (BOOL)(complete->status == HCI_SUCCESS && handle <= HCI_HANDLE_MAX);

    (void)length;
    le->initiating = FALSE;
    le->connecting = NULL;
    if (usable && link != NULL && complete->role == HCI_LE_ROLE_CENTRAL)
    {
        link->ready = TRUE;
        link_up(link, handle);
        att_link_up(core, link);
        smp_link_up(core, link);
    }
    else
    {
        if (usable)
        {
            (void)link_send_disconnect(core, handle, HCI_REMOTE_USER_TERMINATED, NULL, NULL);
        }
        if (link != NULL)
        {
            link_down(link, complete->status != HCI_SUCCESS ? complete->status : HCI_UNSPECIFIED_ERROR);
        }
    }
    le_scan_update(core);
}

/**
 * le_report_connect() - A device advertises that it can be connected: connect when that is wanted.
 * @core: the core
 * @report: the advertising report
 * @slot: the device's bond, or NULL
 * @address: the device's identity address, or the one it advertises with
 * @kind: its enum CoreAddressKind
 *
 * Wanted is a link that waits for the device, or a bond that asks to be
 * connected.
 */
static void le_report_connect(struct Core *core, const struct HciLeAdvertisingReport *report,
                              const struct BondSlot *slot, const UBYTE *address, UBYTE kind)
{
    struct Link *link = link_by_identity(core, address, kind);

    if (core->le.initiating || core->adapter.state != CORE_STATE_RUNNING)
    {
        return;
    }
    if (link == NULL && slot != NULL && le_bond_wanted(slot))
    {
        link = link_new(core, address, kind, CORE_LINK_CONNECTING);
    }
    if (link != NULL && link->state == CORE_LINK_CONNECTING)
    {
        le_initiate(core, link, report->address, le_kind(report->addressType));
    }
}

/**
 * le_report() - Take one advertising report.
 * @core: the core
 * @report: the report
 * @data: its advertising data
 * @rssi: the signal strength in dBm
 */
static void le_report(struct Core *core, const struct HciLeAdvertisingReport *report, const UBYTE *data, BYTE rssi)
{
    UBYTE kind = le_kind(report->addressType);
    const UBYTE *address = report->address;
    const struct BondSlot *slot = le_bond_resolve(core, address, kind);

    if (slot != NULL)
    {
        address = slot->bond.address.octets;
        kind = slot->bond.kind;
    }
    if (report->type == HCI_LE_ADV_IND || report->type == HCI_LE_ADV_DIRECT_IND)
    {
        le_report_connect(core, report, slot, address, kind);
    }
    if (core->le.discovering)
    {
        discovery_le_report(core, address, kind, (BOOL)(report->type == HCI_LE_SCAN_RSP), data, report->length,
                            rssi);
    }
}

/**
 * le_event_advertising_report() - LE Advertising Report subevent.
 * @core: the core
 * @parameters: the subevent code, a count, then for each report struct HciLeAdvertisingReport, data and RSSI
 * @length: their length in octets
 */
static void le_event_advertising_report(struct Core *core, const UBYTE *parameters, ULONG length)
{
    struct Reader reader;

    reader_init(&reader, parameters, length);
    reader_skip(&reader, 1);

    ULONG count = reader_u8(&reader);

    for (ULONG index = 0; index < count; index++)
    {
        const struct HciLeAdvertisingReport *report =
            (const struct HciLeAdvertisingReport *)reader_bytes(&reader, sizeof(*report));
        const UBYTE *data = reader_failed(&reader) ? NULL : reader_bytes(&reader, report->length);
        BYTE rssi = (BYTE)reader_u8(&reader);

        if (reader_failed(&reader))
        {
            return;
        }
        le_report(core, report, data, rssi);
    }
}

/**
 * le_event_long_term_key_request() - LE Long Term Key Request subevent: we hold no key to give.
 * @core: the core
 * @parameters: struct HciLeLongTermKeyRequest
 * @length: its length in octets
 *
 * Only a peripheral is asked for a key, and the core is never one.
 */
static void le_event_long_term_key_request(struct Core *core, const UBYTE *parameters, ULONG length)
{
    const struct HciLeLongTermKeyRequest *request = (const struct HciLeLongTermKeyRequest *)parameters;

    (void)length;
    (void)command_send_handle(core, HCI_LE_LONG_TERM_KEY_NEGATIVE_REPLY, le16(request->handle), NULL, NULL);
}

/**
 * le_event_meta() - LE Meta event: hand a subevent to its handler.
 * @core: the core
 * @parameters: the subevent code, then its parameters
 * @length: their length in octets, at least 1
 *
 * A subevent shorter than its handler needs is dropped.
 */
void le_event_meta(struct Core *core, const UBYTE *parameters, ULONG length)
{
    static const struct MetaRow rows[] = {
        {HCI_LE_CONNECTION_COMPLETE, sizeof(struct HciLeConnectionComplete), le_event_connection_complete},
        {HCI_LE_ADVERTISING_REPORT, 2, le_event_advertising_report},
        {HCI_LE_LONG_TERM_KEY_REQUEST, sizeof(struct HciLeLongTermKeyRequest), le_event_long_term_key_request},
    };

    for (ULONG index = 0; index < sizeof(rows) / sizeof(rows[0]); index++)
    {
        if (rows[index].subevent == parameters[0] && length >= rows[index].minimum)
        {
            rows[index].handler(core, parameters, length);
            return;
        }
    }
}

/**
 * core_bond_reconnect() - Say whether a bonded LE device is to be connected whenever it advertises.
 * @core: the core
 * @address: the device's identity address
 * @kind: its enum CoreAddressKind
 * @wanted: TRUE to connect to it, FALSE to leave it alone
 *
 * The platform asks for it while something serves the device. Nothing is
 * stored: a bond given to the core does not ask.
 *
 * Return: an enum CoreResult; CORE_ERROR_UNKNOWN when the device has no bond.
 */
LONG core_bond_reconnect(struct Core *core, const struct CoreAddress *address, UBYTE kind, BOOL wanted)
{
    struct BondSlot *slot = bond_find(core, address->octets, kind);

    if (slot == NULL || kind == CORE_ADDRESS_CLASSIC)
    {
        return CORE_ERROR_UNKNOWN;
    }
    if (wanted)
    {
        slot->bond.flags |= CORE_BOND_RECONNECT;
        core->le.broken = FALSE;
        core->le.rescan = TRUE;
    }
    else
    {
        slot->bond.flags &= (UBYTE)~CORE_BOND_RECONNECT;
    }
    le_scan_update(core);

    return CORE_OK;
}
