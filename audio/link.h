/* SPDX-License-Identifier: MPL-2.0 */
/*
 * link.h - what passes between the AHI driver (harald.audio) and the audio
 * service (HaraldAudio): messages to the service's public port.
 *
 * The driver mixes and keeps time; the service owns the connection to the
 * sink and the encoder. The driver finds the port under Forbid() each time
 * it sends, so the service may come and go; without it the driver plays
 * into nothing and the players keep their timing. The driver says nothing
 * of volume: AHI's output volume is a preference it applies anew whenever
 * a player starts, which would set a pair of headphones to "full" each
 * time. The sink's volume is the sink's, the service's and its user's. The service replies
 * every message at once, after it has taken what the message holds, and
 * replies all of them before it removes its port.
 *
 * Programs ask the service too. What the service knows of the sink is one
 * struct AudioLinkStatus: what the device can do (its sound, its volume,
 * its buttons, its battery), and how each stands. A program reads it once
 * (AUDIO_LINK_STATUS), or subscribes and is sent a struct AudioLinkEvent
 * on a port of its own whenever something it named changes:
 *
 * - An event is the service's message: reply it, soon. The service keeps
 *   AUDIO_LINK_EVENTS_HELD of them a subscriber. While a program holds
 *   them all, changes are kept back and told as one event with the latest
 *   status once a message is back; buttons are kept in their order, the
 *   last AUDIO_LINK_BUTTONS_HELD of them. The sound never waits for a
 *   subscriber.
 * - A program unsubscribes before it deletes its port: after the answer
 *   to AUDIO_LINK_UNSUBSCRIBE nothing more is sent, and it replies what
 *   is left on its port. exec cannot tell the service that a port is
 *   gone: a program that ends without unsubscribing leaves the service
 *   writing to freed memory.
 * - The service says AUDIO_LINK_EVENT_CLOSING to every subscriber when it
 *   ends, and waits a moment for its messages. After that event the
 *   subscription is over; the program need not unsubscribe.
 *
 * audio_control(), audio_request(), audio_subscribe() and
 * audio_unsubscribe() (audio/control.c) are the program's side.
 */

#ifndef HARALD_AUDIO_LINK_H
#define HARALD_AUDIO_LINK_H

#include <exec/ports.h>
#include <exec/types.h>

#define AUDIO_LINK_PORT "harald.audio"   /* the service's public port */
#define AUDIO_LINK_CHANNELS 2u           /* samples are left and right, interleaved */

/* What a message says. */
enum AudioLinkKind : UBYTE
{
    AUDIO_LINK_START,   /* playback starts: rate is valid */
    AUDIO_LINK_SAMPLES, /* sound: samples, frames and rate are valid */
    AUDIO_LINK_STOP,    /* playback has stopped */
    AUDIO_LINK_CONTROL, /* a program asks about the sink or changes it: the message is a struct AudioLinkControl */
    AUDIO_LINK_REQUEST, /* a program asks for the status or for events: the message is a struct AudioLinkRequest */
    AUDIO_LINK_EVENT,   /* the service to a subscriber: the message is a struct AudioLinkEvent */
};

/* A message of the driver to the service. */
struct AudioLinkMessage
{
    struct Message message; /* exec's; replied to the driver's port */
    UBYTE          kind;    /* enum AudioLinkKind */
    UBYTE          pad;     /* 0 */
    UWORD          dropped; /* blocks the driver could not hand over since the last message */
    ULONG          rate;    /* sample frames a second: 44100 or 48000 */
    ULONG          frames;  /* sample frames in samples */
    const WORD    *samples; /* signed 16-bit, left then right; the driver's until the reply */
};

#define AUDIO_LINK_ADDRESS_SIZE 6u /* a device address, most significant octet first */
#define AUDIO_LINK_VOLUME_MAX 127u /* the loudest volume of a sink */

/* What a program wants of the service. Every action answers with the state afterwards. */
enum AudioLinkAction : UBYTE
{
    AUDIO_LINK_QUERY,      /* nothing: say how things stand */
    AUDIO_LINK_SET_VOLUME, /* set the sink's volume to volume */
    AUDIO_LINK_SET_SINK,   /* play to the paired device with the address sink, from now on */
};

/* What the service answers, as flags. */
enum AudioLinkFlag : UBYTE
{
    AUDIO_LINK_HAS_SINK = 1u << 0, /* sink is valid: there is a device the sound goes to */
    AUDIO_LINK_STREAMING = 1u << 1, /* sound goes out to it now */
    AUDIO_LINK_VOLUME_KNOWN = 1u << 2, /* volume is valid */
};

/* A message of a program to the service (audio_control(), audio/control.c). */
struct AudioLinkControl
{
    struct Message message;                     /* exec's; replied to the program's port */
    UBYTE          kind;                        /* AUDIO_LINK_CONTROL */
    UBYTE          action;                      /* enum AudioLinkAction */
    UBYTE          volume;                      /* to set, and as answered: 0 to AUDIO_LINK_VOLUME_MAX */
    UBYTE          flags;                       /* as answered: enum AudioLinkFlag */
    UBYTE          sink[AUDIO_LINK_ADDRESS_SIZE]; /* to set, and as answered: the sink's address */
};

#define AUDIO_LINK_EVENTS_HELD 4u   /* event messages the service keeps a subscriber */
#define AUDIO_LINK_BUTTONS_HELD 8u  /* buttons kept for a subscriber that holds every message */
#define AUDIO_LINK_SUBSCRIBERS 4u   /* programs subscribed at once */
#define AUDIO_LINK_BATTERY_MAX 100u /* a full battery, in percent */
#define AUDIO_LINK_NAME_SIZE 32u    /* the sink's name as the status gives it, with its NUL */

/* What the service can do with the sink: AudioLinkStatus.capabilities. */
enum AudioLinkCapability : UBYTE
{
    AUDIO_LINK_CAN_SOUND = 1u << 0,   /* it is sent the sound */
    AUDIO_LINK_CAN_VOLUME = 1u << 1,  /* its own volume can be set and is told; without it the sound is scaled here */
    AUDIO_LINK_CAN_BUTTONS = 1u << 2, /* its remote control channel is open: its buttons arrive */
    AUDIO_LINK_CAN_BATTERY = 1u << 3, /* it has the Hands-Free service, which the battery level is read through */
};

/* How the sink stands: AudioLinkStatus.state. */
enum AudioLinkState : UBYTE
{
    AUDIO_LINK_IS_SINK = 1u << 0,       /* there is a sink: address and the rest are valid */
    AUDIO_LINK_IS_CONNECTED = 1u << 1,  /* it is connected */
    AUDIO_LINK_IS_STREAMING = 1u << 2,  /* sound goes out to it now */
    AUDIO_LINK_HAS_VOLUME = 1u << 3,    /* volume is valid */
    AUDIO_LINK_HAS_BATTERY = 1u << 4,   /* battery, batterySource and batteryAge are valid */
    AUDIO_LINK_HAS_CODEC = 1u << 5,     /* rate to bitpool are valid: a stream is set up */
    AUDIO_LINK_BATTERY_READING = 1u << 6, /* the battery level is being read now: the device's buttons may be dead meanwhile */
};

/* Who told the battery level: AudioLinkStatus.batterySource. */
enum AudioLinkBatterySource : UBYTE
{
    AUDIO_LINK_BATTERY_NONE,      /* nobody yet */
    AUDIO_LINK_BATTERY_INDICATOR, /* the Hands-Free profile's battery indicator, in percent */
    AUDIO_LINK_BATTERY_VENDOR,    /* Apple's accessory report, in ten steps */
};

/* What the service knows of the sink. */
struct AudioLinkStatus
{
    UBYTE address[AUDIO_LINK_ADDRESS_SIZE]; /* the sink's address */
    UBYTE capabilities;  /* enum AudioLinkCapability */
    UBYTE state;         /* enum AudioLinkState */
    UBYTE volume;        /* 0 to AUDIO_LINK_VOLUME_MAX */
    UBYTE battery;       /* 0 to AUDIO_LINK_BATTERY_MAX */
    UBYTE batterySource; /* enum AudioLinkBatterySource */
    UBYTE signal;        /* how well it is received: an enum HaraldSignal (libraries/harald.h) */
    UBYTE button;        /* its last button: an AV/C operation (AVRCP 1.6.2, 24.2), 0 for none yet */
    UBYTE mode;          /* the stream: an enum SbcMode (audio/sbc.h) */
    UBYTE blocks;        /* the stream: blocks a frame */
    UBYTE subbands;      /* the stream: subbands */
    UBYTE allocation;    /* the stream: an enum SbcAllocation */
    UBYTE bitpool;       /* the stream: the bitpool */
    ULONG rate;          /* the stream: sample frames a second */
    ULONG buttonCount;   /* its buttons pressed since the service started */
    ULONG batteryAge;    /* seconds since the battery level was told */
    char  name[AUDIO_LINK_NAME_SIZE]; /* its name in UTF-8, cut to fit at a character's end; "" while unknown */
};

/* What a subscriber is told of, as a mask: AudioLinkRequest.events and AudioLinkEvent.events. */
enum AudioLinkEventKind : ULONG
{
    AUDIO_LINK_EVENT_SINK = 1u << 0,    /* another sink, or the sink connected or went: address, capabilities, state */
    AUDIO_LINK_EVENT_STREAM = 1u << 1,  /* sound started or stopped, or the stream was set up anew */
    AUDIO_LINK_EVENT_VOLUME = 1u << 2,  /* the volume changed */
    AUDIO_LINK_EVENT_BUTTON = 1u << 3,  /* a button went down or up: button and down of the event; one event each */
    AUDIO_LINK_EVENT_BATTERY = 1u << 4, /* the battery level was told, or its reading began or ended */
    AUDIO_LINK_EVENT_SIGNAL = 1u << 5,  /* the signal level changed */
    AUDIO_LINK_EVENT_CLOSING = 1u << 6, /* the service ends: the subscription is over; told whatever was asked for */
    AUDIO_LINK_EVENT_ALL = 0x3Fu,       /* everything a program can ask for */
};

/* What a program asks with a struct AudioLinkRequest. */
enum AudioLinkAsk : UBYTE
{
    AUDIO_LINK_STATUS,       /* say how the sink stands */
    AUDIO_LINK_SUBSCRIBE,    /* send port the events named from now on; again to change what is named */
    AUDIO_LINK_UNSUBSCRIBE,  /* send port nothing more */
    AUDIO_LINK_READ_BATTERY, /* read the battery level now instead of when it is next due */
};

/* What the service answers to a request. */
enum AudioLinkResult : UBYTE
{
    AUDIO_LINK_DONE,    /* done; status is how the sink stands */
    AUDIO_LINK_FULL,    /* AUDIO_LINK_SUBSCRIBERS programs are subscribed already */
    AUDIO_LINK_UNKNOWN, /* the service does not know the request, or the port is not subscribed */
};

/* A request of a program to the service (audio_request(), audio/control.c). Every one answers with the status. */
struct AudioLinkRequest
{
    struct Message  message; /* exec's; replied to the program's port */
    UBYTE           kind;    /* AUDIO_LINK_REQUEST */
    UBYTE           ask;     /* enum AudioLinkAsk */
    UBYTE           result;  /* as answered: enum AudioLinkResult */
    UBYTE           pad;     /* 0 */
    ULONG           events;  /* AUDIO_LINK_SUBSCRIBE: the events wanted, a mask of enum AudioLinkEventKind */
    struct MsgPort *port;    /* AUDIO_LINK_SUBSCRIBE, AUDIO_LINK_UNSUBSCRIBE: the program's port for events */
    struct AudioLinkStatus status; /* as answered */
};

/* An event: the service's message on a subscriber's port. Reply it. */
struct AudioLinkEvent
{
    struct Message message; /* exec's; replied to the service */
    UBYTE          kind;    /* AUDIO_LINK_EVENT */
    UBYTE          button;  /* AUDIO_LINK_EVENT_BUTTON: the AV/C operation */
    UBYTE          down;    /* AUDIO_LINK_EVENT_BUTTON: it went down; 0 when it went up */
    UBYTE          pad;     /* 0 */
    ULONG          events;  /* what changed: a mask of enum AudioLinkEventKind */
    struct AudioLinkStatus status; /* how the sink stands now */
};

BOOL audio_control(struct AudioLinkControl *control);
BOOL audio_request(struct AudioLinkRequest *request);
BOOL audio_subscribe(struct MsgPort *port, ULONG events, struct AudioLinkStatus *status);
void audio_unsubscribe(struct MsgPort *port);

#endif /* HARALD_AUDIO_LINK_H */
