/* SPDX-License-Identifier: MPL-2.0 */
/*
 * battery.h - when the sink's battery level is read: the audio service's
 * use of the Hands-Free connection (hfp/ag.h), kept apart from the
 * operating system so that the logic tests can drive it. Portable.
 *
 * A speaker or headset tells its battery level on the Hands-Free
 * connection only. That connection is not kept: a speaker was seen to
 * send none of its buttons while it is open
 * (docs/device-behaviour/sly-essb-hfp.md). So it is opened, the level is
 * taken, and it is closed again, now and then:
 *
 *     the sink is connected and has    battery_device()
 *     the Hands-Free service
 *     the sink is gone, or another     battery_device() with
 *                                      BATTERY_DEVICE_NONE
 *     the answer to ops.query          battery_channel()
 *     the connection is established    battery_established()
 *     the level was told               battery_level()
 *     the connection closed or failed  battery_closed()
 *     a program wants the level now    battery_refresh()
 *     after every wait                 battery_time(); wait at most
 *                                      battery_wait() milliseconds
 *
 * Decided here:
 *
 * - The first reading is BATTERY_FIRST_MS after the sink connected, so
 *   that its sound and its remote control are set up first; the next
 *   BATTERY_INTERVAL_MS after a level was told, BATTERY_RETRY_MS after a
 *   reading that told none.
 * - The device's server channel is asked for once a device, and kept.
 * - A reading ends BATTERY_LINGER_MS after the level was told: a device
 *   that tells its level twice (the indicator, then the vendor's report)
 *   is heard out. One that tells nothing within BATTERY_READ_MS of the
 *   connection is closed; one that never answers the query or never
 *   connects, after BATTERY_SETUP_MS.
 * - A connection the device opened itself is a reading like ours: it is
 *   closed when the level is told.
 * - The level last told stays known between readings and while the sink
 *   is away for a moment; another sink starts unknown.
 */

#ifndef HARALD_AUDIO_BATTERY_H
#define HARALD_AUDIO_BATTERY_H

#include <exec/types.h>

#define BATTERY_DEVICE_NONE 0u           /* no device: HARALD_HANDLE_NONE */
#define BATTERY_CHANNEL_NONE 0u          /* the device gave no server channel */
#define BATTERY_WAIT_FOREVER 0xFFFFFFFFu /* battery_wait(): nothing is timed */
#define BATTERY_FIRST_MS 8000u           /* from the sink's connection to the first reading; a working value */
#define BATTERY_INTERVAL_MS 600000u      /* from a level told to the next reading: ten minutes */
#define BATTERY_RETRY_MS 120000u         /* from a reading that told nothing to the next */
#define BATTERY_SETUP_MS 30000u          /* the longest the query and the connection may take */
#define BATTERY_READ_MS 10000u           /* the longest an established connection is kept without a level */
#define BATTERY_LINGER_MS 1500u          /* how long the connection stays after a level was told */

/* Where a reading stands. */
enum BatteryState : UBYTE
{
    BATTERY_IDLE,       /* no device to read */
    BATTERY_WAITING,    /* the next reading is due later */
    BATTERY_QUERYING,   /* the device's server channel is asked for */
    BATTERY_CONNECTING, /* the connection is being made */
    BATTERY_READING,    /* it is established: the level is awaited */
    BATTERY_CLOSING,    /* the level was told: the connection is closed when the linger ends */
};

/* What the part calls: from inside battery_time() and battery_device() only. */
struct BatteryOps
{
    /* Ask the device for its Hands-Free record; battery_channel() follows. FALSE when it
     * cannot be asked now: it is asked again a second later. */
    BOOL (*query)(APTR context, ULONG device);
    /* Connect to the device's server channel; battery_established() or battery_closed()
     * follows. FALSE when it cannot be tried. */
    BOOL (*connect)(APTR context, ULONG device, UBYTE server);
    /* Close the Hands-Free connection with the device, whoever opened it. */
    void (*disconnect)(APTR context, ULONG device);
};

/* The part's state: the platform's to keep, this part's to read and write. */
struct Battery
{
    const struct BatteryOps *ops;     /* what it calls */
    APTR                     context; /* for them */
    ULONG                    now;     /* the time as last told, in milliseconds */
    ULONG                    device;  /* the device read, BATTERY_DEVICE_NONE for none */
    ULONG                    owner;   /* the device server, percent, source and toldAt belong to */
    ULONG                    due;     /* when the state's time ends */
    ULONG                    toldAt;  /* when the level was told */
    ULONG                    interval; /* from a level told to the next reading */
    UBYTE                    state;   /* enum BatteryState */
    UBYTE                    server;  /* the owner's server channel, BATTERY_CHANNEL_NONE while unknown */
    UBYTE                    percent; /* the level last told */
    UBYTE                    source;  /* who told it: the platform's number */
    BOOL                     known;   /* percent, source and toldAt are valid */
    BOOL                     open;    /* a Hands-Free connection with the device is open or being made */
};

void battery_init(struct Battery *battery, const struct BatteryOps *ops, APTR context, ULONG now);
void battery_interval(struct Battery *battery, ULONG milliseconds);
void battery_device(struct Battery *battery, ULONG device);
void battery_channel(struct Battery *battery, UBYTE server);
void battery_established(struct Battery *battery, ULONG device);
void battery_level(struct Battery *battery, ULONG device, UBYTE percent, UBYTE source);
void battery_closed(struct Battery *battery, ULONG device);
void battery_refresh(struct Battery *battery);
void battery_time(struct Battery *battery, ULONG now);
ULONG battery_wait(const struct Battery *battery);
BOOL battery_reading(const struct Battery *battery);

#endif /* HARALD_AUDIO_BATTERY_H */
