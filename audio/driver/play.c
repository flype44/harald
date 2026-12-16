/* SPDX-License-Identifier: MPL-2.0 */
/*
 * play.c - the process of a playback of harald.audio.
 *
 * Once a pass it calls AHI's player and mixer, turns what the mixer made
 * into 16-bit stereo, hands that to the audio service and waits until the
 * pass's samples are due. Time is counted in samples: a pass of n sample
 * frames makes the next one due n / rate seconds later on the E clock,
 * with the remainder carried, so the rate is exact over any length of
 * time. A process that falls behind by more than CATCH_UP_LIMIT plays on
 * from now instead of running after the lost time.
 */

#include <devices/ahi.h>
#include <dos/dostags.h>
#include <exec/execbase.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <proto/timer.h>
#include <proto/utility.h>

#include "audio/driver/driver_private.h"

#define ABSOLUTE_EXEC_BASE 4u    /* where exec.library's base is kept */
#define CATCH_UP_LIMIT 10u       /* a process this many passes behind gives the lost time up */
#define MICROS_PER_MILLI 1000u   /* microseconds in a millisecond, and milliseconds in a second */
#define HIFI_SHIFT 16u           /* a HiFi sample's 16 bits of sound are its upper ones */

/* How AHI's pre-timer and post-timer are called: the audio control in A2. */
typedef BOOL (*PreTimer)(struct AHIAudioCtrlDrv *control asm("a2"));
typedef void (*PostTimer)(struct AHIAudioCtrlDrv *control asm("a2"));

/**
 * play_collect() - Take back what the service has replied.
 * @playback: the playback
 */
static void play_collect(struct Playback *playback)
{
    struct ExecBase *SysBase = playback->base->sysBase;
    struct Message *message;

    while ((message = GetMsg(playback->port)) != NULL)
    {
        ((struct DriverBlock *)message)->busy = FALSE;
    }
}

/**
 * play_send() - Hand a message to the service, if it is there.
 * @playback: the playback
 * @block: the message, not busy
 * @kind: an enum AudioLinkKind
 *
 * Return: TRUE when the service has it now.
 */
static BOOL play_send(struct Playback *playback, struct DriverBlock *block, UBYTE kind)
{
    struct ExecBase *SysBase = playback->base->sysBase;

    block->link.message.mn_ReplyPort = playback->port;
    block->link.message.mn_Length = sizeof(block->link);
    block->link.kind = kind;
    block->link.rate = playback->control->ahiac_MixFreq;
    block->link.dropped = playback->dropped;

    Forbid();

    struct MsgPort *service = FindPort((STRPTR)AUDIO_LINK_PORT);

    if (service != NULL)
    {
        block->busy = TRUE;
        PutMsg(service, &block->link.message);
    }
    Permit();
    if (service != NULL)
    {
        playback->dropped = 0;
    }

    return (BOOL)(service != NULL);
}

/**
 * play_tell() - Tell the service that playback starts or has stopped, and wait until it knows.
 * @playback: the playback
 * @kind: AUDIO_LINK_START or AUDIO_LINK_STOP
 */
static void play_tell(struct Playback *playback, UBYTE kind)
{
    struct ExecBase *SysBase = playback->base->sysBase;

    if (!play_send(playback, &playback->word, kind))
    {
        return;
    }
    while (playback->word.busy)
    {
        (void)WaitPort(playback->port);
        play_collect(playback);
    }
}

/**
 * play_free_block() - Find a pass's block that the service does not have.
 * @playback: the playback
 *
 * Return: the block, NULL when the service has them all.
 */
static struct DriverBlock *play_free_block(struct Playback *playback)
{
    play_collect(playback);
    for (ULONG index = 0; index < DRIVER_BLOCKS; index++)
    {
        if (!playback->blocks[index]->busy)
        {
            return playback->blocks[index];
        }
    }

    return NULL;
}

/**
 * play_convert() - Turn what the mixer made into 16-bit stereo.
 * @playback: the playback
 * @samples: where the sound goes: two words a sample frame
 * @frames: the sample frames the mixer made
 *
 * The mixer's buffer is 16-bit or, in a HiFi mode, 32-bit; mono is played
 * on both sides.
 */
static void play_convert(const struct Playback *playback, WORD *samples, ULONG frames)
{
    ULONG type = playback->control->ahiac_BuffType;
    const WORD *narrow = playback->mixBuffer;
    const LONG *wide = playback->mixBuffer;

    for (ULONG frame = 0; frame < frames; frame++)
    {
        switch (type)
        {
        case AHIST_S16S:
            samples[0] = narrow[frame * AUDIO_LINK_CHANNELS];
            samples[1] = narrow[frame * AUDIO_LINK_CHANNELS + 1];
            break;
        case AHIST_S32S:
            samples[0] = (WORD)(wide[frame * AUDIO_LINK_CHANNELS] >> HIFI_SHIFT);
            samples[1] = (WORD)(wide[frame * AUDIO_LINK_CHANNELS + 1] >> HIFI_SHIFT);
            break;
        case AHIST_M32S:
            samples[0] = (WORD)(wide[frame] >> HIFI_SHIFT);
            samples[1] = samples[0];
            break;
        default:
            samples[0] = narrow[frame];
            samples[1] = narrow[frame];
            break;
        }
        samples += AUDIO_LINK_CHANNELS;
    }
}

/**
 * play_pass() - One pass: the player, the mixer, and the sound to the service.
 * @playback: the playback
 *
 * AHI's pre-timer says when the mixing is to be left out, to spare the
 * processor; the pass's time goes by all the same. A pass the service has
 * no room for is counted and lost.
 *
 * Return: the sample frames the pass stands for.
 */
static ULONG play_pass(struct Playback *playback)
{
    struct UtilityBase *UtilityBase = playback->base->utilityBase;
    struct AHIAudioCtrlDrv *control = playback->control;

    (void)CallHookPkt(control->ahiac_PlayerFunc, control, NULL);

    ULONG frames = control->ahiac_BuffSamples;

    if (!((PreTimer)(void (*)(void))control->ahiac_PreTimer)(control))
    {
        struct DriverBlock *block = play_free_block(playback);

        (void)CallHookPkt(control->ahiac_MixerFunc, control, playback->mixBuffer);
        if (block != NULL)
        {
            play_convert(playback, (WORD *)block->link.samples, frames);
            block->link.frames = frames;
        }
        if (block == NULL || !play_send(playback, block, AUDIO_LINK_SAMPLES))
        {
            playback->dropped++;
        }
    }
    ((PostTimer)(void (*)(void))control->ahiac_PostTimer)(control);

    return frames;
}

/**
 * play_ticks() - The E clock ticks a number of sample frames take, the remainder carried to the next call.
 * @playback: the playback
 * @frames: the sample frames, at most 65535
 *
 * Return: the ticks.
 */
static ULONG play_ticks(struct Playback *playback, ULONG frames)
{
    ULONG rate = playback->control->ahiac_MixFreq;
    ULONG rest = frames * (playback->clockRate % rate) + playback->remainder;

    playback->remainder = rest % rate;

    return frames * (playback->clockRate / rate) + rest / rate;
}

/**
 * play_wait() - Wait until the next pass is due.
 * @playback: the playback
 * @frames: the sample frames of the pass just made
 *
 * The times are the E clock's low word; their differences are right
 * across its wrap.
 */
static void play_wait(struct Playback *playback, ULONG frames)
{
    struct ExecBase *SysBase = playback->base->sysBase;
    struct Device *TimerBase = playback->timer->tr_node.io_Device;
    ULONG pass = play_ticks(playback, frames);
    struct EClockVal now;

    playback->due += pass;
    (void)ReadEClock(&now);

    LONG lead = (LONG)(playback->due - now.ev_lo);

    if (lead < -(LONG)(pass * CATCH_UP_LIMIT))
    {
        playback->due = now.ev_lo;
    }
    if (lead <= 0)
    {
        return;
    }
    playback->timer->tr_node.io_Command = TR_ADDREQUEST;
    playback->timer->tr_time.tv_secs = 0;
    playback->timer->tr_time.tv_micro = (ULONG)lead * MICROS_PER_MILLI / (playback->clockRate / MICROS_PER_MILLI);
    (void)DoIO(&playback->timer->tr_node);
}

/**
 * play_close() - Give back what play_open() took.
 * @playback: the playback
 */
static void play_close(struct Playback *playback)
{
    struct ExecBase *SysBase = playback->base->sysBase;

    if (playback->timer != NULL && playback->timer->tr_node.io_Device != NULL)
    {
        CloseDevice(&playback->timer->tr_node);
    }
    if (playback->timer != NULL)
    {
        DeleteIORequest(&playback->timer->tr_node);
    }
    if (playback->timerPort != NULL)
    {
        DeleteMsgPort(playback->timerPort);
    }
    if (playback->port != NULL)
    {
        DeleteMsgPort(playback->port);
    }
    playback->timer = NULL;
    playback->timerPort = NULL;
    playback->port = NULL;
}

/**
 * play_open() - Take what the process needs: its ports, its timer, the clock's rate and the time now.
 * @playback: the playback
 *
 * Return: FALSE when something is missing; play_close() gives back what was taken.
 */
static BOOL play_open(struct Playback *playback)
{
    struct ExecBase *SysBase = playback->base->sysBase;
    struct EClockVal now;

    playback->port = CreateMsgPort();
    playback->timerPort = CreateMsgPort();
    if (playback->port == NULL || playback->timerPort == NULL)
    {
        return FALSE;
    }
    playback->timer = (struct timerequest *)CreateIORequest(playback->timerPort, sizeof(*playback->timer));
    if (playback->timer == NULL)
    {
        return FALSE;
    }
    if (OpenDevice((STRPTR)TIMERNAME, UNIT_MICROHZ, &playback->timer->tr_node, 0) != 0)
    {
        playback->timer->tr_node.io_Device = NULL;
        return FALSE;
    }

    struct Device *TimerBase = playback->timer->tr_node.io_Device;

    playback->clockRate = ReadEClock(&now);
    playback->due = now.ev_lo;
    playback->remainder = 0;

    return TRUE;
}

/**
 * play_report() - Tell who waits that the process runs, cannot run, or has ended.
 * @playback: the playback
 *
 * Under Forbid(), which lasts until the process waits or is gone: the one
 * told does not go on before that.
 */
static void play_report(struct Playback *playback)
{
    struct ExecBase *SysBase = playback->base->sysBase;

    Forbid();
    Signal(playback->caller, playback->callerSignal);
}

/**
 * play_drain() - Wait until the service has given every pass back.
 * @playback: the playback
 */
static void play_drain(struct Playback *playback)
{
    struct ExecBase *SysBase = playback->base->sysBase;

    for (ULONG index = 0; index < DRIVER_BLOCKS; index++)
    {
        while (playback->blocks[index]->busy)
        {
            (void)WaitPort(playback->port);
            play_collect(playback);
        }
    }
}

/**
 * driver_play() - The process of a playback: plays until it is told to stop.
 *
 * Its playback is its task's user data, set by who made it. It tells that
 * one when it runs, or cannot, and when it has ended.
 */
void driver_play(void)
{
    struct ExecBase *SysBase = *(struct ExecBase **)ABSOLUTE_EXEC_BASE;
    struct Playback *playback = FindTask(NULL)->tc_UserData;

    playback->started = play_open(playback);
    if (!playback->started)
    {
        play_close(playback);
        play_report(playback);
        return;
    }
    play_report(playback);
    Permit();
    play_tell(playback, AUDIO_LINK_START);
    while (!playback->stop)
    {
        play_wait(playback, play_pass(playback));
    }
    play_tell(playback, AUDIO_LINK_STOP);
    play_drain(playback);
    play_close(playback);
    play_report(playback);
}
