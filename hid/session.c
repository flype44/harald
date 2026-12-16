/* SPDX-License-Identifier: MPL-2.0 */
/*
 * session.c - the HID protocol of one device (Human Interface Device
 * Profile 1.1.1, 3 and 5.2): its two channels, the messages on them, and
 * the report that sets its lights.
 *
 * A connection is the control channel and the interrupt channel, both
 * open. Either side may make it:
 *
 * - The host opens the control channel, then the interrupt channel. To a
 *   device that knows the boot protocol it sends Set_Protocol(report) on
 *   the control channel first and opens the interrupt channel when the
 *   device has answered, or has not within HANDSHAKE_MS: no report then
 *   arrives in a protocol the host did not choose.
 * - A device that reconnects opens both itself. The host takes them in
 *   the order they come (devices open control first; one that does not is
 *   served all the same, as hosts do in practice), sends Set_Protocol as
 *   soon as the control channel is there, and opens nothing.
 * - One channel of a kind for a device: a second is closed, whoever opened
 *   it. What is missing after a mix of the two is opened by whoever
 *   opened the control channel.
 *
 * When either channel closes, the connection has ended: everything the
 * device held down is released and the other channel is closed, the
 * interrupt channel before the control channel.
 *
 * Messages from the device:
 *
 * - control channel: a handshake is consumed (the host's one request is
 *   Set_Protocol, and its answer is only waited for, whatever it says); a
 *   virtual cable unplug ends the connection for good; an input report is
 *   taken as on the interrupt channel; everything else is ignored. The
 *   host sends no handshake: the profile forbids it one.
 * - interrupt channel: input reports; everything else is ignored.
 *
 * The lights go out as an output report on the interrupt channel, once
 * when the connection is made and whenever the wanted lights change.
 */

#include "hid/host_private.h"

#define HANDSHAKE_MS 1000u          /* how long Set_Protocol's answer is waited for; a working value */
#define HIDP_TYPE_SHIFT 4u          /* the message type sits above the parameter in the header octet */
#define HIDP_PARAMETER_MASK 0x0Fu   /* the parameter */
#define HIDP_HEADER_SIZE 1u         /* a message's header */

/* The header octet of a message. */
#define HIDP_HEADER(type, parameter) ((UBYTE)(((type) << HIDP_TYPE_SHIFT) | (parameter)))

/* Message types (profile, table 3.1). */
enum HidpType : UBYTE
{
    HIDP_HANDSHAKE = 0x0,    /* the device's answer to a request */
    HIDP_HID_CONTROL = 0x1,  /* a major change of state */
    HIDP_SET_PROTOCOL = 0x7, /* choose boot or report protocol */
    HIDP_DATA = 0xA,         /* a report */
};

/* HID_CONTROL operations. */
enum HidpControl : UBYTE
{
    HIDP_VIRTUAL_CABLE_UNPLUG = 0x5, /* forget each other */
};

/* Protocol modes of SET_PROTOCOL. */
enum HidpProtocol : UBYTE
{
    HIDP_PROTOCOL_BOOT = 0,   /* the fixed boot reports */
    HIDP_PROTOCOL_REPORT = 1, /* the reports of the descriptor */
};

/* Report types of DATA. */
enum HidpReport : UBYTE
{
    HIDP_REPORT_OTHER = 0,   /* an answer to a Get request */
    HIDP_REPORT_INPUT = 1,   /* from the device */
    HIDP_REPORT_OUTPUT = 2,  /* to the device */
    HIDP_REPORT_FEATURE = 3, /* a setting */
};

/* The PSM of each kind of channel. */
static const UWORD channelPsm[HID_CHANNEL_COUNT] = {
    [HID_CHANNEL_CONTROL] = HID_HOST_PSM_CONTROL,
    [HID_CHANNEL_INTERRUPT] = HID_HOST_PSM_INTERRUPT,
};

/**
 * session_channel() - Find the device a channel belongs to.
 * @host: the host
 * @channel: the platform's name for the channel
 * @kind: where its kind goes
 *
 * Return: the device, NULL when the host has no such channel.
 */
static struct HidDevice *session_channel(struct HidHost *host, ULONG channel, UBYTE *kind)
{
    for (ULONG slot = 0; slot < HID_HOST_DEVICES; slot++)
    {
        struct HidDevice *device = &host->devices[slot];

        for (UBYTE which = 0; device->used && which < HID_CHANNEL_COUNT; which++)
        {
            if (device->channels[which].state != HID_CHANNEL_ABSENT && device->channels[which].id == channel)
            {
                *kind = which;
                return device;
            }
        }
    }

    return NULL;
}

/**
 * session_send() - Send a message on a channel of a device.
 * @host: the host
 * @channel: the channel
 * @message: the message, header first
 * @length: its length in octets
 *
 * Return: an enum HidHostSend; HID_HOST_SEND_FAILED also for a channel that is not open and a message above its MTU.
 */
static UBYTE session_send(const struct HidHost *host, const struct HidChannel *channel, const UBYTE *message,
                          ULONG length)
{
    if (channel->state != HID_CHANNEL_OPEN || length > channel->mtu)
    {
        return HID_HOST_SEND_FAILED;
    }

    return host->ops->send(host->context, channel->id, message, length);
}

/**
 * session_drop() - Forget a channel.
 * @channel: the channel
 */
static void session_drop(struct HidChannel *channel)
{
    channel->state = HID_CHANNEL_ABSENT;
    channel->id = HID_HOST_CHANNEL_NONE;
    channel->mtu = 0;
    channel->ours = FALSE;
}

/**
 * hid_session_end() - The connection of a device is over.
 * @host: the host
 * @device: the device
 *
 * Everything it held down is released; the platform is told when there was a connection.
 */
void hid_session_end(struct HidHost *host, struct HidDevice *device)
{
    if (!device->running)
    {
        return;
    }
    device->running = FALSE;
    hid_input_release(host, device);
    host->ops->notify(host->context, device->id, HID_HOST_NOTICE_ENDED);
}

/**
 * hid_session_close() - End a device's connection and close its channels.
 * @host: the host
 * @device: the device
 *
 * The interrupt channel is closed before the control channel. What was
 * under way for the connection is given up; the device stays known.
 */
void hid_session_close(struct HidHost *host, struct HidDevice *device)
{
    hid_session_end(host, device);
    for (ULONG kind = HID_CHANNEL_COUNT; kind > 0; kind--)
    {
        struct HidChannel *channel = &device->channels[kind - 1];

        if (channel->state != HID_CHANNEL_ABSENT)
        {
            host->ops->close(host->context, channel->id);
            session_drop(channel);
        }
    }
    device->wantOpen = FALSE;
    device->protocolSent = FALSE;
    device->protocolPending = FALSE;
    device->awaitHandshake = FALSE;
    device->ledsPending = FALSE;
    device->timer = HID_TIMER_NONE;
}

/**
 * session_open() - Open a channel to a device.
 * @host: the host
 * @device: the device
 * @kind: which channel: an enum HidChannelKind
 *
 * A channel that cannot be opened ends the connection.
 */
static void session_open(struct HidHost *host, struct HidDevice *device, UBYTE kind)
{
    struct HidChannel *channel = &device->channels[kind];
    ULONG id = host->ops->open(host->context, device->id, channelPsm[kind], HID_HOST_SECURITY);

    if (id == HID_HOST_CHANNEL_NONE)
    {
        hid_session_close(host, device);
        return;
    }
    channel->id = id;
    channel->state = HID_CHANNEL_OPENING;
    channel->ours = TRUE;
}

/**
 * session_protocol() - Send Set_Protocol(report) on a device's control channel.
 * @host: the host
 * @device: the device, its control channel open
 *
 * When the host opened the channel, the interrupt channel waits for the
 * answer. A message that found no room goes out again when there is some.
 */
static void session_protocol(struct HidHost *host, struct HidDevice *device)
{
    const struct HidChannel *control = &device->channels[HID_CHANNEL_CONTROL];
    UBYTE message = HIDP_HEADER(HIDP_SET_PROTOCOL, HIDP_PROTOCOL_REPORT);
    UBYTE result = session_send(host, control, &message, sizeof(message));

    device->protocolSent = TRUE;
    device->protocolPending = (BOOL)(result == HID_HOST_SEND_FULL);
    if (control->ours && result != HID_HOST_SEND_FAILED)
    {
        device->awaitHandshake = TRUE;
        hid_timer_start(host, device, HID_TIMER_HANDSHAKE, HANDSHAKE_MS);
    }
}

/**
 * hid_session_leds() - Send a device the lights that are wanted.
 * @host: the host
 * @device: the device
 *
 * Each of its output reports that has a lock-key light goes out on the
 * interrupt channel, built whole. A device without a connection or
 * without lights gets nothing; a report above the channel's MTU or
 * HID_OUTPUT_MAX is not sent.
 */
void hid_session_leds(struct HidHost *host, struct HidDevice *device)
{
    const struct HidChannel *interrupt = &device->channels[HID_CHANNEL_INTERRUPT];
    UBYTE message[HIDP_HEADER_SIZE + HID_OUTPUT_MAX];

    device->ledsPending = FALSE;
    for (ULONG number = 0; device->running && number < device->parsed.count.reports; number++)
    {
        const struct HidReport *report = &device->parsed.reports[number];
        ULONG size = 0;

        if (report->kind == HID_REPORT_OUTPUT)
        {
            size = hid_output_leds(&device->parsed, report, host->leds, message + HIDP_HEADER_SIZE, HID_OUTPUT_MAX);
        }
        message[0] = HIDP_HEADER(HIDP_DATA, HIDP_REPORT_OUTPUT);
        if (size > 0 && session_send(host, interrupt, message, HIDP_HEADER_SIZE + size) == HID_HOST_SEND_FULL)
        {
            device->ledsPending = TRUE;
        }
    }
}

/**
 * session_start() - Both channels of a device are open: its connection is made.
 * @host: the host
 * @device: the device
 */
static void session_start(struct HidHost *host, struct HidDevice *device)
{
    device->running = TRUE;
    host->ops->notify(host->context, device->id, HID_HOST_NOTICE_READY);
    hid_session_leds(host, device);
}

/**
 * session_control_open() - Do what is next for a device whose control channel is open.
 * @host: the host
 * @device: the device, known
 */
static void session_control_open(struct HidHost *host, struct HidDevice *device)
{
    const struct HidChannel *control = &device->channels[HID_CHANNEL_CONTROL];
    const struct HidChannel *interrupt = &device->channels[HID_CHANNEL_INTERRUPT];

    if ((device->attributes.flags & HID_HOST_FLAG_BOOT_DEVICE) != 0 && !device->protocolSent)
    {
        session_protocol(host, device);
    }
    if (interrupt->state == HID_CHANNEL_ABSENT && control->ours && !device->awaitHandshake)
    {
        session_open(host, device, HID_CHANNEL_INTERRUPT);
    }
    if (interrupt->state == HID_CHANNEL_OPEN && !device->running)
    {
        session_start(host, device);
    }
}

/**
 * hid_session_advance() - Do what is next for a device's connection.
 * @host: the host
 * @device: the device
 *
 * Called after everything that may let the connection go on: the device
 * became known, a channel opened, an answer came, a wait ended.
 */
void hid_session_advance(struct HidHost *host, struct HidDevice *device)
{
    const struct HidChannel *control = &device->channels[HID_CHANNEL_CONTROL];

    if (!device->known || device->refused)
    {
        return;
    }
    if (control->state == HID_CHANNEL_ABSENT && device->wantOpen)
    {
        session_open(host, device, HID_CHANNEL_CONTROL);
    }
    else if (control->state == HID_CHANNEL_OPEN)
    {
        session_control_open(host, device);
    }
}

/**
 * hid_session_timeout() - A device's timer expired.
 * @host: the host
 * @device: the device
 *
 * A device that did not open its channels in time has them opened; an
 * answer to Set_Protocol that did not come is not waited for any longer.
 */
void hid_session_timeout(struct HidHost *host, struct HidDevice *device)
{
    if (device->timer == HID_TIMER_GRACE)
    {
        device->wantOpen = TRUE;
    }
    else
    {
        device->awaitHandshake = FALSE;
    }
    device->timer = HID_TIMER_NONE;
    hid_session_advance(host, device);
}

/**
 * hid_session_unplug() - Tell a device to forget this host, and close its channels.
 * @host: the host
 * @device: the device
 *
 * The virtual cable unplug goes out when the control channel is open.
 */
void hid_session_unplug(struct HidHost *host, struct HidDevice *device)
{
    UBYTE message = HIDP_HEADER(HIDP_HID_CONTROL, HIDP_VIRTUAL_CABLE_UNPLUG);

    (void)session_send(host, &device->channels[HID_CHANNEL_CONTROL], &message, sizeof(message));
    hid_session_close(host, device);
}

/**
 * session_unplugged() - A device sent a virtual cable unplug.
 * @host: the host
 * @device: the device
 *
 * No handshake answers it: the channels are closed, the platform is told
 * to forget the bond, and the host forgets the device.
 */
static void session_unplugged(struct HidHost *host, struct HidDevice *device)
{
    ULONG id = device->id;

    hid_session_close(host, device);
    hid_device_free(device);
    host->ops->notify(host->context, id, HID_HOST_NOTICE_UNPLUGGED);
}

/**
 * session_handshake() - A device answered a request.
 * @host: the host
 * @device: the device
 *
 * The one request is Set_Protocol; an answer nobody waits for is dropped.
 */
static void session_handshake(struct HidHost *host, struct HidDevice *device)
{
    if (!device->awaitHandshake)
    {
        return;
    }
    device->awaitHandshake = FALSE;
    device->timer = HID_TIMER_NONE;
    hid_session_advance(host, device);
}

/**
 * session_input() - Take an input report as it is transferred on a channel.
 * @host: the host
 * @device: the device
 * @report: the report: its ID first when the descriptor uses IDs
 * @length: its length in octets
 *
 * A report that comes before the connection is made is dropped, not kept.
 */
static void session_input(struct HidHost *host, struct HidDevice *device, const UBYTE *report, ULONG length)
{
    struct HidReportData split;

    if (device->running && hid_report_split(&device->parsed, report, length, &split))
    {
        hid_input_report(host, device, split.id, split.data, split.length);
    }
}

/**
 * session_control_message() - Take a message from a device's control channel.
 * @host: the host
 * @device: the device
 * @message: the message, at least its header
 * @length: its length in octets
 */
static void session_control_message(struct HidHost *host, struct HidDevice *device, const UBYTE *message,
                                    ULONG length)
{
    UBYTE parameter = message[0] & HIDP_PARAMETER_MASK;

    switch (message[0] >> HIDP_TYPE_SHIFT)
    {
    case HIDP_HANDSHAKE:
        session_handshake(host, device);
        break;
    case HIDP_HID_CONTROL:
        if (parameter == HIDP_VIRTUAL_CABLE_UNPLUG)
        {
            session_unplugged(host, device);
        }
        break;
    case HIDP_DATA:
        if (parameter == HIDP_REPORT_INPUT)
        {
            session_input(host, device, message + HIDP_HEADER_SIZE, length - HIDP_HEADER_SIZE);
        }
        break;
    default:
        break;
    }
}

/**
 * hid_host_channel_opened() - A channel the host opened is open.
 * @host: the host
 * @channel: the channel, as struct HidHostOps.open returned it
 * @mtu: the largest message to send on it
 */
void hid_host_channel_opened(struct HidHost *host, ULONG channel, ULONG mtu)
{
    UBYTE kind;
    struct HidDevice *device = session_channel(host, channel, &kind);

    if (device == NULL || device->channels[kind].state != HID_CHANNEL_OPENING)
    {
        return;
    }
    device->channels[kind].state = HID_CHANNEL_OPEN;
    device->channels[kind].mtu = mtu;
    hid_session_advance(host, device);
}

/**
 * hid_host_channel_incoming() - A device opened a channel.
 * @host: the host
 * @device: the device, as hid_host_present() named it
 * @psm: the PSM it opened: an enum HidHostPsm
 * @channel: the platform's name for the channel
 * @mtu: the largest message to send on it
 *
 * The channel is closed again when the device is not one the host was
 * told of, cannot be used, is an LE device, or has a channel of that kind
 * already.
 */
void hid_host_channel_incoming(struct HidHost *host, ULONG device, UWORD psm, ULONG channel, ULONG mtu)
{
    struct HidDevice *owner = hid_device_find(host, device);
    UBYTE kind = psm == HID_HOST_PSM_CONTROL ? HID_CHANNEL_CONTROL : HID_CHANNEL_INTERRUPT;

    if (owner == NULL || owner->refused || owner->le || psm != channelPsm[kind] ||
        owner->channels[kind].state != HID_CHANNEL_ABSENT)
    {
        host->ops->close(host->context, channel);
        return;
    }
    owner->channels[kind].id = channel;
    owner->channels[kind].mtu = mtu;
    owner->channels[kind].state = HID_CHANNEL_OPEN;
    owner->channels[kind].ours = FALSE;
    if (kind == HID_CHANNEL_CONTROL && owner->timer == HID_TIMER_GRACE)
    {
        owner->timer = HID_TIMER_NONE;
    }
    hid_session_advance(host, owner);
}

/**
 * hid_host_channel_closed() - A channel closed, or one the host asked for never opened.
 * @host: the host
 * @channel: the channel; its name is free from now on
 *
 * The device's connection has ended: its other channel is closed too.
 */
void hid_host_channel_closed(struct HidHost *host, ULONG channel)
{
    UBYTE kind;
    struct HidDevice *device = session_channel(host, channel, &kind);

    if (device == NULL)
    {
        return;
    }
    session_drop(&device->channels[kind]);
    hid_session_close(host, device);
}

/**
 * hid_host_channel_data() - A message arrived on a channel.
 * @host: the host
 * @channel: the channel
 * @data: the message
 * @length: its length in octets
 */
void hid_host_channel_data(struct HidHost *host, ULONG channel, const UBYTE *data, ULONG length)
{
    UBYTE kind;
    struct HidDevice *device = session_channel(host, channel, &kind);

    if (device == NULL || length < HIDP_HEADER_SIZE)
    {
        return;
    }
    if (kind == HID_CHANNEL_CONTROL)
    {
        session_control_message(host, device, data, length);
    }
    else if (data[0] == HIDP_HEADER(HIDP_DATA, HIDP_REPORT_INPUT))
    {
        session_input(host, device, data + HIDP_HEADER_SIZE, length - HIDP_HEADER_SIZE);
    }
}

/**
 * hid_host_channel_writable() - A channel that refused a message has room again.
 * @host: the host
 * @channel: the channel
 *
 * What found no room goes out now.
 */
void hid_host_channel_writable(struct HidHost *host, ULONG channel)
{
    UBYTE kind;
    struct HidDevice *device = session_channel(host, channel, &kind);

    if (device == NULL)
    {
        return;
    }
    if (kind == HID_CHANNEL_CONTROL && device->protocolPending)
    {
        session_protocol(host, device);
    }
    if (kind == HID_CHANNEL_INTERRUPT && device->ledsPending)
    {
        hid_session_leds(host, device);
    }
}
