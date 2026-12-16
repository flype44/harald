/* SPDX-License-Identifier: MPL-2.0 */
/*
 * initiator.c - the source's own commands, their answers and their timer:
 * the initiator role of AVDTP 1.3, which A2DP 5.1.1.1 makes mandatory for
 * a source.
 *
 * One command of the source's is under way at a time; its transaction
 * label is one more than the last one's. An answer counts only when its
 * label and signal identifier are the command's (8.4.6); a later one is
 * dropped, as is one after the command's time ran out.
 *
 * The set-up (GAVDP 3.1.1) runs on the answers: Discover gives the
 * endpoints worth trying (audio sinks not in use); each is asked for its
 * capabilities until one gives a usable SBC configuration (codec.c);
 * that one is configured. A refused Set Configuration tries the next
 * endpoint, except for a collision (BAD_STATE, or SEP_IN_USE), which is
 * tried again after a delay drawn from the clock (AVDTP 9.11). Open,
 * Start, Suspend, Close and Abort follow from stream.c.
 *
 * An answer that comes when what it was for no longer matters (the
 * platform changed its mind, the sink configured the stream itself, the
 * stream moved on) is taken without consequence.
 */

#include "audio/source_private.h"

#define ANSWER_MS 3000u           /* T_GAVDP100: how long an answer is waited for, the top of GAVDP 8's proposed range */
#define SUSPEND_ANSWER_MS 10000u  /* Suspend's: sinks drain their buffers first; a working value (docs/device-behaviour) */
#define COLLISION_MS 500u         /* the least delay before Set Configuration is sent again after a collision; a working value */
#define COLLISION_SPREAD_MS 1000u /* the range of the part of the delay that is drawn from the clock */
#define COLLISION_RETRIES 3u      /* how often Set Configuration is sent again after collisions */

_Static_assert(AVDTP_SINGLE_HEADER + sizeof(struct AvdtpSetConfiguration) <= AUDIO_MESSAGE_MAX, "AUDIO_MESSAGE_MAX");
_Static_assert(sizeof(struct AvdtpCapabilities) <= AUDIO_ANSWER_MAX, "AUDIO_ANSWER_MAX");

/**
 * setup_wanted() - Whether the platform still wants a stream of a device.
 * @device: the device
 *
 * Return: TRUE while it plays or pauses.
 */
static BOOL setup_wanted(const struct AudioDevice *device)
{
    return (BOOL)(device->wanted == AUDIO_WANT_PLAY || device->wanted == AUDIO_WANT_PAUSE);
}

/**
 * initiator_command() - Send a command of the source's and wait for its answer.
 * @source: the source
 * @device: the device, with no command under way
 * @signal: its signal identifier
 * @parameters: its parameters, NULL for none
 * @length: their length
 */
void initiator_command(struct AudioSource *source, struct AudioDevice *device, UBYTE signal, const UBYTE *parameters,
                       ULONG length)
{
    device->label = device->nextLabel;
    device->nextLabel = (UBYTE)((device->nextLabel + 1) % AUDIO_LABELS);
    device->pending = signal;
    device->answerDeadline = source->now + (signal == AVDTP_SUSPEND ? SUSPEND_ANSWER_MS : ANSWER_MS);
    signal_send(source, device, device->label, AVDTP_COMMAND, signal, parameters, length);
}

/**
 * initiator_simple() - Send a command whose one parameter is the sink's endpoint.
 * @source: the source
 * @device: the device
 * @signal: AVDTP_OPEN, AVDTP_START, AVDTP_SUSPEND or AVDTP_CLOSE
 */
void initiator_simple(struct AudioSource *source, struct AudioDevice *device, UBYTE signal)
{
    UBYTE seid = AVDTP_SEID_OCTET(device->remote);

    initiator_command(source, device, signal, &seid, sizeof(seid));
}

/**
 * initiator_discover() - Begin the set-up: ask the sink for its endpoints.
 * @source: the source
 * @device: the device
 */
void initiator_discover(struct AudioSource *source, struct AudioDevice *device)
{
    device->candidateCount = 0;
    device->candidate = 0;
    initiator_command(source, device, AVDTP_DISCOVER, NULL, 0);
}

/**
 * initiator_configure() - Send Set Configuration of the chosen configuration to the sink's endpoint.
 * @source: the source
 * @device: the device; its remote endpoint and configuration are the choice
 */
void initiator_configure(struct AudioSource *source, struct AudioDevice *device)
{
    struct AvdtpSetConfiguration message;

    message.acceptor = AVDTP_SEID_OCTET(device->remote);
    message.initiator = AVDTP_SEID_OCTET(AUDIO_SOURCE_SEID);
    (void)codec_configuration(&device->configuration, (UBYTE *)&message.capabilities);
    initiator_command(source, device, AVDTP_SET_CONFIGURATION, (const UBYTE *)&message, sizeof(message));
}

/**
 * initiator_abort() - Abort the stream (AVDTP 6.17).
 * @source: the source
 * @device: the device
 *
 * A command under way is forgotten. Without a sink endpoint there is
 * nothing to abort: the stream is idle at once.
 */
void initiator_abort(struct AudioSource *source, struct AudioDevice *device)
{
    UBYTE seid = AVDTP_SEID_OCTET(device->remote);

    device->pending = 0;
    if (device->remote == 0)
    {
        channel_close_media(source, device);
        stream_state(source, device, AUDIO_SOURCE_STATE_IDLE);
        return;
    }
    stream_state(source, device, AUDIO_SOURCE_STATE_ABORTING);
    initiator_command(source, device, AVDTP_ABORT, &seid, sizeof(seid));
}

/**
 * ask_capabilities() - Ask the endpoint tried now for its capabilities.
 * @source: the source
 * @device: the device
 *
 * Get All Capabilities of a sink of AVDTP 1.3 or later, Get Capabilities
 * of an older one, of one whose version is not known, and of one that did
 * not know Get All Capabilities (GAVDP 3.1.1).
 */
static void ask_capabilities(struct AudioSource *source, struct AudioDevice *device)
{
    UBYTE seid = AVDTP_SEID_OCTET(device->candidates[device->candidate]);
    UBYTE signal = AVDTP_GET_CAPABILITIES;

    if (device->version >= AVDTP_VERSION_ALL_CAPABILITIES && !device->fallback)
    {
        signal = AVDTP_GET_ALL_CAPABILITIES;
    }
    initiator_command(source, device, signal, &seid, sizeof(seid));
}

/**
 * next_candidate() - Try the sink's next endpoint; refuse the sink when there is none.
 * @source: the source
 * @device: the device
 */
static void next_candidate(struct AudioSource *source, struct AudioDevice *device)
{
    device->candidate++;
    if (device->candidate < device->candidateCount)
    {
        ask_capabilities(source, device);
        return;
    }
    audio_give_up(source, device, AUDIO_SOURCE_NOTICE_REFUSED);
}

/**
 * endpoint_usable() - Whether an endpoint of a Discover answer is worth trying.
 * @endpoint: the endpoint
 *
 * Return: TRUE for an audio sink that is not in use and has a valid SEID.
 */
static BOOL endpoint_usable(const struct AvdtpEndpoint *endpoint)
{
    UBYTE seid = AVDTP_SEID_OF(endpoint->seid);

    return (BOOL)((endpoint->seid & AVDTP_IN_USE) == 0 && (endpoint->type >> AVDTP_MEDIA_SHIFT) == AVDTP_MEDIA_AUDIO &&
                  (endpoint->type & AVDTP_TSEP_SINK) != 0 && seid != AVDTP_SEID_FORBIDDEN &&
                  seid != AVDTP_SEID_RESERVED);
}

/**
 * read_endpoints() - Keep the endpoints of a Discover answer that are worth trying.
 * @device: the device
 * @parameters: the answer's parameters: two octets an endpoint
 * @length: their length
 *
 * The first AUDIO_ENDPOINTS are kept, in the order given.
 *
 * Return: FALSE for an answer that is no list of endpoints, or an empty one (8.6.2).
 */
static BOOL read_endpoints(struct AudioDevice *device, const UBYTE *parameters, ULONG length)
{
    if (length == 0 || length % sizeof(struct AvdtpEndpoint) != 0)
    {
        return FALSE;
    }
    device->candidateCount = 0;
    device->candidate = 0;
    for (ULONG offset = 0; offset < length; offset += sizeof(struct AvdtpEndpoint))
    {
        const struct AvdtpEndpoint *endpoint = (const struct AvdtpEndpoint *)(parameters + offset);

        if (endpoint_usable(endpoint) && device->candidateCount < AUDIO_ENDPOINTS)
        {
            device->candidates[device->candidateCount++] = AVDTP_SEID_OF(endpoint->seid);
        }
    }

    return TRUE;
}

/**
 * answered_discover() - The answer to Discover.
 * @source: the source
 * @device: the device
 * @message: an enum AvdtpMessage
 * @signal: AVDTP_DISCOVER
 * @parameters: the endpoints
 * @length: their length
 *
 * A sink without an endpoint worth trying is refused.
 */
static void answered_discover(struct AudioSource *source, struct AudioDevice *device, UBYTE message, UBYTE signal,
                              const UBYTE *parameters, ULONG length)
{
    (void)signal;
    if (!setup_wanted(device) || device->state != AUDIO_SOURCE_STATE_IDLE)
    {
        return;
    }
    if (message != AVDTP_ACCEPT || !read_endpoints(device, parameters, length))
    {
        audio_give_up(source, device, AUDIO_SOURCE_NOTICE_FAILED);
        return;
    }
    if (device->candidateCount == 0)
    {
        audio_give_up(source, device, AUDIO_SOURCE_NOTICE_REFUSED);
        return;
    }
    ask_capabilities(source, device);
}

/**
 * answered_capabilities() - The answer to Get Capabilities or Get All Capabilities.
 * @source: the source
 * @device: the device
 * @message: an enum AvdtpMessage
 * @signal: the command's signal identifier
 * @parameters: the service capabilities
 * @length: their length
 *
 * An endpoint whose capabilities give a configuration is configured, when
 * the source's endpoint is still free; otherwise the next one is tried.
 */
static void answered_capabilities(struct AudioSource *source, struct AudioDevice *device, UBYTE message,
                                  UBYTE signal, const UBYTE *parameters, ULONG length)
{
    if (!setup_wanted(device) || device->state != AUDIO_SOURCE_STATE_IDLE)
    {
        return;
    }
    if (message == AVDTP_GENERAL_REJECT && signal == AVDTP_GET_ALL_CAPABILITIES)
    {
        device->fallback = TRUE;
        ask_capabilities(source, device);
        return;
    }
    if (message != AVDTP_ACCEPT ||
        !codec_choose(parameters, length, device->rate, device->ceiling, &device->configuration))
    {
        next_candidate(source, device);
        return;
    }
    if (audio_endpoint_holder(source) != NULL)
    {
        audio_give_up(source, device, AUDIO_SOURCE_NOTICE_BUSY);
        return;
    }
    if (stream_rate(device) != device->rate)
    {
        /* the sink does not offer the platform's rate: no use in setting the stream up anew for it */
        device->renewedFor = device->rate;
    }
    device->remote = device->candidates[device->candidate];
    initiator_configure(source, device);
}

/**
 * collided() - The sink refused Set Configuration because it is configuring too, or is configured.
 * @source: the source
 * @device: the device
 *
 * It is sent again after COLLISION_MS and a part of COLLISION_SPREAD_MS
 * taken from the clock, at most COLLISION_RETRIES times.
 */
static void collided(struct AudioSource *source, struct AudioDevice *device)
{
    if (device->retries >= COLLISION_RETRIES)
    {
        audio_give_up(source, device, AUDIO_SOURCE_NOTICE_FAILED);
        return;
    }
    device->retries++;
    audio_wait_start(source, device, AUDIO_WAIT_RETRY, COLLISION_MS + source->now % COLLISION_SPREAD_MS);
}

/**
 * answered_configure() - The answer to Set Configuration.
 * @source: the source
 * @device: the device
 * @message: an enum AvdtpMessage
 * @signal: AVDTP_SET_CONFIGURATION
 * @parameters: a reject's service category and error code
 * @length: their length
 */
static void answered_configure(struct AudioSource *source, struct AudioDevice *device, UBYTE message, UBYTE signal,
                               const UBYTE *parameters, ULONG length)
{
    (void)signal;
    if (device->state != AUDIO_SOURCE_STATE_IDLE)
    {
        return;
    }
    if (message == AVDTP_ACCEPT)
    {
        device->initiator = TRUE;
        device->mayStart = TRUE;
        device->retries = 0;
        stream_state(source, device, AUDIO_SOURCE_STATE_CONFIGURED);
        return;
    }
    if (!setup_wanted(device))
    {
        return;
    }

    UBYTE error = message == AVDTP_REJECT && length >= sizeof(struct AvdtpRejectNaming) ? parameters[1] : AVDTP_OK;

    if (error == AVDTP_SEP_IN_USE || error == AVDTP_BAD_STATE)
    {
        collided(source, device);
        return;
    }
    next_candidate(source, device);
}

/**
 * answered_open() - The answer to Open: the media channel is opened, or the stream aborted.
 * @source: the source
 * @device: the device
 * @message: an enum AvdtpMessage
 * @signal: AVDTP_OPEN
 * @parameters: a reject's error code
 * @length: its length
 */
static void answered_open(struct AudioSource *source, struct AudioDevice *device, UBYTE message, UBYTE signal,
                          const UBYTE *parameters, ULONG length)
{
    (void)signal;
    (void)parameters;
    (void)length;
    if (device->state != AUDIO_SOURCE_STATE_CONFIGURED)
    {
        return;
    }
    if (message == AVDTP_ACCEPT)
    {
        stream_state(source, device, AUDIO_SOURCE_STATE_OPEN);
        channel_open_media(source, device);
        return;
    }
    if (setup_wanted(device))
    {
        audio_give_up(source, device, AUDIO_SOURCE_NOTICE_FAILED);
    }
    initiator_abort(source, device);
}

/**
 * answered_start() - The answer to Start.
 * @source: the source
 * @device: the device
 * @message: an enum AvdtpMessage
 * @signal: AVDTP_START
 * @parameters: a reject's endpoint and error code
 * @length: their length
 *
 * A refusal of a stream that is still open fails the platform's play,
 * which turns into a pause: the stream stays open, and is not started
 * again until the platform asks.
 */
static void answered_start(struct AudioSource *source, struct AudioDevice *device, UBYTE message, UBYTE signal,
                           const UBYTE *parameters, ULONG length)
{
    (void)signal;
    (void)parameters;
    (void)length;
    if (device->state != AUDIO_SOURCE_STATE_OPEN)
    {
        return;
    }
    if (message == AVDTP_ACCEPT)
    {
        stream_state(source, device, AUDIO_SOURCE_STATE_STREAMING);
        return;
    }
    if (device->wanted == AUDIO_WANT_PLAY)
    {
        device->wanted = AUDIO_WANT_PAUSE;
        audio_notify(source, device, AUDIO_SOURCE_NOTICE_FAILED);
    }
}

/**
 * answered_suspend() - The answer to Suspend.
 * @source: the source
 * @device: the device
 * @message: an enum AvdtpMessage
 * @signal: AVDTP_SUSPEND
 * @parameters: a reject's endpoint and error code
 * @length: their length
 *
 * A refusal of a stream that still streams fails the platform's pause:
 * the stream streams on, and is not suspended again until the platform asks.
 */
static void answered_suspend(struct AudioSource *source, struct AudioDevice *device, UBYTE message, UBYTE signal,
                             const UBYTE *parameters, ULONG length)
{
    (void)signal;
    (void)parameters;
    (void)length;
    if (device->state != AUDIO_SOURCE_STATE_STREAMING)
    {
        return;
    }
    if (message == AVDTP_ACCEPT)
    {
        stream_state(source, device, AUDIO_SOURCE_STATE_OPEN);
        return;
    }
    if (device->wanted == AUDIO_WANT_PAUSE)
    {
        device->wanted = AUDIO_WANT_NONE;
        audio_notify(source, device, AUDIO_SOURCE_NOTICE_FAILED);
    }
}

/**
 * answered_close() - The answer to Close: the source closes the media channel (6.13), or aborts.
 * @source: the source
 * @device: the device
 * @message: an enum AvdtpMessage
 * @signal: AVDTP_CLOSE
 * @parameters: a reject's error code
 * @length: its length
 *
 * A Close the sink sent meanwhile has the stream closing already: it is
 * closed whatever the answer.
 */
static void answered_close(struct AudioSource *source, struct AudioDevice *device, UBYTE message, UBYTE signal,
                           const UBYTE *parameters, ULONG length)
{
    (void)signal;
    (void)parameters;
    (void)length;
    if (message == AVDTP_ACCEPT || device->state == AUDIO_SOURCE_STATE_CLOSING)
    {
        channel_close_media(source, device);
        stream_state(source, device, AUDIO_SOURCE_STATE_IDLE);
        return;
    }
    if (stream_live(device->state))
    {
        initiator_abort(source, device);
    }
}

/**
 * answered_abort() - The answer to Abort: the source closes the media channel; the stream is idle.
 * @source: the source
 * @device: the device
 * @message: an enum AvdtpMessage
 * @signal: AVDTP_ABORT
 * @parameters: none
 * @length: 0
 */
static void answered_abort(struct AudioSource *source, struct AudioDevice *device, UBYTE message, UBYTE signal,
                           const UBYTE *parameters, ULONG length)
{
    (void)message;
    (void)signal;
    (void)parameters;
    (void)length;
    channel_close_media(source, device);
    stream_state(source, device, AUDIO_SOURCE_STATE_IDLE);
}

/* What takes the answer to each command the source sends, by its signal identifier. */
static void (*const answers[AVDTP_SIGNAL_LAST + 1])(struct AudioSource *source, struct AudioDevice *device,
                                                    UBYTE message, UBYTE signal, const UBYTE *parameters,
                                                    ULONG length) = {
    [AVDTP_DISCOVER] = answered_discover,
    [AVDTP_GET_CAPABILITIES] = answered_capabilities,
    [AVDTP_SET_CONFIGURATION] = answered_configure,
    [AVDTP_OPEN] = answered_open,
    [AVDTP_START] = answered_start,
    [AVDTP_CLOSE] = answered_close,
    [AVDTP_SUSPEND] = answered_suspend,
    [AVDTP_ABORT] = answered_abort,
    [AVDTP_GET_ALL_CAPABILITIES] = answered_capabilities,
};

/**
 * initiator_answer() - An answer came from the sink: take it if it is the one waited for.
 * @source: the source
 * @device: the device
 * @label: its transaction label
 * @message: AVDTP_ACCEPT, AVDTP_REJECT or AVDTP_GENERAL_REJECT
 * @signal: its signal identifier
 * @parameters: its parameters
 * @length: their length
 */
void initiator_answer(struct AudioSource *source, struct AudioDevice *device, UBYTE label, UBYTE message,
                      UBYTE signal, const UBYTE *parameters, ULONG length)
{
    if (device->pending == 0 || label != device->label || signal != device->pending || signal > AVDTP_SIGNAL_LAST ||
        answers[signal] == NULL)
    {
        return;
    }
    device->pending = 0;
    answers[signal](source, device, message, signal, parameters, length);
    stream_advance(source, device);
}

/**
 * initiator_timeout() - The answer to the source's command did not come in time.
 * @source: the source
 * @device: the device
 *
 * After Discover, Get (All) Capabilities or Abort the sink is taken as
 * lost: its channels are closed. After a command of the stream's, the
 * stream is aborted; a platform's play whose set-up it was fails.
 */
void initiator_timeout(struct AudioSource *source, struct AudioDevice *device)
{
    UBYTE signal = device->pending;

    device->pending = 0;
    switch (signal)
    {
    case AVDTP_SET_CONFIGURATION:
    case AVDTP_OPEN:
    case AVDTP_START:
        if (setup_wanted(device))
        {
            audio_give_up(source, device, AUDIO_SOURCE_NOTICE_FAILED);
        }
        initiator_abort(source, device);
        break;
    case AVDTP_SUSPEND:
    case AVDTP_CLOSE:
        initiator_abort(source, device);
        break;
    default:
        channel_end(source, device, TRUE);
        break;
    }
}
