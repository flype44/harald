/* SPDX-License-Identifier: MPL-2.0 */
/*
 * sbc.c - the SBC audio encoder, from A2DP 1.4.1 Appendix B: the analysis filter (B.7.1,
 * Figure 8.5), scale factors (B.7.2), the joint stereo decision (B.7.3), the bit allocation
 * (B.6.3, shared with a decoder), quantisation (B.7.5) and the frame's syntax (B.4, B.5) with its
 * CRC (B.6.1.1). sbc.h says how the arithmetic is scaled.
 */

#include "audio/sbc.h"

#define SBC_SYNCWORD 0x9Cu          /* the frame's first octet (B.5.1) */
#define SBC_HEADER_SIZE 4u          /* octets before the joint flags: syncword, fields, bitpool, CRC */
#define SBC_FREQUENCY_SHIFT 6u      /* sampling_frequency's place in the header's second octet (Table 8.12) */
#define SBC_BLOCKS_SHIFT 4u         /* blocks' place there */
#define SBC_MODE_SHIFT 2u           /* channel_mode's place there */
#define SBC_ALLOCATION_SHIFT 1u     /* allocation_method's place there; subbands is the lowest bit */
#define SBC_BLOCKS_STEP 4u          /* the block counts are multiples of 4: the code is blocks / 4 - 1 (Table 8.17) */
#define SBC_SUBBANDS_FEW 4u         /* the smaller subband count, code 0 (Table 8.20) */
#define SBC_SCALE_FACTOR_BITS 4u    /* bits of a scale factor (Table 8.13) */
#define SBC_OCTET_BITS 8u           /* bits of an octet */
#define SBC_CRC_INITIAL 0x0Fu       /* the CRC register's initial state (B.6.1.1) */
#define SBC_NIBBLE_BITS 4u          /* the CRC takes its input four bits at a time: every field it covers is a multiple */
#define SBC_NIBBLE_MASK 0x0Fu       /* a nibble's bits */
#define SBC_OCTET_MASK 0xFFu        /* an octet's bits */
#define SBC_SAMPLE_BITS_MAX 16u     /* bits of a quantised sample at most (B.6.3) */
#define SBC_FIRST_SLICE_BITS 2u     /* a subband's first bitslice gives it two bits (B.6.3) */
#define SBC_SILENT_NEED (-5)        /* the loudness bitneed of a subband with scale factor 0 (B.6.3.1) */
#define SBC_PER_SUBBAND_ALONE 16u   /* bitpool per subband at most, mono and dual channel (B.5.1) */
#define SBC_PER_SUBBAND_SHARED 32u  /* bitpool per subband at most, stereo and joint stereo (B.5.1) */
#define SBC_TAPS 10u                /* the prototype's length in subbands: L = 10 M (B.7.1) */
#define SBC_PARTIALS 2u             /* partial sums Y a subband: 2M of them, each of every 2M-th product (Figure 8.5) */
#define SBC_ODD_MIRROR 5u           /* the matrix column M/2 + j is minus column 5M/2 - j: 5 half subband counts */
#define SBC_LOUDNESS_DIVISOR 2      /* a positive loudness is halved into the bitneed (B.6.3.1) */
#define SBC_WINDOW_SHIFT_FEW 16u    /* the 4-subband prototype is scaled by 2^16 (sbc.h) */
#define SBC_WINDOW_SHIFT_MANY 17u   /* the 8-subband prototype is scaled by 2^17 (sbc.h) */
#define SBC_MATRIX_SHIFT 13u        /* the folded matrix is scaled by 2^13 (sbc.h) */
#define SBC_FOLD_FRACTION 2u        /* fraction bits of the matrix's inputs (sbc.h) */
#define SBC_SAMPLE_FRACTION (SBC_MATRIX_SHIFT + SBC_FOLD_FRACTION) /* fraction bits of a subband sample */
#define SBC_LONG_BITS 32u           /* bits of a LONG */
#define SBC_FLUSH_BITS 16u          /* the writer stores two octets at a time */
#define SBC_FREQUENCIES 4u          /* sampling frequencies (Table 8.16) */
#define SBC_ROW (SBC_CHANNELS_MAX * SBC_SUBBANDS_MAX) /* subband samples of a block, both channels */
#define SBC_ALWAYS_INLINE __attribute__((always_inline)) /* inlined even where it is large: its loops unroll there */
#define SBC_NEVER_INLINE __attribute__((noinline))       /* kept a function of its own */
#define SBC_UNLIKELY(condition) __builtin_expect((condition), 0) /* laid out off the straight path */

/* Prototype filter for 4 subbands (Table 8.23), scaled by 2^16 and rounded. */
static const WORD windowFew[SBC_TAPS * SBC_SUBBANDS_FEW] = {
    0, 35, 98, 179,
    251, 255, 122, -201,
    715, 1339, 1892, 2110,
    1696, 402, -1889, -5089,
    8886, 12779, 16164, 18470,
    19288, 18470, 16164, 12779,
    -8886, -5089, -1889, 402,
    1696, 2110, 1892, 1339,
    -715, -201, 122, 255,
    251, 179, 98, 35,
};

/* Prototype filter for 8 subbands (Table 8.24), scaled by 2^17 and rounded. */
static const WORD windowMany[SBC_TAPS * SBC_SUBBANDS_MAX] = {
    0, 21, 45, 73,
    108, 149, 194, 234,
    264, 276, 261, 212,
    118, -23, -216, -458,
    742, 1052, 1371, 1671,
    1921, 2085, 2126, 2008,
    1696, 1161, 383, -644,
    -1919, -3422, -5122, -6971,
    8913, 10877, 12789, 14575,
    16157, 17467, 18449, 19057,
    19262, 19057, 18449, 17467,
    16157, 14575, 12789, 10877,
    -8913, -6971, -5122, -3422,
    -1919, -644, 383, 1161,
    1696, 2008, 2126, 2085,
    1921, 1671, 1371, 1052,
    -742, -458, -216, -23,
    118, 212, 261, 276,
    264, 234, 194, 149,
    108, 73, 45, 21,
};

/* The folded matrix for 4 subbands: 2^13 cos((i + 1/2) j pi / 4), row i, column j, rounded. */
static const LONG matrixFew[SBC_SUBBANDS_FEW * SBC_SUBBANDS_FEW] = {
    8192, 7568, 5793, 3135,
    8192, 3135, -5793, -7568,
    8192, -3135, -5793, 7568,
    8192, -7568, 5793, -3135,
};

/* The folded matrix for 8 subbands: 2^13 cos((i + 1/2) j pi / 8), row i, column j, rounded. */
static const LONG matrixMany[SBC_SUBBANDS_MAX * SBC_SUBBANDS_MAX] = {
    8192, 8035, 7568, 6811, 5793, 4551, 3135, 1598,
    8192, 6811, 3135, -1598, -5793, -8035, -7568, -4551,
    8192, 4551, -3135, -8035, -5793, 1598, 7568, 6811,
    8192, 1598, -7568, -4551, 5793, 6811, -3135, -8035,
    8192, -1598, -7568, 4551, 5793, -6811, -3135, 8035,
    8192, -4551, -3135, 8035, -5793, -1598, 7568, -6811,
    8192, -6811, 3135, 1598, -5793, 8035, -7568, 4551,
    8192, -8035, 7568, -6811, 5793, -4551, 3135, -1598,
};

/* The CRC register (B.6.1.1) after four zero bits are shifted through it from each value of its top nibble, the
   rest 0: Figure 8.2's shifts with G(X) = X^8 + X^4 + X^3 + X^2 + 1 ($1D without X^8), four at a time. */
static const UBYTE crcNibble[SBC_NIBBLE_MASK + 1u] = {
    0x00, 0x1D, 0x3A, 0x27, 0x74, 0x69, 0x4E, 0x53, 0xE8, 0xF5, 0xD2, 0xCF, 0x9C, 0x81, 0xA6, 0xBB,
};

/* Loudness offsets for 4 subbands by sampling frequency (Table 8.21). */
static const BYTE offsetsFew[SBC_FREQUENCIES][SBC_SUBBANDS_FEW] = {
    {-1, 0, 0, 0},
    {-2, 0, 0, 1},
    {-2, 0, 0, 1},
    {-2, 0, 0, 1},
};

/* Loudness offsets for 8 subbands by sampling frequency (Table 8.22). */
static const BYTE offsetsMany[SBC_FREQUENCIES][SBC_SUBBANDS_MAX] = {
    {-2, 0, 0, 0, 0, 0, 0, 1},
    {-3, 0, 0, 0, 0, 0, 1, 2},
    {-4, 0, 0, 0, 0, 0, 1, 2},
    {-4, 0, 0, 0, 0, 0, 1, 2},
};

/* How one subband's samples are quantised in this frame (B.7.5). */
struct SbcQuantizer
{
    ULONG offset; /* the scale factor in subband sample units: added, it makes a sample positive */
    ULONG mask;   /* the bits of an offset sample below its level's lowest bit */
    ULONG where;  /* the subband's place in a block's row of samples: channel * SBC_SUBBANDS_MAX + subband */
    ULONG bits;   /* bits of its level; whole words, so the loop loads them without widening */
    ULONG shift;  /* the place of its level's lowest bit in an offset sample */
};

/* Where the frame's bits go: whole octets, and the bits not yet stored. */
struct SbcWriter
{
    UBYTE *octet;      /* the next octet to store */
    ULONG accumulator; /* the bits not yet stored, the last in the lowest bit */
    ULONG pending;     /* how many there are: fewer than SBC_FLUSH_BITS between calls */
};

/**
 * channels_of() - How many channels a mode codes.
 * @mode: the channel mode
 *
 * Return: 1 or 2 (Table 8.18).
 */
static ULONG channels_of(enum SbcMode mode)
{
    return mode == SBC_MODE_MONO ? 1u : SBC_CHANNELS_MAX;
}

/**
 * codes_valid() - Whether a configuration's frequency, mode and allocation method are ones of the header.
 * @config: the configuration
 *
 * Return: TRUE when all three are.
 */
static BOOL codes_valid(const struct SbcConfig *config)
{
    return (BOOL)(config->frequency <= SBC_FREQUENCY_48000 && config->mode <= SBC_MODE_JOINT_STEREO &&
                  config->allocation <= SBC_ALLOCATION_SNR);
}

/**
 * shape_valid() - Whether a configuration's block and subband counts are ones of the header.
 * @config: the configuration
 *
 * Return: TRUE for 4, 8, 12 or 16 blocks (Table 8.17) and 4 or 8 subbands (Table 8.20).
 */
static BOOL shape_valid(const struct SbcConfig *config)
{
    BOOL blocks = (BOOL)(config->blocks >= SBC_BLOCKS_STEP && config->blocks <= SBC_BLOCKS_MAX &&
                         config->blocks % SBC_BLOCKS_STEP == 0);

    return (BOOL)(blocks && (config->subbands == SBC_SUBBANDS_FEW || config->subbands == SBC_SUBBANDS_MAX));
}

/**
 * bitpool_limit() - The largest bitpool a configuration's mode and subbands allow.
 * @config: the configuration, its mode and subbands valid
 *
 * Return: 16 a subband for mono and dual channel, 32 for stereo and joint stereo (B.5.1), and no
 * more than A2DP's largest (4.3.2.6).
 */
static ULONG bitpool_limit(const struct SbcConfig *config)
{
    BOOL alone = (BOOL)(config->mode == SBC_MODE_MONO || config->mode == SBC_MODE_DUAL_CHANNEL);
    ULONG limit = (alone ? SBC_PER_SUBBAND_ALONE : SBC_PER_SUBBAND_SHARED) * config->subbands;

    return limit < SBC_BITPOOL_MAX ? limit : SBC_BITPOOL_MAX;
}

/**
 * sbc_config_valid() - Whether a configuration can be encoded.
 * @config: the configuration
 *
 * Return: TRUE when every field has a value of the frame header and the bitpool is within the
 * limits of its mode (B.5.1) and of A2DP (4.3.2.6).
 */
BOOL sbc_config_valid(const struct SbcConfig *config)
{
    if (config == NULL || !codes_valid(config) || !shape_valid(config))
    {
        return FALSE;
    }

    return (BOOL)(config->bitpool >= SBC_BITPOOL_MIN && config->bitpool <= bitpool_limit(config));
}

/**
 * sbc_frame_size() - The octets of a frame (B.9).
 * @config: the configuration
 *
 * Return: the size, or 0 for a configuration that is not valid.
 */
ULONG sbc_frame_size(const struct SbcConfig *config)
{
    ULONG channels;
    ULONG sampleBits;

    if (!sbc_config_valid(config))
    {
        return 0;
    }
    channels = channels_of(config->mode);
    if (config->mode == SBC_MODE_MONO || config->mode == SBC_MODE_DUAL_CHANNEL)
    {
        sampleBits = (ULONG)config->blocks * channels * config->bitpool;
    }
    else
    {
        ULONG joinBits = config->mode == SBC_MODE_JOINT_STEREO ? config->subbands : 0u;

        sampleBits = joinBits + (ULONG)config->blocks * config->bitpool;
    }

    return SBC_HEADER_SIZE + SBC_SCALE_FACTOR_BITS * config->subbands * channels / SBC_OCTET_BITS +
           (sampleBits + SBC_OCTET_BITS - 1u) / SBC_OCTET_BITS;
}

/**
 * sbc_frame_samples() - The samples of each channel that one frame takes.
 * @config: the configuration
 *
 * Return: blocks times subbands, or 0 for a configuration that is not valid.
 */
ULONG sbc_frame_samples(const struct SbcConfig *config)
{
    return sbc_config_valid(config) ? (ULONG)config->blocks * config->subbands : 0u;
}

/**
 * sbc_encoder_init() - Set an encoder up for a configuration, with silence as the input before the first frame.
 * @encoder: the encoder
 * @config: the configuration
 *
 * Return: FALSE for a configuration that is not valid; the encoder then makes no frames.
 */
BOOL sbc_encoder_init(struct SbcEncoder *encoder, const struct SbcConfig *config)
{
    BOOL valid = sbc_config_valid(config);

    encoder->frameSize = 0;
    for (ULONG channel = 0; channel < SBC_CHANNELS_MAX; channel++)
    {
        for (ULONG index = 0; index < SBC_HISTORY_MAX; index++)
        {
            encoder->history[channel][index] = 0;
        }
    }
    if (!valid)
    {
        return FALSE;
    }
    encoder->config = *config;
    encoder->channels = (UBYTE)channels_of(config->mode);
    encoder->header = (UBYTE)(((ULONG)config->frequency << SBC_FREQUENCY_SHIFT) |
                              ((ULONG)(config->blocks / SBC_BLOCKS_STEP - 1u) << SBC_BLOCKS_SHIFT) |
                              ((ULONG)config->mode << SBC_MODE_SHIFT) |
                              ((ULONG)config->allocation << SBC_ALLOCATION_SHIFT) |
                              (config->subbands == SBC_SUBBANDS_FEW ? 0u : 1u));
    encoder->window = config->subbands == SBC_SUBBANDS_FEW ? windowFew : windowMany;
    encoder->matrix = config->subbands == SBC_SUBBANDS_FEW ? matrixFew : matrixMany;
    encoder->frameSize = (UWORD)sbc_frame_size(config);

    return TRUE;
}

/**
 * sbc_encoder_set_bitpool() - Change the bitpool between two frames, the input's history kept (4.3.2.6).
 * @encoder: the encoder, set up
 * @bitpool: the new bitpool
 *
 * Return: FALSE, and nothing changed, for a bitpool the configuration does not allow.
 */
BOOL sbc_encoder_set_bitpool(struct SbcEncoder *encoder, UBYTE bitpool)
{
    struct SbcConfig changed = encoder->config;

    changed.bitpool = bitpool;
    if (encoder->frameSize == 0 || !sbc_config_valid(&changed))
    {
        return FALSE;
    }
    encoder->config.bitpool = bitpool;
    encoder->frameSize = (UWORD)sbc_frame_size(&changed);

    return TRUE;
}

/**
 * magnitude() - The magnitude of a subband sample.
 * @value: the sample, above -2^31
 *
 * Return: its absolute value.
 */
static inline ULONG magnitude(LONG value)
{
    LONG sign = value >> (SBC_LONG_BITS - 1u);

    return (ULONG)((value ^ sign) - sign);
}

/**
 * scale_factor_of() - The smallest scale factor whose scalefactor, 2^(scale factor + 1) (B.6.2), is above
 * every sample of a subband (B.7.2).
 * @magnitudes: the magnitudes of the subband's samples ORed together: the highest bit set is the largest's
 *
 * Return: the scale factor, 0 to 15.
 */
static inline UBYTE scale_factor_of(ULONG magnitudes)
{
    LONG length = (LONG)SBC_LONG_BITS - __builtin_clz((unsigned int)(magnitudes | 1u));
    LONG factor = length - (LONG)(SBC_SAMPLE_FRACTION + 1u);

    return factor > 0 ? (UBYTE)factor : 0u;
}

/**
 * take_input() - Put a frame's interleaved samples behind each channel's history.
 * @encoder: the encoder
 * @pcm: the frame's samples, the channels interleaved
 */
static void take_input(struct SbcEncoder *encoder, const WORD *pcm)
{
    ULONG channels = encoder->channels;
    ULONG count = (ULONG)encoder->config.blocks * encoder->config.subbands;
    ULONG start = SBC_HISTORY_BLOCKS * encoder->config.subbands;

    for (ULONG channel = 0; channel < channels; channel++)
    {
        WORD *to = &encoder->history[channel][start];
        const WORD *from = &pcm[channel];

        for (ULONG index = 0; index < count; index++)
        {
            to[index] = from[index * channels];
        }
    }
}

/**
 * slide_history() - Keep the last SBC_HISTORY_BLOCKS blocks of each channel's input for the next frame.
 * @encoder: the encoder, after a frame
 */
static void slide_history(struct SbcEncoder *encoder)
{
    ULONG kept = SBC_HISTORY_BLOCKS * encoder->config.subbands;
    ULONG used = (ULONG)encoder->config.blocks * encoder->config.subbands;

    for (ULONG channel = 0; channel < encoder->channels; channel++)
    {
        WORD *history = encoder->history[channel];

        for (ULONG index = 0; index < kept; index++)
        {
            history[index] = history[index + used];
        }
    }
}

/**
 * analyse_block() - The analysis filter of one block of one channel (Figure 8.5): the window, the partial
 * sums, and the matrixing with its symmetries folded (sbc.h). Inlined with constant @subbands, whose loops
 * are then unrolled into straight-line code.
 * @newest: the block's newest input sample, X[0]; X[i] is newest[-i]
 * @out: where the block's subband samples go, @subbands of them
 * @window: the prototype filter, scaled
 * @matrix: the folded matrix, @subbands by @subbands
 * @subbands: 4 or 8
 * @foldShift: how far the partial sums are shifted to the matrix's input
 */
static inline SBC_ALWAYS_INLINE void analyse_block(const WORD *newest, LONG *out, const WORD *window,
                                                   const LONG *matrix, const ULONG subbands, const ULONG foldShift)
{
    LONG partial[SBC_PARTIALS * SBC_SUBBANDS_MAX];
    LONG folded[SBC_SUBBANDS_MAX];
    ULONG half = subbands / SBC_PARTIALS;
    LONG rounding = (LONG)(1u << (foldShift - 1u));

    /* Y[i] = sum of C[i + 2Mk] X[i + 2Mk], k = 0..4 */
#pragma GCC unroll 16
    for (ULONG index = 0; index < SBC_PARTIALS * subbands; index++)
    {
        LONG sum = 0;

#pragma GCC unroll 5
        for (ULONG tap = index; tap < SBC_TAPS * subbands; tap += SBC_PARTIALS * subbands)
        {
            sum += (LONG)window[tap] * (LONG)newest[-(LONG)tap];
        }
        partial[index] = sum;
    }
    /* The matrix's column k = M/2 + j equals column M/2 - j, and is minus column 5M/2 - j; column 3M/2 is 0. */
    folded[0] = (partial[half] + rounding) >> foldShift;
#pragma GCC unroll 4
    for (ULONG index = 1; index <= half; index++)
    {
        folded[index] = (partial[half + index] + partial[half - index] + rounding) >> foldShift;
    }
#pragma GCC unroll 4
    for (ULONG index = half + 1u; index < subbands; index++)
    {
        folded[index] = (partial[half + index] - partial[SBC_ODD_MIRROR * half - index] + rounding) >> foldShift;
    }
#pragma GCC unroll 8
    for (ULONG row = 0; row < subbands; row++)
    {
        LONG sum = 0;

#pragma GCC unroll 8
        for (ULONG column = 0; column < subbands; column++)
        {
            sum += matrix[row * subbands + column] * folded[column];
        }
        out[row] = sum;
    }
}

/**
 * analyse_few() - analyse_block() for 4 subbands, as a function of its own: straight-line code, and within
 * one call every coefficient is used once, so none is hoisted out of a loop and spilled.
 * @newest: the block's newest input sample
 * @out: where its 4 subband samples go
 * @window: the 4-subband prototype, scaled
 * @matrix: the 4-subband folded matrix
 */
static SBC_NEVER_INLINE void analyse_few(const WORD *newest, LONG *out, const WORD *window, const LONG *matrix)
{
    analyse_block(newest, out, window, matrix, SBC_SUBBANDS_FEW, SBC_WINDOW_SHIFT_FEW - SBC_FOLD_FRACTION);
}

/**
 * analyse_many() - analyse_block() for 8 subbands, as a function of its own (see analyse_few()).
 * @newest: the block's newest input sample
 * @out: where its 8 subband samples go
 * @window: the 8-subband prototype, scaled
 * @matrix: the 8-subband folded matrix
 */
static SBC_NEVER_INLINE void analyse_many(const WORD *newest, LONG *out, const WORD *window, const LONG *matrix)
{
    analyse_block(newest, out, window, matrix, SBC_SUBBANDS_MAX, SBC_WINDOW_SHIFT_MANY - SBC_FOLD_FRACTION);
}

/**
 * analyse_frame() - The subband samples of every block and channel of the frame.
 * @encoder: the encoder, its input taken
 */
static void analyse_frame(struct SbcEncoder *encoder)
{
    ULONG subbands = encoder->config.subbands;
    ULONG newest = SBC_TAPS * subbands - 1u;
    void (*analyse)(const WORD *, LONG *, const WORD *, const LONG *) =
        subbands == SBC_SUBBANDS_FEW ? analyse_few : analyse_many;

    for (ULONG channel = 0; channel < encoder->channels; channel++)
    {
        for (ULONG block = 0; block < encoder->config.blocks; block++)
        {
            analyse(&encoder->history[channel][block * subbands + newest], encoder->samples[block][channel],
                    encoder->window, encoder->matrix);
        }
    }
}

/**
 * find_scale_factors() - The scale factor of every channel's subbands (B.7.2).
 * @encoder: the encoder, its subband samples made
 * @scaleFactors: where they go
 */
static void find_scale_factors(const struct SbcEncoder *encoder, UBYTE scaleFactors[SBC_CHANNELS_MAX][SBC_SUBBANDS_MAX])
{
    for (ULONG channel = 0; channel < encoder->channels; channel++)
    {
        for (ULONG subband = 0; subband < encoder->config.subbands; subband++)
        {
            ULONG magnitudes = 0;

            for (ULONG block = 0; block < encoder->config.blocks; block++)
            {
                magnitudes |= magnitude(encoder->samples[block][channel][subband]);
            }
            scaleFactors[channel][subband] = scale_factor_of(magnitudes);
        }
    }
}

/**
 * join_subband() - Code one subband as sum and difference when their scale factors add up to less than
 * the left and right ones do (B.7.3); the decoder makes left = sum + difference and right = sum -
 * difference (B.6.5), so the sum is half of left plus right and the difference half of left minus right.
 * @encoder: the encoder, its subband samples made
 * @subband: the subband
 * @scaleFactors: the frame's scale factors; the subband's are replaced when it is joined
 *
 * Return: TRUE when the subband is joined.
 */
static BOOL join_subband(struct SbcEncoder *encoder, ULONG subband,
                         UBYTE scaleFactors[SBC_CHANNELS_MAX][SBC_SUBBANDS_MAX])
{
    ULONG sums = 0;
    ULONG differences = 0;
    UBYTE sumFactor;
    UBYTE differenceFactor;

    for (ULONG block = 0; block < encoder->config.blocks; block++)
    {
        LONG left = encoder->samples[block][0][subband] >> 1;
        LONG right = encoder->samples[block][1][subband] >> 1;

        sums |= magnitude(left + right);
        differences |= magnitude(left - right);
    }
    sumFactor = scale_factor_of(sums);
    differenceFactor = scale_factor_of(differences);
    if ((ULONG)scaleFactors[0][subband] + scaleFactors[1][subband] <= (ULONG)sumFactor + differenceFactor)
    {
        return FALSE;
    }
    for (ULONG block = 0; block < encoder->config.blocks; block++)
    {
        LONG left = encoder->samples[block][0][subband] >> 1;
        LONG right = encoder->samples[block][1][subband] >> 1;

        encoder->samples[block][0][subband] = left + right;
        encoder->samples[block][1][subband] = left - right;
    }
    scaleFactors[0][subband] = sumFactor;
    scaleFactors[1][subband] = differenceFactor;

    return TRUE;
}

/**
 * join_subbands() - The joint stereo decision of every subband but the last, which is never joined (B.5.1).
 * @encoder: the encoder, its subband samples made
 * @scaleFactors: the frame's scale factors; a joined subband's are replaced
 *
 * Return: the join flags as the header carries them: subband 0 in the highest of @subbands bits, the
 * last subband's bit (RFU) 0.
 */
static ULONG join_subbands(struct SbcEncoder *encoder, UBYTE scaleFactors[SBC_CHANNELS_MAX][SBC_SUBBANDS_MAX])
{
    ULONG subbands = encoder->config.subbands;
    ULONG flags = 0;

    for (ULONG subband = 0; subband + 1u < subbands; subband++)
    {
        if (join_subband(encoder, subband, scaleFactors))
        {
            flags |= 1u << (subbands - 1u - subband);
        }
    }

    return flags;
}

/**
 * bitneed_of() - A subband's bitneed (B.6.3.1).
 * @config: the configuration
 * @scaleFactor: the subband's scale factor
 * @subband: the subband
 *
 * Return: the scale factor for the SNR method; for the loudness method the scale factor less the
 * subband's offset, halved when positive, and SBC_SILENT_NEED for scale factor 0.
 */
static LONG bitneed_of(const struct SbcConfig *config, UBYTE scaleFactor, ULONG subband)
{
    LONG loudness;

    if (config->allocation == SBC_ALLOCATION_SNR)
    {
        return scaleFactor;
    }
    if (scaleFactor == 0)
    {
        return SBC_SILENT_NEED;
    }
    loudness = (LONG)scaleFactor - (config->subbands == SBC_SUBBANDS_FEW ? offsetsFew[config->frequency][subband]
                                                                         : offsetsMany[config->frequency][subband]);

    return loudness > 0 ? loudness / SBC_LOUDNESS_DIVISOR : loudness;
}

/**
 * slices_at() - How many bits one bitslice takes (B.6.3): one from every subband whose bitneed is more
 * than one and less than 16 above it, two from every subband whose bitneed is just above it.
 * @needs: the bitneeds
 * @count: how many
 * @bitslice: the bitslice
 *
 * Return: the bits.
 */
static ULONG slices_at(const BYTE *needs, ULONG count, LONG bitslice)
{
    ULONG slices = 0;

    for (ULONG index = 0; index < count; index++)
    {
        LONG need = needs[index];

        if (need > bitslice + 1 && need < bitslice + (LONG)SBC_SAMPLE_BITS_MAX)
        {
            slices++;
        }
        else if (need == bitslice + 1)
        {
            slices += SBC_FIRST_SLICE_BITS;
        }
    }

    return slices;
}

/**
 * find_bitslice() - Lower the bitslice from the largest bitneed until the next one no longer fits the
 * bitpool (B.6.3).
 * @needs: the bitneeds
 * @count: how many
 * @bitpool: the bits to spend
 * @bitcount: set to the bits the bitslices above the result take
 *
 * Return: the bitslice.
 */
static LONG find_bitslice(const BYTE *needs, ULONG count, ULONG bitpool, ULONG *bitcount)
{
    LONG largest = 0;
    LONG bitslice;
    ULONG counted = 0;
    ULONG slices = 0;

    for (ULONG index = 0; index < count; index++)
    {
        largest = needs[index] > largest ? needs[index] : largest;
    }
    bitslice = largest + 1;
    do
    {
        bitslice--;
        counted += slices;
        slices = slices_at(needs, count, bitslice);
    } while (counted + slices < bitpool);
    if (counted + slices == bitpool)
    {
        counted += slices;
        bitslice--;
    }
    *bitcount = counted;

    return bitslice;
}

/**
 * add_first_bits() - The first pass over the bits left (B.6.3): a bit more to every subband that has
 * from 2 to 15, two to a subband whose bitneed is just above the bitslice.
 * @needs: the bitneeds
 * @bits: the bits so far
 * @count: how many subbands
 * @bitpool: the bits to spend
 * @bitcount: the bits spent so far
 * @bitslice: the bitslice find_bitslice() gave
 *
 * Return: the bits spent after the pass.
 */
static ULONG add_first_bits(const BYTE *needs, UBYTE *bits, ULONG count, ULONG bitpool, ULONG bitcount, LONG bitslice)
{
    for (ULONG index = 0; bitcount < bitpool && index < count; index++)
    {
        if (bits[index] >= SBC_FIRST_SLICE_BITS && bits[index] < SBC_SAMPLE_BITS_MAX)
        {
            bits[index]++;
            bitcount++;
        }
        else if (needs[index] == bitslice + 1 && bitpool > bitcount + 1u)
        {
            bits[index] = SBC_FIRST_SLICE_BITS;
            bitcount += SBC_FIRST_SLICE_BITS;
        }
    }

    return bitcount;
}

/**
 * allocate_values() - The bit allocation of B.6.3 over a run of subbands in the order its last passes
 * take them: one channel's subbands, or both channels' subband by subband.
 * @needs: the bitneeds
 * @bits: where the bits go
 * @count: how many subbands
 * @bitpool: the bits to spend, at most 16 a subband
 */
static void allocate_values(const BYTE *needs, UBYTE *bits, ULONG count, ULONG bitpool)
{
    ULONG bitcount;
    LONG bitslice = find_bitslice(needs, count, bitpool, &bitcount);

    for (ULONG index = 0; index < count; index++)
    {
        LONG above = needs[index] - bitslice;

        bits[index] = (UBYTE)(above < (LONG)SBC_FIRST_SLICE_BITS ? 0
                              : above > (LONG)SBC_SAMPLE_BITS_MAX ? SBC_SAMPLE_BITS_MAX : (ULONG)above);
    }
    bitcount = add_first_bits(needs, bits, count, bitpool, bitcount, bitslice);
    for (ULONG index = 0; bitcount < bitpool && index < count; index++)
    {
        if (bits[index] < SBC_SAMPLE_BITS_MAX)
        {
            bits[index]++;
            bitcount++;
        }
    }
}

/**
 * allocate_alone() - The bit allocation of one channel on its own, for mono and dual channel (B.6.3.1).
 * @config: the configuration, valid
 * @scaleFactors: the channel's scale factors
 * @bits: where the bits of its subbands go
 */
static void allocate_alone(const struct SbcConfig *config, const UBYTE *scaleFactors, UBYTE *bits)
{
    BYTE needs[SBC_SUBBANDS_MAX] = {0};

    for (ULONG subband = 0; subband < config->subbands; subband++)
    {
        needs[subband] = (BYTE)bitneed_of(config, scaleFactors[subband], subband);
    }
    allocate_values(needs, bits, config->subbands, config->bitpool);
}

/**
 * allocate_together() - The bit allocation of both channels together, for stereo and joint stereo
 * (B.6.3.2): its last passes take the subbands one by one, the first channel's before the second's.
 * @config: the configuration, valid
 * @scaleFactors: the scale factors
 * @bits: where the bits of both channels' subbands go
 */
static void allocate_together(const struct SbcConfig *config,
                              const UBYTE scaleFactors[SBC_CHANNELS_MAX][SBC_SUBBANDS_MAX],
                              UBYTE bits[SBC_CHANNELS_MAX][SBC_SUBBANDS_MAX])
{
    BYTE needs[SBC_ROW] = {0};
    UBYTE run[SBC_ROW];
    ULONG count = SBC_CHANNELS_MAX * config->subbands;

    for (ULONG index = 0; index < count; index++)
    {
        ULONG subband = index / SBC_CHANNELS_MAX;

        needs[index] = (BYTE)bitneed_of(config, scaleFactors[index % SBC_CHANNELS_MAX][subband], subband);
    }
    allocate_values(needs, run, count, config->bitpool);
    for (ULONG index = 0; index < count; index++)
    {
        bits[index % SBC_CHANNELS_MAX][index / SBC_CHANNELS_MAX] = run[index];
    }
}

/**
 * allocate_bits() - The bit allocation of a frame from its scale factors (B.6.3).
 * @config: the configuration, valid
 * @scaleFactors: the scale factors
 * @bits: where the bits of every channel's subbands go; subbands and channels the configuration does not
 *        have get none
 */
static void allocate_bits(const struct SbcConfig *config, const UBYTE scaleFactors[SBC_CHANNELS_MAX][SBC_SUBBANDS_MAX],
                          UBYTE bits[SBC_CHANNELS_MAX][SBC_SUBBANDS_MAX])
{
    for (ULONG index = 0; index < SBC_ROW; index++)
    {
        bits[index / SBC_SUBBANDS_MAX][index % SBC_SUBBANDS_MAX] = 0;
    }
    if (config->mode == SBC_MODE_STEREO || config->mode == SBC_MODE_JOINT_STEREO)
    {
        allocate_together(config, scaleFactors, bits);
        return;
    }
    for (ULONG channel = 0; channel < channels_of(config->mode); channel++)
    {
        allocate_alone(config, scaleFactors[channel], bits[channel]);
    }
}

/**
 * sbc_allocate() - The bit allocation a decoder derives from a frame's scale factors (B.6.3).
 * @config: the configuration
 * @scaleFactors: the frame's scale factors, as transmitted: a joined subband's are the sum's and the difference's
 * @bits: where the bits of each channel's subbands go
 *
 * Return: FALSE, and nothing allocated, for a configuration that is not valid.
 */
BOOL sbc_allocate(const struct SbcConfig *config, const UBYTE scaleFactors[SBC_CHANNELS_MAX][SBC_SUBBANDS_MAX],
                  UBYTE bits[SBC_CHANNELS_MAX][SBC_SUBBANDS_MAX])
{
    if (!sbc_config_valid(config))
    {
        return FALSE;
    }
    allocate_bits(config, scaleFactors, bits);

    return TRUE;
}

/**
 * crc_bits() - Shift bits through the CRC register (B.6.1.1, Figure 8.2), the first bit first, four at a time.
 * @crc: the register
 * @value: the bits, the first in the highest place of @count
 * @count: how many, a multiple of SBC_NIBBLE_BITS
 *
 * Return: the register after them.
 */
static UBYTE crc_bits(UBYTE crc, ULONG value, ULONG count)
{
    ULONG state = crc;

    for (ULONG left = count; left > 0; left -= SBC_NIBBLE_BITS)
    {
        ULONG nibble = (value >> (left - SBC_NIBBLE_BITS)) & SBC_NIBBLE_MASK;

        state = ((state << SBC_NIBBLE_BITS) ^ crcNibble[(state >> SBC_NIBBLE_BITS) ^ nibble]) & SBC_OCTET_MASK;
    }

    return (UBYTE)state;
}

/**
 * put_bits() - Add bits to the frame.
 * @writer: the writer
 * @value: the bits, no more than @count of them
 * @count: how many, at most 16
 */
static inline void put_bits(struct SbcWriter *writer, ULONG value, ULONG count)
{
    writer->accumulator = (writer->accumulator << count) | value;
    writer->pending += count;
    if (SBC_UNLIKELY(writer->pending >= SBC_FLUSH_BITS))
    {
        ULONG flushed;

        writer->pending -= SBC_FLUSH_BITS;
        flushed = writer->accumulator >> writer->pending;
        writer->octet[0] = (UBYTE)(flushed >> SBC_OCTET_BITS);
        writer->octet[1] = (UBYTE)flushed;
        writer->octet += 2;
    }
}

/**
 * finish_bits() - Store the bits left, then padding (B.5.4) up to the frame's end.
 * @writer: the writer
 * @end: the octet after the frame
 */
static void finish_bits(struct SbcWriter *writer, const UBYTE *end)
{
    while (writer->pending >= SBC_OCTET_BITS)
    {
        writer->pending -= SBC_OCTET_BITS;
        *writer->octet++ = (UBYTE)(writer->accumulator >> writer->pending);
    }
    if (writer->pending > 0)
    {
        *writer->octet++ = (UBYTE)(writer->accumulator << (SBC_OCTET_BITS - writer->pending));
        writer->pending = 0;
    }
    while (writer->octet < end)
    {
        *writer->octet++ = 0;
    }
}

/**
 * make_quantizers() - How each subband that has bits is quantised in this frame, in the order a block's
 * samples are written: channel by channel, subband by subband (Table 8.14).
 * @encoder: the encoder
 * @scaleFactors: the frame's scale factors
 * @bits: the frame's bit allocation
 * @quantizers: where they go
 *
 * A sample s below its scalefactor 2^(k + 1) is quantised to floor((s / 2^(k + 1) + 1) (2^b - 1) / 2)
 * (B.7.5). In subband sample units the scalefactor is 2^(k + 16); with t = s + 2^(k + 16), below
 * 2^n where n = k + 17, the level is floor(t (2^b - 1) / 2^n) = floor(t / 2^(n - b) - t / 2^n). As
 * t / 2^n is below 1, that is t >> (n - b), less one exactly when the bits shifted out, scaled by
 * 2^b, are fewer than t.
 *
 * Return: how many subbands have bits.
 */
static ULONG make_quantizers(const struct SbcEncoder *encoder,
                             const UBYTE scaleFactors[SBC_CHANNELS_MAX][SBC_SUBBANDS_MAX],
                             const UBYTE bits[SBC_CHANNELS_MAX][SBC_SUBBANDS_MAX], struct SbcQuantizer *quantizers)
{
    ULONG count = 0;

    for (ULONG channel = 0; channel < encoder->channels; channel++)
    {
        for (ULONG subband = 0; subband < encoder->config.subbands; subband++)
        {
            ULONG width = (ULONG)scaleFactors[channel][subband] + SBC_SAMPLE_FRACTION + 2u;
            struct SbcQuantizer *quantizer = &quantizers[count];

            if (bits[channel][subband] == 0)
            {
                continue;
            }
            quantizer->offset = 1u << (width - 1u);
            quantizer->bits = bits[channel][subband];
            quantizer->shift = width - quantizer->bits;
            quantizer->mask = (1u << quantizer->shift) - 1u;
            quantizer->where = channel * SBC_SUBBANDS_MAX + subband;
            count++;
        }
    }

    return count;
}

/**
 * write_samples() - Quantise the frame's subband samples and write them (B.7.5, Table 8.14).
 * @encoder: the encoder
 * @quantizers: the quantisers of the subbands that have bits, in writing order
 * @count: how many
 * @writer: the writer
 */
static void write_samples(const struct SbcEncoder *encoder, const struct SbcQuantizer *quantizers, ULONG count,
                          struct SbcWriter *writer)
{
    for (ULONG block = 0; block < encoder->config.blocks; block++)
    {
        const LONG *row = encoder->samples[block][0];

        for (ULONG index = 0; index < count; index++)
        {
            const struct SbcQuantizer *quantizer = &quantizers[index];
            ULONG offset = (ULONG)row[quantizer->where] + quantizer->offset;
            ULONG below = (offset & quantizer->mask) << quantizer->bits;
            ULONG level = (offset >> quantizer->shift) - (ULONG)(below < offset);

            put_bits(writer, level, quantizer->bits);
        }
    }
}

/**
 * write_frame() - Write the frame: header with CRC, join flags, scale factors, samples and padding (B.4).
 * @encoder: the encoder
 * @scaleFactors: the frame's scale factors
 * @bits: the frame's bit allocation
 * @join: the join flags, as join_subbands() gives them
 * @frame: where the frame goes, encoder->frameSize octets
 */
static void write_frame(const struct SbcEncoder *encoder, const UBYTE scaleFactors[SBC_CHANNELS_MAX][SBC_SUBBANDS_MAX],
                        const UBYTE bits[SBC_CHANNELS_MAX][SBC_SUBBANDS_MAX], ULONG join, UBYTE *frame)
{
    struct SbcWriter writer = {frame + SBC_HEADER_SIZE, 0, 0};
    struct SbcQuantizer quantizers[SBC_ROW];
    UBYTE crc = crc_bits(SBC_CRC_INITIAL, encoder->header, SBC_OCTET_BITS);
    ULONG subbands = encoder->config.subbands;

    frame[0] = SBC_SYNCWORD;
    frame[1] = encoder->header;
    frame[2] = encoder->config.bitpool;
    crc = crc_bits(crc, encoder->config.bitpool, SBC_OCTET_BITS);
    if (encoder->config.mode == SBC_MODE_JOINT_STEREO)
    {
        put_bits(&writer, join, subbands);
        crc = crc_bits(crc, join, subbands);
    }
    for (ULONG channel = 0; channel < encoder->channels; channel++)
    {
        for (ULONG subband = 0; subband < subbands; subband++)
        {
            put_bits(&writer, scaleFactors[channel][subband], SBC_SCALE_FACTOR_BITS);
            crc = crc_bits(crc, scaleFactors[channel][subband], SBC_SCALE_FACTOR_BITS);
        }
    }
    frame[3] = crc;
    write_samples(encoder, quantizers, make_quantizers(encoder, scaleFactors, bits, quantizers), &writer);
    finish_bits(&writer, frame + encoder->frameSize);
}

/**
 * sbc_encode() - Encode one frame.
 * @encoder: the encoder, set up
 * @pcm: sbc_frame_samples() samples of each channel, 16 bits in the machine's byte order, the channels
 *       interleaved (left first)
 * @frame: where the frame goes, sbc_frame_size() octets
 *
 * Return: the frame's size in octets, or 0 when the encoder has no valid configuration.
 */
ULONG sbc_encode(struct SbcEncoder *encoder, const WORD *pcm, UBYTE *frame)
{
    UBYTE scaleFactors[SBC_CHANNELS_MAX][SBC_SUBBANDS_MAX] = {0};
    UBYTE bits[SBC_CHANNELS_MAX][SBC_SUBBANDS_MAX];
    ULONG join = 0;

    if (encoder->frameSize == 0)
    {
        return 0;
    }
    take_input(encoder, pcm);
    analyse_frame(encoder);
    find_scale_factors(encoder, scaleFactors);
    if (encoder->config.mode == SBC_MODE_JOINT_STEREO)
    {
        join = join_subbands(encoder, scaleFactors);
    }
    allocate_bits(&encoder->config, scaleFactors, bits);
    write_frame(encoder, scaleFactors, bits, join, frame);
    slide_history(encoder);

    return encoder->frameSize;
}
