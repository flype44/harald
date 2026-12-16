/* SPDX-License-Identifier: MPL-2.0 */
/*
 * AhiTone - the rig for the audio service (tests/README.md): play a tone
 * through an AHI audio mode, by default harald.audio's.
 *
 *     AhiTone [MODE=<audio ID in hexadecimal>] [SECONDS=<n>] [LEVEL=<percent>] [OUTPUT=<percent>] [RIGHT]
 *
 * A 440 Hz sine at LEVEL percent of full volume (10: quiet, for ears in
 * headphones) for SECONDS (5), in the middle, or with
 * RIGHT on the right side only. OUTPUT sets the mode's output volume
 * first, which harald.audio passes on as the sink's own volume. The
 * program says what it did in plain words and returns 0 when the tone
 * was played.
 */

#include <devices/ahi.h>
#include <dos/dos.h>
#include <dos/rdargs.h>
#include <exec/memory.h>
#include <proto/ahi.h>
#include <proto/dos.h>
#include <proto/exec.h>

#include <stdlib.h>

#define AHI_VERSION 4               /* the oldest ahi.device the program works with */
#define DEFAULT_MODE 0x0B1E0001UL   /* harald.audio's mode */
#define DEFAULT_SECONDS 5           /* how long the tone lasts */
#define MIX_RATE 44100UL            /* the mixing rate asked for */
#define TONE_HERTZ 440UL            /* the tone */
#define PERIOD_SAMPLES 100UL        /* samples of one period of the tone */
#define HALF_PERIOD 50              /* samples of half a period */
#define AMPLITUDE 30000             /* the sine's peak */
#define SINE_SCALE 4                /* Bhaskara's approximation: sin = 4x(h - x) / (5h*h/4 - x(h - x)), h a half period */
#define DEFAULT_LEVEL 10            /* the tone's volume in percent */
#define VOLUME_FULL 0x10000L        /* AHI's 1.0 */
#define PAN_MIDDLE 0x8000L          /* the middle */
#define PAN_RIGHT 0x10000L          /* the right side */
#define PERCENT 100                 /* OUTPUT is a percentage */
#define TICKS_PER_SECOND 50         /* Delay()'s ticks */
#define HEX_BASE 16                 /* MODE is hexadecimal */

struct Library *AHIBase;

/* The program's arguments. */
struct Arguments
{
    STRPTR mode;    /* MODE: the audio ID in hexadecimal, NULL for harald.audio's */
    LONG  *seconds; /* SECONDS, NULL for the default */
    LONG  *level;   /* LEVEL: the tone's volume in percent, NULL for the default */
    LONG  *output;  /* OUTPUT: the output volume in percent, NULL to leave it */
    LONG   right;   /* RIGHT: the tone goes to the right side only */
};

/**
 * tone_fill() - Write one period of a sine.
 * @samples: room for PERIOD_SAMPLES samples
 *
 * Bhaskara's approximation, good to a fifth of a percent, in whole numbers.
 */
static void tone_fill(WORD *samples)
{
    for (LONG index = 0; index < HALF_PERIOD; index++)
    {
        LONG product = index * (HALF_PERIOD - index);
        LONG value = AMPLITUDE * SINE_SCALE * product / (HALF_PERIOD * HALF_PERIOD * 5 / SINE_SCALE - product);

        samples[index] = (WORD)value;
        samples[index + HALF_PERIOD] = (WORD)-value;
    }
}

/**
 * tone_play() - Play the tone on an audio control for a time.
 * @control: the audio control, its sound 0 loaded
 * @arguments: the program's arguments
 * @seconds: how long
 *
 * Return: FALSE when AHI did not start playing.
 */
static BOOL tone_play(struct AHIAudioCtrl *control, const struct Arguments *arguments, LONG seconds)
{
    const struct TagItem play[] = {{AHIC_Play, TRUE}, {TAG_DONE, 0}};
    const struct TagItem stop[] = {{AHIC_Play, FALSE}, {TAG_DONE, 0}};

    if (arguments->output != NULL)
    {
        const struct TagItem volume[] = {{AHIC_OutputVolume, (ULONG)(*arguments->output * VOLUME_FULL / PERCENT)},
                                         {TAG_DONE, 0}};

        (void)AHI_ControlAudioA(control, (struct TagItem *)volume);
        Printf((STRPTR)"The output volume is set to %ld percent.\n", *arguments->output);
    }
    AHI_SetFreq(0, PERIOD_SAMPLES * TONE_HERTZ, control, AHISF_IMM);
    AHI_SetVol(0, (arguments->level != NULL ? *arguments->level : DEFAULT_LEVEL) * VOLUME_FULL / PERCENT,
               arguments->right ? PAN_RIGHT : PAN_MIDDLE, control, AHISF_IMM);
    AHI_SetSound(0, 0, 0, 0, control, AHISF_IMM);
    if (AHI_ControlAudioA(control, (struct TagItem *)play) != AHIE_OK)
    {
        return FALSE;
    }
    Printf((STRPTR)"Playing a %ld Hz tone for %ld seconds%s.\n", TONE_HERTZ, seconds,
           (ULONG)(arguments->right ? " on the right side" : ""));
    Delay(seconds * TICKS_PER_SECOND);
    (void)AHI_ControlAudioA(control, (struct TagItem *)stop);

    return TRUE;
}

/**
 * tone_run() - Allocate the mode, load the tone and play it.
 * @arguments: the program's arguments
 *
 * Return: RETURN_OK when the tone was played, RETURN_ERROR when the mode could not be had or did not play.
 */
static LONG tone_run(const struct Arguments *arguments)
{
    static WORD samples[PERIOD_SAMPLES];
    ULONG mode = arguments->mode != NULL ? strtoul((const char *)arguments->mode, NULL, HEX_BASE) : DEFAULT_MODE;
    const struct TagItem tags[] = {{AHIA_AudioID, mode}, {AHIA_MixFreq, MIX_RATE}, {AHIA_Channels, 1},
                                   {AHIA_Sounds, 1},     {TAG_DONE, 0}};
    struct AHISampleInfo sound = {AHIST_M16S, samples, PERIOD_SAMPLES};
    struct AHIAudioCtrl *control = AHI_AllocAudioA((struct TagItem *)tags);
    LONG rc = RETURN_ERROR;

    if (control == NULL)
    {
        Printf((STRPTR)"The audio mode %08lx cannot be allocated. Is its driver and mode file installed?\n", mode);
        return RETURN_ERROR;
    }
    tone_fill(samples);
    if (AHI_LoadSound(0, AHIST_SAMPLE, &sound, control) == AHIE_OK &&
        tone_play(control, arguments, arguments->seconds != NULL ? *arguments->seconds : DEFAULT_SECONDS))
    {
        Printf((STRPTR)"Done.\n");
        rc = RETURN_OK;
    }
    else
    {
        Printf((STRPTR)"The mode did not play.\n");
    }
    AHI_FreeAudio(control);

    return rc;
}

/**
 * main() - Play a tone through an AHI audio mode.
 *
 * Return: RETURN_OK, RETURN_ERROR when the tone was not played, RETURN_FAIL without ahi.device or with bad arguments.
 */
int main(void)
{
    struct Arguments arguments = {NULL, NULL, NULL, NULL, 0};
    struct RDArgs *parsed = ReadArgs((STRPTR)"MODE/K,SECONDS/K/N,LEVEL/K/N,OUTPUT/K/N,RIGHT/S", (LONG *)&arguments, NULL);
    struct MsgPort *port = CreateMsgPort();
    struct AHIRequest *request = port != NULL ? (struct AHIRequest *)CreateIORequest(port, sizeof(*request)) : NULL;
    LONG rc = RETURN_FAIL;

    if (parsed != NULL && request != NULL)
    {
        request->ahir_Version = AHI_VERSION;
        if (OpenDevice((STRPTR)AHINAME, AHI_NO_UNIT, (struct IORequest *)request, 0) == 0)
        {
            AHIBase = &request->ahir_Std.io_Device->dd_Library;
            rc = tone_run(&arguments);
            CloseDevice((struct IORequest *)request);
        }
        else
        {
            Printf((STRPTR)"ahi.device cannot be opened.\n");
        }
    }
    if (request != NULL)
    {
        DeleteIORequest((struct IORequest *)request);
    }
    if (port != NULL)
    {
        DeleteMsgPort(port);
    }
    if (parsed != NULL)
    {
        FreeArgs(parsed);
    }

    return rc;
}
