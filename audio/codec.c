/* SPDX-License-Identifier: MPL-2.0 */
/*
 * codec.c - SBC as the source offers it (A2DP 4.3): the capabilities the
 * source answers with, a configuration chosen from a sink's
 * capabilities, the check of a configuration the sink sets, and the
 * numbers the platform's encoder is given.
 *
 * Service capabilities are a run of category, length and value (AVDTP
 * 8.21.1) whose shape the sink decides: they are walked with the reader.
 * In a sink's capabilities a category the source does not know is passed
 * over, and the first media codec capability is the one that counts.
 */

#include "audio/source_private.h"
#include "core/reader.h"

#define SOURCE_FREQUENCIES (A2DP_SBC_44100 | A2DP_SBC_48000)                         /* the rates the source streams at */
#define SOURCE_MODES (A2DP_SBC_MONO | A2DP_SBC_STEREO | A2DP_SBC_JOINT_STEREO)      /* its channel modes */
#define SOURCE_BLOCKS_BANDS (A2DP_SBC_BLOCK_LENGTHS | A2DP_SBC_SUBBANDS_8 | A2DP_SBC_ALLOCATIONS) /* its block lengths, subbands, allocation methods */
#define BANDS_LIMIT_SINGLE 16u /* the highest bitpool a subband allows in mono and dual channel (A2DP B.5.1) */
#define BANDS_LIMIT_DOUBLE 32u /* in stereo and joint stereo */
#define FIELD_COUNT 5u         /* the bit fields of the codec information */

/* The recommended high-quality bitpools of A2DP Table 4.7. */
enum CodecBitpool : UBYTE
{
    BITPOOL_MONO_44100 = 31,   /* mono at 44.1 kHz */
    BITPOOL_MONO_48000 = 29,   /* mono at 48 kHz */
    BITPOOL_STEREO_44100 = 53, /* joint stereo at 44.1 kHz */
    BITPOOL_STEREO_48000 = 51, /* joint stereo at 48 kHz */
};

/* The numbers of SBC. */
enum CodecNumber : UBYTE
{
    BLOCKS_4 = 4,    /* the shortest block length */
    BLOCKS_8 = 8,    /* the second */
    BLOCKS_12 = 12,  /* the third */
    BLOCKS_16 = 16,  /* the longest */
    SUBBANDS_4 = 4,  /* the smaller number of subbands */
    SUBBANDS_8 = 8,  /* the larger, the one the source encodes with */
};

/* One bit field of the codec information: where it is and what is wrong with it. */
struct CodecField
{
    UBYTE octet;       /* 0 or 1: the octet of struct A2dpSbc it is in */
    UBYTE mask;        /* its bits */
    UBYTE ours;        /* the source's values */
    UBYTE invalid;     /* the error of none or several values */
    UBYTE unsupported; /* the error of a value the source does not have */
};

/* The bit fields, in the order their errors are reported (A2DP Table 5.5). */
static const struct CodecField fields[FIELD_COUNT] = {
    {0, A2DP_SBC_FREQUENCIES, SOURCE_FREQUENCIES, A2DP_INVALID_SAMPLING_FREQUENCY,
     A2DP_NOT_SUPPORTED_SAMPLING_FREQUENCY},
    {0, A2DP_SBC_MODES, SOURCE_MODES, A2DP_INVALID_CHANNEL_MODE, A2DP_NOT_SUPPORTED_CHANNEL_MODE},
    {1, A2DP_SBC_BLOCK_LENGTHS, A2DP_SBC_BLOCK_LENGTHS, A2DP_INVALID_BLOCK_LENGTH, A2DP_INVALID_BLOCK_LENGTH},
    {1, A2DP_SBC_SUBBANDS, A2DP_SBC_SUBBANDS_8, A2DP_INVALID_SUBBANDS, A2DP_NOT_SUPPORTED_SUBBANDS},
    {1, A2DP_SBC_ALLOCATIONS, A2DP_SBC_ALLOCATIONS, A2DP_INVALID_ALLOCATION_METHOD,
     A2DP_NOT_SUPPORTED_ALLOCATION_METHOD},
};

/* The source's preferences, best first. */
static const UBYTE modePreference[] = {A2DP_SBC_JOINT_STEREO, A2DP_SBC_STEREO, A2DP_SBC_MONO};
static const UBYTE blockPreference[] = {A2DP_SBC_BLOCKS_16, A2DP_SBC_BLOCKS_12, A2DP_SBC_BLOCKS_8, A2DP_SBC_BLOCKS_4};
static const UBYTE allocationPreference[] = {A2DP_SBC_LOUDNESS, A2DP_SBC_SNR};

/**
 * codec_write() - Write the media transport and media codec capabilities of an SBC information.
 * @sbc: the codec information
 * @buffer: room for struct AvdtpCapabilities
 *
 * Return: their length.
 */
static ULONG codec_write(const struct A2dpSbc *sbc, UBYTE *buffer)
{
    struct AvdtpCapabilities capabilities;

    capabilities.transport = AVDTP_CATEGORY_MEDIA_TRANSPORT;
    capabilities.empty = 0;
    capabilities.codec.category = AVDTP_CATEGORY_MEDIA_CODEC;
    capabilities.codec.length = (UBYTE)(sizeof(capabilities.codec) - AVDTP_CAPABILITY_HEADER);
    capabilities.codec.mediaType = (UBYTE)(AVDTP_MEDIA_AUDIO << AVDTP_MEDIA_SHIFT);
    capabilities.codec.codec = A2DP_CODEC_SBC;
    capabilities.codec.sbc = *sbc;
    audio_copy(buffer, (const UBYTE *)&capabilities, sizeof(capabilities));

    return sizeof(capabilities);
}

/**
 * codec_capabilities() - Write the capabilities of the source's endpoint.
 * @buffer: room for struct AvdtpCapabilities
 *
 * Return: their length.
 */
ULONG codec_capabilities(UBYTE *buffer)
{
    struct A2dpSbc sbc = {SOURCE_FREQUENCIES | SOURCE_MODES, SOURCE_BLOCKS_BANDS, A2DP_BITPOOL_LOWEST,
                          A2DP_BITPOOL_HIGHEST};

    return codec_write(&sbc, buffer);
}

/**
 * codec_configuration() - Write a configuration as service capabilities.
 * @sbc: the configuration
 * @buffer: room for struct AvdtpCapabilities
 *
 * Return: their length.
 */
ULONG codec_configuration(const struct A2dpSbc *sbc, UBYTE *buffer)
{
    return codec_write(sbc, buffer);
}

/**
 * bands_limit() - The highest bitpool SBC allows a channel mode and number of subbands (A2DP B.5.1).
 * @mode: the channel mode's bit
 * @subbands: the subbands' bit
 *
 * Return: the limit, at most A2DP_BITPOOL_HIGHEST.
 */
static ULONG bands_limit(UBYTE mode, UBYTE subbands)
{
    ULONG count = subbands == A2DP_SBC_SUBBANDS_4 ? SUBBANDS_4 : SUBBANDS_8;
    ULONG per = mode == A2DP_SBC_MONO || mode == A2DP_SBC_DUAL_CHANNEL ? BANDS_LIMIT_SINGLE : BANDS_LIMIT_DOUBLE;

    return count * per < A2DP_BITPOOL_HIGHEST ? count * per : A2DP_BITPOOL_HIGHEST;
}

/**
 * recommended() - The high-quality bitpool of A2DP Table 4.7 for a rate and channel mode.
 * @frequency: the sampling frequency's bit
 * @mode: the channel mode's bit
 *
 * Return: the bitpool; mono's for mono and dual channel, joint stereo's for the others.
 */
static UBYTE recommended(UBYTE frequency, UBYTE mode)
{
    BOOL single = (BOOL)(mode == A2DP_SBC_MONO || mode == A2DP_SBC_DUAL_CHANNEL);

    if (frequency == A2DP_SBC_48000)
    {
        return single ? BITPOOL_MONO_48000 : BITPOOL_STEREO_48000;
    }

    return single ? BITPOOL_MONO_44100 : BITPOOL_STEREO_44100;
}

/**
 * first_of() - The first preferred value that is offered.
 * @offered: the bits offered
 * @preference: the values, best first
 * @count: how many
 *
 * Return: its bit, 0 when none is offered.
 */
static UBYTE first_of(UBYTE offered, const UBYTE *preference, ULONG count)
{
    for (ULONG index = 0; index < count; index++)
    {
        if ((offered & preference[index]) != 0)
        {
            return preference[index];
        }
    }

    return 0;
}

/**
 * codec_find() - Find the SBC codec information in a sink's capabilities.
 * @capabilities: the service capabilities
 * @length: their length
 * @sbc: where the information goes
 *
 * Return: FALSE when the capabilities do not hold together, or their
 * first media codec capability is not SBC of audio with its four octets.
 */
static BOOL codec_find(const UBYTE *capabilities, ULONG length, struct A2dpSbc *sbc)
{
    struct Reader reader;

    reader_init(&reader, capabilities, length);
    while (reader_left(&reader) > 0)
    {
        UBYTE category = reader_u8(&reader);
        UBYTE size = reader_u8(&reader);
        const UBYTE *value = reader_bytes(&reader, size);

        if (value == NULL || reader_failed(&reader))
        {
            return FALSE;
        }
        if (category == AVDTP_CATEGORY_MEDIA_CODEC)
        {
            BOOL usable = (BOOL)(size >= AVDTP_CODEC_HEADER + sizeof(*sbc) &&
                                 (value[0] >> AVDTP_MEDIA_SHIFT) == AVDTP_MEDIA_AUDIO && value[1] == A2DP_CODEC_SBC);

            audio_copy((UBYTE *)sbc, value + AVDTP_CODEC_HEADER, usable ? sizeof(*sbc) : 0);
            return usable;
        }
    }

    return FALSE;
}

/**
 * choose_frequency() - The sampling frequency: the platform's when the sink has it, else the other the source has.
 * @offered: the sink's frequency bits, with the source's
 * @rate: the platform's rate in Hz
 *
 * Return: its bit, 0 when the two have none in common.
 */
static UBYTE choose_frequency(UBYTE offered, ULONG rate)
{
    UBYTE preferred = rate == AUDIO_SOURCE_RATE_48000 ? A2DP_SBC_48000 : A2DP_SBC_44100;
    UBYTE other = (UBYTE)(SOURCE_FREQUENCIES & ~preferred);

    if ((offered & preferred) != 0)
    {
        return preferred;
    }

    return (UBYTE)(offered & other);
}

/**
 * choose_bitpool() - The bitpool range: from the larger of 2 and the sink's minimum to the best both allow.
 * @sink: the sink's codec information
 * @chosen: the configuration so far: its rate and mode are chosen; the range goes here
 * @ceiling: the platform's highest bitpool, 0 for the recommended one
 *
 * Return: FALSE when the sink's range and the source's do not meet.
 */
static BOOL choose_bitpool(const struct A2dpSbc *sink, struct A2dpSbc *chosen, UBYTE ceiling)
{
    UBYTE mode = (UBYTE)(chosen->frequencyMode & A2DP_SBC_MODES);
    ULONG lowest = sink->minimum > A2DP_BITPOOL_LOWEST ? sink->minimum : A2DP_BITPOOL_LOWEST;
    ULONG highest = bands_limit(mode, (UBYTE)(chosen->blocksBands & A2DP_SBC_SUBBANDS));
    ULONG target = ceiling != 0 ? ceiling : recommended((UBYTE)(chosen->frequencyMode & A2DP_SBC_FREQUENCIES), mode);

    if (sink->maximum < highest)
    {
        highest = sink->maximum;
    }
    if (lowest > highest)
    {
        return FALSE;
    }
    target = target < lowest ? lowest : target;
    chosen->minimum = (UBYTE)lowest;
    chosen->maximum = (UBYTE)(target < highest ? target : highest);

    return TRUE;
}

/**
 * codec_choose() - Choose a configuration from a sink endpoint's capabilities.
 * @capabilities: the service capabilities its Get (All) Capabilities answer gave
 * @length: their length
 * @rate: the rate the platform's sound is in, Hz
 * @ceiling: the platform's highest bitpool, 0 for the recommended one
 * @chosen: where the configuration goes
 *
 * Return: FALSE when the endpoint offers no SBC configuration the source can stream.
 */
BOOL codec_choose(const UBYTE *capabilities, ULONG length, ULONG rate, UBYTE ceiling, struct A2dpSbc *chosen)
{
    struct A2dpSbc sink;

    if (!codec_find(capabilities, length, &sink))
    {
        return FALSE;
    }

    UBYTE offered = (UBYTE)(sink.frequencyMode & SOURCE_MODES);
    UBYTE frequency = choose_frequency((UBYTE)(sink.frequencyMode & SOURCE_FREQUENCIES), rate);
    UBYTE mode = first_of(offered, modePreference, sizeof(modePreference));
    UBYTE blocks = first_of(sink.blocksBands, blockPreference, sizeof(blockPreference));
    UBYTE allocation = first_of(sink.blocksBands, allocationPreference, sizeof(allocationPreference));

    if (frequency == 0 || mode == 0 || blocks == 0 || allocation == 0 || (sink.blocksBands & A2DP_SBC_SUBBANDS_8) == 0)
    {
        return FALSE;
    }
    chosen->frequencyMode = (UBYTE)(frequency | mode);
    chosen->blocksBands = (UBYTE)(blocks | A2DP_SBC_SUBBANDS_8 | allocation);

    return choose_bitpool(&sink, chosen, ceiling);
}

/**
 * single_bit() - Whether exactly one bit is set.
 * @bits: the bits
 *
 * Return: TRUE for one.
 */
static BOOL single_bit(UBYTE bits)
{
    return (BOOL)(bits != 0 && (bits & (bits - 1)) == 0);
}

/**
 * check_sbc() - Check a configuration's SBC codec information (A2DP 4.3.2, 5.1.3).
 * @sbc: the information
 *
 * Every field must have one value, and one the source has; the bitpools
 * must be within 2 to 250, the minimum no higher than the maximum or than
 * SBC allows the mode and subbands.
 *
 * Return: AVDTP_OK, or the A2DP error code of the first field that fails.
 */
static UBYTE check_sbc(const struct A2dpSbc *sbc)
{
    UBYTE octets[] = {sbc->frequencyMode, sbc->blocksBands};

    for (ULONG index = 0; index < FIELD_COUNT; index++)
    {
        UBYTE bits = (UBYTE)(octets[fields[index].octet] & fields[index].mask);

        if (!single_bit(bits))
        {
            return fields[index].invalid;
        }
        if ((bits & fields[index].ours) == 0)
        {
            return fields[index].unsupported;
        }
    }
    if (sbc->minimum < A2DP_BITPOOL_LOWEST || sbc->minimum > A2DP_BITPOOL_HIGHEST)
    {
        return A2DP_INVALID_MINIMUM_BITPOOL;
    }
    if (sbc->maximum < sbc->minimum || sbc->maximum > A2DP_BITPOOL_HIGHEST)
    {
        return A2DP_INVALID_MAXIMUM_BITPOOL;
    }
    if (sbc->minimum > bands_limit((UBYTE)(sbc->frequencyMode & A2DP_SBC_MODES), (UBYTE)(sbc->blocksBands & A2DP_SBC_SUBBANDS)))
    {
        return A2DP_NOT_SUPPORTED_MINIMUM_BITPOOL;
    }

    return AVDTP_OK;
}

/**
 * check_codec() - Check a configuration's media codec capability.
 * @value: the capability's value: media type, codec type, codec information
 * @length: its length
 * @sbc: where the SBC information goes
 *
 * Return: AVDTP_OK, or an enum AvdtpError.
 */
static UBYTE check_codec(const UBYTE *value, ULONG length, struct A2dpSbc *sbc)
{
    if (length < AVDTP_CODEC_HEADER)
    {
        return AVDTP_BAD_LENGTH;
    }
    if ((value[0] >> AVDTP_MEDIA_SHIFT) != AVDTP_MEDIA_AUDIO)
    {
        return AVDTP_UNSUPPORTED_CONFIGURATION;
    }
    if (value[1] != A2DP_CODEC_SBC)
    {
        return value[1] <= A2DP_CODEC_ATRAC || value[1] == A2DP_CODEC_VENDOR ? A2DP_NOT_SUPPORTED_CODEC_TYPE
                                                                           : A2DP_INVALID_CODEC_TYPE;
    }
    if (length != AVDTP_CODEC_HEADER + sizeof(*sbc))
    {
        return AVDTP_BAD_LENGTH;
    }
    audio_copy((UBYTE *)sbc, value + AVDTP_CODEC_HEADER, sizeof(*sbc));

    return check_sbc(sbc);
}

/**
 * check_category() - Check one service capability of a configuration.
 * @category: its service category
 * @value: its value
 * @length: its length
 * @reconfigure: it is in a Reconfigure, where only application services may be
 * @sbc: where the SBC information goes
 *
 * The media transport (Set Configuration only) and the media codec are
 * taken; content protection is no type the source supports; every other
 * service AVDTP defines is not offered, or no application service.
 *
 * Return: AVDTP_OK, or an enum AvdtpError.
 */
static UBYTE check_category(UBYTE category, const UBYTE *value, ULONG length, BOOL reconfigure, struct A2dpSbc *sbc)
{
    if (category == AVDTP_CATEGORY_NONE || category > AVDTP_CATEGORY_LAST)
    {
        return AVDTP_BAD_SERV_CATEGORY;
    }
    if (category == AVDTP_CATEGORY_MEDIA_CODEC)
    {
        return check_codec(value, length, sbc);
    }
    if (category == AVDTP_CATEGORY_CONTENT_PROTECTION)
    {
        return length < sizeof(UWORD) ? AVDTP_BAD_CP_FORMAT : A2DP_INVALID_CP_TYPE;
    }
    if (reconfigure)
    {
        return AVDTP_INVALID_CAPABILITIES;
    }
    if (category == AVDTP_CATEGORY_MEDIA_TRANSPORT)
    {
        return length == 0 ? AVDTP_OK : AVDTP_BAD_MEDIA_TRANSPORT_FORMAT;
    }

    return AVDTP_UNSUPPORTED_CONFIGURATION;
}

/**
 * check_missing() - Check that a configuration names what a stream needs.
 * @seen: the categories it named, a bit each
 * @reconfigure: it is a Reconfigure's, which needs only the media codec
 * @category: where the category that is missing goes
 *
 * Return: AVDTP_OK, or AVDTP_UNSUPPORTED_CONFIGURATION.
 */
static UBYTE check_missing(ULONG seen, BOOL reconfigure, UBYTE *category)
{
    if (!reconfigure && (seen & (1u << AVDTP_CATEGORY_MEDIA_TRANSPORT)) == 0)
    {
        *category = AVDTP_CATEGORY_MEDIA_TRANSPORT;
        return AVDTP_UNSUPPORTED_CONFIGURATION;
    }
    if ((seen & (1u << AVDTP_CATEGORY_MEDIA_CODEC)) == 0)
    {
        *category = AVDTP_CATEGORY_MEDIA_CODEC;
        return AVDTP_UNSUPPORTED_CONFIGURATION;
    }
    *category = AVDTP_CATEGORY_NONE;

    return AVDTP_OK;
}

/**
 * codec_check() - Check the service capabilities of a Set Configuration or a Reconfigure.
 * @capabilities: the capabilities
 * @length: their length
 * @reconfigure: they are a Reconfigure's
 * @sbc: where the SBC configuration goes
 * @category: where the service category that failed first goes; AVDTP_CATEGORY_NONE when none did
 *
 * A capability that runs past the end fails with BAD_LENGTH, a category
 * named twice with BAD_PAYLOAD_FORMAT (8.21.1: at most one of each).
 *
 * Return: AVDTP_OK, or an enum AvdtpError.
 */
UBYTE codec_check(const UBYTE *capabilities, ULONG length, BOOL reconfigure, struct A2dpSbc *sbc, UBYTE *category)
{
    struct Reader reader;
    ULONG seen = 0;

    reader_init(&reader, capabilities, length);
    while (reader_left(&reader) > 0)
    {
        *category = reader_u8(&reader);

        UBYTE size = reader_u8(&reader);
        const UBYTE *value = reader_bytes(&reader, size);
        ULONG bit = *category <= AVDTP_CATEGORY_LAST ? 1u << *category : 0;

        if (value == NULL || reader_failed(&reader))
        {
            return AVDTP_BAD_LENGTH;
        }
        if ((seen & bit) != 0)
        {
            return AVDTP_BAD_PAYLOAD_FORMAT;
        }

        UBYTE error = check_category(*category, value, size, reconfigure, sbc);

        if (error != AVDTP_OK)
        {
            return error;
        }
        seen |= bit;
    }

    return check_missing(seen, reconfigure, category);
}

/**
 * bit_position() - Which of a run of single-bit values, one bit apart, is set.
 * @bits: the bits
 * @first: the run's first value's bit
 * @count: how many values the run has
 *
 * Return: the first set one's index; the last index when none is set.
 */
static ULONG bit_position(UBYTE bits, UBYTE first, ULONG count)
{
    ULONG index = 0;

    while (index + 1 < count && (bits & (first << index)) == 0)
    {
        index++;
    }

    return index;
}

/**
 * codec_stream() - The numbers the platform's encoder is given for a configuration.
 * @sbc: the configuration
 * @ceiling: the platform's highest bitpool, 0 for the recommended one
 * @stream: where they go; the channel and MTU are left alone
 *
 * The bitpool is the ceiling within the configuration's range.
 */
void codec_stream(const struct A2dpSbc *sbc, UBYTE ceiling, struct AudioSourceStream *stream)
{
    static const UBYTE blocks[] = {BLOCKS_16, BLOCKS_12, BLOCKS_8, BLOCKS_4};
    static const UBYTE modes[] = {AUDIO_SOURCE_JOINT_STEREO, AUDIO_SOURCE_STEREO, AUDIO_SOURCE_DUAL_CHANNEL,
                                  AUDIO_SOURCE_MONO};
    UBYTE frequency = (UBYTE)(sbc->frequencyMode & A2DP_SBC_FREQUENCIES);
    UBYTE mode = (UBYTE)(sbc->frequencyMode & A2DP_SBC_MODES);
    UBYTE target = ceiling != 0 ? ceiling : recommended(frequency, mode);

    stream->rate = frequency == A2DP_SBC_48000 ? AUDIO_SOURCE_RATE_48000 : AUDIO_SOURCE_RATE_44100;
    stream->blocks = blocks[bit_position(sbc->blocksBands, A2DP_SBC_BLOCKS_16, sizeof(blocks))];
    stream->subbands = (sbc->blocksBands & A2DP_SBC_SUBBANDS_4) != 0 ? SUBBANDS_4 : SUBBANDS_8;
    stream->mode = modes[bit_position(mode, A2DP_SBC_JOINT_STEREO, sizeof(modes))];
    stream->allocation = (sbc->blocksBands & A2DP_SBC_SNR) != 0 ? AUDIO_SOURCE_SNR : AUDIO_SOURCE_LOUDNESS;
    stream->minimum = sbc->minimum;
    stream->maximum = sbc->maximum;
    target = target < sbc->minimum ? sbc->minimum : target;
    stream->bitpool = target < sbc->maximum ? target : sbc->maximum;
}
