/* SPDX-License-Identifier: MPL-2.0 */
/*
 * sbc.c - the logic program for the SBC encoder (tests/README.md): audio/sbc.c, each step one call
 * or a run of frames.
 *
 *     LogicSbc @<file>       the steps, one a line, from a file
 *     LogicSbc <step>...     or as arguments
 *
 * Octets and samples go in and out in hexadecimal.
 *
 *     config=<frequency>,<blocks>,<subbands>,<mode>,<allocation>,<bitpool>
 *                            sbc_config_valid() as .valid, sbc_frame_size() as .size and
 *                            sbc_frame_samples() as .samples of a configuration, and
 *                            sbc_encoder_init() with it as .ready. The frequency is in Hz, the mode
 *                            mono, dual, stereo or joint, the allocation loudness or snr; another
 *                            frequency or word stands for a code no header has
 *     bitpool=<bitpool>      sbc_encoder_set_bitpool() as .accepted, and the frame size after it as .size
 *     encode=<frames>,<pcm>  sbc_encode() of that many frames, from samples of four hexadecimal digits
 *                            each (16 bits, two's complement), the channels interleaved: the frames'
 *                            octets one after the other as .octets.N, up to OCTETS_PER_LINE each, the
 *                            sizes sbc_encode() returned added up as .total, and whether it wrote past
 *                            the size it returned as .overrun
 *     allocate=<scale factors>
 *                            sbc_allocate() for the configuration of the last config step, of a
 *                            hexadecimal digit a scale factor, channel by channel, subband by subband:
 *                            its result as .valid and the bits in the same order as .bits, separated
 *                            by commas
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <emu68test/kv.h>
#include <emu68test/logic.h>

#include "audio/sbc.h"

#define HEX_PER_OCTET 2u        /* hexadecimal digits in an octet */
#define HEX_PER_SAMPLE 4u       /* hexadecimal digits in a sample */
#define HEX_BASE 16u            /* a hexadecimal digit's values */
#define DECIMAL_BASE 10         /* strtoul: decimal */
#define NIBBLE_BITS 4u          /* bits in a hexadecimal digit */
#define LETTER_DIGIT_BASE 10u   /* the value of the digit 'a' */
#define SCRIPT_STEPS_MAX 256    /* steps in a script file */
#define FRAMES_MAX 48u          /* frames an encode step takes */
#define OCTETS_PER_LINE 128u    /* octets a .octets.N line carries */
#define GUARD_SIZE 16u          /* octets after a frame's room that the encoder must leave alone */
#define GUARD_FILL 0xA5u        /* what they hold */
#define NAME_TEXT 24u           /* room for a fact's name such as .octets.123 */
#define BITS_TEXT 64u           /* room for .bits: 16 numbers of up to two digits and their commas */
#define FREQUENCY_UNKNOWN 4u    /* the code of a frequency no header has */
#define BYTE_MAX 255u           /* the largest number a UBYTE field takes */
#define HERTZ_MAX 1000000u      /* the largest frequency a config step takes */
#define SUBBANDS_FEW 4u         /* the smaller subband count: an allocate step for a configuration with another
                                   count than 8 takes 4 a channel */
#define SAMPLE_COUNT_MAX (FRAMES_MAX * SBC_BLOCKS_MAX * SBC_SUBBANDS_MAX * SBC_CHANNELS_MAX) /* samples a step takes */

/* What the steps work on. */
struct SbcProgram
{
    struct SbcConfig config;                              /* the last config step's */
    struct SbcEncoder encoder;                            /* set up with it */
    WORD pcm[SAMPLE_COUNT_MAX];                           /* an encode step's samples */
    UBYTE frames[FRAMES_MAX * SBC_FRAME_SIZE_MAX];        /* its frames */
    UBYTE room[SBC_FRAME_SIZE_MAX + GUARD_SIZE];          /* where one frame is made, with the guard behind it */
};

static const ULONG frequencies[] = {16000, 32000, 44100, 48000}; /* in the order of enum SbcFrequency */
static const char *const modes[] = {"mono", "dual", "stereo", "joint"}; /* in the order of enum SbcMode */
static const char *const allocations[] = {"loudness", "snr"};      /* in the order of enum SbcAllocation */

/**
 * hex_value() - The value of a hexadecimal digit.
 * @digit: the character
 *
 * Return: 0 to 15, or HEX_BASE for a character that is no digit.
 */
static ULONG hex_value(char digit)
{
    if (digit >= '0' && digit <= '9')
    {
        return (ULONG)(digit - '0');
    }
    if (digit >= 'a' && digit <= 'f')
    {
        return (ULONG)(digit - 'a') + LETTER_DIGIT_BASE;
    }
    if (digit >= 'A' && digit <= 'F')
    {
        return (ULONG)(digit - 'A') + LETTER_DIGIT_BASE;
    }

    return HEX_BASE;
}

/**
 * take_number() - Take a decimal number and the comma after it off a step's operands.
 * @cursor: the operands; moved behind the comma
 * @value: where the number goes
 * @max: the largest it may be
 *
 * Return: FALSE for no number, one above @max, or no comma after it.
 */
static BOOL take_number(const char **cursor, ULONG *value, ULONG max)
{
    char *end = NULL;
    unsigned long number = strtoul(*cursor, &end, DECIMAL_BASE);

    if (end == *cursor || *end != ',' || number > max)
    {
        return FALSE;
    }
    *value = (ULONG)number;
    *cursor = end + 1;

    return TRUE;
}

/**
 * take_last() - Take a decimal number that is all that is left of a step's operands.
 * @text: the operands left, or NULL
 * @value: where the number goes
 * @max: the largest it may be
 *
 * Return: FALSE for anything else, or a number above @max.
 */
static BOOL take_last(const char *text, ULONG *value, ULONG max)
{
    char *end = NULL;
    unsigned long number = text != NULL ? strtoul(text, &end, DECIMAL_BASE) : 0;

    if (text == NULL || end == text || *end != '\0' || number > max)
    {
        return FALSE;
    }
    *value = (ULONG)number;

    return TRUE;
}

/**
 * take_word() - Take a word and the comma after it off a step's operands, as its place in a list.
 * @cursor: the operands; moved behind the comma
 * @words: the list
 * @count: its length
 *
 * Return: the word's place, @count for a word not in the list.
 */
static ULONG take_word(const char **cursor, const char *const *words, ULONG count)
{
    const char *comma = strchr(*cursor, ',');
    size_t length = comma != NULL ? (size_t)(comma - *cursor) : strlen(*cursor);
    ULONG found = count;

    for (ULONG index = 0; index < count; index++)
    {
        if (strlen(words[index]) == length && strncmp(words[index], *cursor, length) == 0)
        {
            found = index;
        }
    }
    *cursor = comma != NULL ? comma + 1 : *cursor + length;

    return found;
}

/**
 * frequency_code() - The code of a sampling frequency.
 * @hertz: the frequency in Hz
 *
 * Return: its enum SbcFrequency, or FREQUENCY_UNKNOWN for one no header has.
 */
static ULONG frequency_code(ULONG hertz)
{
    for (ULONG index = 0; index < LOGIC_COUNT_OF(frequencies); index++)
    {
        if (frequencies[index] == hertz)
        {
            return index;
        }
    }

    return FREQUENCY_UNKNOWN;
}

/**
 * step_config() - sbc_config_valid(), sbc_frame_size(), sbc_frame_samples() and sbc_encoder_init().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: frequency, blocks, subbands, mode, allocation and bitpool
 *
 * Return: FALSE for operands of another shape.
 */
static BOOL step_config(void *context, const char *prefix, const char *operands)
{
    struct SbcProgram *program = context;
    ULONG hertz;
    ULONG blocks;
    ULONG subbands;
    ULONG mode;
    ULONG allocation;
    ULONG bitpool;

    if (operands == NULL || !take_number(&operands, &hertz, HERTZ_MAX) || !take_number(&operands, &blocks, BYTE_MAX) ||
        !take_number(&operands, &subbands, BYTE_MAX))
    {
        return FALSE;
    }
    mode = take_word(&operands, modes, LOGIC_COUNT_OF(modes));
    allocation = take_word(&operands, allocations, LOGIC_COUNT_OF(allocations));
    if (!take_last(operands, &bitpool, BYTE_MAX))
    {
        return FALSE;
    }
    program->config = (struct SbcConfig){(enum SbcFrequency)frequency_code(hertz), (UBYTE)blocks, (UBYTE)subbands,
                                         (enum SbcMode)mode, (enum SbcAllocation)allocation, (UBYTE)bitpool};
    logic_print_flag(prefix, ".valid", sbc_config_valid(&program->config));
    logic_print_number(prefix, ".size", sbc_frame_size(&program->config));
    logic_print_number(prefix, ".samples", sbc_frame_samples(&program->config));
    logic_print_flag(prefix, ".ready", sbc_encoder_init(&program->encoder, &program->config));

    return TRUE;
}

/**
 * step_bitpool() - sbc_encoder_set_bitpool().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the bitpool
 *
 * Return: FALSE for anything but a number up to BYTE_MAX.
 */
static BOOL step_bitpool(void *context, const char *prefix, const char *operands)
{
    struct SbcProgram *program = context;
    ULONG bitpool;

    if (!take_last(operands, &bitpool, BYTE_MAX))
    {
        return FALSE;
    }
    logic_print_flag(prefix, ".accepted", sbc_encoder_set_bitpool(&program->encoder, (UBYTE)bitpool));
    logic_print_number(prefix, ".size", program->encoder.frameSize);

    return TRUE;
}

/**
 * take_samples() - Take samples of four hexadecimal digits each, exactly as many as there are.
 * @text: the digits
 * @pcm: where the samples go
 * @count: how many there must be
 *
 * Return: FALSE for another number of digits, or a character that is no digit.
 */
static BOOL take_samples(const char *text, WORD *pcm, ULONG count)
{
    if (strlen(text) != count * HEX_PER_SAMPLE)
    {
        return FALSE;
    }
    for (ULONG index = 0; index < count; index++)
    {
        ULONG value = 0;

        for (ULONG digit = 0; digit < HEX_PER_SAMPLE; digit++)
        {
            ULONG nibble = hex_value(text[index * HEX_PER_SAMPLE + digit]);

            if (nibble == HEX_BASE)
            {
                return FALSE;
            }
            value = (value << NIBBLE_BITS) | nibble;
        }
        pcm[index] = (WORD)(UWORD)value;
    }

    return TRUE;
}

/**
 * print_octets() - Print octets as .octets.N, OCTETS_PER_LINE to a line, in hexadecimal.
 * @prefix: the step's prefix
 * @octets: the octets
 * @count: how many
 */
static void print_octets(const char *prefix, const UBYTE *octets, ULONG count)
{
    char text[OCTETS_PER_LINE * HEX_PER_OCTET + 1u];
    char name[NAME_TEXT];

    for (ULONG line = 0; line * OCTETS_PER_LINE < count; line++)
    {
        ULONG first = line * OCTETS_PER_LINE;
        ULONG last = first + OCTETS_PER_LINE < count ? first + OCTETS_PER_LINE : count;

        for (ULONG index = first; index < last; index++)
        {
            sprintf(text + (index - first) * HEX_PER_OCTET, "%02x", octets[index]);
        }
        text[(last - first) * HEX_PER_OCTET] = '\0';
        snprintf(name, sizeof(name), ".octets.%lu", (unsigned long)line);
        logic_print_text(prefix, name, text);
    }
}

/**
 * encode_one() - Encode one frame in the room behind which the guard lies, and keep it.
 * @program: the program
 * @pcm: the frame's samples
 * @to: where the frame is kept
 * @overrun: set when the encoder wrote past the size it returned
 *
 * Return: the size sbc_encode() returned.
 */
static ULONG encode_one(struct SbcProgram *program, const WORD *pcm, UBYTE *to, BOOL *overrun)
{
    ULONG size;

    memset(program->room, GUARD_FILL, sizeof(program->room));
    size = sbc_encode(&program->encoder, pcm, program->room);
    for (ULONG index = size; index < sizeof(program->room); index++)
    {
        *overrun = (BOOL)(*overrun || program->room[index] != GUARD_FILL);
    }
    memcpy(to, program->room, size <= SBC_FRAME_SIZE_MAX ? size : SBC_FRAME_SIZE_MAX);

    return size;
}

/**
 * step_encode() - sbc_encode() of a run of frames.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the frame count and the samples
 *
 * Return: FALSE for more than FRAMES_MAX frames, or samples that are not exactly the frames'.
 */
static BOOL step_encode(void *context, const char *prefix, const char *operands)
{
    struct SbcProgram *program = context;
    ULONG frames;
    ULONG perFrame = sbc_frame_samples(&program->config) * (program->config.mode == SBC_MODE_MONO ? 1u : 2u);
    ULONG total = 0;
    BOOL overrun = FALSE;

    if (operands == NULL || !take_number(&operands, &frames, FRAMES_MAX) ||
        !take_samples(operands, program->pcm, frames * perFrame))
    {
        return FALSE;
    }
    for (ULONG frame = 0; frame < frames; frame++)
    {
        total += encode_one(program, &program->pcm[frame * perFrame], &program->frames[total], &overrun);
    }
    logic_print_number(prefix, ".total", total);
    logic_print_flag(prefix, ".overrun", overrun);
    print_octets(prefix, program->frames, total);

    return TRUE;
}

/**
 * print_bits() - Print a bit allocation as .bits: the numbers channel by channel, separated by commas.
 * @prefix: the step's prefix
 * @bits: the allocation
 * @channels: how many channels to print
 * @subbands: how many subbands of each
 */
static void print_bits(const char *prefix, UBYTE bits[SBC_CHANNELS_MAX][SBC_SUBBANDS_MAX], ULONG channels,
                       ULONG subbands)
{
    char text[BITS_TEXT] = "";

    for (ULONG index = 0; index < channels * subbands; index++)
    {
        size_t used = strlen(text);

        snprintf(text + used, sizeof(text) - used, index > 0 ? ",%u" : "%u",
                 (unsigned int)bits[index / subbands][index % subbands]);
    }
    logic_print_text(prefix, ".bits", text);
}

/**
 * step_allocate() - sbc_allocate().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the scale factors, a hexadecimal digit each, channel by channel
 *
 * Return: FALSE for another number of digits than the configuration has scale factors.
 */
static BOOL step_allocate(void *context, const char *prefix, const char *operands)
{
    struct SbcProgram *program = context;
    ULONG channels = program->config.mode == SBC_MODE_MONO ? 1u : SBC_CHANNELS_MAX;
    ULONG subbands = program->config.subbands == SBC_SUBBANDS_MAX ? SBC_SUBBANDS_MAX : SUBBANDS_FEW;
    UBYTE scaleFactors[SBC_CHANNELS_MAX][SBC_SUBBANDS_MAX] = {{0}};
    UBYTE bits[SBC_CHANNELS_MAX][SBC_SUBBANDS_MAX] = {{0}};

    if (operands == NULL || strlen(operands) != channels * subbands)
    {
        return FALSE;
    }
    for (ULONG index = 0; index < channels * subbands; index++)
    {
        ULONG value = hex_value(operands[index]);

        if (value == HEX_BASE)
        {
            return FALSE;
        }
        scaleFactors[index / subbands][index % subbands] = (UBYTE)value;
    }
    logic_print_flag(prefix, ".valid", sbc_allocate(&program->config, scaleFactors, bits));
    print_bits(prefix, bits, channels, subbands);

    return TRUE;
}

/**
 * print_state() - Print the state after a step: the steps print what they found themselves.
 * @context: unused
 * @prefix: the step's prefix
 */
static void print_state(const void *context, const char *prefix)
{
    (void)context;
    (void)prefix;
}

static const struct LogicStep steps[] = {
    {"config", step_config},
    {"bitpool", step_bitpool},
    {"encode", step_encode},
    {"allocate", step_allocate},
};

static const struct LogicProgram logicProgram = {"sbc", steps, LOGIC_COUNT_OF(steps), print_state};

/**
 * read_script() - Read a script file's lines as arguments.
 * @name: the file's name
 * @arguments: where the arguments go, from index 1
 * @max: how many fit there
 *
 * Return: the argument count with the program's name, 0 when the file cannot be read.
 */
static int read_script(const char *name, char **arguments, int max)
{
    FILE *file = fopen(name, "rb");
    long size = 0;
    char *text;
    int count = 1;

    if (file == NULL)
    {
        return 0;
    }
    if (fseek(file, 0, SEEK_END) == 0)
    {
        size = ftell(file);
        rewind(file);
    }
    text = size > 0 ? malloc((size_t)size + 1) : NULL;
    if (text == NULL || fread(text, 1, (size_t)size, file) != (size_t)size)
    {
        fclose(file);
        return 0;
    }
    fclose(file);
    text[size] = '\0';
    for (char *line = strtok(text, "\r\n"); line != NULL && count < max; line = strtok(NULL, "\r\n"))
    {
        arguments[count++] = line;
    }

    return count;
}

/**
 * main() - Take the steps.
 * @argc: the argument count
 * @argv: the steps, or @<file> naming a file of them
 *
 * Return: logic_main()'s return code; KV_RC_ENVIRONMENT without a readable script.
 */
int main(int argc, char **argv)
{
    static char *script[SCRIPT_STEPS_MAX];
    static struct SbcProgram program;

    if (argc == 2 && argv[1][0] == '@')
    {
        script[0] = argv[0];
        argc = read_script(argv[1] + 1, script, SCRIPT_STEPS_MAX);
        argv = script;
    }
    if (argc == 0)
    {
        kv_begin("sbc");
        kv_environment("the script cannot be read");
        return kv_end(KV_RC_ENVIRONMENT);
    }

    return logic_main(&logicProgram, &program, argc, argv);
}
