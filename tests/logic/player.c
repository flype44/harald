/* SPDX-License-Identifier: MPL-2.0 */
/*
 * player.c - the logic program for the player (tests/README.md): the player (audio/player.h) with a scripted
 * platform send function around it.
 *
 *     LogicPlayer @<file>       the steps, one a line, from a file
 *     LogicPlayer <step>...     or as arguments
 *
 * Numbers are decimal or 0x hexadecimal; sound goes in as hexadecimal, four digits a sample (16 bits, two's
 * complement), left then right, and is handed to the player in a buffer of exactly its size, so that a read past
 * it is the host build's to find. Each step, then the state after it as step.N.*:
 *
 *     init                         player_init() again
 *     start=<rate>,<mtu>,<blocks>,<subbands>,<mode>,<allocation>,<bitpool>
 *                                  player_start() with a stream on the platform's channel (PLATFORM_CHANNEL); the
 *                                  mode and the allocation are the codes of enum AudioSourceMode and
 *                                  enum AudioSourceAllocation; its result as step.N.accepted
 *     stop                         player_stop()
 *     samples=<gain>:<hex>         player_samples() with that sound: one sample frame is eight digits
 *     writable                     player_writable()
 *     answers=<letters>            what the platform's send says to the next sends, a letter each: d done,
 *                                  f full, x failed; replaces what is left of an earlier list
 *     channel=<done|full|failed>   what it says once the list is used up (done at the start)
 *
 * After each step: sent, dropped, queued (packets that wait), carried and filled (sample frames and SBC frames kept
 * back), timestamp, sequence, active, and the player's frame_size, frame_samples and per_packet; and the sends the
 * step made, in order, as call.K = "<send|full|failed> <channel> <length>" with the packet's octets, 128 to a
 * line, as call.K.octets.N; calls is how many there were (the octets of the first PACKETS_MAX are kept).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <emu68test/kv.h>
#include <emu68test/logic.h>

#include "audio/player.h"

#define PLATFORM_CHANNEL 42u    /* the stream's media channel */
#define PACKETS_MAX 64u         /* sends kept for one step */
#define ANSWERS_MAX 64u         /* letters an answers step takes */
#define OCTETS_PER_LINE 128u    /* octets a .octets.N line carries */
#define START_NUMBERS 7u        /* numbers a start step takes */
#define GAIN_TEXT 16u           /* room for a step's gain */
#define HEX_PER_OCTET 2u        /* hexadecimal digits in an octet */
#define HEX_PER_SAMPLE 4u       /* hexadecimal digits in a sample */
#define HEX_BASE 16u            /* a hexadecimal digit's values */
#define NIBBLE_BITS 4u          /* bits in a hexadecimal digit */
#define LETTER_DIGIT_BASE 10u   /* the value of the digit 'a' */
#define BYTE_MAX 255u           /* the largest number a UBYTE field takes */
#define FIRST_BYTE_FIELD 2u     /* the first of a start step's numbers that is a UBYTE */
#define SCRIPT_STEPS_MAX 256    /* steps in a script file */
#define CALL_TEXT 48u           /* room for a send as text */

/* One send the platform was asked for. */
struct SentPacket
{
    UBYTE result;                  /* what the platform said: an enum PlayerSend */
    ULONG channel;                 /* the channel it was asked to send on */
    UWORD length;                  /* the packet's length */
    UBYTE data[PLAYER_PACKET_MAX]; /* the packet */
};

/* What the steps work on. */
struct PlayerProgram
{
    struct Player player;                  /* the player under test */
    ULONG callCount;                       /* sends in this step, however many were kept */
    struct SentPacket calls[PACKETS_MAX];  /* the first PACKETS_MAX of them */
    char answers[ANSWERS_MAX];             /* the scripted answers, as letters */
    ULONG answerCount;                     /* how many */
    ULONG answerNext;                      /* the next to give */
    UBYTE steady;                          /* what is said when the script is used up: an enum PlayerSend */
};

static const char *const resultWords[] = {"send", "full", "failed"}; /* in the order of enum PlayerSend */
static const char *const channelWords[] = {"done", "full", "failed"}; /* the same, as a channel step names them */
static const char answerLetters[] = {'d', 'f', 'x'};                  /* the same, as an answers step spells them */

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
 * read_sound() - Read stereo sound into a buffer of exactly its size.
 * @text: eight hexadecimal digits a sample frame, possibly none
 * @frames: where the number of sample frames goes
 *
 * Return: the buffer, to be freed; NULL for a text that is not whole sample frames, or without memory.
 */
static WORD *read_sound(const char *text, ULONG *frames)
{
    ULONG perFrame = PLAYER_CHANNELS * HEX_PER_SAMPLE;
    ULONG count = (ULONG)strlen(text) / perFrame;
    WORD *pcm = strlen(text) % perFrame == 0 ? malloc(count > 0 ? count * PLAYER_CHANNELS * sizeof(WORD) : 1) : NULL;

    if (pcm != NULL && !take_samples(text, pcm, count * PLAYER_CHANNELS))
    {
        free(pcm);
        return NULL;
    }
    *frames = count;

    return pcm;
}

/**
 * next_answer() - What the platform's send says now.
 * @state: the program
 *
 * Return: the next scripted answer, or the steady one when the script is used up; an enum PlayerSend.
 */
static UBYTE next_answer(struct PlayerProgram *state)
{
    if (state->answerNext >= state->answerCount)
    {
        return state->steady;
    }
    char letter = state->answers[state->answerNext++];

    for (UBYTE result = 0; result < LOGIC_COUNT_OF(answerLetters); result++)
    {
        if (answerLetters[result] == letter)
        {
            return result;
        }
    }

    return PLAYER_SEND_FAILED;
}

/**
 * platform_send() - The player's send function: keep what it was asked and answer as the script says.
 * @context: the program
 * @channel: the channel
 * @data: the packet
 * @length: its length in octets
 *
 * Return: an enum PlayerSend.
 */
static UBYTE platform_send(APTR context, ULONG channel, const UBYTE *data, ULONG length)
{
    struct PlayerProgram *state = context;
    UBYTE result = next_answer(state);

    if (state->callCount < PACKETS_MAX)
    {
        struct SentPacket *call = &state->calls[state->callCount];

        call->result = result;
        call->channel = channel;
        call->length = (UWORD)length;
        memcpy(call->data, data, length < PLAYER_PACKET_MAX ? length : PLAYER_PACKET_MAX);
    }
    state->callCount++;

    return result;
}

/**
 * step_init() - player_init().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: none
 *
 * Return: FALSE for operands.
 */
static BOOL step_init(void *context, const char *prefix, const char *operands)
{
    struct PlayerProgram *state = context;

    (void)prefix;
    if (operands != NULL)
    {
        return FALSE;
    }
    player_init(&state->player, platform_send, state);

    return TRUE;
}

/**
 * step_start() - player_start().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: rate, mtu, blocks, subbands, mode, allocation and bitpool
 *
 * Return: FALSE for operands of another shape, or a field that does not fit its octet.
 */
static BOOL step_start(void *context, const char *prefix, const char *operands)
{
    struct PlayerProgram *state = context;
    ULONG numbers[START_NUMBERS];

    if (!logic_numbers(operands, numbers, START_NUMBERS))
    {
        return FALSE;
    }
    for (ULONG index = FIRST_BYTE_FIELD; index < START_NUMBERS; index++)
    {
        if (numbers[index] > BYTE_MAX)
        {
            return FALSE;
        }
    }

    const struct AudioSourceStream stream = {
        .channel = PLATFORM_CHANNEL,
        .mtu = numbers[1],
        .rate = numbers[0],
        .blocks = (UBYTE)numbers[2],
        .subbands = (UBYTE)numbers[3],
        .mode = (UBYTE)numbers[4],
        .allocation = (UBYTE)numbers[5],
        .bitpool = (UBYTE)numbers[6],
        .minimum = (UBYTE)numbers[6],
        .maximum = (UBYTE)numbers[6],
    };

    logic_print_flag(prefix, ".accepted", player_start(&state->player, &stream));

    return TRUE;
}

/**
 * step_stop() - player_stop().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: none
 *
 * Return: FALSE for operands.
 */
static BOOL step_stop(void *context, const char *prefix, const char *operands)
{
    struct PlayerProgram *state = context;

    (void)prefix;
    if (operands != NULL)
    {
        return FALSE;
    }
    player_stop(&state->player);

    return TRUE;
}

/**
 * step_samples() - player_samples().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the gain, ':' and the sound
 *
 * Return: FALSE for operands of another shape.
 */
static BOOL step_samples(void *context, const char *prefix, const char *operands)
{
    struct PlayerProgram *state = context;
    const char *colon = operands != NULL ? strchr(operands, ':') : NULL;
    char text[GAIN_TEXT];
    ULONG gain;
    ULONG frames;

    (void)prefix;
    if (colon == NULL || (size_t)(colon - operands) >= sizeof(text))
    {
        return FALSE;
    }
    memcpy(text, operands, (size_t)(colon - operands));
    text[colon - operands] = '\0';
    if (!logic_numbers(text, &gain, 1))
    {
        return FALSE;
    }

    WORD *pcm = read_sound(colon + 1, &frames);

    if (pcm == NULL)
    {
        return FALSE;
    }
    player_samples(&state->player, pcm, frames, gain);
    free(pcm);

    return TRUE;
}

/**
 * step_writable() - player_writable().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: none
 *
 * Return: FALSE for operands.
 */
static BOOL step_writable(void *context, const char *prefix, const char *operands)
{
    struct PlayerProgram *state = context;

    (void)prefix;
    if (operands != NULL)
    {
        return FALSE;
    }
    player_writable(&state->player);

    return TRUE;
}

/**
 * step_answers() - Script the platform's next answers.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: a letter each: d, f or x
 *
 * Return: FALSE for more than ANSWERS_MAX letters, or a letter that is none of those.
 */
static BOOL step_answers(void *context, const char *prefix, const char *operands)
{
    struct PlayerProgram *state = context;
    ULONG count = operands != NULL ? (ULONG)strlen(operands) : ANSWERS_MAX + 1u;

    (void)prefix;
    if (count > ANSWERS_MAX)
    {
        return FALSE;
    }
    for (ULONG index = 0; index < count; index++)
    {
        if (memchr(answerLetters, operands[index], sizeof(answerLetters)) == NULL)
        {
            return FALSE;
        }
    }
    memcpy(state->answers, operands, count);
    state->answerCount = count;
    state->answerNext = 0;

    return TRUE;
}

/**
 * step_channel() - Script what the platform says when the answers are used up.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: done, full or failed
 *
 * Return: FALSE for another word.
 */
static BOOL step_channel(void *context, const char *prefix, const char *operands)
{
    struct PlayerProgram *state = context;

    (void)prefix;
    for (UBYTE result = 0; operands != NULL && result < LOGIC_COUNT_OF(channelWords); result++)
    {
        if (strcmp(operands, channelWords[result]) == 0)
        {
            state->steady = result;
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * print_call() - Print one send: its result, channel and length, and its octets.
 * @prefix: the step's prefix
 * @index: the send's place in the step
 * @call: the send
 */
static void print_call(const char *prefix, ULONG index, const struct SentPacket *call)
{
    char key[LOGIC_KEY_TEXT];
    char text[CALL_TEXT];
    char line[OCTETS_PER_LINE * HEX_PER_OCTET + 1u];

    logic_key(key, prefix, ".call.%lu", (unsigned long)index);
    snprintf(text, sizeof(text), "%s %lu %u", resultWords[call->result], (unsigned long)call->channel,
             (unsigned int)call->length);
    kv_str(key, text);
    for (ULONG first = 0; first < call->length; first += OCTETS_PER_LINE)
    {
        ULONG last = first + OCTETS_PER_LINE < call->length ? first + OCTETS_PER_LINE : call->length;

        for (ULONG octet = first; octet < last; octet++)
        {
            sprintf(line + (octet - first) * HEX_PER_OCTET, "%02x", call->data[octet]);
        }
        logic_key(key, prefix, ".call.%lu.octets.%lu", (unsigned long)index, (unsigned long)(first / OCTETS_PER_LINE));
        kv_str(key, line);
    }
}

/**
 * print_state() - Print the player's state and the sends of the step, and forget them.
 * @context: the program
 * @prefix: the step's prefix
 */
static void print_state(const void *context, const char *prefix)
{
    struct PlayerProgram *state = (struct PlayerProgram *)context;
    const struct Player *player = &state->player;

    logic_print_number(prefix, ".sent", player->sent);
    logic_print_number(prefix, ".dropped", player->dropped);
    logic_print_number(prefix, ".queued", player->count);
    logic_print_number(prefix, ".carried", player->carried);
    logic_print_number(prefix, ".filled", player->filled);
    logic_print_number(prefix, ".timestamp", player->timestamp);
    logic_print_number(prefix, ".sequence", player->sequence);
    logic_print_flag(prefix, ".active", player->active);
    logic_print_number(prefix, ".frame_size", player->frameSize);
    logic_print_number(prefix, ".frame_samples", player->frameSamples);
    logic_print_number(prefix, ".per_packet", player->perPacket);
    logic_print_number(prefix, ".calls", state->callCount);
    for (ULONG index = 0; index < state->callCount && index < PACKETS_MAX; index++)
    {
        print_call(prefix, index, &state->calls[index]);
    }
    state->callCount = 0;
}

static const struct LogicStep steps[] = {
    {"init", step_init},
    {"start", step_start},
    {"stop", step_stop},
    {"samples", step_samples},
    {"writable", step_writable},
    {"answers", step_answers},
    {"channel", step_channel},
};

static const struct LogicProgram logicProgram = {"player", steps, LOGIC_COUNT_OF(steps), print_state};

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
    static struct PlayerProgram program;

    if (argc == 2 && argv[1][0] == '@')
    {
        script[0] = argv[0];
        argc = read_script(argv[1] + 1, script, SCRIPT_STEPS_MAX);
        argv = script;
    }
    if (argc == 0)
    {
        kv_begin("player");
        kv_environment("the script cannot be read");
        return kv_end(KV_RC_ENVIRONMENT);
    }
    player_init(&program.player, platform_send, &program);

    return logic_main(&logicProgram, &program, argc, argv);
}
