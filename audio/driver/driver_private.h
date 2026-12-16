/* SPDX-License-Identifier: MPL-2.0 */
/*
 * driver_private.h - the AHI driver harald.audio: its base and what it keeps
 * for a playback.
 *
 * AHI mixes (AHISF_MIXING | AHISF_TIMING); the driver's process calls the
 * player and the mixer once a pass, turns the pass into 16-bit stereo and
 * hands it to the audio service (audio/link.h). It paces the passes by
 * their sample count against the E clock, so the sound is produced at the
 * mixing rate whatever happens to the connection.
 */

#ifndef HARALD_AUDIO_DRIVER_PRIVATE_H
#define HARALD_AUDIO_DRIVER_PRIVATE_H

#include <devices/timer.h>
#include <dos/dos.h>
#include <exec/libraries.h>
#include <exec/ports.h>
#include <exec/types.h>
#include <libraries/ahi_sub.h>

#include "audio/link.h"

#define DRIVER_VERSION 4       /* the driver interface this is written to: ahi.device 4 and newer open it */
#define DRIVER_REVISION 1      /* the driver's revision */
#define DRIVER_BLOCKS 4u       /* passes that can be with the service at once */
#define DRIVER_PRIORITY 6      /* the process's priority: above programs and the schedulers that demote them */
#define DRIVER_STACK 8192u     /* its stack, in bytes */

/* The library base. */
struct DriverBase
{
    struct Library      library;     /* exec library node; first, the base address */
    struct ExecBase    *sysBase;     /* exec.library; driver_disable() reads it at this offset */
    struct DosLibrary  *dosBase;     /* dos.library */
    struct UtilityBase *utilityBase; /* utility.library */
    BPTR                segList;     /* our segment list, returned by the last expunge */
    BOOL                taken;       /* an audio control has the driver: there is one sink, so one playback */
};

/* A pass on its way to the service. */
struct DriverBlock
{
    struct AudioLinkMessage link; /* the message; first, so a reply is its block */
    BOOL                    busy; /* the service has it */
};

/* A playback: what AHIsub_AllocAudio() makes for an audio control. */
struct Playback
{
    struct DriverBase       *base;                  /* the library */
    struct AHIAudioCtrlDrv  *control;               /* AHI's side */
    struct Process          *process;               /* the process that plays, NULL when none runs */
    struct Task             *caller;                /* who waits for the process to start or to end */
    ULONG                    callerSignal;          /* what to signal it with */
    struct MsgPort          *port;                  /* the process's: the service's replies */
    struct MsgPort          *timerPort;             /* the process's: its timer request's replies */
    struct timerequest      *timer;                 /* the process's timer request */
    APTR                     mixBuffer;             /* what the mixer fills; ahiac_BuffSize bytes */
    struct DriverBlock      *blocks[DRIVER_BLOCKS]; /* the passes, each with room for the longest */
    struct DriverBlock       word;                  /* the message that says start and stop */
    ULONG                    due;                   /* the E clock's low word when the next pass is due */
    ULONG                    remainder;             /* what the pacing carries over, in ticks times the rate */
    ULONG                    clockRate;             /* E clock ticks a second */
    UWORD                    dropped;               /* passes not handed over since the last message */
    volatile BOOL            stop;                  /* the process is to end */
    BOOL                     started;               /* the process got what it needs and runs */
};

void driver_play(void);

#endif /* HARALD_AUDIO_DRIVER_PRIVATE_H */
