/* SPDX-License-Identifier: MPL-2.0 */
/*
 * media.c - the media packet as the source sends it (AVDTP 7.2.1, A2DP
 * 4.3.3 and 4.3.4): RTP's fixed header as AVDTP profiles it, then SBC's
 * payload header, then whole SBC frames (format (a) of A2DP Figure 4.2).
 *
 * The header has version 2, no padding, no extension, no CSRC, marker 0,
 * a dynamic payload type, and the constant SSRC AUDIO_SOURCE_SSRC (one
 * source per media channel: nothing else needs telling apart). The
 * timestamp counts samples at the stream's rate and is the first frame's;
 * the sequence number is one more each packet. Both are the platform's.
 */

#include "audio/source_private.h"

_Static_assert(sizeof(struct AvdtpMediaHeader) == AUDIO_SOURCE_MEDIA_HEADER, "AUDIO_SOURCE_MEDIA_HEADER");

/**
 * audio_source_media_header() - Write a media packet's headers.
 * @buffer: where they go
 * @capacity: its room, at least AUDIO_SOURCE_MEDIA_HEADER
 * @sequence: the packet's sequence number
 * @timestamp: the sampling instant of its first frame's first sample, in samples
 * @frames: the whole SBC frames that follow, 1 to AUDIO_SOURCE_FRAMES_MAX
 *
 * Return: AUDIO_SOURCE_MEDIA_HEADER, or 0 when the room or the number of frames is wrong.
 */
ULONG audio_source_media_header(UBYTE *buffer, ULONG capacity, UWORD sequence, ULONG timestamp, UBYTE frames)
{
    struct AvdtpMediaHeader header;

    if (buffer == NULL || capacity < sizeof(header) || frames == 0 || frames > AUDIO_SOURCE_FRAMES_MAX)
    {
        return 0;
    }
    header.flags = AVDTP_RTP_VERSION;
    header.type = AUDIO_SOURCE_PAYLOAD_TYPE;
    header.sequence = be16(sequence);
    header.timestamp = be32(timestamp);
    header.source = be32(AUDIO_SOURCE_SSRC);
    header.frames = (UBYTE)(frames & A2DP_FRAMES_MASK);
    audio_copy(buffer, (const UBYTE *)&header, sizeof(header));

    return sizeof(header);
}

/**
 * audio_source_frames() - How many whole SBC frames fit one media packet.
 * @mtu: the media channel's MTU, as struct AudioSourceStream gives it
 * @frameLength: one frame's length in octets
 *
 * Return: the frames, at most AUDIO_SOURCE_FRAMES_MAX; 0 when not even one fits.
 */
ULONG audio_source_frames(ULONG mtu, ULONG frameLength)
{
    if (frameLength == 0 || mtu <= AUDIO_SOURCE_MEDIA_HEADER)
    {
        return 0;
    }

    ULONG frames = (mtu - AUDIO_SOURCE_MEDIA_HEADER) / frameLength;

    return frames < AUDIO_SOURCE_FRAMES_MAX ? frames : AUDIO_SOURCE_FRAMES_MAX;
}
