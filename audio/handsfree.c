/* SPDX-License-Identifier: MPL-2.0 */
/*
 * handsfree.c - the audio service's Hands-Free side (audio/handsfree.h).
 *
 * Decided here:
 *
 * - The gateway's record is published and its server channel served, as
 *   the profile asks of a gateway; a connection the device opens is a
 *   reading like ours and is closed when its level is told
 *   (audio/battery.h).
 * - Without the listener (another program has RFCOMM's PSM) there is no
 *   Hands-Free side: the sound is served all the same.
 * - The gateway's and the multiplexer's functions are called from inside
 *   one another; what closes a connection is done from handsfree_time(),
 *   where none of them is on the stack.
 */

#include <exec/memory.h>
#include <proto/exec.h>
#include <proto/harald.h>

#include "audio/handsfree.h"
#include "audio/link.h"
#include "hfp/ag.h"
#include "hfp/rfcomm.h"

#define QUERY_NONE 0 /* no query of a device's Hands-Free record is under way */

/**
 * op_open() - struct RfcommOps.open: open a channel to a device.
 * @context: the Hands-Free side
 * @device: the device
 * @psm: the PSM
 * @security: an enum HaraldSecurity
 *
 * Return: the channel, RFCOMM_CHANNEL_NONE when it cannot be opened.
 */
static ULONG op_open(APTR context, ULONG device, UWORD psm, UBYTE security)
{
    struct HandsFree *handsFree = context;
    const struct HaraldChannelSpec spec = {psm, security, 0};
    LONG channel = HaraldOpenChannel(handsFree->session, device, &spec);

    return channel > 0 ? (ULONG)channel : RFCOMM_CHANNEL_NONE;
}

/**
 * op_close() - struct RfcommOps.close: close a channel.
 * @context: the Hands-Free side, unused
 * @channel: the channel
 */
static void op_close(APTR context, ULONG channel)
{
    (void)context;
    (void)HaraldCloseChannel(channel);
}

/**
 * op_send() - struct RfcommOps.send: send one frame on a channel.
 * @context: the Hands-Free side, unused
 * @channel: the channel
 * @data: the frame
 * @length: its length in octets
 *
 * Return: an enum RfcommSend.
 */
static UBYTE op_send(APTR context, ULONG channel, const UBYTE *data, ULONG length)
{
    LONG result = HaraldSend(channel, data, length);

    (void)context;
    if (result == HARALD_OK)
    {
        return RFCOMM_SEND_DONE;
    }

    return result == HARALD_ERROR_FULL ? RFCOMM_SEND_FULL : RFCOMM_SEND_FAILED;
}

/**
 * op_notify() - struct RfcommOps.notify: a port opened, closed or failed; the gateway and the schedule are told.
 * @context: the Hands-Free side
 * @device: the device
 * @port: the port
 * @server: its server channel, unused
 * @notice: an enum RfcommNotice
 */
static void op_notify(APTR context, ULONG device, ULONG port, UBYTE server, UBYTE notice)
{
    struct HandsFree *handsFree = context;

    (void)server;
    handsFree->changed = TRUE;
    if (notice == RFCOMM_NOTICE_OPEN)
    {
        if (ag_open(handsFree->ag, port, device))
        {
            battery_established(&handsFree->battery, device);
        }
        return;
    }
    ag_closed(handsFree->ag, port);
    battery_closed(&handsFree->battery, device);
}

/**
 * op_data() - struct RfcommOps.data: data on a port goes to the gateway.
 * @context: the Hands-Free side
 * @port: the port
 * @data: the data
 * @length: its length
 */
static void op_data(APTR context, ULONG port, const UBYTE *data, ULONG length)
{
    struct HandsFree *handsFree = context;

    ag_data(handsFree->ag, port, data, length);
}

static const struct RfcommOps rfcommOps = {op_open, op_close, op_send, op_notify, op_data};

/**
 * op_write() - struct AgOps.write: the gateway's answer goes out on its port.
 * @context: the Hands-Free side
 * @port: the port
 * @data: the answer
 * @length: its length
 *
 * Return: FALSE when the port cannot take it.
 */
static BOOL op_write(APTR context, ULONG port, const UBYTE *data, ULONG length)
{
    struct HandsFree *handsFree = context;

    return rfcomm_write(handsFree->rfcomm, port, data, length);
}

/**
 * op_ag_notify() - struct AgOps.notify: nothing to do; the level is what the connection is for.
 * @context: the Hands-Free side, unused
 * @port: the port, unused
 * @notice: an enum AgNotice, unused
 */
static void op_ag_notify(APTR context, ULONG port, UBYTE notice)
{
    (void)context;
    (void)port;
    (void)notice;
}

/**
 * op_features() - struct AgOps.features: nothing to do.
 * @context: the Hands-Free side, unused
 * @port: the port, unused
 * @features: the bit map of AT+BRSF, unused
 */
static void op_features(APTR context, ULONG port, ULONG features)
{
    (void)context;
    (void)port;
    (void)features;
}

/**
 * op_indicator() - struct AgOps.indicator: remember that the level that follows is the indicator's.
 * @context: the Hands-Free side
 * @port: the port, unused
 * @number: the indicator
 * @value: its value, unused
 */
static void op_indicator(APTR context, ULONG port, UWORD number, ULONG value)
{
    struct HandsFree *handsFree = context;

    (void)port;
    (void)value;
    handsFree->indicatorTold = (BOOL)(number == AG_INDICATOR_BATTERY);
}

/**
 * op_battery() - struct AgOps.battery: the level goes to the schedule, with who told it.
 * @context: the Hands-Free side
 * @port: the port
 * @percent: the level
 *
 * The gateway tells the HF indicator first when the level is one (op_indicator()); else it is the vendor's report.
 */
static void op_battery(APTR context, ULONG port, UBYTE percent)
{
    struct HandsFree *handsFree = context;
    struct AgPortInfo info;
    UBYTE source = handsFree->indicatorTold ? AUDIO_LINK_BATTERY_INDICATOR : AUDIO_LINK_BATTERY_VENDOR;

    handsFree->indicatorTold = FALSE;
    for (ULONG index = 0; ag_port(handsFree->ag, index, &info); index++)
    {
        if (info.port == port)
        {
            battery_level(&handsFree->battery, info.device, percent, source);
            handsFree->changed = TRUE;
        }
    }
}

/**
 * op_line() - struct AgOps.line: nothing to do.
 * @context: the Hands-Free side, unused
 * @port: the port, unused
 * @line: the line, unused
 * @known: unused
 */
static void op_line(APTR context, ULONG port, const char *line, BOOL known)
{
    (void)context;
    (void)port;
    (void)line;
    (void)known;
}

static const struct AgOps agOps = {op_write, op_ag_notify, op_features, op_indicator, op_battery, op_line};

/**
 * op_query() - struct BatteryOps.query: ask a device for its Hands-Free record.
 * @context: the Hands-Free side
 * @device: the device
 *
 * Return: FALSE when it cannot be asked now.
 */
static BOOL op_query(APTR context, ULONG device)
{
    struct HandsFree *handsFree = context;
    const struct HaraldUUID uuid = HARALD_UUID16(AG_UUID_HANDS_FREE);
    LONG request = handsFree->query == QUERY_NONE ? HaraldQueryServices(handsFree->session, device, &uuid) : 0;

    if (request <= 0)
    {
        return FALSE;
    }
    handsFree->query = request;
    handsFree->queried = device;
    handsFree->changed = TRUE;

    return TRUE;
}

/**
 * op_connect() - struct BatteryOps.connect: connect to a device's server channel, unless it connected to us.
 * @context: the Hands-Free side
 * @device: the device
 * @server: its server channel
 *
 * Return: FALSE when it cannot be tried.
 */
static BOOL op_connect(APTR context, ULONG device, UBYTE server)
{
    struct HandsFree *handsFree = context;

    handsFree->changed = TRUE;
    if (rfcomm_session(handsFree->rfcomm, device))
    {
        return TRUE;
    }

    return (BOOL)(rfcomm_connect(handsFree->rfcomm, device, server) != RFCOMM_PORT_NONE);
}

/**
 * op_disconnect() - struct BatteryOps.disconnect: close every port with a device; its session goes with the last.
 * @context: the Hands-Free side
 * @device: the device
 */
static void op_disconnect(APTR context, ULONG device)
{
    struct HandsFree *handsFree = context;
    struct RfcommPortInfo info;
    ULONG ports[RFCOMM_PORTS];
    ULONG count = 0;

    for (ULONG index = 0; count < RFCOMM_PORTS && rfcomm_port(handsFree->rfcomm, index, &info); index++)
    {
        if (info.device == device)
        {
            ports[count++] = info.port;
        }
    }
    for (ULONG index = 0; index < count; index++)
    {
        rfcomm_disconnect(handsFree->rfcomm, ports[index]);
    }
    handsFree->changed = TRUE;
}

static const struct BatteryOps batteryOps = {op_query, op_connect, op_disconnect};

/**
 * handsfree_open() - Take the memory of the parts.
 * @handsFree: the Hands-Free side, cleared
 *
 * Return: FALSE when there is none; handsfree_close() gives back what was taken.
 */
BOOL handsfree_open(struct HandsFree *handsFree)
{
    handsFree->rfcomm = AllocVec(rfcomm_size(), MEMF_ANY | MEMF_CLEAR);
    handsFree->ag = AllocVec(ag_size(), MEMF_ANY | MEMF_CLEAR);

    return (BOOL)(handsFree->rfcomm != NULL && handsFree->ag != NULL);
}

/**
 * handsfree_close() - Give back what handsfree_open() took.
 * @handsFree: the Hands-Free side, stopped
 */
void handsfree_close(struct HandsFree *handsFree)
{
    FreeVec(handsFree->ag);
    FreeVec(handsFree->rfcomm);
}

/**
 * handsfree_start() - Listen on RFCOMM's PSM, serve our channel, publish the record, watch the Hands-Free service.
 * @handsFree: the Hands-Free side, opened
 * @session: the service's session
 * @now: the time, in milliseconds
 *
 * Return: FALSE when the PSM is another program's: there is no Hands-Free side then.
 */
BOOL handsfree_start(struct HandsFree *handsFree, HaraldHandle session, ULONG now)
{
    const struct HaraldUUID uuid = HARALD_UUID16(AG_UUID_HANDS_FREE);
    const struct HaraldChannelSpec spec = {RFCOMM_PSM, RFCOMM_SECURITY, 0};
    UBYTE record[AG_RECORD_MAX];
    LONG listener = HaraldListen(session, &spec);

    battery_init(&handsFree->battery, &batteryOps, handsFree, now);
    if (listener <= 0)
    {
        return FALSE;
    }
    handsFree->session = session;
    handsFree->listener = (HaraldHandle)listener;
    rfcomm_init(handsFree->rfcomm, &rfcommOps, handsFree, now);
    ag_init(handsFree->ag, &agOps, handsFree);
    (void)rfcomm_serve(handsFree->rfcomm, AG_SERVER_CHANNEL);

    ULONG length = ag_record(record, sizeof(record), AG_SERVER_CHANNEL);

    if (length != 0)
    {
        (void)HaraldPublishService(session, record, length);
    }
    (void)HaraldWatchService(session, &uuid);

    return TRUE;
}

/**
 * handsfree_stop() - Close what is open with the devices; the session is the service's to close.
 * @handsFree: the Hands-Free side
 */
void handsfree_stop(struct HandsFree *handsFree)
{
    if (handsFree->session != HARALD_HANDLE_NONE)
    {
        battery_device(&handsFree->battery, BATTERY_DEVICE_NONE);
        rfcomm_stop(handsFree->rfcomm);
        handsFree->session = HARALD_HANDLE_NONE;
    }
}

/**
 * handsfree_sink() - Tell which device's battery is read: the sink, connected, with the Hands-Free service.
 * @handsFree: the Hands-Free side
 * @device: the device, HARALD_HANDLE_NONE for none
 */
void handsfree_sink(struct HandsFree *handsFree, HaraldHandle device)
{
    if (handsFree->session == HARALD_HANDLE_NONE || device == handsFree->battery.device)
    {
        return;
    }
    battery_device(&handsFree->battery, device);
    handsFree->changed = TRUE;
}

/**
 * handsfree_gone() - A device is no longer connected: its ports are gone.
 * @handsFree: the Hands-Free side
 * @device: the device
 */
void handsfree_gone(struct HandsFree *handsFree, HaraldHandle device)
{
    if (handsFree->session != HARALD_HANDLE_NONE)
    {
        rfcomm_gone(handsFree->rfcomm, device);
    }
}

/**
 * handsfree_answer() - A request ended: if it is our query, the record gives the device's server channel.
 * @handsFree: the Hands-Free side
 * @event: the HARALD_EVENT_REQUEST_COMPLETE
 *
 * Return: TRUE when the request was ours.
 */
static BOOL handsfree_answer(struct HandsFree *handsFree, const struct HaraldEvent *event)
{
    if (handsFree->query == QUERY_NONE || event->request != handsFree->query)
    {
        return FALSE;
    }

    LONG length = event->error == HARALD_OK ? HaraldGetServices(handsFree->session, event->request, NULL, 0) : 0;
    UBYTE *answer = length > 0 ? AllocVec((ULONG)length, MEMF_ANY) : NULL;
    UBYTE server = BATTERY_CHANNEL_NONE;

    handsFree->query = QUERY_NONE;
    if (answer != NULL)
    {
        (void)HaraldGetServices(handsFree->session, event->request, answer, (ULONG)length);
        server = ag_record_channel(answer, (ULONG)length);
    }
    FreeVec(answer);
    if (handsFree->queried == handsFree->battery.device)
    {
        battery_channel(&handsFree->battery, server);
    }

    return TRUE;
}

/**
 * handsfree_event() - Take an event of the session's: a channel's, or the answer to our query.
 * @handsFree: the Hands-Free side
 * @event: the event
 *
 * A channel that is not the multiplexer's is passed over by it.
 *
 * Return: TRUE when the event was ours alone: a channel a device opened on our listener, or our query's answer.
 */
BOOL handsfree_event(struct HandsFree *handsFree, const struct HaraldEvent *event)
{
    if (handsFree->session == HARALD_HANDLE_NONE)
    {
        return FALSE;
    }
    switch (event->kind)
    {
    case HARALD_EVENT_REQUEST_COMPLETE:
        return handsfree_answer(handsFree, event);
    case HARALD_EVENT_CHANNEL_OPEN:
        if (event->listener == handsFree->listener)
        {
            rfcomm_channel_incoming(handsFree->rfcomm, event->device, RFCOMM_PSM, event->channel, event->value);
            return TRUE;
        }
        if (event->listener == HARALD_HANDLE_NONE)
        {
            rfcomm_channel_opened(handsFree->rfcomm, event->channel, event->value);
        }
        break;
    case HARALD_EVENT_CHANNEL_CLOSED:
        rfcomm_channel_closed(handsFree->rfcomm, event->channel);
        break;
    case HARALD_EVENT_CHANNEL_DATA:
        rfcomm_channel_data(handsFree->rfcomm, event->channel, event->data, event->length);
        break;
    case HARALD_EVENT_CHANNEL_WRITABLE:
        rfcomm_channel_writable(handsFree->rfcomm, event->channel);
        break;
    default:
        break;
    }

    return FALSE;
}

/**
 * handsfree_refresh() - A program wants the battery level now.
 * @handsFree: the Hands-Free side
 */
void handsfree_refresh(struct HandsFree *handsFree)
{
    battery_refresh(&handsFree->battery);
}

/**
 * handsfree_time() - Tell the parts the time: what is due is done.
 * @handsFree: the Hands-Free side
 * @now: the time, in milliseconds
 */
void handsfree_time(struct HandsFree *handsFree, ULONG now)
{
    if (handsFree->session == HARALD_HANDLE_NONE)
    {
        return;
    }
    rfcomm_time(handsFree->rfcomm, now);
    battery_time(&handsFree->battery, now);
}

/**
 * handsfree_wait() - How long the service may wait before the next handsfree_time().
 * @handsFree: the Hands-Free side
 *
 * Return: milliseconds, BATTERY_WAIT_FOREVER when nothing is timed.
 */
ULONG handsfree_wait(const struct HandsFree *handsFree)
{
    if (handsFree->session == HARALD_HANDLE_NONE)
    {
        return BATTERY_WAIT_FOREVER;
    }

    ULONG rfcomm = rfcomm_wait(handsFree->rfcomm);
    ULONG battery = battery_wait(&handsFree->battery);

    return rfcomm < battery ? rfcomm : battery;
}

/**
 * handsfree_changed() - Whether what a program is told of changed since the last call.
 * @handsFree: the Hands-Free side
 *
 * Return: TRUE once after a change.
 */
BOOL handsfree_changed(struct HandsFree *handsFree)
{
    BOOL changed = handsFree->changed;

    handsFree->changed = FALSE;

    return changed;
}

_Static_assert(BATTERY_WAIT_FOREVER == RFCOMM_WAIT_FOREVER, "wait forever");
_Static_assert(BATTERY_DEVICE_NONE == HARALD_HANDLE_NONE, "no device");
