/* SPDX-License-Identifier: MPL-2.0 */
/*
 * harald.library: resident structure, the four standard vectors and the
 * table of the client calls (api.c).
 */

#include <exec/resident.h>
#include <exec/nodes.h>
#include <proto/exec.h>

#include "library/harald_private.h"

extern const struct Resident haraldResident;

LONG doNotExecute(void);

/**
 * doNotExecute() - Refuse to run as a program; offset 0 of the module.
 *
 * Return: -1.
 */
LONG __attribute__((used, section(".text.entry"))) doNotExecute(void)
{
    return -1;
}

extern const UBYTE endOfCode;   /* end of the module, from the layout script */
static const char libraryName[] = LIBRARY_NAME;
static const char libraryIdString[] = LIBRARY_IDSTRING;
static const APTR initTable[4];

const struct Resident haraldResident __attribute__((used, section(".text.modhdr"))) = {
    RTC_MATCHWORD,
    (struct Resident *)&haraldResident,
    (APTR)&endOfCode,
    RTF_AUTOINIT,
    HARALD_VERSION,
    NT_LIBRARY,
    HARALD_LIBRARY_PRIORITY,
    (char *)libraryName,
    (char *)libraryIdString,
    (APTR)initTable,
};

/**
 * harald_free_base() - Free the library base with its vector table.
 * @haraldBase: the library base
 */
static void harald_free_base(struct HaraldBase *haraldBase)
{
    struct ExecBase *SysBase = haraldBase->sysBase;
    ULONG negativeSize = haraldBase->library.lib_NegSize;

    FreeMem((UBYTE *)haraldBase - negativeSize, negativeSize + haraldBase->library.lib_PosSize);
}

#define DOS_VERSION 39 /* dos.library of AmigaOS 3.0, the oldest the stack process runs on */

/**
 * LibInit() - Initialise the library base made by MakeLibrary().
 * @base: the new library base (D0)
 * @segList: the module's segment list (A0)
 * @SysBase: exec.library (A6)
 *
 * Return: the library base, NULL without dos.library.
 */
static struct Library *LibInit(struct Library *base asm("d0"), BPTR segList asm("a0"),
                               struct ExecBase *SysBase asm("a6"))
{
    struct HaraldBase *haraldBase = (struct HaraldBase *)base;

    haraldBase->sysBase = SysBase;
    haraldBase->segList = segList;
    haraldBase->library.lib_Revision = HARALD_REVISION;
    haraldBase->stack = NULL;
    InitSemaphore(&haraldBase->lock);

    haraldBase->dosBase = (struct DosLibrary *)OpenLibrary((STRPTR)"dos.library", DOS_VERSION);
    if (haraldBase->dosBase == NULL)
    {
        harald_free_base(haraldBase);
        return NULL;
    }

    return base;
}

/**
 * LibExpunge() - Remove the library from the system once nobody has it open.
 * @haraldBase: the library base (A6)
 *
 * Called under Forbid(). The running stack counts as an opener.
 *
 * Return: the segment list to unload, 0 while the library is still open.
 */
static BPTR LibExpunge(struct HaraldBase *haraldBase asm("a6"))
{
    struct ExecBase *SysBase = haraldBase->sysBase;

    if (haraldBase->library.lib_OpenCnt > 0)
    {
        haraldBase->library.lib_Flags |= LIBF_DELEXP;
        return 0;
    }

    BPTR segList = haraldBase->segList;

    Remove(&haraldBase->library.lib_Node);
    CloseLibrary(&haraldBase->dosBase->dl_lib);
    harald_free_base(haraldBase);

    return segList;
}

/**
 * LibOpen() - Count an opener.
 * @version: the version the opener asked for (D0)
 * @haraldBase: the library base (A6)
 *
 * Return: the library base.
 */
static struct HaraldBase *LibOpen(ULONG version asm("d0"), struct HaraldBase *haraldBase asm("a6"))
{
    (void)version;

    haraldBase->library.lib_OpenCnt++;
    haraldBase->library.lib_Flags &= (UBYTE)~LIBF_DELEXP;

    return haraldBase;
}

/**
 * LibClose() - Drop an opener; expunge when it was the last and an expunge is pending.
 * @haraldBase: the library base (A6)
 *
 * Return: the segment list to unload, 0 when the library stays.
 */
static BPTR LibClose(struct HaraldBase *haraldBase asm("a6"))
{
    haraldBase->library.lib_OpenCnt--;

    if (haraldBase->library.lib_OpenCnt == 0 && (haraldBase->library.lib_Flags & LIBF_DELEXP))
    {
        return LibExpunge(haraldBase);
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

static const APTR functionTable[] = {
    (APTR)LibOpen,
    (APTR)LibClose,
    (APTR)LibExpunge,
    (APTR)LibReserved,
    (APTR)HaraldStartStack,
    (APTR)HaraldStopStack,
    (APTR)HaraldOpenSession,
    (APTR)HaraldCloseSession,
    (APTR)HaraldGetAdapters,
    (APTR)HaraldGetAdapterInfo,
    (APTR)HaraldStartDiscovery,
    (APTR)HaraldStopDiscovery,
    (APTR)HaraldGetDeviceInfo,
    (APTR)HaraldSetTrace,
    (APTR)HaraldGetDevices,
    (APTR)HaraldFindDevice,
    (APTR)HaraldRegisterAgent,
    (APTR)HaraldPair,
    (APTR)HaraldAnswerPairing,
    (APTR)HaraldForget,
    (APTR)HaraldWatchService,
    (APTR)HaraldQueryServices,
    (APTR)HaraldGetServices,
    (APTR)HaraldOpenChannel,
    (APTR)HaraldListen,
    (APTR)HaraldSend,
    (APTR)HaraldCloseChannel,
    (APTR)HaraldSetDeviceData,
    (APTR)HaraldGetDeviceData,
    (APTR)HaraldGattRequest,
    (APTR)HaraldGattNotify,
    (APTR)HaraldConnect,
    (APTR)HaraldDisconnect,
    (APTR)HaraldPublishService,
    (APTR)HaraldWithdrawService,
    (APTR)-1,
};

static const APTR initTable[4] = {
    (APTR)sizeof(struct HaraldBase),
    (APTR)functionTable,
    NULL,
    (APTR)LibInit,
};
