/* SPDX-License-Identifier: MPL-2.0 */
/*
 * trace.c - the packet trace: every HCI packet of every controller, written
 * to a file in the btsnoop format (core/btsnoop.h).
 */

#include <devices/timer.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/timer.h>

#include "core/btsnoop.h"
#include "library/harald_private.h"

/**
 * trace_close() - Stop tracing.
 * @stack: the stack
 */
void trace_close(struct Stack *stack)
{
    struct DosLibrary *DOSBase = stack->base->dosBase;

    if (stack->traceFile != 0)
    {
        Close(stack->traceFile);
        stack->traceFile = 0;
    }
}

/**
 * trace_open() - Start tracing into a new file; a trace that runs is ended first.
 * @stack: the stack
 * @name: the file's name with its full path
 *
 * Return: HARALD_OK, HARALD_ERROR_FILE when the file cannot be made.
 */
LONG trace_open(struct Stack *stack, CONST_STRPTR name)
{
    struct DosLibrary *DOSBase = stack->base->dosBase;
    struct BtsnoopHeader header;

    trace_close(stack);
    stack->traceFile = Open(name, MODE_NEWFILE);
    if (stack->traceFile == 0)
    {
        return HARALD_ERROR_FILE;
    }
    btsnoop_header(&header);
    if (Write(stack->traceFile, &header, sizeof(header)) != (LONG)sizeof(header))
    {
        trace_close(stack);
        return HARALD_ERROR_FILE;
    }

    return HARALD_OK;
}

/**
 * trace_packet() - Write one packet to the trace, when there is one.
 * @stack: the stack
 * @packet: the packet, type octet first
 * @length: its length in octets
 * @received: it came from the controller
 *
 * A packet too large for the scratch buffer is left out. A write that
 * fails ends the trace.
 */
void trace_packet(struct Stack *stack, const UBYTE *packet, ULONG length, BOOL received)
{
    struct ExecBase *SysBase = stack->base->sysBase;
    struct DosLibrary *DOSBase = stack->base->dosBase;
    struct Device *TimerBase = stack->timer.req->tr_node.io_Device;
    struct BtsnoopRecord *record = (struct BtsnoopRecord *)stack->traceScratch;
    struct timeval now;

    if (stack->traceFile == 0 || length == 0 || length > sizeof(stack->traceScratch) - sizeof(*record))
    {
        return;
    }
    GetSysTime(&now);
    btsnoop_record(record, packet, length, received, now.tv_secs, now.tv_micro);
    CopyMem((APTR)packet, record + 1, length);
    if (Write(stack->traceFile, record, (LONG)(sizeof(*record) + length)) < 0)
    {
        trace_close(stack);
    }
}
