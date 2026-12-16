/* SPDX-License-Identifier: MPL-2.0 */
/*
 * sbc.h - the SBC audio encoder: A2DP 1.4.1 Appendix B (the codec), section 4.3 (its settings).
 *
 * Portable: no operating-system calls, no allocation, no floating point, no writable global data.
 * The caller keeps a struct SbcEncoder (about 2 KB, so not on a small task stack), hands it the
 * PCM of one frame at a time and the room for the frame, and gets every octet of the frame:
 * header, CRC, joint stereo flags, scale factors, quantised samples and padding. Frames of one
 * configuration all have the size of B.9's formula, padding included.
 *
 * Arithmetic: 32-bit fixed point, with no 64-bit product anywhere, since the analysis runs for
 * every input sample (about 18 multiplications a sample with 8 subbands). The precision follows
 * from the input: 16-bit samples, so the analysis aims to add less error than their own rounding
 * (0.29 of a sample step, rms).
 * - The window (Figure 8.5, Tables 8.23 and 8.24) multiplies 16-bit samples by the prototype
 *   rounded to 16 bits: scaled by 2^16 for 4 subbands and 2^17 for 8, so its largest coefficient
 *   fills the 16 bits in both. A partial sum of five products stays below 2^30 for any input.
 * - The matrixing folds the cosine matrix's symmetries (cos((i + 1/2)(k - M/2) pi / M) is even
 *   about k = M/2 and odd about k = 5M/2) into an M x M matrix rounded to 2^13; its inputs are
 *   rounded to a quarter of a sample step first. Every partial sum of a subband sample then stays
 *   below 2^31: the largest any input can give is 52402 sample steps (8 subbands; 51760 with 4),
 *   times 2^15.
 * - A subband sample carries 15 fraction bits, its scale factor's comparison and the quantiser
 *   (B.7.5, exact: no product is formed) work on that.
 * Against a floating-point analysis the error is 0.3 of a sample step rms at full scale (-85 dB
 * relative; about 1 step at worst) and 0.15 for quiet signals: below the input's own rounding, and
 * 20 dB below the error of the filter bank's reconstruction itself (about -64 dB). Round trips match
 * a floating-point encoder's to within 0.1 dB for noise. Where a subband's largest sample lies within
 * about a step of a power of two, the scale factor may come out one higher than exact arithmetic
 * gives: a near-silent subband beside a loud tone can then take bits from the tone (up to 3.5 dB of
 * the tone's SNR in the tests, which stays above 60 dB).
 *
 * The per-sample work is straight-line code (the loops over taps and subbands are unrolled), as a
 * JIT that ends its translation at every call and every taken forward branch wants.
 */

#ifndef HARALD_AUDIO_SBC_H
#define HARALD_AUDIO_SBC_H

#include <exec/types.h>

#define SBC_SUBBANDS_MAX 8u        /* subbands of a frame at most */
#define SBC_BLOCKS_MAX 16u         /* blocks of a frame at most */
#define SBC_CHANNELS_MAX 2u        /* channels of a frame at most */
#define SBC_FRAME_SIZE_MAX 524u    /* octets of the largest frame: dual channel, 8 subbands, 16 blocks, bitpool 128 */
#define SBC_BITPOOL_MIN 2u         /* the smallest bitpool A2DP allows (4.3.2.6) */
#define SBC_BITPOOL_MAX 250u       /* the largest bitpool A2DP allows (4.3.2.6) */
#define SBC_HISTORY_BLOCKS 9u      /* blocks of input before a frame that its first block's window still sees */
#define SBC_HISTORY_MAX ((SBC_HISTORY_BLOCKS + SBC_BLOCKS_MAX) * SBC_SUBBANDS_MAX) /* samples of a channel's input */

/* The sampling frequency; the values are the frame header's codes (Table 8.16). */
enum SbcFrequency : UBYTE
{
    SBC_FREQUENCY_16000, /* 16 kHz */
    SBC_FREQUENCY_32000, /* 32 kHz */
    SBC_FREQUENCY_44100, /* 44.1 kHz */
    SBC_FREQUENCY_48000, /* 48 kHz */
};

/* How the channels are coded; the values are the frame header's codes (Table 8.18). */
enum SbcMode : UBYTE
{
    SBC_MODE_MONO,         /* one channel */
    SBC_MODE_DUAL_CHANNEL, /* two channels, each with a bitpool of its own */
    SBC_MODE_STEREO,       /* two channels sharing one bitpool */
    SBC_MODE_JOINT_STEREO, /* stereo, with sum and difference in the subbands where that saves bits */
};

/* How the bits are allocated; the values are the frame header's codes (Table 8.19). */
enum SbcAllocation : UBYTE
{
    SBC_ALLOCATION_LOUDNESS, /* by the scale factors weighted by the loudness offsets (Tables 8.21, 8.22) */
    SBC_ALLOCATION_SNR,      /* by the scale factors alone */
};

/* What the frames are made with: the settings A2DP negotiates (section 4.3.2). */
struct SbcConfig
{
    enum SbcFrequency frequency;   /* the sampling frequency */
    UBYTE blocks;                  /* blocks a frame: 4, 8, 12 or 16 */
    UBYTE subbands;                /* subbands: 4 or 8 */
    enum SbcMode mode;             /* how the channels are coded */
    enum SbcAllocation allocation; /* how the bits are allocated */
    UBYTE bitpool;                 /* bits a block may spend on samples: SBC_BITPOOL_MIN to SBC_BITPOOL_MAX, at most
                                      16 a subband per channel (mono, dual channel) or 32 a subband (stereo) */
};

/* An encoder: its configuration, each channel's recent input, and the frame being made. */
struct SbcEncoder
{
    struct SbcConfig config; /* what the frames are made with */
    UWORD frameSize;         /* octets of every frame; 0 while the encoder has no valid configuration */
    UBYTE channels;          /* 1 or 2 */
    UBYTE header;            /* the header's second octet: frequency, blocks, mode, allocation, subbands */
    const WORD *window;      /* the prototype filter for the subband count, scaled; read through a pointer, its
                                values stay in memory operands rather than becoming long multiply sequences */
    const LONG *matrix;      /* the folded matrix for the subband count, likewise */
    WORD history[SBC_CHANNELS_MAX][SBC_HISTORY_MAX];                  /* each channel's input, oldest first: the
                                                                         SBC_HISTORY_BLOCKS blocks before the frame,
                                                                         then the frame's */
    LONG samples[SBC_BLOCKS_MAX][SBC_CHANNELS_MAX][SBC_SUBBANDS_MAX]; /* the frame's subband samples, in sample
                                                                         steps with 15 fraction bits */
};

BOOL sbc_config_valid(const struct SbcConfig *config);
ULONG sbc_frame_size(const struct SbcConfig *config);
ULONG sbc_frame_samples(const struct SbcConfig *config);
BOOL sbc_encoder_init(struct SbcEncoder *encoder, const struct SbcConfig *config);
BOOL sbc_encoder_set_bitpool(struct SbcEncoder *encoder, UBYTE bitpool);
ULONG sbc_encode(struct SbcEncoder *encoder, const WORD *pcm, UBYTE *frame);
BOOL sbc_allocate(const struct SbcConfig *config, const UBYTE scaleFactors[SBC_CHANNELS_MAX][SBC_SUBBANDS_MAX],
                  UBYTE bits[SBC_CHANNELS_MAX][SBC_SUBBANDS_MAX]);

#endif /* HARALD_AUDIO_SBC_H */
