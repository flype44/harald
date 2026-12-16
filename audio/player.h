/* SPDX-License-Identifier: MPL-2.0 */
/*
 * player.h - from sound to media packets: the encoder's input, the packets
 * and the queue they wait in.
 *
 * The player takes 16-bit stereo sound as it comes, cuts it into SBC
 * frames (audio/sbc.h), puts as many frames into a media packet as the
 * stream's MTU carries (audio/source.h) and hands the packets to its
 * platform's send function. Packets the channel has no room for wait in
 * a bounded queue; when that is full the oldest is dropped and counted,
 * so the sound that goes out is never older than the queue is long.
 * Portable: no operating-system calls, no allocation; one context.
 */

#ifndef HARALD_AUDIO_PLAYER_H
#define HARALD_AUDIO_PLAYER_H

#include <exec/types.h>

#include "audio/sbc.h"
#include "audio/source.h"

#define PLAYER_QUEUE 12u          /* packets that can wait: about 170 ms of sound at the usual five frames a packet */
#define PLAYER_PACKET_MAX 1024u   /* the longest packet made, in octets; a longer MTU is not used up */
#define PLAYER_CHANNELS 2u        /* the sound is left and right, interleaved */
#define PLAYER_GAIN_FULL 0x10000u /* the gain that leaves the sound as it is */

/* What the platform's send function says. */
enum PlayerSend : UBYTE
{
    PLAYER_SEND_DONE,   /* handed on */
    PLAYER_SEND_FULL,   /* no room now: player_writable() follows */
    PLAYER_SEND_FAILED, /* refused for good: the packet is lost */
};

/* Send one media packet on the stream's channel (HaraldSend()). Returns an enum PlayerSend. */
typedef UBYTE (*PlayerSendFunction)(APTR context, ULONG channel, const UBYTE *data, ULONG length);

/* A media packet that waits, or is being filled. */
struct PlayerPacket
{
    UWORD length;                  /* its length in octets */
    UBYTE data[PLAYER_PACKET_MAX]; /* the packet */
};

/* A player. */
struct Player
{
    PlayerSendFunction  send;      /* the platform's send function */
    APTR                context;   /* what it is called with */
    struct SbcEncoder   encoder;   /* the encoder of the stream */
    ULONG               channel;   /* the stream's media channel */
    ULONG               rate;      /* the stream's sampling frequency in Hz */
    ULONG               timestamp; /* the sample frames encoded before the packet being filled */
    ULONG               sent;      /* packets handed on since player_start() */
    ULONG               dropped;   /* packets dropped since player_start(): the queue was full, or the send failed */
    UWORD               sequence;  /* the next packet's sequence number */
    UWORD               frameSize; /* octets of an SBC frame */
    UWORD               frameSamples; /* sample frames an SBC frame takes */
    UWORD               carried;   /* sample frames in carry, waiting for a whole SBC frame */
    UBYTE               perPacket; /* SBC frames a packet holds */
    UBYTE               filled;    /* SBC frames in the packet being filled */
    UBYTE               head;      /* the queue's oldest packet */
    UBYTE               count;     /* packets that wait */
    BOOL                active;    /* a stream is set: sound is taken */
    BOOL                blocked;   /* the channel had no room: nothing is sent until player_writable() */
    BOOL                mono;      /* the stream is mono: left and right are mixed */
    WORD                carry[SBC_BLOCKS_MAX * SBC_SUBBANDS_MAX * PLAYER_CHANNELS]; /* the sound of the next SBC frame */
    struct PlayerPacket queue[PLAYER_QUEUE]; /* the packets; the one being filled is behind the waiting ones */
};

void player_init(struct Player *player, PlayerSendFunction send, APTR context);
BOOL player_start(struct Player *player, const struct AudioSourceStream *stream);
void player_stop(struct Player *player);
void player_samples(struct Player *player, const WORD *samples, ULONG frames, ULONG gain);
void player_writable(struct Player *player);

#endif /* HARALD_AUDIO_PLAYER_H */
