/* SPDX-License-Identifier: MPL-2.0 */
/*
 * HaraldAudio - the audio service: the sound of the AHI driver harald.audio
 * to a paired wireless speaker or headphones.
 *
 * A client of harald.library around four portable parts: the audio source
 * (audio/source.h: the stream set-up with the sink), the remote control
 * (audio/remote.h: the sink's volume and buttons), the SBC encoder
 * (audio/sbc.h) and the player (audio/player.h: frames, packets, the
 * queue). The driver hands it the sound through the public port of
 * audio/link.h. One loop takes the session's events, the driver's
 * messages and the timer.
 *
 * Decided here:
 *
 * - The sink: the one that is connected, else the one the user chose, else
 *   the first paired device known to be an audio sink. It is connected to
 *   once when the adapter comes up, and when a player starts.
 * - The stream stays open while the player pauses: it is suspended, and
 *   started again with the next sound.
 * - Volume: the sink's volume is the sink's. AHI's output volume is not
 *   passed on: it is a preference AHI applies whenever a player starts,
 *   and set a pair of headphones to full each time (seen on hardware). A
 *   sink without a volume of its own gets its sound scaled here by its
 *   own volume keys.
 * - The sink's other buttons do nothing here: they are told to the
 *   programs that subscribed (audio/link.h), which know what plays.
 * - Everything a program may want of the sink is this program's to know
 *   and to tell: its sound, its volume, its buttons, how well it is
 *   received, and its battery level, read through the Hands-Free side
 *   (audio/handsfree.h). After each pass of the loop the status is put
 *   together and the subscribers are told of what changed
 *   (audio/events.h). The signal level is the stack's: it is asked for
 *   every SIGNAL_INTERVAL_MS while a subscriber wants it.
 */

#include <devices/timer.h>
#include <dos/dos.h>
#include <exec/memory.h>
#include <libraries/harald.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/harald.h>
#include <proto/timer.h>

#include <string.h>

#include "audio/events.h"
#include "audio/handsfree.h"
#include "audio/link.h"
#include "audio/player.h"
#include "audio/remote.h"
#include "audio/source.h"

#define SERVICE_PRIORITY 6     /* just above ordinary programs and the schedulers that demote them */
#define MILLISECONDS 1000u     /* in a second; microseconds in a millisecond */
#define DEVICES_MAX 64u        /* devices looked through for a sink */
#define ADAPTERS_MAX 8u        /* adapters looked at when the program starts */
#define RECORDS 3u             /* the service records published: the source, and the remote control's two */
#define RECORD_ROOM 128u       /* room for the longest of them */
#define GAIN_STEP 0x1000u      /* what a volume key of a sink without a volume changes the gain by: a sixteenth */
#define QUERY_NONE 0           /* no query of a device's service records is under way */
#define CHOICE_FILE "Harald/audio-sink" /* where the chosen sink's address is kept, under ENVARC: and ENV: */
#define RESUME_MS 3000u          /* how long a sink that connected by itself is given before it is played to again */
#define SIGNAL_INTERVAL_MS 2000u /* how often the sink's signal level is asked for while a subscriber wants it */
#define HANDS_FREE_SERVICE 0x111Eu /* the Hands-Free service, which the battery level is read through */
#define UTF8_CONTINUATION_MASK 0xC0u /* the bits that tell an octet inside a character of UTF-8 */
#define UTF8_CONTINUATION 0x80u    /* their value there */

static const char version[] __attribute__((used)) = "$VER: HaraldAudio " TOOL_VERSION;

struct Library *HaraldBase;
struct Device *TimerBase;

/* What the program works with. */
struct Service
{
    struct MsgPort     *port;       /* the session's events */
    struct MsgPort     *link;       /* the driver's messages: the public port */
    struct MsgPort     *replies;    /* the timer request's replies */
    struct timerequest *timer;      /* the timer request */
    struct AudioSource *source;     /* the audio source */
    struct Remote      *remote;     /* the remote control */
    HaraldHandle        session;    /* the session */
    HaraldHandle        listenAudio;   /* the listener on the stream set-up's PSM */
    HaraldHandle        listenControl; /* the listener on the remote control's PSM */
    HaraldHandle        sink;       /* the sink the sound goes to, HARALD_HANDLE_NONE for none */
    HaraldHandle        queried;    /* the device whose service records are asked for */
    LONG                query;      /* that query's request number, QUERY_NONE for none */
    ULONG               rate;       /* the sampling frequency the driver plays at */
    ULONG               gain;       /* what the sound is scaled by here: a fraction of PLAYER_GAIN_FULL */
    UBYTE               level;      /* the sink's volume as last known, 0 to AUDIO_LINK_VOLUME_MAX */
    BOOL                levelKnown; /* level is valid */
    BOOL                chosen;     /* preferred is valid: the user chose a sink */
    UBYTE               preferred[AUDIO_LINK_ADDRESS_SIZE]; /* the address of the sink the user chose */
    BOOL                greeted;    /* the sink was connected to once, when the adapter came up */
    BOOL                playing;    /* a player plays: the driver runs */
    BOOL                absolute;   /* the sink's own volume can be set */
    BOOL                remoteUp;   /* the remote control was told of the sink */
    BOOL                timerArmed; /* the timer request is under way */
    BOOL                quit;       /* the program was told to end */
    UBYTE               block[AUDIO_SOURCE_BLOCK_SIZE]; /* a device's block, on its way to the source */
    struct Player       player;     /* the player */
    struct AudioSourceStream stream; /* the sink's stream, while streamKnown */
    BOOL                streamKnown; /* stream is valid: the sink's stream started and has not ended */
    UBYTE               button;     /* the sink's last button: an enum RemoteOperation, 0 for none yet */
    BOOL                buttonDown; /* it is held */
    ULONG               buttonCount; /* the sink's buttons pressed since the program started */
    struct AudioEvents *events;     /* the programs that subscribed */
    struct HandsFree    handsFree;  /* the Hands-Free side: the sink's battery level */
    BOOL                handsFreeUp; /* it serves: RFCOMM's PSM was ours to listen on */
    struct HaraldDeviceInfo sinkInfo; /* what the stack says of the sink, as last asked */
    BOOL                sinkKnown;  /* sinkInfo is valid */
    ULONG               signalDue;  /* when the sink is asked about next */
    ULONG               resumeDue;  /* when the sink that came back is played to again */
    BOOL                resume;     /* resumeDue is valid */
};

/**
 * service_now() - The time.
 *
 * Return: milliseconds; the number wraps.
 */
static ULONG service_now(void)
{
    struct timeval now;

    GetSysTime(&now);

    return now.tv_secs * MILLISECONDS + now.tv_micro / MILLISECONDS;
}

/**
 * op_query() - struct AudioSourceOps.query: ask a device for its Audio Sink service records.
 * @context: the program
 * @device: the device
 *
 * Return: FALSE when it could not be asked, or another query is under way.
 */
static BOOL op_query(APTR context, ULONG device)
{
    struct Service *service = context;
    const struct HaraldUUID uuid = HARALD_UUID16(AUDIO_SOURCE_SINK_SERVICE);

    if (service->query != QUERY_NONE)
    {
        return FALSE;
    }

    LONG request = HaraldQueryServices(service->session, device, &uuid);

    if (request <= 0)
    {
        return FALSE;
    }
    service->query = request;
    service->queried = device;

    return TRUE;
}

/**
 * op_open() - The ops' open: open a channel to a device.
 * @context: the program
 * @device: the device
 * @psm: the PSM
 * @security: an enum HaraldSecurity
 *
 * Return: the channel, 0 when it cannot be opened.
 */
static ULONG op_open(APTR context, ULONG device, UWORD psm, UBYTE security)
{
    struct Service *service = context;
    const struct HaraldChannelSpec spec = {psm, security, 0};
    LONG channel = HaraldOpenChannel(service->session, device, &spec);

    return channel > 0 ? (ULONG)channel : HARALD_HANDLE_NONE;
}

/**
 * op_close() - The ops' close: close a channel.
 * @context: the program, unused
 * @channel: the channel
 */
static void op_close(APTR context, ULONG channel)
{
    (void)context;
    (void)HaraldCloseChannel(channel);
}

/**
 * op_send() - The ops' send, and the player's: send one message on a channel.
 * @context: the program, unused
 * @channel: the channel
 * @data: the message
 * @length: its length in octets
 *
 * The three parts name the outcomes alike: done, full, failed.
 *
 * Return: PLAYER_SEND_DONE, PLAYER_SEND_FULL or PLAYER_SEND_FAILED.
 */
static UBYTE op_send(APTR context, ULONG channel, const UBYTE *data, ULONG length)
{
    LONG result = HaraldSend(channel, data, length);

    (void)context;
    if (result == HARALD_OK)
    {
        return PLAYER_SEND_DONE;
    }

    return result == HARALD_ERROR_FULL ? PLAYER_SEND_FULL : PLAYER_SEND_FAILED;
}

_Static_assert((UBYTE)PLAYER_SEND_DONE == (UBYTE)AUDIO_SOURCE_SEND_DONE && (UBYTE)PLAYER_SEND_DONE == (UBYTE)REMOTE_SEND_DONE, "send: done");
_Static_assert((UBYTE)PLAYER_SEND_FULL == (UBYTE)AUDIO_SOURCE_SEND_FULL && (UBYTE)PLAYER_SEND_FULL == (UBYTE)REMOTE_SEND_FULL, "send: full");
_Static_assert((UBYTE)PLAYER_SEND_FAILED == (UBYTE)AUDIO_SOURCE_SEND_FAILED && (UBYTE)PLAYER_SEND_FAILED == (UBYTE)REMOTE_SEND_FAILED,
               "send: failed");

/**
 * op_store() - struct AudioSourceOps.store: keep a block with a device's bond.
 * @context: the program
 * @device: the device
 * @block: the block
 * @length: its length in octets
 */
static void op_store(APTR context, ULONG device, const UBYTE *block, ULONG length)
{
    struct Service *service = context;

    (void)HaraldSetDeviceData(service->session, device, AUDIO_SOURCE_SINK_SERVICE, block, length);
}

/**
 * service_playback() - Tell the remote control whether sound goes out.
 * @service: the program
 */
static void service_playback(struct Service *service)
{
    remote_playback(service->remote, service->player.active ? REMOTE_PLAYBACK_PLAYING : REMOTE_PLAYBACK_PAUSED);
}

/**
 * op_notify() - struct AudioSourceOps.notify: something happened to a device's stream.
 * @context: the program
 * @device: the device
 * @notice: an enum AudioSourceNotice
 *
 * Whatever it is, the sink's stream no longer streams. Nothing is tried
 * again here: the next player that starts asks anew.
 */
static void op_notify(APTR context, ULONG device, UBYTE notice)
{
    struct Service *service = context;

    (void)notice;
    if (device == service->sink)
    {
        player_stop(&service->player);
        service->streamKnown = FALSE;
        service_playback(service);
    }
}

/**
 * op_started() - struct AudioSourceOps.started: a device's stream streams.
 * @context: the program
 * @device: the device
 * @stream: the stream
 *
 * The device is the sink from now on. The remote control learns of it,
 * once; a stream nobody plays to, or one at another rate than the
 * driver's, is paused.
 */
static void op_started(APTR context, ULONG device, const struct AudioSourceStream *stream)
{
    struct Service *service = context;
    struct AudioSourceDeviceInfo info;
    BOOL initiated = FALSE;

    for (ULONG index = 0; audio_source_device(service->source, index, &info); index++)
    {
        initiated = (BOOL)(initiated || (info.device == device && info.initiator));
    }
    if (device != service->sink)
    {
        service->sink = device;
        service->remoteUp = FALSE;
        service->absolute = FALSE;
        service->gain = PLAYER_GAIN_FULL;
    }
    if (!service->remoteUp)
    {
        service->remoteUp = remote_audio_up(service->remote, device, initiated, initiated);
    }
    service->stream = *stream;
    service->streamKnown = TRUE;
    if (!service->playing || stream->rate != service->rate || !player_start(&service->player, stream))
    {
        audio_source_pause(service->source, device);
    }
    service_playback(service);
}

static const struct AudioSourceOps sourceOps = {op_query, op_open, op_close, op_send, op_store, op_notify, op_started};

/**
 * op_remote_notify() - struct RemoteOps.notify: something happened to a device's control channel.
 * @context: the program
 * @device: the device
 * @notice: an enum RemoteNotice
 *
 * Without the channel the sink's volume cannot be set.
 */
static void op_remote_notify(APTR context, ULONG device, UBYTE notice)
{
    struct Service *service = context;

    if (device == service->sink && notice != REMOTE_NOTICE_READY)
    {
        service->absolute = FALSE;
    }
}

/**
 * service_step() - Change the gain by a step, within nothing and full.
 * @service: the program
 * @up: louder
 */
static void service_step(struct Service *service, BOOL up)
{
    if (up)
    {
        service->gain = service->gain + GAIN_STEP < PLAYER_GAIN_FULL ? service->gain + GAIN_STEP : PLAYER_GAIN_FULL;
    }
    else
    {
        service->gain = service->gain > GAIN_STEP ? service->gain - GAIN_STEP : 0;
    }
}

/**
 * op_button() - struct RemoteOps.button: a button of a device went down or up.
 * @context: the program
 * @device: the device
 * @operation: an enum RemoteOperation
 * @down: it went down
 *
 * The volume keys of a sink that has no volume of its own change the
 * gain here. The other buttons do nothing here. Every button of the
 * sink's is counted and told to the subscribers.
 */
static void op_button(APTR context, ULONG device, UBYTE operation, BOOL down)
{
    struct Service *service = context;
    BOOL key = (BOOL)(operation == REMOTE_OPERATION_VOLUME_UP || operation == REMOTE_OPERATION_VOLUME_DOWN);

    if (device != service->sink)
    {
        return;
    }
    service->button = operation;
    service->buttonDown = down;
    service->buttonCount += down ? 1u : 0u;
    audio_events_button(service->events, operation, down);
    if (down && key && !service->absolute)
    {
        service_step(service, (BOOL)(operation == REMOTE_OPERATION_VOLUME_UP));
    }
}

/**
 * op_volume() - struct RemoteOps.volume: the device's volume is now this.
 * @context: the program
 * @device: the device
 * @volume: the volume, 0 to REMOTE_VOLUME_MAX
 *
 * It is kept for the programs that ask (audio/link.h).
 */
static void op_volume(APTR context, ULONG device, UBYTE volume)
{
    struct Service *service = context;

    if (device == service->sink)
    {
        service->level = volume;
        service->levelKnown = TRUE;
    }
}

/**
 * op_absolute() - struct RemoteOps.absolute: whether the device's volume can be set.
 * @context: the program
 * @device: the device
 * @supported: it can
 *
 * A sink whose volume is set is sent the sound as it is.
 */
static void op_absolute(APTR context, ULONG device, BOOL supported)
{
    struct Service *service = context;

    if (device != service->sink)
    {
        return;
    }
    service->absolute = supported;
    service->gain = PLAYER_GAIN_FULL;
}

static const struct RemoteOps remoteOps = {op_open, op_close, op_send, op_remote_notify, op_button, op_volume, op_absolute};

/**
 * service_present() - A paired sink is connected, or is to be: tell the source, with the block kept for it.
 * @service: the program
 * @device: the device
 *
 * The first one is the sink.
 */
static void service_present(struct Service *service, HaraldHandle device)
{
    LONG length = HaraldGetDeviceData(service->session, device, AUDIO_SOURCE_SINK_SERVICE, service->block,
                                      sizeof(service->block));
    BOOL kept = (BOOL)(length > 0 && (ULONG)length <= sizeof(service->block));

    audio_source_present(service->source, device, kept ? service->block : NULL, kept ? (ULONG)length : 0);
    if (service->sink == HARALD_HANDLE_NONE)
    {
        service->sink = device;
    }
}

/**
 * service_connected() - A paired sink has connected: the sink a player waits for is played to.
 * @service: the program
 * @device: the device
 */
static void service_connected(struct Service *service, HaraldHandle device)
{
    service_present(service, device);
    if (service->playing && device == service->sink && !service->player.active)
    {
        audio_source_play(service->source, device, service->rate, 0);
    }
}

/**
 * service_is_sink() - Whether a device is a paired audio sink.
 * @device: the device
 *
 * Return: TRUE when the stack knows it to have the Audio Sink service.
 */
static BOOL service_is_sink(HaraldHandle device)
{
    struct HaraldDeviceInfo info;

    if (HaraldGetDeviceInfo(device, &info, sizeof(info)) != HARALD_OK || !(info.flags & HARALD_DEVICE_BONDED))
    {
        return FALSE;
    }
    for (ULONG index = 0; index < info.serviceCount && index < HARALD_DEVICE_SERVICES; index++)
    {
        if (info.services[index] == AUDIO_SOURCE_SINK_SERVICE)
        {
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * service_is_chosen() - Whether a device is the sink the user chose.
 * @service: the program
 * @device: the device
 *
 * Return: TRUE when the user chose one and this is it.
 */
static BOOL service_is_chosen(const struct Service *service, HaraldHandle device)
{
    struct HaraldDeviceInfo info;

    return (BOOL)(service->chosen && HaraldGetDeviceInfo(device, &info, sizeof(info)) == HARALD_OK &&
                  memcmp(info.address, service->preferred, AUDIO_LINK_ADDRESS_SIZE) == 0);
}

/**
 * service_save() - Keep the address of the sink the user chose, for the next start.
 * @service: the program, a sink chosen
 *
 * In ENVARC: for good and in ENV: for now, as settings are kept. Its
 * drawers are made when they are not there.
 */
static void service_save(const struct Service *service)
{
    static const char *const drawers[] = {"ENVARC:Harald", "ENV:Harald"};
    static const char *const files[] = {"ENVARC:" CHOICE_FILE, "ENV:" CHOICE_FILE};

    for (ULONG index = 0; index < sizeof(files) / sizeof(files[0]); index++)
    {
        BPTR lock = CreateDir((STRPTR)drawers[index]);
        BPTR file;

        if (lock != 0)
        {
            UnLock(lock);
        }
        file = Open((STRPTR)files[index], MODE_NEWFILE);
        if (file != 0)
        {
            (void)Write(file, (APTR)service->preferred, AUDIO_LINK_ADDRESS_SIZE);
            (void)Close(file);
        }
    }
}

/**
 * service_load() - Read the address of the sink the user chose, if one was chosen.
 * @service: the program
 */
static void service_load(struct Service *service)
{
    BPTR file = Open((STRPTR)"ENV:" CHOICE_FILE, MODE_OLDFILE);

    if (file == 0)
    {
        return;
    }
    service->chosen = (BOOL)(Read(file, service->preferred, AUDIO_LINK_ADDRESS_SIZE) == (LONG)AUDIO_LINK_ADDRESS_SIZE);
    (void)Close(file);
}

/**
 * service_find_sink() - Look for a sink among the paired devices, when there is none yet.
 * @service: the program
 *
 * The sink the user chose, else the first paired audio sink, is told to
 * the source, which connects to it when it is asked to play. A sink there
 * is already is told again: the source forgets a sink whose connection
 * ended, and it would refuse to play to it (seen on hardware: a speaker
 * disconnected, then a player started, and nothing was sent).
 */
static void service_find_sink(struct Service *service)
{
    static HaraldHandle devices[DEVICES_MAX];

    if (service->sink != HARALD_HANDLE_NONE)
    {
        service_present(service, service->sink);
        return;
    }

    LONG count = HaraldGetDevices(service->session, devices, DEVICES_MAX);
    HaraldHandle first = HARALD_HANDLE_NONE;

    for (LONG index = 0; index < count && index < (LONG)DEVICES_MAX; index++)
    {
        if (!service_is_sink(devices[index]))
        {
            continue;
        }
        if (service_is_chosen(service, devices[index]))
        {
            first = devices[index];
            break;
        }
        first = first == HARALD_HANDLE_NONE ? devices[index] : first;
    }
    if (first != HARALD_HANDLE_NONE)
    {
        service_present(service, first);
    }
}

/**
 * service_use() - Play to another sink from now on.
 * @service: the program
 * @device: the sink
 *
 * The sink before it is let go; a player that plays is heard on the new one.
 */
static void service_use(struct Service *service, HaraldHandle device)
{
    if (device == service->sink)
    {
        return;
    }
    if (service->sink != HARALD_HANDLE_NONE)
    {
        player_stop(&service->player);
        audio_source_release(service->source, service->sink);
        remote_release(service->remote, service->sink);
    }
    service->sink = HARALD_HANDLE_NONE;
    service->remoteUp = FALSE;
    service->absolute = FALSE;
    service->levelKnown = FALSE;
    service->streamKnown = FALSE;
    service->gain = PLAYER_GAIN_FULL;
    service_present(service, device);
    if (service->playing)
    {
        audio_source_play(service->source, device, service->rate, 0);
    }
}

/**
 * service_choose() - The user chose a sink: remember it, and use it if it is a paired audio sink.
 * @service: the program
 * @address: the sink's address
 *
 * The choice is kept in ENVARC: and ENV:, for the next start.
 */
static void service_choose(struct Service *service, const UBYTE *address)
{
    static HaraldHandle devices[DEVICES_MAX];
    LONG count = HaraldGetDevices(service->session, devices, DEVICES_MAX);

    memcpy(service->preferred, address, AUDIO_LINK_ADDRESS_SIZE);
    service->chosen = TRUE;
    service_save(service);
    for (LONG index = 0; index < count && index < (LONG)DEVICES_MAX; index++)
    {
        if (service_is_sink(devices[index]) && service_is_chosen(service, devices[index]))
        {
            service_use(service, devices[index]);
            return;
        }
    }
}

/**
 * service_volume() - Set the sink's volume: its own when it has one, else the gain here.
 * @service: the program
 * @volume: the volume, 0 to AUDIO_LINK_VOLUME_MAX
 */
static void service_volume(struct Service *service, UBYTE volume)
{
    UBYTE level = volume < AUDIO_LINK_VOLUME_MAX ? volume : AUDIO_LINK_VOLUME_MAX;

    if (service->sink == HARALD_HANDLE_NONE)
    {
        return;
    }
    if (service->absolute)
    {
        (void)remote_set_volume(service->remote, service->sink, level);
    }
    else
    {
        service->gain = ((ULONG)level + 1) * (PLAYER_GAIN_FULL / (AUDIO_LINK_VOLUME_MAX + 1));
    }
    service->level = level;
    service->levelKnown = TRUE;
}

/**
 * service_control() - A program asks about the sink or changes it: do it, and answer how things stand.
 * @service: the program
 * @control: the program's message; the answer is written into it
 */
static void service_control(struct Service *service, struct AudioLinkControl *control)
{
    struct HaraldDeviceInfo info;

    if (control->action == AUDIO_LINK_SET_VOLUME)
    {
        service_volume(service, control->volume);
    }
    else if (control->action == AUDIO_LINK_SET_SINK)
    {
        service_choose(service, control->sink);
    }
    control->flags = 0;
    control->volume = service->level;
    if (service->sink != HARALD_HANDLE_NONE && HaraldGetDeviceInfo(service->sink, &info, sizeof(info)) == HARALD_OK)
    {
        memcpy(control->sink, info.address, AUDIO_LINK_ADDRESS_SIZE);
        control->flags = (UBYTE)(AUDIO_LINK_HAS_SINK | (service->player.active ? AUDIO_LINK_STREAMING : 0) |
                                 (service->levelKnown ? AUDIO_LINK_VOLUME_KNOWN : 0));
    }
}

/**
 * service_begin() - A player plays: make the source play to the sink, connecting to it if need be.
 * @service: the program
 * @rate: the sampling frequency the driver plays at
 */
static void service_begin(struct Service *service, ULONG rate)
{
    service->playing = TRUE;
    service->rate = rate;
    service_find_sink(service);
    if (service->sink != HARALD_HANDLE_NONE)
    {
        audio_source_play(service->source, service->sink, service->rate, 0);
    }
}

/**
 * service_link() - Take one message of the driver's.
 * @service: the program
 * @message: the message
 *
 * A player that starts makes the source play to the sink; one that stops
 * pauses the stream. Sound from a player that started before this
 * program did counts as its start.
 */
static void service_link(struct Service *service, const struct AudioLinkMessage *message)
{
    switch (message->kind)
    {
    case AUDIO_LINK_START:
        service_begin(service, message->rate);
        break;
    case AUDIO_LINK_SAMPLES:
        if (!service->playing)
        {
            service_begin(service, message->rate);
        }
        player_samples(&service->player, message->samples, message->frames, service->gain);
        break;
    default:
        service->playing = FALSE;
        if (service->sink != HARALD_HANDLE_NONE)
        {
            audio_source_pause(service->source, service->sink);
        }
        break;
    }
}

/**
 * service_greet() - An adapter changed: once it runs, connect to the sink.
 * @service: the program
 * @adapter: the adapter
 *
 * Headphones that are switched on when the machine starts are then ready
 * before the first sound, and their volume and buttons are served. The
 * stream is set up as for a player and paused when it starts, since
 * nobody plays: a connection with nothing on it is one a headset was seen
 * to end after a few seconds. It is tried once: a sink that does not
 * answer is connected to when a player starts, as ever.
 */
static void service_greet(struct Service *service, HaraldHandle adapter)
{
    struct HaraldAdapterInfo info;

    if (service->greeted || HaraldGetAdapterInfo(adapter, &info, sizeof(info)) != HARALD_OK ||
        info.state != HARALD_ADAPTER_RUNNING)
    {
        return;
    }
    service->greeted = TRUE;
    service_find_sink(service);
    if (service->sink != HARALD_HANDLE_NONE)
    {
        audio_source_play(service->source, service->sink, service->rate, 0);
    }
}

/**
 * service_greet_all() - Look at the adapters that are there when the program starts.
 * @service: the program, its session open
 *
 * One that runs already sends no event to say so.
 */
static void service_greet_all(struct Service *service)
{
    HaraldHandle adapters[ADAPTERS_MAX];
    LONG count = HaraldGetAdapters(service->session, adapters, ADAPTERS_MAX);

    for (LONG index = 0; index < count && index < (LONG)ADAPTERS_MAX; index++)
    {
        service_greet(service, adapters[index]);
    }
}

/**
 * service_gone() - A device changed: one that is no longer connected is gone for the source and the remote control.
 * @service: the program
 * @device: the device
 *
 * The sink that is gone stays the sink: the next player connects to it again.
 */
static void service_gone(struct Service *service, HaraldHandle device)
{
    struct HaraldDeviceInfo info;

    if (HaraldGetDeviceInfo(device, &info, sizeof(info)) == HARALD_OK && (info.flags & HARALD_DEVICE_CONNECTED))
    {
        return;
    }
    audio_source_gone(service->source, device);
    remote_gone(service->remote, device);
    handsfree_gone(&service->handsFree, device);
    if (device == service->sink)
    {
        player_stop(&service->player);
        service->remoteUp = FALSE;
        service->absolute = FALSE;
        service->streamKnown = FALSE;
    }
}

/**
 * service_adapter_removed() - An adapter is gone: a sink that was its device is the sink no longer.
 * @service: the program
 *
 * The devices of an adapter go with it, their handles too, and no event
 * says so for each. The sink is asked for: one the stack no longer knows
 * is let go, and the next adapter that runs is connected from as the
 * first was, so that headphones are heard again once their adapter is
 * back.
 */
static void service_adapter_removed(struct Service *service)
{
    struct HaraldDeviceInfo info;

    if (service->sink == HARALD_HANDLE_NONE || HaraldGetDeviceInfo(service->sink, &info, sizeof(info)) == HARALD_OK)
    {
        return;
    }
    player_stop(&service->player);
    audio_source_gone(service->source, service->sink);
    remote_gone(service->remote, service->sink);
    service->sink = HARALD_HANDLE_NONE;
    service->remoteUp = FALSE;
    service->absolute = FALSE;
    service->levelKnown = FALSE;
    service->streamKnown = FALSE;
    service->gain = PLAYER_GAIN_FULL;
    service->greeted = FALSE;
}

/**
 * service_answer() - A request ended: the query of a device's service records.
 * @service: the program
 * @event: the HARALD_EVENT_REQUEST_COMPLETE
 */
static void service_answer(struct Service *service, const struct HaraldEvent *event)
{
    if (service->query == QUERY_NONE || event->request != service->query)
    {
        return;
    }

    LONG length = event->error == HARALD_OK ? HaraldGetServices(service->session, event->request, NULL, 0) : 0;
    UBYTE *answer = length > 0 ? AllocVec((ULONG)length, MEMF_ANY) : NULL;

    service->query = QUERY_NONE;
    if (answer != NULL)
    {
        (void)HaraldGetServices(service->session, event->request, answer, (ULONG)length);
    }
    audio_source_services(service->source, service->queried, answer, answer != NULL ? (ULONG)length : 0);
    FreeVec(answer);
}

/**
 * service_look() - Ask the stack about the sink, and tell the Hands-Free side whose battery to read.
 * @service: the program
 *
 * The battery is read of a sink that is connected and has the Hands-Free service.
 */
static void service_look(struct Service *service)
{
    HaraldHandle read = HARALD_HANDLE_NONE;

    service->sinkKnown = (BOOL)(service->sink != HARALD_HANDLE_NONE &&
                                HaraldGetDeviceInfo(service->sink, &service->sinkInfo, sizeof(service->sinkInfo)) ==
                                    HARALD_OK);
    service->signalDue = service_now() + SIGNAL_INTERVAL_MS;
    if (service->sinkKnown && (service->sinkInfo.flags & HARALD_DEVICE_CONNECTED))
    {
        for (ULONG index = 0; index < service->sinkInfo.serviceCount && index < HARALD_DEVICE_SERVICES; index++)
        {
            read = service->sinkInfo.services[index] == HANDS_FREE_SERVICE ? service->sink : read;
        }
    }
    handsfree_sink(&service->handsFree, read);
}

/**
 * service_resume_later() - The sink opened a channel to us while a player plays and nothing is sent: play to it soon.
 * @service: the program
 * @device: the device that opened the channel
 *
 * A sink that is switched on connects by itself. No SERVICE_PRESENT says so, and it sets its stream up or
 * leaves that to us, but does not start it: the player, which never stopped, would go unheard (seen on
 * hardware: a speaker switched off and on while a radio played). It is given RESUME_MS to finish what it
 * began, then it is played to as when the player started.
 */
static void service_resume_later(struct Service *service, HaraldHandle device)
{
    if (service->playing && device == service->sink && !service->player.active && !service->resume)
    {
        service->resume = TRUE;
        service->resumeDue = service_now() + RESUME_MS;
    }
}

/**
 * service_resume_time() - Time passed: play to the sink that came back, when that is due and still wanted.
 * @service: the program
 */
static void service_resume_time(struct Service *service)
{
    if (!service->resume || (LONG)(service_now() - service->resumeDue) < 0)
    {
        return;
    }
    service->resume = FALSE;
    if (service->playing && service->sink != HARALD_HANDLE_NONE && !service->player.active)
    {
        audio_source_play(service->source, service->sink, service->rate, 0);
    }
}

/**
 * service_resume_wait() - Shorten a wait to when the sink that came back is played to.
 * @service: the program
 * @wait: the wait so far, in milliseconds
 *
 * Return: the wait.
 */
static ULONG service_resume_wait(const struct Service *service, ULONG wait)
{
    LONG left = (LONG)(service->resumeDue - service_now());
    ULONG due = left > 0 ? (ULONG)left : 0;

    return service->resume && due < wait ? due : wait;
}

/**
 * service_channel_open() - A channel is open: one a part opened, or one a device opened on a listener.
 * @service: the program
 * @event: the HARALD_EVENT_CHANNEL_OPEN
 *
 * A channel a part opened is told to both: each knows its own.
 */
static void service_channel_open(struct Service *service, const struct HaraldEvent *event)
{
    if (event->listener == HARALD_HANDLE_NONE)
    {
        audio_source_channel_opened(service->source, event->channel, event->value);
        remote_channel_opened(service->remote, event->channel, event->value);
    }
    else if (event->listener == service->listenAudio)
    {
        service_resume_later(service, event->device);
        service_present(service, event->device);
        audio_source_channel_incoming(service->source, event->device, AUDIO_SOURCE_PSM, event->channel, event->value);
    }
    else
    {
        remote_channel_incoming(service->remote, event->device, REMOTE_PSM_CONTROL, event->channel, event->value);
    }
}

/**
 * service_writable() - A channel has room again: the media channel's packets go out, the parts' messages too.
 * @service: the program
 * @channel: the channel
 */
static void service_writable(struct Service *service, ULONG channel)
{
    if (service->player.active && channel == service->player.channel)
    {
        player_writable(&service->player);
    }
    audio_source_channel_writable(service->source, channel);
    remote_channel_writable(service->remote, channel);
}

/**
 * service_channel() - Take an event of a channel; any other event is passed over.
 * @service: the program
 * @event: the event
 */
static void service_channel(struct Service *service, const struct HaraldEvent *event)
{
    switch (event->kind)
    {
    case HARALD_EVENT_CHANNEL_OPEN:
        service_channel_open(service, event);
        break;
    case HARALD_EVENT_CHANNEL_CLOSED:
        audio_source_channel_closed(service->source, event->channel);
        remote_channel_closed(service->remote, event->channel);
        break;
    case HARALD_EVENT_CHANNEL_DATA:
        audio_source_channel_data(service->source, event->channel, event->data, event->length);
        remote_channel_data(service->remote, event->channel, event->data, event->length);
        break;
    case HARALD_EVENT_CHANNEL_WRITABLE:
        service_writable(service, event->channel);
        break;
    default:
        break;
    }
}

/**
 * service_take() - Take one event of the session's.
 * @service: the program
 * @event: the event
 *
 * The Hands-Free side takes its own first. After an event that is no
 * channel's, the sink is looked at anew.
 */
static void service_take(struct Service *service, const struct HaraldEvent *event)
{
    if (handsfree_event(&service->handsFree, event))
    {
        return;
    }
    switch (event->kind)
    {
    case HARALD_EVENT_SERVICE_PRESENT:
        if (event->value != HANDS_FREE_SERVICE)
        {
            service_connected(service, event->device);
        }
        break;
    case HARALD_EVENT_DEVICE_CHANGED:
        service_gone(service, event->device);
        break;
    case HARALD_EVENT_ADAPTER_ADDED:
    case HARALD_EVENT_ADAPTER_CHANGED:
        service_greet(service, event->adapter);
        break;
    case HARALD_EVENT_ADAPTER_REMOVED:
        service_adapter_removed(service);
        break;
    case HARALD_EVENT_REQUEST_COMPLETE:
        service_answer(service, event);
        break;
    case HARALD_EVENT_STACK_STOPPING:
        service->quit = TRUE;
        break;
    default:
        service_channel(service, event);
        return;
    }
    service_look(service);
}

/**
 * service_signal_wait() - Shorten a wait to when the sink's signal level is asked for next.
 * @service: the program
 * @wait: the wait so far, in milliseconds
 *
 * Return: the wait; unchanged while no subscriber wants the signal level or the sink is away.
 */
static ULONG service_signal_wait(const struct Service *service, ULONG wait)
{
    LONG left = (LONG)(service->signalDue - service_now());
    ULONG due = left > 0 ? (ULONG)left : 0;

    if ((audio_events_wanted(service->events) & AUDIO_LINK_EVENT_SIGNAL) == 0 || !service->sinkKnown ||
        !(service->sinkInfo.flags & HARALD_DEVICE_CONNECTED))
    {
        return wait;
    }

    return due < wait ? due : wait;
}

/**
 * service_arm() - Ask the timer for the parts' next timeout.
 * @service: the program
 */
static void service_arm(struct Service *service)
{
    ULONG source = audio_source_wait(service->source);
    ULONG remote = remote_wait(service->remote);
    ULONG handsFree = handsfree_wait(&service->handsFree);
    ULONG wait = source < remote ? source : remote;

    wait = handsFree < wait ? handsFree : wait;
    wait = service_signal_wait(service, wait);
    wait = service_resume_wait(service, wait);

    if (service->timerArmed)
    {
        AbortIO((struct IORequest *)service->timer);
        (void)WaitIO((struct IORequest *)service->timer);
        (void)SetSignal(0, 1UL << service->replies->mp_SigBit);
        service->timerArmed = FALSE;
    }
    if (wait != AUDIO_SOURCE_WAIT_FOREVER)
    {
        service->timer->tr_node.io_Command = TR_ADDREQUEST;
        service->timer->tr_time.tv_secs = wait / MILLISECONDS;
        service->timer->tr_time.tv_micro = (wait % MILLISECONDS) * MILLISECONDS;
        SendIO((struct IORequest *)service->timer);
        service->timerArmed = TRUE;
    }
}

_Static_assert(AUDIO_SOURCE_WAIT_FOREVER == REMOTE_WAIT_FOREVER, "wait forever");
_Static_assert(AUDIO_SOURCE_WAIT_FOREVER == BATTERY_WAIT_FOREVER, "wait forever");

/**
 * service_control_open() - Whether the sink's remote control channel is open.
 * @service: the program, with a sink
 *
 * Return: TRUE when its buttons can arrive.
 */
static BOOL service_control_open(const struct Service *service)
{
    struct RemoteDeviceInfo info;

    for (ULONG index = 0; remote_device(service->remote, index, &info); index++)
    {
        if (info.device == service->sink && info.state == REMOTE_STATE_OPEN)
        {
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * status_battery() - Put what the Hands-Free side knows of the sink's battery into a status.
 * @service: the program, with a sink
 * @status: the status
 */
static void status_battery(const struct Service *service, struct AudioLinkStatus *status)
{
    const struct Battery *battery = &service->handsFree.battery;

    if (!service->handsFreeUp || battery->owner != service->sink)
    {
        return;
    }
    if (battery->device == service->sink)
    {
        status->capabilities |= AUDIO_LINK_CAN_BATTERY;
        status->state |= battery_reading(battery) ? AUDIO_LINK_BATTERY_READING : 0;
    }
    if (battery->known)
    {
        status->state |= AUDIO_LINK_HAS_BATTERY;
        status->battery = battery->percent;
        status->batterySource = battery->source;
        status->batteryAge = (service_now() - battery->toldAt) / MILLISECONDS;
    }
}

/**
 * status_stream() - Put the sink's stream into a status.
 * @service: the program, with a sink
 * @status: the status
 */
static void status_stream(const struct Service *service, struct AudioLinkStatus *status)
{
    status->state |= service->player.active ? AUDIO_LINK_IS_STREAMING : 0;
    if (!service->streamKnown)
    {
        return;
    }
    status->state |= AUDIO_LINK_HAS_CODEC;
    status->rate = service->stream.rate;
    status->mode = service->stream.mode;
    status->blocks = service->stream.blocks;
    status->subbands = service->stream.subbands;
    status->allocation = service->stream.allocation;
    status->bitpool = service->stream.bitpool;
}

/**
 * status_name() - Put the sink's name into a status, cut to fit where a character of UTF-8 ends.
 * @service: the program, the sink known
 * @status: the status, cleared
 */
static void status_name(const struct Service *service, struct AudioLinkStatus *status)
{
    const char *name = (service->sinkInfo.flags & HARALD_DEVICE_NAME) ? service->sinkInfo.name : "";
    ULONG length = 0;

    while (name[length] != '\0' && length < AUDIO_LINK_NAME_SIZE - 1u)
    {
        length++;
    }
    while (length != 0 && name[length] != '\0' && ((UBYTE)name[length] & UTF8_CONTINUATION_MASK) == UTF8_CONTINUATION)
    {
        length--;
    }
    memcpy(status->name, name, length);
}

/**
 * service_status() - Put together how the sink stands (audio/link.h).
 * @service: the program
 * @status: where it goes
 */
static void service_status(const struct Service *service, struct AudioLinkStatus *status)
{
    BOOL connected = (BOOL)(service->sinkKnown && (service->sinkInfo.flags & HARALD_DEVICE_CONNECTED));

    memset(status, 0, sizeof(*status));
    if (service->sink == HARALD_HANDLE_NONE || !service->sinkKnown)
    {
        return;
    }
    memcpy(status->address, service->sinkInfo.address, AUDIO_LINK_ADDRESS_SIZE);
    status->state = (UBYTE)(AUDIO_LINK_IS_SINK | (connected ? AUDIO_LINK_IS_CONNECTED : 0) |
                            (service->levelKnown ? AUDIO_LINK_HAS_VOLUME : 0));
    status->capabilities = (UBYTE)(AUDIO_LINK_CAN_SOUND | (service->absolute ? AUDIO_LINK_CAN_VOLUME : 0) |
                                   (service_control_open(service) ? AUDIO_LINK_CAN_BUTTONS : 0));
    status->volume = service->level;
    status->signal = connected ? service->sinkInfo.signal : HARALD_SIGNAL_UNKNOWN;
    status->button = service->button;
    status->buttonCount = service->buttonCount;
    status_name(service, status);
    status_stream(service, status);
    status_battery(service, status);
}

/**
 * service_request() - A program asks for the status, subscribes, unsubscribes or wants the battery read now.
 * @service: the program
 * @request: the program's message; the answer is written into it
 */
static void service_request(struct Service *service, struct AudioLinkRequest *request)
{
    request->result = AUDIO_LINK_DONE;
    switch (request->ask)
    {
    case AUDIO_LINK_STATUS:
        break;
    case AUDIO_LINK_SUBSCRIBE:
    case AUDIO_LINK_UNSUBSCRIBE:
        audio_events_request(service->events, request);
        break;
    case AUDIO_LINK_READ_BATTERY:
        handsfree_refresh(&service->handsFree);
        break;
    default:
        request->result = AUDIO_LINK_UNKNOWN;
        break;
    }
    service_look(service);
    service_status(service, &request->status);
}

/**
 * service_tell() - After a pass of the loop: tell the subscribers of what changed.
 * @service: the program
 *
 * The stack is asked about the sink when the Hands-Free side changed, and
 * every SIGNAL_INTERVAL_MS while a subscriber wants the signal level.
 */
static void service_tell(struct Service *service)
{
    struct AudioLinkStatus status;
    BOOL signal = (BOOL)((audio_events_wanted(service->events) & AUDIO_LINK_EVENT_SIGNAL) != 0 &&
                         (LONG)(service_now() - service->signalDue) >= 0);

    audio_events_returned(service->events);
    if (handsfree_changed(&service->handsFree) || signal)
    {
        service_look(service);
    }
    service_status(service, &status);
    audio_events_status(service->events, &status);
}

/**
 * service_port() - Take one message of the public port: the driver's sound, or a program's question.
 * @service: the program
 * @message: the message
 *
 * A message too short for what its kind says is answered untouched.
 */
static void service_port(struct Service *service, struct Message *message)
{
    UBYTE kind = ((const struct AudioLinkMessage *)message)->kind;

    if (kind == AUDIO_LINK_CONTROL)
    {
        service_control(service, (struct AudioLinkControl *)message);
        service_look(service);
    }
    else if (kind == AUDIO_LINK_REQUEST)
    {
        if (message->mn_Length >= sizeof(struct AudioLinkRequest))
        {
            service_request(service, (struct AudioLinkRequest *)message);
        }
    }
    else if (kind <= AUDIO_LINK_STOP)
    {
        service_link(service, (const struct AudioLinkMessage *)message);
    }
}

/**
 * service_messages() - Take what waits on the two ports: the driver's messages first, they hold its sound.
 * @service: the program
 */
static void service_messages(struct Service *service)
{
    struct Message *message;

    while ((message = GetMsg(service->link)) != NULL)
    {
        service_port(service, message);
        ReplyMsg(message);
    }
    while ((message = GetMsg(service->port)) != NULL)
    {
        service_take(service, (const struct HaraldEvent *)message);
        ReplyMsg(message);
    }
}

/**
 * service_loop() - Serve until the stack stops or the user breaks.
 * @service: the program, its session open
 */
static void service_loop(struct Service *service)
{
    ULONG events = 1UL << service->port->mp_SigBit;
    ULONG link = 1UL << service->link->mp_SigBit;
    ULONG timer = 1UL << service->replies->mp_SigBit;
    ULONG returned = audio_events_signals(service->events);

    while (!service->quit)
    {
        service_arm(service);

        ULONG signals = Wait(events | link | timer | returned | SIGBREAKF_CTRL_C);

        if ((signals & timer) && service->timerArmed && CheckIO((struct IORequest *)service->timer) != NULL)
        {
            (void)WaitIO((struct IORequest *)service->timer);
            service->timerArmed = FALSE;
        }
        audio_source_time(service->source, service_now());
        remote_time(service->remote, service_now());
        handsfree_time(&service->handsFree, service_now());
        service_resume_time(service);
        service_messages(service);
        service_tell(service);
        service->quit = (BOOL)(service->quit || (signals & SIGBREAKF_CTRL_C));
    }
}

/**
 * service_publish() - Put the service records into the stack's service database.
 * @service: the program, its session open
 *
 * The audio source's, and the remote control's two. They go with the session.
 */
static void service_publish(struct Service *service)
{
    static ULONG (*const records[RECORDS])(UBYTE *buffer, ULONG capacity) = {audio_source_record, remote_record_target,
                                                                             remote_record_controller};
    UBYTE record[RECORD_ROOM];

    for (ULONG index = 0; index < RECORDS; index++)
    {
        ULONG length = records[index](record, sizeof(record));

        if (length != 0)
        {
            (void)HaraldPublishService(service->session, record, length);
        }
    }
}

/**
 * service_unlink() - Take the driver's port out of the system and reply what is on it.
 * @service: the program
 *
 * The driver finds the port under Forbid(): once it is removed nothing more comes.
 */
static void service_unlink(struct Service *service)
{
    struct Message *message;

    Forbid();
    RemPort(service->link);
    while ((message = GetMsg(service->link)) != NULL)
    {
        ReplyMsg(message);
    }
    Permit();
}

/**
 * service_serve() - Open the session, serve, and close it.
 * @service: the program, its ports and timer open
 *
 * Return: RETURN_OK, RETURN_WARN when the stack is not started or the PSMs are another program's.
 */
static LONG service_serve(struct Service *service)
{
    const struct HaraldUUID uuid = HARALD_UUID16(AUDIO_SOURCE_SINK_SERVICE);
    const struct HaraldChannelSpec audio = {AUDIO_SOURCE_PSM, AUDIO_SOURCE_SECURITY, 0};
    const struct HaraldChannelSpec control = {REMOTE_PSM_CONTROL, REMOTE_SECURITY, 0};
    struct Message *message;
    LONG rc = RETURN_WARN;

    service->session = HaraldOpenSession(service->port);
    if (service->session == HARALD_HANDLE_NONE)
    {
        return RETURN_WARN;
    }

    LONG first = HaraldListen(service->session, &audio);
    LONG second = HaraldListen(service->session, &control);

    if (first > 0 && second > 0)
    {
        service->listenAudio = (HaraldHandle)first;
        service->listenControl = (HaraldHandle)second;
        audio_source_init(service->source, &sourceOps, service, service_now());
        remote_init(service->remote, &remoteOps, service, service_now(), service_now());
        player_init(&service->player, op_send, service);
        service_load(service);
        service_publish(service);
        (void)HaraldWatchService(service->session, &uuid);
        service->handsFreeUp = handsfree_start(&service->handsFree, service->session, service_now());
        service_greet_all(service);
        service_look(service);
        AddPort(service->link);
        service_loop(service);
        service_unlink(service);
        service_arm(service);
        handsfree_stop(&service->handsFree);
        audio_source_stop(service->source);
        remote_stop(service->remote);
        rc = RETURN_OK;
    }
    HaraldCloseSession(service->session);
    while ((message = GetMsg(service->port)) != NULL)
    {
        ReplyMsg(message);
    }

    return rc;
}

/**
 * service_close() - Give back what service_open() took.
 * @service: the program
 */
static void service_close(struct Service *service)
{
    if (service->timerArmed)
    {
        AbortIO((struct IORequest *)service->timer);
        (void)WaitIO((struct IORequest *)service->timer);
    }
    if (TimerBase != NULL)
    {
        CloseDevice((struct IORequest *)service->timer);
    }
    DeleteIORequest((struct IORequest *)service->timer);
    DeleteMsgPort(service->replies);
    DeleteMsgPort(service->link);
    DeleteMsgPort(service->port);
    audio_events_close(service->events);
    handsfree_close(&service->handsFree);
    FreeVec(service->remote);
    FreeVec(service->source);
    CloseLibrary(HaraldBase);
}

/**
 * service_open_sides() - Take the memory of the parts: the source, the remote control, the subscribers, the Hands-Free side.
 * @service: the program
 *
 * Return: FALSE when there is none; service_close() gives back what was taken.
 */
static BOOL service_open_sides(struct Service *service)
{
    service->source = AllocVec(audio_source_size(), MEMF_ANY | MEMF_CLEAR);
    service->remote = AllocVec(remote_size(), MEMF_ANY | MEMF_CLEAR);
    service->events = audio_events_open();

    return (BOOL)(service->source != NULL && service->remote != NULL && service->events != NULL &&
                  handsfree_open(&service->handsFree));
}

/**
 * service_open() - Take what the program needs: the library, its ports, timer.device, the parts' memory.
 * @service: the program, cleared
 *
 * The driver's port gets its name here and joins the system when the
 * session is open. A second copy of the program finds the name taken.
 *
 * Return: FALSE when something is missing; service_close() gives back what was taken.
 */
static BOOL service_open(struct Service *service)
{
    HaraldBase = OpenLibrary((STRPTR)HARALD_NAME, 0);
    service->port = CreateMsgPort();
    service->link = CreateMsgPort();
    service->replies = CreateMsgPort();
    service->sink = HARALD_HANDLE_NONE;
    service->gain = PLAYER_GAIN_FULL;
    service->rate = AUDIO_SOURCE_RATE_44100;
    if (HaraldBase == NULL || service->port == NULL || service->link == NULL || service->replies == NULL ||
        !service_open_sides(service) || FindPort((STRPTR)AUDIO_LINK_PORT) != NULL)
    {
        return FALSE;
    }
    service->link->mp_Node.ln_Name = (char *)AUDIO_LINK_PORT;
    service->timer = (struct timerequest *)CreateIORequest(service->replies, sizeof(struct timerequest));
    if (service->timer == NULL ||
        OpenDevice((STRPTR)TIMERNAME, UNIT_VBLANK, (struct IORequest *)service->timer, 0) != 0)
    {
        return FALSE;
    }
    TimerBase = service->timer->tr_node.io_Device;

    return TRUE;
}

/**
 * main() - Serve wireless speakers and headphones until the stack stops.
 *
 * Return: RETURN_OK, RETURN_WARN when the stack is not started, RETURN_FAIL.
 */
int main(void)
{
    static struct Service service;
    LONG rc = RETURN_FAIL;

    if (service_open(&service))
    {
        LONG priority = SetTaskPri(FindTask(NULL), SERVICE_PRIORITY);

        rc = service_serve(&service);
        (void)SetTaskPri(FindTask(NULL), priority);
    }
    service_close(&service);

    return rc;
}
