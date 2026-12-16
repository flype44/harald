/* SPDX-License-Identifier: MPL-2.0 */
/*
 * remote.c - the remote control's devices: what the platform tells of them,
 * the life of a device's control channel, and the time.
 *
 * A device is known from the moment the platform says its audio connection
 * is up (remote_audio_up()) or it opens the channel itself. Its channel
 * is one of three: none, being opened by us, open. How it comes about is
 * in remote.h. When it ends, everything that hung on it is given up: the
 * button held is released, what was registered for and what waits to be
 * sent are forgotten, and the volume is the platform's again.
 *
 * Each device has a timer for each thing that waits (enum RemoteTimer);
 * remote_wait() is the shortest of them.
 */

#include "audio/remote_private.h"

#define RANDOM_FALLBACK 0x2545F491u /* the state of the random numbers when the seed is 0, which has none */
#define RANDOM_SHIFT_LEFT 13u       /* the xorshift32 generator's three shifts */
#define RANDOM_SHIFT_RIGHT 17u      /* ... */
#define RANDOM_SHIFT_LEFT_2 5u      /* ... */

/**
 * remote_size() - How much memory a remote needs.
 *
 * Return: the size of a struct Remote in octets.
 */
ULONG remote_size(void)
{
    return sizeof(struct Remote);
}

/**
 * remote_init() - Make a remote of memory.
 * @remote: remote_size() octets, aligned for a ULONG
 * @ops: what the remote calls; it must outlive the remote
 * @context: the argument of those calls
 * @now: the time, in milliseconds; it may wrap
 * @seed: the seed of the random time a collision of channels is retried after; it should differ from the device's
 */
void remote_init(struct Remote *remote, const struct RemoteOps *ops, APTR context, ULONG now, ULONG seed)
{
    remote_clear(remote, sizeof(*remote));
    remote->ops = ops;
    remote->context = context;
    remote->now = now;
    remote->random = seed != 0 ? seed : RANDOM_FALLBACK;
    remote->playback = REMOTE_PLAYBACK_STOPPED;
}

/**
 * remote_find() - Find a device by the platform's name for it.
 * @remote: the remote
 * @device: the name
 *
 * Return: the device, NULL when the remote was not told of it.
 */
struct RemoteDevice *remote_find(struct Remote *remote, ULONG device)
{
    for (ULONG slot = 0; slot < REMOTE_DEVICES; slot++)
    {
        if (remote->devices[slot].used && remote->devices[slot].id == device)
        {
            return &remote->devices[slot];
        }
    }

    return NULL;
}

/**
 * remote_new() - Take a free slot for a device.
 * @remote: the remote
 * @device: the platform's name for the device
 *
 * Return: the device, NULL when REMOTE_DEVICES are served already.
 */
static struct RemoteDevice *remote_new(struct Remote *remote, ULONG device)
{
    for (ULONG slot = 0; slot < REMOTE_DEVICES; slot++)
    {
        struct RemoteDevice *found = &remote->devices[slot];

        if (!found->used)
        {
            remote_clear(found, sizeof(*found));
            found->used = TRUE;
            found->id = device;
            found->state = REMOTE_STATE_WAITING;
            return found;
        }
    }

    return NULL;
}

/**
 * remote_arm() - Start one of a device's timers.
 * @remote: the remote
 * @device: the device
 * @timer: an enum RemoteTimer
 * @delay: for how long, in milliseconds
 */
void remote_arm(struct Remote *remote, struct RemoteDevice *device, UBYTE timer, ULONG delay)
{
    device->armed |= (UBYTE)(1u << timer);
    device->deadline[timer] = remote->now + delay;
}

/**
 * remote_disarm() - Stop one of a device's timers.
 * @device: the device
 * @timer: an enum RemoteTimer
 */
void remote_disarm(struct RemoteDevice *device, UBYTE timer)
{
    device->armed &= (UBYTE)~(1u << timer);
}

/**
 * remote_random() - The next random number.
 * @remote: the remote
 *
 * Return: a number from a xorshift generator; nothing here needs a good one.
 */
static ULONG remote_random(struct Remote *remote)
{
    ULONG state = remote->random;

    state ^= state << RANDOM_SHIFT_LEFT;
    state ^= state >> RANDOM_SHIFT_RIGHT;
    state ^= state << RANDOM_SHIFT_LEFT_2;
    remote->random = state;

    return state;
}

/**
 * remote_open() - Open the control channel to a device.
 * @remote: the remote
 * @device: the device, with no channel
 *
 * The platform is told when the channel cannot be opened.
 */
static void remote_open(struct Remote *remote, struct RemoteDevice *device)
{
    ULONG channel = remote->ops->open(remote->context, device->id, REMOTE_PSM_CONTROL, REMOTE_SECURITY);

    remote_disarm(device, REMOTE_TIMER_OPEN);
    if (channel == REMOTE_CHANNEL_NONE)
    {
        remote->ops->notify(remote->context, device->id, REMOTE_NOTICE_FAILED);
        return;
    }
    device->channel = channel;
    device->state = REMOTE_STATE_OPENING;
}

/**
 * remote_up() - The control channel of a device is open.
 * @remote: the remote
 * @device: the device
 * @channel: the platform's name for it
 * @mtu: the largest packet to send on it
 */
static void remote_up(struct Remote *remote, struct RemoteDevice *device, ULONG channel, ULONG mtu)
{
    remote_disarm(device, REMOTE_TIMER_OPEN);
    device->channel = channel;
    device->mtu = mtu;
    device->state = REMOTE_STATE_OPEN;
    device->ready = TRUE;
    remote->ops->notify(remote->context, device->id, REMOTE_NOTICE_READY);
    remote_volume_start(remote, device);
}

/**
 * remote_drop() - A device's channel is over, or it never came: give up what hung on it.
 * @remote: the remote
 * @device: the device
 *
 * The button held is released first; the platform is told when it was told READY. The device stays known.
 */
static void remote_drop(struct Remote *remote, struct RemoteDevice *device)
{
    remote_target_release(remote, device);
    remote_target_reset(device);
    remote_avctp_reset(device);
    remote_volume_reset(device);
    for (UBYTE timer = 0; timer < REMOTE_TIMER_COUNT; timer++)
    {
        remote_disarm(device, timer);
    }
    device->channel = REMOTE_CHANNEL_NONE;
    device->mtu = 0;
    device->state = REMOTE_STATE_WAITING;
    if (device->ready)
    {
        device->ready = FALSE;
        remote->ops->notify(remote->context, device->id, REMOTE_NOTICE_ENDED);
    }
}

/**
 * remote_forget() - Close a device's channel, give up what hung on it and free its slot.
 * @remote: the remote
 * @device: the device
 * @close: the channel is to be closed: it did not go with the connection
 */
static void remote_forget(struct Remote *remote, struct RemoteDevice *device, BOOL close)
{
    if (close && device->channel != REMOTE_CHANNEL_NONE)
    {
        remote->ops->close(remote->context, device->channel);
    }
    remote_drop(remote, device);
    remote_clear(device, sizeof(*device));
}

/**
 * remote_stop() - End every channel.
 * @remote: the remote
 *
 * Every channel is closed, every device forgotten. The remote can be used again.
 */
void remote_stop(struct Remote *remote)
{
    for (ULONG slot = 0; slot < REMOTE_DEVICES; slot++)
    {
        if (remote->devices[slot].used)
        {
            remote_forget(remote, &remote->devices[slot], TRUE);
        }
    }
}

/**
 * remote_audio_up() - The audio connection to a device is up.
 * @remote: the remote
 * @device: the platform's name for the device
 * @initiated: we made the audio connection: the channel is opened at once; else the device is given
 *             REMOTE_DELAY_MS to open it first
 * @central: we are the Central of the connection: a collision of channels is retried at once
 *
 * Told of a device that has a channel, or is opening one, the remote only notes whether it is the Central.
 *
 * Return: FALSE when REMOTE_DEVICES are served already.
 */
BOOL remote_audio_up(struct Remote *remote, ULONG device, BOOL initiated, BOOL central)
{
    struct RemoteDevice *found = remote_find(remote, device);

    if (found == NULL)
    {
        found = remote_new(remote, device);
    }
    if (found == NULL)
    {
        return FALSE;
    }
    found->central = central;
    if (found->state != REMOTE_STATE_WAITING)
    {
        return TRUE;
    }
    if (initiated)
    {
        remote_open(remote, found);
    }
    else
    {
        remote_arm(remote, found, REMOTE_TIMER_OPEN, REMOTE_DELAY_MS);
    }

    return TRUE;
}

/**
 * remote_release() - The audio connection to a device ended; the connection did not.
 * @remote: the remote
 * @device: the platform's name for the device
 *
 * Its channel is closed and the device forgotten.
 */
void remote_release(struct Remote *remote, ULONG device)
{
    struct RemoteDevice *found = remote_find(remote, device);

    if (found != NULL)
    {
        remote_forget(remote, found, TRUE);
    }
}

/**
 * remote_gone() - A device is no longer connected.
 * @remote: the remote
 * @device: the platform's name for the device
 *
 * Its channel went with the connection: none is closed, and what the stack still tells of it is ignored.
 */
void remote_gone(struct Remote *remote, ULONG device)
{
    struct RemoteDevice *found = remote_find(remote, device);

    if (found != NULL)
    {
        remote_forget(remote, found, FALSE);
    }
}

/**
 * remote_find_channel() - Find the device a channel belongs to.
 * @remote: the remote
 * @channel: the platform's name for the channel
 *
 * Return: the device, NULL when the remote has no such channel.
 */
static struct RemoteDevice *remote_find_channel(struct Remote *remote, ULONG channel)
{
    for (ULONG slot = 0; slot < REMOTE_DEVICES; slot++)
    {
        const struct RemoteDevice *found = &remote->devices[slot];

        if (found->used && found->state != REMOTE_STATE_WAITING && found->channel == channel)
        {
            return &remote->devices[slot];
        }
    }

    return NULL;
}

/**
 * remote_channel_opened() - A channel the remote opened is open.
 * @remote: the remote
 * @channel: the channel, as struct RemoteOps.open returned it
 * @mtu: the largest packet to send on it
 */
void remote_channel_opened(struct Remote *remote, ULONG channel, ULONG mtu)
{
    struct RemoteDevice *device = remote_find_channel(remote, channel);

    if (device != NULL && device->state == REMOTE_STATE_OPENING)
    {
        remote_up(remote, device, channel, mtu);
    }
}

/**
 * remote_collide() - The device opened its channel while ours was being opened (AVRCP 4.1.1).
 * @remote: the remote
 * @device: the device
 * @channel: the device's channel
 *
 * Both are closed. The Central opens again at once; the other side waits a random time first.
 */
static void remote_collide(struct Remote *remote, struct RemoteDevice *device, ULONG channel)
{
    remote->ops->close(remote->context, device->channel);
    remote->ops->close(remote->context, channel);
    remote_drop(remote, device);
    if (device->central)
    {
        remote_open(remote, device);
        return;
    }

    ULONG span = REMOTE_RETRY_MAX_MS - REMOTE_RETRY_MIN_MS + 1u;

    remote_arm(remote, device, REMOTE_TIMER_OPEN, REMOTE_RETRY_MIN_MS + remote_random(remote) % span);
}

/**
 * remote_channel_incoming() - A device opened a channel.
 * @remote: the remote
 * @device: the platform's name for the device
 * @psm: the PSM it opened
 * @channel: the platform's name for the channel
 * @mtu: the largest packet to send on it
 *
 * The channel is closed again when it is not on REMOTE_PSM_CONTROL, when REMOTE_DEVICES are served already, or
 * when the device has one (and it is open, which stays); a device that is opening one has both closed.
 */
void remote_channel_incoming(struct Remote *remote, ULONG device, UWORD psm, ULONG channel, ULONG mtu)
{
    struct RemoteDevice *found = remote_find(remote, device);

    if (psm != REMOTE_PSM_CONTROL)
    {
        remote->ops->close(remote->context, channel);
        return;
    }
    if (found == NULL)
    {
        found = remote_new(remote, device);
    }
    if (found == NULL || found->state == REMOTE_STATE_OPEN)
    {
        remote->ops->close(remote->context, channel);
    }
    else if (found->state == REMOTE_STATE_OPENING)
    {
        remote_collide(remote, found, channel);
    }
    else
    {
        remote_up(remote, found, channel, mtu);
    }
}

/**
 * remote_channel_closed() - A channel closed, or one the remote opened never opened.
 * @remote: the remote
 * @channel: the channel; its name is free from now on
 *
 * The platform is told: ENDED when the channel had been reported READY, else FAILED for one the remote opened.
 */
void remote_channel_closed(struct Remote *remote, ULONG channel)
{
    struct RemoteDevice *device = remote_find_channel(remote, channel);

    if (device == NULL)
    {
        return;
    }
    if (device->state == REMOTE_STATE_OPENING)
    {
        remote->ops->notify(remote->context, device->id, REMOTE_NOTICE_FAILED);
    }
    remote_drop(remote, device);
}

/**
 * remote_channel_data() - A packet arrived on a channel.
 * @remote: the remote
 * @channel: the channel
 * @data: the packet
 * @length: its length in octets
 */
void remote_channel_data(struct Remote *remote, ULONG channel, const UBYTE *data, ULONG length)
{
    struct RemoteDevice *device = remote_find_channel(remote, channel);

    if (device != NULL && device->state == REMOTE_STATE_OPEN)
    {
        remote_avctp_receive(remote, device, data, length);
    }
}

/**
 * remote_channel_writable() - A channel that refused a packet has room again.
 * @remote: the remote
 * @channel: the channel
 *
 * What was kept goes out now.
 */
void remote_channel_writable(struct Remote *remote, ULONG channel)
{
    struct RemoteDevice *device = remote_find_channel(remote, channel);

    if (device != NULL)
    {
        remote_avctp_flush(remote, device);
    }
}

/**
 * remote_expired() - A device's timer expired.
 * @remote: the remote
 * @device: the device
 * @timer: an enum RemoteTimer
 */
static void remote_expired(struct Remote *remote, struct RemoteDevice *device, UBYTE timer)
{
    remote_disarm(device, timer);
    switch (timer)
    {
    case REMOTE_TIMER_OPEN:
        if (device->state == REMOTE_STATE_WAITING)
        {
            remote_open(remote, device);
        }
        break;
    case REMOTE_TIMER_PRESS:
        remote_target_release(remote, device);
        break;
    default:
        remote_volume_timeout(remote, device);
        break;
    }
}

/**
 * remote_remaining() - How long a device's timer still runs.
 * @remote: the remote
 * @device: the device
 * @timer: an enum RemoteTimer
 *
 * Return: milliseconds, 0 when it has expired; REMOTE_WAIT_FOREVER when it is not armed.
 */
static ULONG remote_remaining(const struct Remote *remote, const struct RemoteDevice *device, UBYTE timer)
{
    LONG left = (LONG)(device->deadline[timer] - remote->now);

    if (!device->used || (device->armed & (1u << timer)) == 0)
    {
        return REMOTE_WAIT_FOREVER;
    }

    return left > 0 ? (ULONG)left : 0;
}

/**
 * remote_time() - Tell the remote the time.
 * @remote: the remote
 * @now: the time, in milliseconds; it may wrap
 *
 * What has expired by now is acted on.
 */
void remote_time(struct Remote *remote, ULONG now)
{
    remote->now = now;
    for (ULONG slot = 0; slot < REMOTE_DEVICES; slot++)
    {
        for (UBYTE timer = 0; timer < REMOTE_TIMER_COUNT; timer++)
        {
            if (remote_remaining(remote, &remote->devices[slot], timer) == 0)
            {
                remote_expired(remote, &remote->devices[slot], timer);
            }
        }
    }
}

/**
 * remote_wait() - How long the platform may wait before the next remote_time().
 * @remote: the remote
 *
 * Return: milliseconds, REMOTE_WAIT_FOREVER when nothing is timed.
 */
ULONG remote_wait(const struct Remote *remote)
{
    ULONG wait = REMOTE_WAIT_FOREVER;

    for (ULONG slot = 0; slot < REMOTE_DEVICES; slot++)
    {
        for (UBYTE timer = 0; timer < REMOTE_TIMER_COUNT; timer++)
        {
            ULONG left = remote_remaining(remote, &remote->devices[slot], timer);

            if (left < wait)
            {
                wait = left;
            }
        }
    }

    return wait;
}

/**
 * remote_device() - Tell what is known of a device.
 * @remote: the remote
 * @index: which device, from 0, in the order of the table
 * @info: where its description goes
 *
 * Return: FALSE when there is no such device.
 */
BOOL remote_device(const struct Remote *remote, ULONG index, struct RemoteDeviceInfo *info)
{
    ULONG count = 0;

    for (ULONG slot = 0; slot < REMOTE_DEVICES; slot++)
    {
        const struct RemoteDevice *found = &remote->devices[slot];

        if (found->used && count++ == index)
        {
            info->device = found->id;
            info->channel = found->channel;
            info->mtu = found->mtu;
            info->state = found->state;
            info->volume = found->volumeState;
            info->level = found->level;
            info->held = found->held;
            return TRUE;
        }
    }

    return FALSE;
}
