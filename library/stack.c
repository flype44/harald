/* SPDX-License-Identifier: MPL-2.0 */
/*
 * stack.c - the stack process: the only context that runs the cores.
 *
 * It waits for the transports' replies, the clients' calls and replies,
 * the cores' next timeout and the registry's signal that a transport
 * listed a controller, and after each of them runs every core and passes
 * on what the cores report.
 */

#include <devices/timer.h>
#include <dos/dostags.h>
#include <exec/memory.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/timer.h>

#include "library/harald_private.h"

#define ABSOLUTE_EXEC_BASE 4UL           /* where exec.library's base is kept */
#define MILLISECONDS 1000u               /* in a second, and microseconds in one */
#define TRANSPORT_DRAWER "DEVS:Harald/Transports" /* transports that nothing else loads */
#define TRANSPORT_PATH_SIZE 160u         /* the drawer, a file name and their separator */
#define NO_REQUESTERS ((APTR)-1)         /* pr_WindowPtr: DOS puts up no requester */

static const char stackName[] = "Harald";

/**
 * stack_now() - The time for the cores.
 * @stack: the stack
 *
 * Return: milliseconds; the count wraps.
 */
ULONG stack_now(struct Stack *stack)
{
    struct Device *TimerBase = stack->timer.req->tr_node.io_Device;
    struct timeval now;

    GetSysTime(&now);

    return now.tv_secs * MILLISECONDS + now.tv_micro / MILLISECONDS;
}

/**
 * stack_load_transport() - Load one transport device, so that it can list its controllers.
 * @stack: the stack
 * @path: the device's file
 *
 * Opening it is what loads it; whatever the open's outcome, the device's
 * initialisation has run by then. The unit asked for is one no controller
 * has, so no controller is started for it.
 */
static void stack_load_transport(struct Stack *stack, CONST_STRPTR path)
{
    struct ExecBase *SysBase = stack->base->sysBase;
    struct IOStdReq *request = CreateIORequest(stack->ioPort, sizeof(*request));

    if (request == NULL)
    {
        return;
    }
    if (OpenDevice(path, HCIT_UNIT_NONE, (struct IORequest *)request, 0) == 0)
    {
        CloseDevice((struct IORequest *)request);
    }
    DeleteIORequest((struct IORequest *)request);
}

/**
 * stack_load_transports() - Load every device in the transports' drawer.
 * @stack: the stack
 *
 * A transport that nothing else loads lives there. One that a bus driver
 * makes, or that is in the ROM, lists its controllers without this.
 */
static void stack_load_transports(struct Stack *stack)
{
    struct DosLibrary *DOSBase = stack->base->dosBase;
    BPTR lock = Lock((STRPTR)TRANSPORT_DRAWER, SHARED_LOCK);
    struct FileInfoBlock *info = AllocDosObject(DOS_FIB, NULL);
    char path[TRANSPORT_PATH_SIZE];

    if (lock != 0 && info != NULL && Examine(lock, info))
    {
        while (ExNext(lock, info))
        {
            path[0] = '\0';
            if (info->fib_DirEntryType < 0 && AddPart((STRPTR)path, (STRPTR)TRANSPORT_DRAWER, sizeof(path)) &&
                AddPart((STRPTR)path, (STRPTR)info->fib_FileName, sizeof(path)))
            {
                stack_load_transport(stack, (CONST_STRPTR)path);
            }
        }
    }
    if (info != NULL)
    {
        FreeDosObject(DOS_FIB, info);
    }
    UnLock(lock);
}

/**
 * stack_free() - Free what stack_create() made.
 * @stack: the stack, with every adapter closed
 */
static void stack_free(struct Stack *stack)
{
    struct ExecBase *SysBase = stack->base->sysBase;

    trace_close(stack);
    drv_timer_close(&stack->timer);
    if (stack->registrySignal >= 0)
    {
        FreeSignal(stack->registrySignal);
    }
    DeleteMsgPort(stack->eventPort);
    DeleteMsgPort(stack->ioPort);
    DeleteMsgPort(stack->callPort);
    FreeVec(stack);
}

/**
 * stack_create() - Make the stack's ports, timer and tables.
 * @base: the library base
 *
 * Return: the stack, NULL without memory, signals or timer.device.
 */
static struct Stack *stack_create(struct HaraldBase *base)
{
    struct ExecBase *SysBase = base->sysBase;
    struct Stack *stack = AllocVec(sizeof(*stack), MEMF_PUBLIC | MEMF_CLEAR);

    if (stack == NULL)
    {
        return NULL;
    }
    stack->base = base;
    stack->task = FindTask(NULL);
    stack->nextRequest = 1;
    stack->agentSession = STACK_NO_SESSION;
    stack->callPort = CreateMsgPort();
    stack->ioPort = CreateMsgPort();
    stack->eventPort = CreateMsgPort();
    stack->registrySignal = AllocSignal(-1);
    handle_table_init(&stack->sessionHandles, stack->sessionSlots, STACK_SESSIONS_MAX, HANDLE_SESSION);
    handle_table_init(&stack->adapterHandles, stack->adapterSlots, STACK_ADAPTERS_MAX, HANDLE_ADAPTER);
    handle_table_init(&stack->deviceHandles, stack->deviceSlots, STACK_DEVICES_MAX, HANDLE_DEVICE);
    handle_table_init(&stack->channelHandles, stack->channelSlots, STACK_CHANNELS_MAX, HANDLE_CHANNEL);
    handle_table_init(&stack->listenerHandles, stack->listenerSlots, STACK_LISTENERS_MAX, HANDLE_LISTENER);
    handle_table_init(&stack->recordHandles, stack->recordSlots, STACK_RECORDS_MAX, HANDLE_RECORD);

    if (stack->callPort == NULL || stack->ioPort == NULL || stack->eventPort == NULL ||
        stack->registrySignal < 0 || !drv_timer_open(&stack->timer, SysBase))
    {
        stack_free(stack);
        return NULL;
    }

    return stack;
}

/**
 * stack_arm_timer() - Arm the timer for the soonest of the cores' timeouts.
 * @stack: the stack
 *
 * While a device is connected, also for the next reading of its signal.
 */
static void stack_arm_timer(struct Stack *stack)
{
    ULONG wait = CORE_WAIT_FOREVER;

    for (ULONG index = 0; index < STACK_ADAPTERS_MAX; index++)
    {
        struct StackAdapter *adapter = &stack->adapters[index];

        if (adapter->open && core_wait(adapter->core) < wait)
        {
            wait = core_wait(adapter->core);
        }
    }
    if (pairing_connected(stack))
    {
        ULONG left = stack->signalDue - stack_now(stack);

        left = left <= STACK_SIGNAL_INTERVAL ? left : 0;
        wait = left < wait ? left : wait;
    }
    if (stack->timerArmed)
    {
        drv_timer_cancel(&stack->timer);
        stack->timerArmed = FALSE;
    }
    if (wait != CORE_WAIT_FOREVER)
    {
        drv_timer_arm_ms(&stack->timer, wait != 0 ? wait : 1);
        stack->timerArmed = TRUE;
    }
}

/**
 * stack_timer_fired() - Collect the timer request when its signal came.
 * @stack: the stack
 * @signals: the signals a Wait() returned
 */
static void stack_timer_fired(struct Stack *stack, ULONG signals)
{
    if (stack->timerArmed && (signals & drv_timer_sigmask(&stack->timer)))
    {
        drv_timer_consume(&stack->timer);
        stack->timerArmed = FALSE;
    }
}

/**
 * stack_tell_time() - Tell every core the time, first thing after a wait.
 * @stack: the stack
 *
 * A core times what it starts from the last time it was told; told late,
 * it would arm its timers in the past.
 */
static void stack_tell_time(struct Stack *stack)
{
    ULONG now = stack_now(stack);

    for (ULONG index = 0; index < STACK_ADAPTERS_MAX; index++)
    {
        if (stack->adapters[index].open)
        {
            core_time(stack->adapters[index].core, now);
        }
    }
}

/**
 * stack_measure() - Read the signal of the connected devices when it is time.
 * @stack: the stack
 *
 * The time is counted on even while nothing is connected, so a device
 * that connects is read within the interval.
 */
static void stack_measure(struct Stack *stack)
{
    ULONG now = stack_now(stack);

    if (stack->signalDue - now <= STACK_SIGNAL_INTERVAL)
    {
        return;
    }
    stack->signalDue = now + STACK_SIGNAL_INTERVAL;
    pairing_measure(stack);
}

/**
 * stack_run_adapters() - Run every controller's core and pass on what it reports.
 * @stack: the stack
 */
static void stack_run_adapters(struct Stack *stack)
{
    for (ULONG index = 0; index < STACK_ADAPTERS_MAX; index++)
    {
        if (stack->adapters[index].open)
        {
            adapter_run(&stack->adapters[index]);
        }
    }
}

/**
 * stack_take_messages() - Take what arrived on the stack's ports.
 * @stack: the stack
 *
 * The transports' replies come first, so that a call sees their effect.
 */
static void stack_take_messages(struct Stack *stack)
{
    struct ExecBase *SysBase = stack->base->sysBase;
    struct Message *message;

    while ((message = GetMsg(stack->ioPort)) != NULL)
    {
        adapter_reply(stack, (struct IOStdReq *)message);
    }
    while ((message = GetMsg(stack->eventPort)) != NULL)
    {
        session_event_replied(stack, (struct StackEvent *)message);
    }
    while ((message = GetMsg(stack->callPort)) != NULL)
    {
        session_call(stack, (struct StackCall *)message);
        ReplyMsg(message);
    }
}

/**
 * stack_loop() - Run the stack until it is told to end.
 * @stack: the stack
 */
static void stack_loop(struct Stack *stack)
{
    struct ExecBase *SysBase = stack->base->sysBase;
    ULONG registry = 1UL << stack->registrySignal;
    ULONG ports = (1UL << stack->callPort->mp_SigBit) | (1UL << stack->ioPort->mp_SigBit) |
                  (1UL << stack->eventPort->mp_SigBit);

    while (!stack->quit)
    {
        stack_arm_timer(stack);

        ULONG signals = Wait(ports | registry | drv_timer_sigmask(&stack->timer));

        stack_tell_time(stack);
        stack_timer_fired(stack, signals);
        if (signals & registry)
        {
            adapter_scan(stack);
        }
        stack_take_messages(stack);
        stack_measure(stack);
        stack_run_adapters(stack);
    }
}

/**
 * stack_stopping() - Whether a controller is still being taken down.
 * @stack: the stack
 *
 * Return: TRUE while an adapter's core has not reached CORE_STATE_DOWN.
 */
static BOOL stack_stopping(const struct Stack *stack)
{
    for (ULONG index = 0; index < STACK_ADAPTERS_MAX; index++)
    {
        const struct StackAdapter *adapter = &stack->adapters[index];
        struct CoreInfo info;

        if (adapter->open && !adapter->gone)
        {
            core_info(adapter->core, &info);
            if (info.state != CORE_STATE_DOWN)
            {
                return TRUE;
            }
        }
    }

    return FALSE;
}

/**
 * stack_stop_adapters() - Take every controller down and wait until each is.
 * @stack: the stack
 *
 * Each core resets its controller and waits for the answer, within its
 * own timeout; the transports' replies and the timer are served meanwhile.
 */
static void stack_stop_adapters(struct Stack *stack)
{
    struct ExecBase *SysBase = stack->base->sysBase;
    ULONG wanted = (1UL << stack->ioPort->mp_SigBit) | drv_timer_sigmask(&stack->timer);

    for (ULONG index = 0; index < STACK_ADAPTERS_MAX; index++)
    {
        if (stack->adapters[index].open && !stack->adapters[index].gone)
        {
            core_stop(stack->adapters[index].core);
        }
    }
    while (stack_stopping(stack))
    {
        struct Message *message;

        stack_arm_timer(stack);
        stack_timer_fired(stack, Wait(wanted));
        stack_tell_time(stack);
        while ((message = GetMsg(stack->ioPort)) != NULL)
        {
            adapter_reply(stack, (struct IOStdReq *)message);
        }
        stack_run_adapters(stack);
    }
}

/**
 * stack_end() - Take every controller down, close it, and free the stack.
 * @stack: the stack
 */
static void stack_end(struct Stack *stack)
{
    struct ExecBase *SysBase = stack->base->sysBase;

    (void)hcit_registry_watch(SysBase, NULL, 0);
    stack_stop_adapters(stack);
    for (ULONG index = 0; index < STACK_ADAPTERS_MAX; index++)
    {
        if (stack->adapters[index].open)
        {
            adapter_close(&stack->adapters[index]);
        }
    }
    if (stack->timerArmed)
    {
        drv_timer_cancel(&stack->timer);
    }
    stack_free(stack);
}

/**
 * stack_entry() - The stack process.
 *
 * It finds its startup in its task's user data, tells the starter how the
 * start went, and runs until a STACK_STOP call. While it runs it counts as
 * an opener of the library, and it ends under Forbid(), so the library
 * cannot be unloaded under its last instructions.
 */
static void stack_entry(void)
{
    struct ExecBase *SysBase = *(struct ExecBase **)ABSOLUTE_EXEC_BASE;
    struct Process *process = (struct Process *)FindTask(NULL);
    struct StackStartup *startup = process->pr_Task.tc_UserData;
    struct HaraldBase *base = startup->base;
    struct Stack *stack = stack_create(base);

    process->pr_WindowPtr = NO_REQUESTERS;
    if (stack != NULL)
    {
        base->library.lib_OpenCnt++;
    }
    startup->stack = stack;
    Signal(startup->starter, startup->signal);
    if (stack == NULL)
    {
        return;
    }

    bondfile_load(stack);
    stack_load_transports(stack);
    (void)hcit_registry_watch(SysBase, stack->task, 1UL << stack->registrySignal);
    adapter_scan(stack);
    stack_loop(stack);

    struct Task *stopper = stack->stopper;
    ULONG stopperSignals = stack->stopperSignals;

    stack_end(stack);
    Forbid();
    base->library.lib_OpenCnt--;
    Signal(stopper, stopperSignals);
}

/**
 * stack_start() - Start the stack process and wait until it is ready.
 * @base: the library base
 *
 * Return: HARALD_OK, HARALD_ERROR_RUNNING, HARALD_ERROR_MEMORY.
 */
LONG stack_start(struct HaraldBase *base)
{
    struct ExecBase *SysBase = base->sysBase;
    struct DosLibrary *DOSBase = base->dosBase;
    BYTE signal = AllocSignal(-1);
    struct StackStartup startup = {base, FindTask(NULL), 0, NULL};
    struct TagItem tags[] = {
        {NP_Entry, (ULONG)stack_entry},  {NP_Name, (ULONG)stackName}, {NP_Priority, (ULONG)STACK_PRIORITY},
        {NP_StackSize, STACK_STACK_SIZE}, {NP_CopyVars, FALSE},        {TAG_DONE, 0},
    };
    LONG result = HARALD_ERROR_MEMORY;

    if (signal < 0)
    {
        return HARALD_ERROR_MEMORY;
    }
    startup.signal = 1UL << signal;

    ObtainSemaphore(&base->lock);
    if (base->stack != NULL)
    {
        result = HARALD_ERROR_RUNNING;
    }
    else
    {
        Forbid();
        struct Process *process = CreateNewProc(tags);

        if (process != NULL)
        {
            process->pr_Task.tc_UserData = &startup;
        }
        Permit();
        if (process != NULL)
        {
            Wait(startup.signal);
            base->stack = startup.stack;
            result = startup.stack != NULL ? HARALD_OK : HARALD_ERROR_MEMORY;
        }
    }
    ReleaseSemaphore(&base->lock);
    FreeSignal(signal);

    return result;
}

/**
 * stack_stop() - Tell the stack to end and wait until its process is gone.
 * @base: the library base
 *
 * Return: HARALD_OK, HARALD_ERROR_NOT_RUNNING, HARALD_ERROR_BUSY while a
 * session is open, HARALD_ERROR_MEMORY when the task has no signal left.
 */
LONG stack_stop(struct HaraldBase *base)
{
    struct ExecBase *SysBase = base->sysBase;
    BYTE signal = AllocSignal(-1);
    struct StackCall call;
    LONG result = HARALD_ERROR_NOT_RUNNING;

    if (signal < 0)
    {
        return HARALD_ERROR_MEMORY;
    }
    call.function = STACK_STOP;
    call.arguments[0] = (ULONG)FindTask(NULL);
    call.arguments[1] = 1UL << signal;
    call.arguments[2] = 0;

    ObtainSemaphore(&base->lock);
    if (base->stack != NULL)
    {
        result = stack_round_trip(base, &call);
        if (result == HARALD_OK)
        {
            Wait(1UL << signal);
            base->stack = NULL;
        }
    }
    ReleaseSemaphore(&base->lock);
    FreeSignal(signal);

    return result;
}
