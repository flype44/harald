/* SPDX-License-Identifier: MPL-2.0 */
/*
 * host.c - the HID host's devices: what the platform tells of them, how
 * they become known, and the time.
 *
 * A device is known when its report descriptor is parsed into its slot's
 * tables. It becomes known from the block kept with its bond, at once, or
 * from its service record, which is asked for when there is no block or
 * the block is not one of ours. The record's descriptor is copied into
 * the host's work area, mended there, parsed, and kept with the bond in
 * the block's layout; a block larger than a bond keeps is not kept, and
 * the device is then asked on every connection.
 *
 * Who opens the channels of a known device: a device that reconnects by
 * itself (HIDReconnectInitiate, the ordinary keyboard and mouse) is given
 * GRACE_MS to open them; if it has not opened its control channel by
 * then, or when it does not reconnect by itself, or when its record had
 * to be asked for first, the host opens them.
 *
 * A device that cannot be used is refused: its channels are closed and
 * its slot kept, so that it is not asked again while it stays connected.
 *
 * An LE device (gatt.c) shares the table, the refusal and the end of a
 * device; it has no channels and no timer.
 */

#include "hid/host_private.h"

#define GRACE_MS 1000u /* how long a reconnecting device has to open its control channel; a working value */

/**
 * hid_copy() - Copy octets; the areas do not overlap.
 * @to: where they go
 * @from: the octets
 * @length: how many
 */
void hid_copy(UBYTE *to, const UBYTE *from, ULONG length)
{
    for (ULONG index = 0; index < length; index++)
    {
        to[index] = from[index];
    }
}

/**
 * hid_clear() - Zero memory.
 * @memory: the memory
 * @length: its length in octets
 */
void hid_clear(APTR memory, ULONG length)
{
    UBYTE *octets = memory;

    for (ULONG index = 0; index < length; index++)
    {
        octets[index] = 0;
    }
}

/**
 * hid_host_size() - How much memory a host needs.
 *
 * Return: the size of a struct HidHost in octets.
 */
ULONG hid_host_size(void)
{
    return sizeof(struct HidHost);
}

/**
 * hid_host_init() - Make a host of memory.
 * @host: hid_host_size() octets, aligned for a ULONG
 * @ops: what the host calls; it must outlive the host
 * @context: the argument of those calls
 * @now: the time, in milliseconds; it may wrap
 */
void hid_host_init(struct HidHost *host, const struct HidHostOps *ops, APTR context, ULONG now)
{
    hid_clear(host, sizeof(*host));
    host->ops = ops;
    host->context = context;
    host->now = now;
}

/**
 * hid_device_find() - Find a device by the platform's name for it.
 * @host: the host
 * @id: the name
 *
 * Return: the device, NULL when the host was not told of it.
 */
struct HidDevice *hid_device_find(struct HidHost *host, ULONG id)
{
    for (ULONG slot = 0; slot < HID_HOST_DEVICES; slot++)
    {
        if (host->devices[slot].used && host->devices[slot].id == id)
        {
            return &host->devices[slot];
        }
    }

    return NULL;
}

/**
 * hid_device_free() - Forget a device: its slot is free again.
 * @device: the device
 */
void hid_device_free(struct HidDevice *device)
{
    hid_clear(device, sizeof(*device));
}

/**
 * hid_device_new() - Take a free slot for a device.
 * @host: the host
 * @id: the platform's name for the device
 *
 * Return: the device, NULL when HID_HOST_DEVICES are served already.
 */
struct HidDevice *hid_device_new(struct HidHost *host, ULONG id)
{
    for (ULONG slot = 0; slot < HID_HOST_DEVICES; slot++)
    {
        struct HidDevice *device = &host->devices[slot];

        if (!device->used)
        {
            device->used = TRUE;
            device->id = id;
            return device;
        }
    }

    return NULL;
}

/**
 * hid_timer_start() - Start a device's timer.
 * @host: the host
 * @device: the device
 * @timer: what is waited for: an enum HidTimer
 * @delay: for how long, in milliseconds
 */
void hid_timer_start(struct HidHost *host, struct HidDevice *device, UBYTE timer, ULONG delay)
{
    device->timer = timer;
    device->deadline = host->now + delay;
}

/**
 * hid_device_close() - End a device's connection and give up what the host holds of it.
 * @host: the host
 * @device: the device
 *
 * A BR/EDR device's channels are closed; an LE device's notifications
 * are no longer taken. The device stays known.
 */
void hid_device_close(struct HidHost *host, struct HidDevice *device)
{
    hid_session_close(host, device);
    if (device->le)
    {
        hid_gatt_close(host, device);
    }
}

/**
 * hid_device_refuse() - A device cannot be used.
 * @host: the host
 * @device: the device
 *
 * Its channels are closed and the platform is told. The slot stays taken
 * until hid_host_gone(), so that channels the device opens meanwhile are
 * closed without asking it again.
 */
void hid_device_refuse(struct HidHost *host, struct HidDevice *device)
{
    hid_device_close(host, device);
    device->known = FALSE;
    device->querying = FALSE;
    device->refused = TRUE;
    host->ops->notify(host->context, device->id, HID_HOST_NOTICE_REFUSED);
}

/**
 * device_page_used() - Whether the host translates input of a usage page.
 * @page: the usage page
 *
 * Return: TRUE for the pages of keyboards, mice and media keys.
 */
static BOOL device_page_used(UWORD page)
{
    return (BOOL)(page == HID_PAGE_GENERIC_DESKTOP || page == HID_PAGE_KEYBOARD || page == HID_PAGE_BUTTON ||
                  page == HID_PAGE_CONSUMER);
}

/**
 * device_usable() - Whether a parsed descriptor has input the host translates.
 * @parsed: the descriptor
 *
 * A device of another kind that happens to speak HID, such as the motion
 * sensor of a pair of headphones, has none: serving it would only keep
 * its channels open.
 *
 * Return: TRUE when an Input field has a usage on one of the host's pages.
 */
static BOOL device_usable(const struct HidDescriptor *parsed)
{
    for (ULONG index = 0; index < parsed->count.fields; index++)
    {
        const struct HidField *field = &parsed->fields[index];

        for (ULONG range = 0; field->kind == HID_REPORT_INPUT && range < field->usageRanges; range++)
        {
            if (device_page_used(parsed->usages[field->usageFirst + range].page))
            {
                return TRUE;
            }
        }
    }

    return FALSE;
}

/**
 * hid_device_parse() - Parse a report descriptor into a device's tables.
 * @device: the device
 * @descriptor: the descriptor
 * @length: its length in octets
 *
 * Return: FALSE for a descriptor that does not parse, needs more than the tables hold, or has no
 * input the host translates.
 */
BOOL hid_device_parse(struct HidDevice *device, const UBYTE *descriptor, ULONG length)
{
    struct HidStorage storage;

    storage.fields = device->fields;
    storage.usages = device->usages;
    storage.collections = device->collections;
    storage.reports = device->reports;
    storage.capacity.fields = HID_HOST_FIELDS;
    storage.capacity.usages = HID_HOST_USAGES;
    storage.capacity.collections = HID_HOST_COLLECTIONS;
    storage.capacity.reports = HID_HOST_REPORTS;

    return (BOOL)(hid_parse(descriptor, length, &storage, &device->parsed) == HID_OK &&
                  device_usable(&device->parsed));
}

/**
 * device_recall() - Make a device known from the block kept with its bond.
 * @device: the device
 * @block: the block, possibly none
 * @length: its length in octets
 *
 * Return: FALSE without a block of this host's that holds together.
 */
static BOOL device_recall(struct HidDevice *device, const UBYTE *block, ULONG length)
{
    const UBYTE *descriptor;
    ULONG size;

    return (BOOL)(block != NULL && hid_cache_read(block, length, &device->attributes, &descriptor, &size) &&
                  hid_device_parse(device, descriptor, size));
}

/**
 * device_learn() - Make a device known from its service record, and keep what was learnt with its bond.
 * @host: the host
 * @device: the device
 * @answer: the answer to the service query
 * @length: its length in octets
 *
 * Return: FALSE when the answer has no HID record with a report descriptor the host can use.
 */
static BOOL device_learn(struct HidHost *host, struct HidDevice *device, const UBYTE *answer, ULONG length)
{
    struct HidAttributes attributes;
    const UBYTE *descriptor;
    ULONG size;

    if (!hid_record_read(answer, length, &attributes, &descriptor, &size) || size > HID_HOST_DESCRIPTOR_MAX)
    {
        return FALSE;
    }

    UBYTE *copy = hid_cache_start(host->work, &attributes, size);

    hid_copy(copy, descriptor, size);
    hid_record_mend(copy, size);
    if (!hid_device_parse(device, copy, size))
    {
        return FALSE;
    }
    device->attributes = attributes;

    ULONG total = hid_cache_finish(host->work, size);

    host->ops->store(host->context, device->id, host->work, total <= HID_HOST_BLOCK_MAX ? total : 0);

    return TRUE;
}

/**
 * hid_host_present() - A paired HID device is connected.
 * @host: the host
 * @device: the platform's name for the device
 * @block: the block kept with its bond, NULL for none
 * @length: the block's length in octets
 *
 * Told of a device it knows already, the host does nothing. A ninth
 * device is refused.
 */
void hid_host_present(struct HidHost *host, ULONG device, const UBYTE *block, ULONG length)
{
    struct HidDevice *found = hid_device_find(host, device);

    if (found != NULL)
    {
        return;
    }
    found = hid_device_new(host, device);
    if (found == NULL)
    {
        host->ops->notify(host->context, device, HID_HOST_NOTICE_REFUSED);
        return;
    }
    if (!device_recall(found, block, length))
    {
        found->querying = host->ops->query(host->context, device);
        if (!found->querying)
        {
            hid_device_refuse(host, found);
        }
        return;
    }
    found->known = TRUE;
    if ((found->attributes.flags & HID_HOST_FLAG_RECONNECT_INITIATE) != 0)
    {
        hid_timer_start(host, found, HID_TIMER_GRACE, GRACE_MS);
    }
    else
    {
        found->wantOpen = TRUE;
    }
    hid_session_advance(host, found);
}

/**
 * hid_host_services() - The answer to a device's service query, or its failure.
 * @host: the host
 * @device: the device
 * @answer: the answer: a sequence of attribute lists; NULL when the query failed
 * @length: its length in octets
 *
 * The answer is the platform's again when this returns.
 */
void hid_host_services(struct HidHost *host, ULONG device, const UBYTE *answer, ULONG length)
{
    struct HidDevice *found = hid_device_find(host, device);

    if (found == NULL || !found->querying)
    {
        return;
    }
    found->querying = FALSE;
    if (answer == NULL || !device_learn(host, found, answer, length))
    {
        hid_device_refuse(host, found);
        return;
    }
    found->known = TRUE;
    found->wantOpen = TRUE;
    hid_session_advance(host, found);
}

/**
 * hid_host_gone() - A device is no longer connected.
 * @host: the host
 * @device: the device
 *
 * Everything it held down is released and the host forgets it. Its
 * channels went with the connection: none is closed, and what the stack
 * still tells of them is ignored. An LE device's notifications are no
 * longer taken, and the completion of a request under way is ignored.
 */
void hid_host_gone(struct HidHost *host, ULONG device)
{
    struct HidDevice *found = hid_device_find(host, device);

    if (found == NULL)
    {
        return;
    }
    hid_session_end(host, found);
    if (found->le)
    {
        hid_gatt_close(host, found);
    }
    hid_device_free(found);
}

/**
 * hid_host_unplug() - The user removes a device: tell it to forget this host.
 * @host: the host
 * @device: the device
 *
 * A virtual cable unplug goes out when the control channel is open, the
 * channels are closed and the host forgets the device. An LE device has
 * no virtual cable: it is let go and forgotten. Removing the bond is the
 * caller's.
 */
void hid_host_unplug(struct HidHost *host, ULONG device)
{
    struct HidDevice *found = hid_device_find(host, device);

    if (found == NULL)
    {
        return;
    }
    if (found->le)
    {
        hid_device_close(host, found);
    }
    else
    {
        hid_session_unplug(host, found);
    }
    hid_device_free(found);
}

/**
 * hid_host_stop() - End every connection.
 * @host: the host
 *
 * Everything held down is released, every channel closed (interrupt
 * before control), every LE device's notifications let go, every device
 * forgotten. The host can be used again.
 */
void hid_host_stop(struct HidHost *host)
{
    for (ULONG slot = 0; slot < HID_HOST_DEVICES; slot++)
    {
        struct HidDevice *device = &host->devices[slot];

        if (device->used)
        {
            hid_device_close(host, device);
            hid_device_free(device);
        }
    }
}

/**
 * hid_host_leds() - The lock-key lights the system wants shown.
 * @host: the host
 * @leds: the lights that are lit: enum HidHostLed bits
 *
 * Every connected keyboard is sent them when they changed; one that
 * connects later is sent them then.
 */
void hid_host_leds(struct HidHost *host, UBYTE leds)
{
    if (leds == host->leds)
    {
        return;
    }
    host->leds = leds;
    for (ULONG slot = 0; slot < HID_HOST_DEVICES; slot++)
    {
        struct HidDevice *device = &host->devices[slot];

        if (device->used && device->le)
        {
            hid_gatt_leds(host, device);
        }
        else if (device->used)
        {
            hid_session_leds(host, device);
        }
    }
}

/**
 * device_remaining() - How long a device's timer still runs.
 * @host: the host
 * @device: the device
 *
 * Return: milliseconds, 0 when it has expired; HID_HOST_WAIT_FOREVER when the device times nothing.
 */
static ULONG device_remaining(const struct HidHost *host, const struct HidDevice *device)
{
    LONG left = (LONG)(device->deadline - host->now);

    if (!device->used || device->timer == HID_TIMER_NONE)
    {
        return HID_HOST_WAIT_FOREVER;
    }

    return left > 0 ? (ULONG)left : 0;
}

/**
 * hid_host_time() - Tell the host the time.
 * @host: the host
 * @now: the time, in milliseconds; it may wrap
 *
 * What has expired by now is acted on.
 */
void hid_host_time(struct HidHost *host, ULONG now)
{
    host->now = now;
    for (ULONG slot = 0; slot < HID_HOST_DEVICES; slot++)
    {
        if (device_remaining(host, &host->devices[slot]) == 0)
        {
            hid_session_timeout(host, &host->devices[slot]);
        }
    }
}

/**
 * hid_host_wait() - How long the platform may wait before the next hid_host_time().
 * @host: the host
 *
 * Return: milliseconds, HID_HOST_WAIT_FOREVER when nothing is timed.
 */
ULONG hid_host_wait(const struct HidHost *host)
{
    ULONG wait = HID_HOST_WAIT_FOREVER;

    for (ULONG slot = 0; slot < HID_HOST_DEVICES; slot++)
    {
        ULONG left = device_remaining(host, &host->devices[slot]);

        if (left < wait)
        {
            wait = left;
        }
    }

    return wait;
}

/**
 * device_state() - Where a device stands.
 * @device: the device
 *
 * Return: an enum HidHostState.
 */
static UBYTE device_state(const struct HidDevice *device)
{
    if (device->refused)
    {
        return HID_HOST_STATE_REFUSED;
    }
    if (device->querying || (device->le && !device->running))
    {
        return HID_HOST_STATE_QUERY;
    }
    if (device->running)
    {
        return HID_HOST_STATE_RUNNING;
    }
    if (device->channels[HID_CHANNEL_CONTROL].state != HID_CHANNEL_ABSENT ||
        device->channels[HID_CHANNEL_INTERRUPT].state != HID_CHANNEL_ABSENT)
    {
        return HID_HOST_STATE_CONNECTING;
    }

    return HID_HOST_STATE_WAITING;
}

/**
 * hid_host_device() - Copy out what the host knows of one of its devices.
 * @host: the host
 * @index: which device, counting those the host serves from 0
 * @info: where it goes
 *
 * Return: FALSE when the host serves no more than @index devices.
 */
BOOL hid_host_device(const struct HidHost *host, ULONG index, struct HidHostDeviceInfo *info)
{
    ULONG seen = 0;

    for (ULONG slot = 0; slot < HID_HOST_DEVICES; slot++)
    {
        const struct HidDevice *device = &host->devices[slot];

        if (!device->used || seen++ != index)
        {
            continue;
        }
        info->device = device->id;
        info->control = device->channels[HID_CHANNEL_CONTROL].id;
        info->interrupt = device->channels[HID_CHANNEL_INTERRUPT].id;
        info->parserVersion = device->attributes.parserVersion;
        info->state = device_state(device);
        info->flags = device->attributes.flags;
        info->subclass = device->attributes.subclass;
        info->country = device->attributes.country;
        return TRUE;
    }

    return FALSE;
}
