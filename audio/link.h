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

BOOL audio_control(struct AudioLinkControl *control);

#endif /* HARALD_AUDIO_LINK_H */
