/* SPDX-License-Identifier: MPL-2.0 */
/*
 * battery.c - when the sink's battery level is read (audio/battery.h).
 */

#include <string.h>

#include "audio/battery.h"

#define BATTERY_ASK_AGAIN_MS 1000u /* from a query that could not be made to the next try */

/**
 * battery_init() - Start with no device.
 * @battery: the part
 * @ops: what it calls
 * @context: for them
 * @now: the time, in milliseconds
 */
void battery_init(struct Battery *battery, const struct BatteryOps *ops, APTR context, ULONG now)
{
    memset(battery, 0, sizeof(*battery));
    battery->ops = ops;
    battery->context = context;
    battery->now = now;
    battery->interval = BATTERY_INTERVAL_MS;
}

/**
 * battery_interval() - Set the time from a level told to the next reading.
 * @battery: the part
 * @milliseconds: the time; it holds from the next level told
 */
void battery_interval(struct Battery *battery, ULONG milliseconds)
{
    battery->interval = milliseconds;
}

/**
 * battery_enter() - Enter a state that lasts at most a time.
 * @battery: the part
 * @state: an enum BatteryState
 * @milliseconds: how long it lasts
 */
static void battery_enter(struct Battery *battery, UBYTE state, ULONG milliseconds)
{
    battery->state = state;
    battery->due = battery->now + milliseconds;
}

/**
 * battery_drop() - End a reading: close the connection if there is one, and wait for the next.
 * @battery: the part
 * @milliseconds: until the next reading
 */
static void battery_drop(struct Battery *battery, ULONG milliseconds)
{
    if (battery->open)
    {
        battery->open = FALSE;
        battery->ops->disconnect(battery->context, battery->device);
    }
    battery_enter(battery, BATTERY_WAITING, milliseconds);
}

/**
 * battery_device() - The sink that can tell its level is connected, or there is none any more.
 * @battery: the part
 * @device: the device, BATTERY_DEVICE_NONE for none
 *
 * Told again for the device being read, it changes nothing. What is known of a device
 * stays until another one comes.
 */
void battery_device(struct Battery *battery, ULONG device)
{
    if (device == battery->device)
    {
        return;
    }
    if (battery->device != BATTERY_DEVICE_NONE && battery->open)
    {
        battery->open = FALSE;
        battery->ops->disconnect(battery->context, battery->device);
    }
    battery->device = device;
    battery->state = BATTERY_IDLE;
    if (device == BATTERY_DEVICE_NONE)
    {
        return;
    }
    if (device != battery->owner)
    {
        battery->owner = device;
        battery->server = BATTERY_CHANNEL_NONE;
        battery->known = FALSE;
    }
    battery_enter(battery, BATTERY_WAITING, BATTERY_FIRST_MS);
}

/**
 * battery_connect() - Connect to the device's server channel.
 * @battery: the part, the channel known
 */
static void battery_connect(struct Battery *battery)
{
    if (!battery->ops->connect(battery->context, battery->device, battery->server))
    {
        battery_enter(battery, BATTERY_WAITING, BATTERY_RETRY_MS);
        return;
    }
    battery->open = TRUE;
    battery_enter(battery, BATTERY_CONNECTING, BATTERY_SETUP_MS);
}

/**
 * battery_channel() - The device's Hands-Free record was read, or could not be.
 * @battery: the part
 * @server: its server channel, BATTERY_CHANNEL_NONE when there is none
 */
void battery_channel(struct Battery *battery, UBYTE server)
{
    if (battery->state != BATTERY_QUERYING)
    {
        return;
    }
    battery->server = server;
    if (server == BATTERY_CHANNEL_NONE)
    {
        battery_enter(battery, BATTERY_WAITING, BATTERY_RETRY_MS);
        return;
    }
    battery_connect(battery);
}

/**
 * battery_established() - A Hands-Free connection with a device is established: ours, or one it opened.
 * @battery: the part
 * @device: the device
 */
void battery_established(struct Battery *battery, ULONG device)
{
    if (device != battery->device || device == BATTERY_DEVICE_NONE)
    {
        return;
    }
    battery->open = TRUE;
    if (battery->state != BATTERY_CLOSING)
    {
        battery_enter(battery, BATTERY_READING, BATTERY_READ_MS);
    }
}

/**
 * battery_level() - A device told its battery level.
 * @battery: the part
 * @device: the device
 * @percent: the level
 * @source: who told it: the platform's number
 *
 * The connection is closed when the linger ends.
 */
void battery_level(struct Battery *battery, ULONG device, UBYTE percent, UBYTE source)
{
    if (device != battery->device || device == BATTERY_DEVICE_NONE)
    {
        return;
    }
    battery->percent = percent;
    battery->source = source;
    battery->toldAt = battery->now;
    battery->known = TRUE;
    battery->open = TRUE;
    battery_enter(battery, BATTERY_CLOSING, BATTERY_LINGER_MS);
}

/**
 * battery_closed() - The Hands-Free connection with a device closed, or was never made.
 * @battery: the part
 * @device: the device
 *
 * A reading under way ends without its level.
 */
void battery_closed(struct Battery *battery, ULONG device)
{
    if (device != battery->device || device == BATTERY_DEVICE_NONE)
    {
        return;
    }
    battery->open = FALSE;
    if (battery->state == BATTERY_CLOSING)
    {
        battery_enter(battery, BATTERY_WAITING, battery->interval);
    }
    else if (battery->state == BATTERY_CONNECTING || battery->state == BATTERY_READING)
    {
        battery_enter(battery, BATTERY_WAITING, BATTERY_RETRY_MS);
    }
}

/**
 * battery_refresh() - A program wants the level now: the reading that waits is due at once.
 * @battery: the part
 */
void battery_refresh(struct Battery *battery)
{
    if (battery->state == BATTERY_WAITING)
    {
        battery->due = battery->now;
    }
}

/**
 * battery_start() - The wait ended: begin a reading.
 * @battery: the part
 */
static void battery_start(struct Battery *battery)
{
    if (battery->server != BATTERY_CHANNEL_NONE)
    {
        battery_connect(battery);
    }
    else if (battery->ops->query(battery->context, battery->device))
    {
        battery_enter(battery, BATTERY_QUERYING, BATTERY_SETUP_MS);
    }
    else
    {
        battery_enter(battery, BATTERY_WAITING, BATTERY_ASK_AGAIN_MS);
    }
}

/**
 * battery_time() - Tell the part the time: what is due is done.
 * @battery: the part
 * @now: the time, in milliseconds; the number wraps
 */
void battery_time(struct Battery *battery, ULONG now)
{
    battery->now = now;
    if (battery->state == BATTERY_IDLE || (LONG)(now - battery->due) < 0)
    {
        return;
    }
    switch (battery->state)
    {
    case BATTERY_WAITING:
        battery_start(battery);
        break;
    case BATTERY_CLOSING:
        battery_drop(battery, battery->interval);
        break;
    default:
        battery_drop(battery, BATTERY_RETRY_MS);
        break;
    }
}

/**
 * battery_wait() - How long the platform may wait before the next battery_time().
 * @battery: the part
 *
 * Return: milliseconds, BATTERY_WAIT_FOREVER when nothing is timed.
 */
ULONG battery_wait(const struct Battery *battery)
{
    LONG left = (LONG)(battery->due - battery->now);

    if (battery->state == BATTERY_IDLE)
    {
        return BATTERY_WAIT_FOREVER;
    }

    return left > 0 ? (ULONG)left : 0;
}

/**
 * battery_reading() - Whether a reading is under way: the Hands-Free connection is open or being made.
 * @battery: the part
 *
 * Return: TRUE from the query to the connection's end.
 */
BOOL battery_reading(const struct Battery *battery)
{
    return (BOOL)(battery->state >= BATTERY_QUERYING);
}
