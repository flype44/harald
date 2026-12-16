/* SPDX-License-Identifier: MPL-2.0 */
/*
 * player.c - from sound to media packets (audio/player.h).
 */

#include "audio/player.h"

#define GAIN_SHIFT 16u /* a gain is a fraction of PLAYER_GAIN_FULL: 16 fraction bits */

/**
 * player_init() - Make a player that has no stream; its packets' sequence numbers start at 0.
 * @player: the player's memory
 * @send: the platform's send function
 * @context: what it is called with
 */
void player_init(struct Player *player, PlayerSendFunction send, APTR context)
{
    player->send = send;
    player->context = context;
    player->sequence = 0;
    player_stop(player);
}

/**
 * player_frequency() - The encoder's code for a sampling frequency.
 * @rate: the frequency in Hz: 44100 or 48000
 *
 * Return: an enum SbcFrequency.
 */
static enum SbcFrequency player_frequency(ULONG rate)
{
    return rate == AUDIO_SOURCE_RATE_48000 ? SBC_FREQUENCY_48000 : SBC_FREQUENCY_44100;
}

/**
 * player_start() - Set the player up for a stream that streams.
 * @player: the player
 * @stream: the stream: its channel, MTU and SBC configuration
 *
 * What waited for another stream is dropped. The stream's mode and
 * allocation method are the SBC frame header's codes, as the encoder's are.
 *
 * Return: FALSE for a configuration the encoder does not take, or whose frame fits no packet.
 */
BOOL player_start(struct Player *player, const struct AudioSourceStream *stream)
{
    const struct SbcConfig config = {
        .frequency = player_frequency(stream->rate),
        .blocks = stream->blocks,
        .subbands = stream->subbands,
        .mode = (enum SbcMode)stream->mode,
        .allocation = (enum SbcAllocation)stream->allocation,
        .bitpool = stream->bitpool,
    };
    ULONG mtu = stream->mtu < PLAYER_PACKET_MAX ? stream->mtu : PLAYER_PACKET_MAX;

    player_stop(player);
    if (!sbc_encoder_init(&player->encoder, &config))
    {
        return FALSE;
    }
    player->frameSize = (UWORD)sbc_frame_size(&config);
    player->frameSamples = (UWORD)sbc_frame_samples(&config);
    player->perPacket = (UBYTE)audio_source_frames(mtu, player->frameSize);
    player->channel = stream->channel;
    player->rate = stream->rate;
    player->mono = (BOOL)(stream->mode == AUDIO_SOURCE_MONO);
    player->timestamp = 0;
    player->sent = 0;
    player->dropped = 0;
    player->active = (BOOL)(player->perPacket != 0);

    return player->active;
}

/**
 * player_stop() - The stream no longer streams: take no more sound, and drop what waits.
 * @player: the player
 */
void player_stop(struct Player *player)
{
    player->active = FALSE;
    player->count = 0;
    player->head = 0;
    player->filled = 0;
    player->carried = 0;
    player->blocked = FALSE;
}

/**
 * player_flush() - Hand on the packets that wait, as far as the channel has room.
 * @player: the player
 *
 * A packet the platform refuses for good is lost. A channel without room
 * is not tried again until the platform says it has some.
 */
static void player_flush(struct Player *player)
{
    while (player->count > 0)
    {
        const struct PlayerPacket *packet = &player->queue[player->head];
        UBYTE result = player->send(player->context, player->channel, packet->data, packet->length);

        if (result == PLAYER_SEND_FULL)
        {
            player->blocked = TRUE;
            return;
        }
        player->head = (UBYTE)((player->head + 1) % PLAYER_QUEUE);
        player->count--;
        if (result == PLAYER_SEND_DONE)
        {
            player->sent++;
        }
        else
        {
            player->dropped++;
        }
    }
}

/**
 * player_writable() - The channel has room again: hand on the packets that wait.
 * @player: the player
 */
void player_writable(struct Player *player)
{
    player->blocked = FALSE;
    player_flush(player);
}

/**
 * player_packet() - The packet being filled: the place behind the packets that wait.
 * @player: the player
 *
 * With every place taken by a packet that waits, the oldest is dropped.
 *
 * Return: the packet.
 */
static struct PlayerPacket *player_packet(struct Player *player)
{
    if (player->count == PLAYER_QUEUE)
    {
        player->head = (UBYTE)((player->head + 1) % PLAYER_QUEUE);
        player->count--;
        player->dropped++;
    }

    return &player->queue[(player->head + player->count) % PLAYER_QUEUE];
}

/**
 * player_frame() - Encode the carried sound, one SBC frame, into the packet being filled.
 * @player: the player, a whole frame's sound carried
 *
 * A mono stream gets the mean of left and right. A packet that has its
 * frames gets its header and joins those that wait, and what the channel
 * has room for goes out at once: sound of any length is taken without
 * the queue filling behind an open channel.
 */
static void player_frame(struct Player *player)
{
    struct PlayerPacket *packet = player_packet(player);

    if (player->mono)
    {
        for (ULONG frame = 0; frame < player->frameSamples; frame++)
        {
            player->carry[frame] = (WORD)((player->carry[frame * PLAYER_CHANNELS] +
                                           player->carry[frame * PLAYER_CHANNELS + 1]) / 2);
        }
    }
    (void)sbc_encode(&player->encoder, player->carry,
                     packet->data + AUDIO_SOURCE_MEDIA_HEADER + player->filled * player->frameSize);
    player->filled++;
    player->carried = 0;
    if (player->filled < player->perPacket)
    {
        return;
    }
    (void)audio_source_media_header(packet->data, AUDIO_SOURCE_MEDIA_HEADER, player->sequence, player->timestamp,
                                    player->filled);
    packet->length = (UWORD)(AUDIO_SOURCE_MEDIA_HEADER + player->filled * player->frameSize);
    player->sequence++;
    player->timestamp += (ULONG)player->filled * player->frameSamples;
    player->filled = 0;
    player->count++;
    if (!player->blocked)
    {
        player_flush(player);
    }
}

/**
 * player_samples() - Take sound: encode what makes whole SBC frames, send what makes whole packets.
 * @player: the player
 * @samples: the sound: 16-bit, left then right
 * @frames: its sample frames
 * @gain: what to multiply the sound with, a fraction of PLAYER_GAIN_FULL
 *
 * Without a stream the sound is dropped.
 */
void player_samples(struct Player *player, const WORD *samples, ULONG frames, ULONG gain)
{
    if (!player->active)
    {
        return;
    }
    for (ULONG frame = 0; frame < frames; frame++)
    {
        WORD *carried = &player->carry[player->carried * PLAYER_CHANNELS];

        if (gain >= PLAYER_GAIN_FULL)
        {
            carried[0] = samples[0];
            carried[1] = samples[1];
        }
        else
        {
            carried[0] = (WORD)((samples[0] * (LONG)gain) >> GAIN_SHIFT);
            carried[1] = (WORD)((samples[1] * (LONG)gain) >> GAIN_SHIFT);
        }
        samples += PLAYER_CHANNELS;
        if (++player->carried == player->frameSamples)
        {
            player_frame(player);
        }
    }
}
