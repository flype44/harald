/* SPDX-License-Identifier: MPL-2.0 */
/*
 * harald.audio - the AHI driver that plays to a wireless audio sink through
 * the audio service (HaraldAudio): resident structure, the four standard
 * vectors and the driver's calls.
 *
 * The driver knows nothing of the radio. AHI mixes; a process of the
 * driver (play.c) hands each pass to the service (audio/link.h), which
 * connects to the sink when playback starts and sends the sound. The
 * mixing rates are the two every sink takes, 44.1 and 48 kHz. There is
 * one sink, so one audio control has the driver at a time. The driver has
 * no output volume: the sink's volume is not AHI's to set (audio/link.h).
 */

#include <devices/ahi.h>
#include <dos/dostags.h>
#include <exec/memory.h>
#include <exec/resident.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <stddef.h>

#include "audio/driver/driver_private.h"

#define SYSTEM_VERSION 39      /* the oldest dos.library and utility.library the driver works with */
#define DRIVER_PRIORITY_LIST 0 /* library priority in the resident list */
#define OUTPUT_BITS 16         /* the bits of a sample the sink gets */
#define SYSBASE_OFFSET 34      /* where the base keeps exec.library: driver_disable() and driver_enable() */

_Static_assert(offsetof(struct DriverBase, sysBase) == SYSBASE_OFFSET, "SYSBASE_OFFSET");

extern const struct Resident driverResident;

LONG doNotExecute(void);
void driver_disable(void);
void driver_enable(void);

/**
 * doNotExecute() - Refuse to run as a program; offset 0 of the module.
 *
 * Return: -1.
 */
LONG __attribute__((used, section(".text.entry"))) doNotExecute(void)
{
    return -1;
}

/*
 * AHIsub_Disable() and AHIsub_Enable(): exec's Disable() and Enable(), which
 * keep the playing process away too. A driver of this version must leave
 * every register as it was, which exec's two calls do; the base is in A6.
 */
__asm__("    .text\n"
        "    .even\n"
        "    .globl _driver_disable\n"
        "_driver_disable:\n"
        "    move.l  a6,-(sp)\n"
        "    movea.l 34(a6),a6\n"
        "    jsr     -120(a6)\n"
        "    movea.l (sp)+,a6\n"
        "    rts\n"
        "    .globl _driver_enable\n"
        "_driver_enable:\n"
        "    move.l  a6,-(sp)\n"
        "    movea.l 34(a6),a6\n"
        "    jsr     -126(a6)\n"
        "    movea.l (sp)+,a6\n"
        "    rts\n");

extern const UBYTE endOfCode; /* end of the module, from the layout script */
static const char libraryName[] = LIBRARY_NAME;
static const char libraryIdString[] = LIBRARY_IDSTRING;
static const char processName[] = "harald.audio";
static const APTR initTable[4];
static const ULONG frequencies[] = {44100, 48000};

#define FREQUENCIES (sizeof(frequencies) / sizeof(frequencies[0])) /* the mixing rates */

const struct Resident driverResident __attribute__((used, section(".text.modhdr"))) = {
    RTC_MATCHWORD,
    (struct Resident *)&driverResident,
    (APTR)&endOfCode,
    RTF_AUTOINIT,
    DRIVER_VERSION,
    NT_LIBRARY,
    DRIVER_PRIORITY_LIST,
    (char *)libraryName,
    (char *)libraryIdString,
    (APTR)initTable,
};

/**
 * driver_free_base() - Close the libraries and free the library base with its vector table.
 * @base: the library base
 */
static void driver_free_base(struct DriverBase *base)
{
    struct ExecBase *SysBase = base->sysBase;
    ULONG negativeSize = base->library.lib_NegSize;

    if (base->utilityBase != NULL)
    {
        CloseLibrary((struct Library *)base->utilityBase);
    }
    if (base->dosBase != NULL)
    {
        CloseLibrary(&base->dosBase->dl_lib);
    }
    FreeMem((UBYTE *)base - negativeSize, negativeSize + base->library.lib_PosSize);
}

/**
 * LibInit() - Initialise the library base made by MakeLibrary().
 * @library: the new library base (D0)
 * @segList: the module's segment list (A0)
 * @SysBase: exec.library (A6)
 *
 * Return: the library base, NULL without dos.library or utility.library.
 */
static struct Library *LibInit(struct Library *library asm("d0"), BPTR segList asm("a0"),
                               struct ExecBase *SysBase asm("a6"))
{
    struct DriverBase *base = (struct DriverBase *)library;

    base->sysBase = SysBase;
    base->segList = segList;
    base->library.lib_Revision = DRIVER_REVISION;
    base->dosBase = (struct DosLibrary *)OpenLibrary((STRPTR)"dos.library", SYSTEM_VERSION);
    base->utilityBase = (struct UtilityBase *)OpenLibrary((STRPTR)"utility.library", SYSTEM_VERSION);
    if (base->dosBase == NULL || base->utilityBase == NULL)
    {
        driver_free_base(base);
        return NULL;
    }

    return library;
}

/**
 * LibExpunge() - Remove the library from the system once nobody has it open.
 * @base: the library base (A6)
 *
 * Called under Forbid().
 *
 * Return: the segment list to unload, 0 while the library is still open.
 */
static BPTR LibExpunge(struct DriverBase *base asm("a6"))
{
    struct ExecBase *SysBase = base->sysBase;

    if (base->library.lib_OpenCnt > 0)
    {
        base->library.lib_Flags |= LIBF_DELEXP;
        return 0;
    }

    BPTR segList = base->segList;

    Remove(&base->library.lib_Node);
    driver_free_base(base);

    return segList;
}

/**
 * LibOpen() - Count an opener.
 * @version: the version the opener asked for (D0)
 * @base: the library base (A6)
 *
 * Return: the library base.
 */
static struct DriverBase *LibOpen(ULONG version asm("d0"), struct DriverBase *base asm("a6"))
{
    (void)version;
    base->library.lib_OpenCnt++;
    base->library.lib_Flags &= (UBYTE)~LIBF_DELEXP;

    return base;
}

/**
 * LibClose() - Drop an opener; expunge when it was the last and an expunge is pending.
 * @base: the library base (A6)
 *
 * Return: the segment list to unload, 0 when the library stays.
 */
static BPTR LibClose(struct DriverBase *base asm("a6"))
{
    base->library.lib_OpenCnt--;
    if (base->library.lib_OpenCnt == 0 && (base->library.lib_Flags & LIBF_DELEXP))
    {
        return LibExpunge(base);
    }

    return 0;
}

/**
 * LibReserved() - The reserved vector.
 *
 * Return: 0.
 */
static ULONG LibReserved(void)
{
    return 0;
}

/**
 * driver_index() - Which of the mixing rates is nearest to a rate.
 * @rate: the rate wanted, in sample frames a second
 *
 * Return: its index in the table of rates.
 */
static ULONG driver_index(ULONG rate)
{
    return rate > (frequencies[0] + frequencies[1]) / 2 ? 1 : 0;
}

/**
 * AHIsub_AllocAudio() - Prepare a playback for an audio control.
 * @tags: the mode's tags from the audio database, unused (A1)
 * @control: AHI's audio control (A2)
 * @base: the library base (A6)
 *
 * AHI mixes and tells the pass's length; the driver takes stereo and HiFi
 * buffers. The mixing rate becomes the nearest one a sink takes.
 *
 * Return: the AHISF_* flags, AHISF_ERROR without memory or when another audio control has the driver.
 */
static ULONG AHIsub_AllocAudio(struct TagItem *tags asm("a1"), struct AHIAudioCtrlDrv *control asm("a2"),
                               struct DriverBase *base asm("a6"))
{
    struct ExecBase *SysBase = base->sysBase;
    struct Playback *playback = NULL;

    (void)tags;
    Forbid();
    if (!base->taken)
    {
        playback = AllocVec(sizeof(*playback), MEMF_PUBLIC | MEMF_CLEAR);
        base->taken = (BOOL)(playback != NULL);
    }
    Permit();
    control->ahiac_DriverData = playback;
    if (playback == NULL)
    {
        return AHISF_ERROR;
    }
    playback->base = base;
    playback->control = control;
    control->ahiac_MixFreq = frequencies[driver_index(control->ahiac_MixFreq)];

    return AHISF_MIXING | AHISF_TIMING | AHISF_KNOWSTEREO | AHISF_KNOWHIFI;
}

/**
 * driver_free() - Free what a playback's process worked with.
 * @playback: the playback, its process gone
 */
static void driver_free(struct Playback *playback)
{
    struct ExecBase *SysBase = playback->base->sysBase;

    for (ULONG index = 0; index < DRIVER_BLOCKS; index++)
    {
        FreeVec(playback->blocks[index]);
        playback->blocks[index] = NULL;
    }
    FreeVec(playback->mixBuffer);
    playback->mixBuffer = NULL;
}

/**
 * driver_allocate() - Allocate what a playback's process works with: the mixing buffer and the passes' blocks.
 * @playback: the playback
 *
 * Return: FALSE without memory; driver_free() frees what there is.
 */
static BOOL driver_allocate(struct Playback *playback)
{
    struct ExecBase *SysBase = playback->base->sysBase;
    ULONG samples = playback->control->ahiac_MaxBuffSamples * AUDIO_LINK_CHANNELS * sizeof(WORD);
    BOOL complete = TRUE;

    playback->mixBuffer = AllocVec(playback->control->ahiac_BuffSize, MEMF_PUBLIC | MEMF_CLEAR);
    for (ULONG index = 0; index < DRIVER_BLOCKS; index++)
    {
        struct DriverBlock *block = AllocVec(sizeof(*block) + samples, MEMF_PUBLIC | MEMF_CLEAR);

        playback->blocks[index] = block;
        complete = (BOOL)(complete && block != NULL);
        if (block != NULL)
        {
            block->link.samples = (const WORD *)(block + 1);
        }
    }

    return (BOOL)(complete && playback->mixBuffer != NULL);
}

/**
 * driver_wait() - Wait for the playback's process to tell that it runs, cannot, or has ended.
 * @playback: the playback, its caller and signal set
 */
static void driver_wait(struct Playback *playback)
{
    struct ExecBase *SysBase = playback->base->sysBase;

    (void)Wait(playback->callerSignal);
}

/**
 * driver_spawn() - Start a playback's process and wait until it runs.
 * @playback: the playback, with what the process works with
 *
 * Return: TRUE when it runs.
 */
static BOOL driver_spawn(struct Playback *playback)
{
    struct ExecBase *SysBase = playback->base->sysBase;
    struct DosLibrary *DOSBase = playback->base->dosBase;
    const struct TagItem tags[] = {
        {NP_Entry, (ULONG)driver_play},
        {NP_Name, (ULONG)processName},
        {NP_Priority, DRIVER_PRIORITY},
        {NP_StackSize, DRIVER_STACK},
        {TAG_DONE, 0},
    };
    BYTE signal = AllocSignal(-1);

    if (signal < 0)
    {
        return FALSE;
    }
    playback->caller = FindTask(NULL);
    playback->callerSignal = 1UL << signal;
    playback->stop = FALSE;
    playback->started = FALSE;
    Forbid();
    playback->process = CreateNewProc(tags);
    if (playback->process != NULL)
    {
        playback->process->pr_Task.tc_UserData = playback;
    }
    Permit();
    if (playback->process != NULL)
    {
        driver_wait(playback);
    }
    if (!playback->started)
    {
        playback->process = NULL;
    }
    FreeSignal(signal);

    return playback->started;
}

/**
 * driver_halt() - End a playback's process, if one runs, and free what it worked with.
 * @playback: the playback, or NULL
 */
static void driver_halt(struct Playback *playback)
{
    if (playback == NULL)
    {
        return;
    }

    struct ExecBase *SysBase = playback->base->sysBase;

    if (playback->process != NULL)
    {
        BYTE signal = AllocSignal(-1);

        playback->caller = FindTask(NULL);
        playback->callerSignal = signal >= 0 ? 1UL << signal : SIGBREAKF_CTRL_F;
        playback->stop = TRUE;
        driver_wait(playback);
        playback->process = NULL;
        FreeSignal(signal);
    }
    driver_free(playback);
}

/**
 * AHIsub_Start() - Start playback.
 * @flags: AHISF_PLAY and AHISF_RECORD; the driver does not record (D0)
 * @control: AHI's audio control (A2)
 * @base: the library base (A6)
 *
 * A playback that runs already is started anew.
 *
 * Return: AHIE_OK, AHIE_NOMEM without memory, AHIE_UNKNOWN when the process could not be started.
 */
static ULONG AHIsub_Start(ULONG flags asm("d0"), struct AHIAudioCtrlDrv *control asm("a2"),
                          struct DriverBase *base asm("a6"))
{
    struct Playback *playback = control->ahiac_DriverData;

    (void)base;
    if (!(flags & AHISF_PLAY))
    {
        return AHIE_OK;
    }
    if (playback == NULL)
    {
        return AHIE_UNKNOWN;
    }
    driver_halt(playback);
    if (!driver_allocate(playback))
    {
        driver_free(playback);
        return AHIE_NOMEM;
    }
    if (!driver_spawn(playback))
    {
        driver_free(playback);
        return AHIE_UNKNOWN;
    }

    return AHIE_OK;
}

/**
 * AHIsub_Update() - AHI changed what the process reads each pass: nothing to do.
 * @flags: none defined (D0)
 * @control: AHI's audio control (A2)
 * @base: the library base (A6)
 *
 * Return: AHIE_OK.
 */
static ULONG AHIsub_Update(ULONG flags asm("d0"), struct AHIAudioCtrlDrv *control asm("a2"),
                           struct DriverBase *base asm("a6"))
{
    (void)flags;
    (void)control;
    (void)base;

    return AHIE_OK;
}

/**
 * AHIsub_Stop() - Stop playback.
 * @flags: AHISF_PLAY and AHISF_RECORD (D0)
 * @control: AHI's audio control (A2)
 * @base: the library base (A6)
 *
 * Return: AHIE_OK.
 */
static ULONG AHIsub_Stop(ULONG flags asm("d0"), struct AHIAudioCtrlDrv *control asm("a2"),
                         struct DriverBase *base asm("a6"))
{
    (void)base;
    if (flags & AHISF_PLAY)
    {
        driver_halt(control->ahiac_DriverData);
    }

    return AHIE_OK;
}

/**
 * AHIsub_FreeAudio() - Free an audio control's playback.
 * @control: AHI's audio control (A2)
 * @base: the library base (A6)
 */
static void AHIsub_FreeAudio(struct AHIAudioCtrlDrv *control asm("a2"), struct DriverBase *base asm("a6"))
{
    struct ExecBase *SysBase = base->sysBase;

    driver_halt(control->ahiac_DriverData);
    if (control->ahiac_DriverData != NULL)
    {
        FreeVec(control->ahiac_DriverData);
        control->ahiac_DriverData = NULL;
        base->taken = FALSE;
    }
}

/**
 * driver_unknown() - A call that is AHI's to do: the mixer's volumes, rates, sounds and effects.
 *
 * Return: AHIS_UNKNOWN.
 */
static ULONG driver_unknown(void)
{
    return AHIS_UNKNOWN;
}

/**
 * driver_text() - The driver's answer to an attribute that is a text.
 * @attribute: the attribute
 *
 * Return: the text, NULL for an attribute that is none of them.
 */
static const char *driver_text(ULONG attribute)
{
    switch (attribute)
    {
    case AHIDB_Author:
        return "The Harald authors";
    case AHIDB_Copyright:
        return "Mozilla Public License 2.0";
    case AHIDB_Version:
        return libraryIdString;
    case AHIDB_Annotation:
        return "Plays to a paired wireless speaker or headphones.";
    case AHIDB_Output:
        return "Wireless";
    default:
        return NULL;
    }
}

/**
 * driver_number() - The driver's answer to an attribute that is a number.
 * @attribute: the attribute
 * @argument: what the attribute is asked about
 * @fallback: the answer to an attribute the driver does not know
 *
 * Return: the answer.
 */
static LONG driver_number(ULONG attribute, LONG argument, LONG fallback)
{
    switch (attribute)
    {
    case AHIDB_Bits:
        return OUTPUT_BITS;
    case AHIDB_Frequencies:
        return (LONG)FREQUENCIES;
    case AHIDB_Frequency:
        return (LONG)frequencies[(ULONG)argument < FREQUENCIES ? argument : 0];
    case AHIDB_Index:
        return (LONG)driver_index((ULONG)argument);
    case AHIDB_Realtime:
        return TRUE;
    case AHIDB_Outputs:
        return 1;
    default:
        return fallback;
    }
}

/**
 * AHIsub_GetAttr() - Say what the driver is and can do.
 * @attribute: the attribute, an AHIDB_* tag (D0)
 * @argument: what it is asked about (D1)
 * @fallback: the answer to an attribute the driver does not know (D2)
 * @tags: the mode's tags, unused (A1)
 * @control: an audio control, unused (A2)
 * @base: the library base (A6)
 *
 * Return: the answer.
 */
static LONG AHIsub_GetAttr(ULONG attribute asm("d0"), LONG argument asm("d1"), LONG fallback asm("d2"),
                           struct TagItem *tags asm("a1"), struct AHIAudioCtrlDrv *control asm("a2"),
                           struct DriverBase *base asm("a6"))
{
    const char *text = driver_text(attribute);

    (void)tags;
    (void)control;
    (void)base;

    return text != NULL ? (LONG)text : driver_number(attribute, argument, fallback);
}

/**
 * AHIsub_HardwareControl() - Set or read a hardware setting: the driver has none.
 * @attribute: the setting (D0)
 * @argument: its value (D1)
 * @control: AHI's audio control, or NULL (A2)
 * @base: the library base (A6)
 *
 * Return: FALSE.
 */
static LONG AHIsub_HardwareControl(ULONG attribute asm("d0"), LONG argument asm("d1"),
                                   struct AHIAudioCtrlDrv *control asm("a2"), struct DriverBase *base asm("a6"))
{
    (void)attribute;
    (void)argument;
    (void)control;
    (void)base;

    return FALSE;
}

static const APTR functionTable[] = {
    (APTR)LibOpen,
    (APTR)LibClose,
    (APTR)LibExpunge,
    (APTR)LibReserved,
    (APTR)AHIsub_AllocAudio,
    (APTR)AHIsub_FreeAudio,
    (APTR)driver_disable,
    (APTR)driver_enable,
    (APTR)AHIsub_Start,
    (APTR)AHIsub_Update,
    (APTR)AHIsub_Stop,
    (APTR)driver_unknown, /* AHIsub_SetVol */
    (APTR)driver_unknown, /* AHIsub_SetFreq */
    (APTR)driver_unknown, /* AHIsub_SetSound */
    (APTR)driver_unknown, /* AHIsub_SetEffect */
    (APTR)driver_unknown, /* AHIsub_LoadSound */
    (APTR)driver_unknown, /* AHIsub_UnloadSound */
    (APTR)AHIsub_GetAttr,
    (APTR)AHIsub_HardwareControl,
    (APTR)-1,
};

static const APTR initTable[4] = {
    (APTR)sizeof(struct DriverBase),
    (APTR)functionTable,
    NULL,
    (APTR)LibInit,
};
