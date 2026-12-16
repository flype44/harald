/* SPDX-License-Identifier: MPL-2.0 */
/*
 * adapter.c - one controller: its transport unit, its core and the files
 * its setup asks for.
 *
 * The stack keeps a fixed set of reads queued on the transport and owns a
 * fixed set of write requests; having none free is the back-pressure the
 * core sees. A controller the transport reports gone is closed and its
 * slot freed; when it comes back the transport lists it again.
 */

#include <exec/errors.h>
#include <exec/memory.h>
#include <proto/dos.h>
#include <proto/exec.h>

#include <debug.h>

#include "library/harald_private.h"

#define REGISTRY_NAMES 8u                     /* controllers read from the registry at a time */
#define FIRMWARE_DRAWER "DEVS:Firmware"       /* where firmware files are */
#define FIRMWARE_PATH_SIZE 96u                /* the drawer, a file name and their separator */

/**
 * adapter_send() - The core's send operation: hand one packet to the transport.
 * @context: the adapter
 * @packet: the packet, type octet first
 * @length: its length in octets
 *
 * Return: FALSE when every write request is with the transport; the core
 * tries again when one comes back.
 */
static BOOL adapter_send(APTR context, const UBYTE *packet, ULONG length)
{
    struct StackAdapter *adapter = context;
    struct ExecBase *SysBase = adapter->stack->base->sysBase;

    if (length > adapter->packetSize)
    {
        Kprintf("[harald] a packet of %ld octets is too large for the transport\n", length);
        return TRUE;
    }
    for (ULONG index = 0; index < STACK_WRITES; index++)
    {
        if (!adapter->writeBusy[index])
        {
            struct IOStdReq *request = adapter->writes[index];

            CopyMem((APTR)packet, request->io_Data, length);
            request->io_Command = CMD_WRITE;
            request->io_Length = length;
            adapter->writeBusy[index] = TRUE;
            SendIO((struct IORequest *)request);
            trace_packet(adapter->stack, packet, length, FALSE);
            return TRUE;
        }
    }

    return FALSE;
}

static const struct CoreOps adapterOps = {adapter_send};

/**
 * adapter_queue_read() - Queue one of the adapter's reads on the transport.
 * @adapter: the adapter
 * @index: which read
 */
static void adapter_queue_read(struct StackAdapter *adapter, ULONG index)
{
    struct ExecBase *SysBase = adapter->stack->base->sysBase;
    struct IOStdReq *request = adapter->reads[index];

    request->io_Command = CMD_READ;
    request->io_Length = adapter->packetSize;
    adapter->readBusy[index] = TRUE;
    SendIO((struct IORequest *)request);
}

/**
 * adapter_read_done() - A read came back: give the packet to the core and queue the read again.
 * @adapter: the adapter
 * @index: which read
 *
 * A read that failed because its buffer was too small, or for a reason of
 * the bus, is queued again; one that was aborted, or that says the
 * controller is gone, is not.
 */
static void adapter_read_done(struct StackAdapter *adapter, ULONG index)
{
    struct IOStdReq *request = adapter->reads[index];

    adapter->readBusy[index] = FALSE;
    if (request->io_Error == 0)
    {
        trace_packet(adapter->stack, request->io_Data, request->io_Actual, TRUE);
        core_receive(adapter->core, request->io_Data, request->io_Actual);
    }
    else if (request->io_Error == HCITERR_GONE)
    {
        adapter->gone = TRUE;
    }
    if (!adapter->gone && request->io_Error != IOERR_ABORTED)
    {
        adapter_queue_read(adapter, index);
    }
}

/**
 * adapter_write_done() - A write came back: the core may send again.
 * @adapter: the adapter
 * @index: which write
 */
static void adapter_write_done(struct StackAdapter *adapter, ULONG index)
{
    adapter->writeBusy[index] = FALSE;
    if (adapter->writes[index]->io_Error == HCITERR_GONE)
    {
        adapter->gone = TRUE;
    }
    else
    {
        core_writable(adapter->core);
    }
}

/**
 * adapter_reply() - A request came back from a transport: find whose it is.
 * @stack: the stack
 * @request: the request
 */
void adapter_reply(struct Stack *stack, struct IOStdReq *request)
{
    for (ULONG slot = 0; slot < STACK_ADAPTERS_MAX; slot++)
    {
        struct StackAdapter *adapter = &stack->adapters[slot];

        for (ULONG index = 0; adapter->open && index < STACK_WRITES; index++)
        {
            if (index < STACK_READS && adapter->reads[index] == request)
            {
                adapter_read_done(adapter, index);
                return;
            }
            if (adapter->writes[index] == request)
            {
                adapter_write_done(adapter, index);
                return;
            }
        }
    }
}

/**
 * adapter_free_files() - Free the firmware files the core held.
 * @adapter: the adapter
 */
static void adapter_free_files(struct StackAdapter *adapter)
{
    struct ExecBase *SysBase = adapter->stack->base->sysBase;

    for (ULONG index = 0; index < STACK_FILES; index++)
    {
        FreeVec(adapter->files[index]);
        adapter->files[index] = NULL;
    }
}

/**
 * adapter_file_slot() - Find room to hold one more firmware file.
 * @adapter: the adapter
 *
 * Return: the free slot, NULL when the adapter holds as many files as it can.
 */
static UBYTE **adapter_file_slot(struct StackAdapter *adapter)
{
    for (ULONG index = 0; index < STACK_FILES; index++)
    {
        if (adapter->files[index] == NULL)
        {
            return &adapter->files[index];
        }
    }

    return NULL;
}

/**
 * adapter_open_file() - Open a firmware file and find its size.
 * @adapter: the adapter
 * @name: the file's name, without a path
 * @size: set to the file's size in octets
 *
 * Return: the file, 0 when it is not there.
 */
static BPTR adapter_open_file(struct StackAdapter *adapter, const char *name, LONG *size)
{
    struct DosLibrary *DOSBase = adapter->stack->base->dosBase;
    char path[FIRMWARE_PATH_SIZE] = "";
    BPTR file = 0;

    if (AddPart((STRPTR)path, (STRPTR)FIRMWARE_DRAWER, sizeof(path)) &&
        AddPart((STRPTR)path, (STRPTR)name, sizeof(path)))
    {
        file = Open((STRPTR)path, MODE_OLDFILE);
    }
    if (file != 0)
    {
        (void)Seek(file, 0, OFFSET_END);
        *size = Seek(file, 0, OFFSET_BEGINNING);
    }

    return file;
}

/**
 * adapter_read_file() - Read a whole firmware file into memory.
 * @adapter: the adapter
 * @name: the file's name, without a path
 * @length: set to the file's length
 *
 * Return: the file, the adapter's to free; NULL when it is not there,
 * cannot be read, or the adapter holds as many files as it can.
 */
static UBYTE *adapter_read_file(struct StackAdapter *adapter, const char *name, ULONG *length)
{
    struct ExecBase *SysBase = adapter->stack->base->sysBase;
    struct DosLibrary *DOSBase = adapter->stack->base->dosBase;
    UBYTE **slot = adapter_file_slot(adapter);
    LONG size = 0;
    BPTR file = slot != NULL ? adapter_open_file(adapter, name, &size) : 0;
    UBYTE *data = NULL;

    if (file == 0)
    {
        return NULL;
    }
    if (size > 0)
    {
        data = AllocVec((ULONG)size, MEMF_ANY);
    }
    if (data != NULL && Read(file, data, size) != size)
    {
        FreeVec(data);
        data = NULL;
    }
    Close(file);
    *slot = data;
    *length = (ULONG)size;

    return data;
}

/**
 * adapter_firmware() - The core asks for a firmware file: read it and hand it over.
 * @adapter: the adapter
 */
static void adapter_firmware(struct StackAdapter *adapter)
{
    const char *name = core_firmware_name(adapter->core);
    ULONG length = 0;
    UBYTE *data = adapter_read_file(adapter, name, &length);

    if (data == NULL)
    {
        Kprintf("[harald] %s/%s is missing or unreadable\n", FIRMWARE_DRAWER, name);
    }
    core_firmware(adapter->core, data, length);
}

/**
 * adapter_control() - Run one control command on the transport and wait for it.
 * @adapter: the adapter
 * @command: the command
 * @data: its payload, or NULL
 * @length: the payload's length
 *
 * Return: FALSE when the transport refused.
 */
static BOOL adapter_control(struct StackAdapter *adapter, UWORD command, APTR data, ULONG length)
{
    struct ExecBase *SysBase = adapter->stack->base->sysBase;
    struct IOStdReq *request = adapter->control;

    request->io_Command = command;
    request->io_Data = data;
    request->io_Length = length;

    return (BOOL)(DoIO((struct IORequest *)request) == 0);
}

/**
 * adapter_line() - The core asks for a change of the line: have the transport make it.
 * @adapter: the adapter
 *
 * The stack waits here while the controller is switched off and on.
 */
static void adapter_line(struct StackAdapter *adapter)
{
    struct CoreLine line;
    struct HciTransportBaud baud;
    BOOL done = TRUE;

    core_line(adapter->core, &line);
    baud.baud = line.baud;
    baud.flags = HCIT_BAUD_FLOW_CONTROL;
    if (line.powerCycle)
    {
        done = adapter_control(adapter, HCIT_CMD_POWER_CYCLE, NULL, 0);
    }
    done = (BOOL)(done && adapter_control(adapter, HCIT_CMD_SET_BAUD, &baud, sizeof(baud)));
    if (!done)
    {
        Kprintf("[harald] %s cannot set the line to %ld baud\n", adapter->name.device, line.baud);
    }
    core_line_done(adapter->core, done);
}

/**
 * adapter_core_event() - Act on one event of the adapter's core.
 * @adapter: the adapter
 * @event: the event
 */
static void adapter_core_event(struct StackAdapter *adapter, const struct CoreEvent *event)
{
    switch (event->kind)
    {
    case CORE_EVENT_FIRMWARE_WANTED:
        adapter_firmware(adapter);
        break;
    case CORE_EVENT_FIRMWARE_DONE:
        adapter_free_files(adapter);
        break;
    case CORE_EVENT_LINE_WANTED:
        adapter_line(adapter);
        break;
    default:
        session_core_event(adapter, event);
        break;
    }
}

/**
 * adapter_run() - Run the adapter's core and pass on what it reports.
 * @adapter: the adapter
 *
 * An adapter whose controller is gone is closed here.
 */
void adapter_run(struct StackAdapter *adapter)
{
    struct CoreEvent event;

    if (adapter->gone)
    {
        session_adapter_removed(adapter);
        adapter_close(adapter);
        return;
    }
    core_run(adapter->core, stack_now(adapter->stack));
    while (core_event(adapter->core, &event))
    {
        adapter_core_event(adapter, &event);
    }
}

/**
 * adapter_free() - Free an adapter's requests, buffers and core.
 * @adapter: the adapter, with nothing under way on the transport
 */
static void adapter_free(struct StackAdapter *adapter)
{
    struct ExecBase *SysBase = adapter->stack->base->sysBase;

    adapter_free_files(adapter);
    for (ULONG index = 0; index < STACK_WRITES; index++)
    {
        struct IOStdReq *read = index < STACK_READS ? adapter->reads[index] : NULL;
        struct IOStdReq *write = adapter->writes[index];

        if (read != NULL)
        {
            FreeVec(read->io_Data);
            DeleteIORequest((struct IORequest *)read);
            adapter->reads[index] = NULL;
        }
        if (write != NULL)
        {
            FreeVec(write->io_Data);
            DeleteIORequest((struct IORequest *)write);
            adapter->writes[index] = NULL;
        }
    }
    FreeVec(adapter->core);
    adapter->core = NULL;
    if (adapter->control != NULL)
    {
        DeleteIORequest((struct IORequest *)adapter->control);
        adapter->control = NULL;
    }
    adapter->open = FALSE;
}

/**
 * adapter_close() - Close a controller's transport unit and free the adapter.
 * @adapter: the adapter, its core stopped or its controller gone
 *
 * Writes under way are waited for: a transport replies a write once it
 * has taken the packet. Reads are aborted.
 */
void adapter_close(struct StackAdapter *adapter)
{
    struct Stack *stack = adapter->stack;
    struct ExecBase *SysBase = stack->base->sysBase;

    for (ULONG index = 0; index < STACK_WRITES; index++)
    {
        if (adapter->writeBusy[index])
        {
            (void)WaitIO((struct IORequest *)adapter->writes[index]);
            adapter->writeBusy[index] = FALSE;
        }
        if (index < STACK_READS && adapter->readBusy[index])
        {
            AbortIO((struct IORequest *)adapter->reads[index]);
            (void)WaitIO((struct IORequest *)adapter->reads[index]);
            adapter->readBusy[index] = FALSE;
        }
    }
    CloseDevice((struct IORequest *)adapter->control);
    handle_free(&stack->adapterHandles, (ULONG)(adapter - stack->adapters));
    adapter_free(adapter);
}

/**
 * adapter_new_request() - Make a request for the opened unit with a packet buffer.
 * @adapter: the adapter, its unit open
 *
 * Return: the request, NULL without memory.
 */
static struct IOStdReq *adapter_new_request(struct StackAdapter *adapter)
{
    struct ExecBase *SysBase = adapter->stack->base->sysBase;
    struct IOStdReq *request = CreateIORequest(adapter->stack->ioPort, sizeof(*request));

    if (request == NULL)
    {
        return NULL;
    }
    request->io_Device = adapter->control->io_Device;
    request->io_Unit = adapter->control->io_Unit;
    request->io_Data = AllocVec(adapter->packetSize, MEMF_PUBLIC);
    if (request->io_Data == NULL)
    {
        DeleteIORequest((struct IORequest *)request);
        return NULL;
    }

    return request;
}

/**
 * adapter_allocate() - Make the adapter's requests, buffers and core.
 * @adapter: the adapter, its unit open and queried
 *
 * Return: FALSE without memory; adapter_free() frees what was made.
 */
static BOOL adapter_allocate(struct StackAdapter *adapter)
{
    struct ExecBase *SysBase = adapter->stack->base->sysBase;
    BOOL complete = TRUE;

    for (ULONG index = 0; index < STACK_WRITES; index++)
    {
        if (index < STACK_READS)
        {
            adapter->reads[index] = adapter_new_request(adapter);
            complete = (BOOL)(complete && adapter->reads[index] != NULL);
        }
        adapter->writes[index] = adapter_new_request(adapter);
        complete = (BOOL)(complete && adapter->writes[index] != NULL);
    }
    adapter->core = AllocVec(core_size(), MEMF_PUBLIC);

    return (BOOL)(complete && adapter->core != NULL);
}

/**
 * adapter_query() - Ask the transport who the controller is and what it takes.
 * @adapter: the adapter, its unit open
 *
 * Return: FALSE when the transport does not answer, or speaks another version of the interface.
 */
static BOOL adapter_query(struct StackAdapter *adapter)
{
    const struct HciTransportQuery none = {0};

    adapter->query = none;
    if (!adapter_control(adapter, HCIT_CMD_QUERY, &adapter->query, sizeof(adapter->query)) ||
        adapter->query.version != HCIT_VERSION)
    {
        return FALSE;
    }
    adapter->packetSize = 0;
    for (ULONG index = 0; index < HCIT_PACKET_TYPES; index++)
    {
        if (adapter->query.maxPacket[index] > adapter->packetSize)
        {
            adapter->packetSize = adapter->query.maxPacket[index];
        }
    }
    if (adapter->packetSize == 0)
    {
        adapter->packetSize = STACK_PACKET_SIZE;
    }

    return TRUE;
}

/**
 * adapter_identity() - Tell the core who the transport says the controller is.
 * @adapter: the adapter, queried
 * @identity: where to
 */
static void adapter_identity(const struct StackAdapter *adapter, struct CoreIdentity *identity)
{
    const struct HciTransportQuery *query = &adapter->query;

    identity->bus = (UBYTE)query->bus;
    identity->line = 0;
    if (query->capabilities & HCIT_CAP_BAUD)
    {
        identity->line |= CORE_LINE_BAUD;
    }
    if (query->capabilities & HCIT_CAP_POWER_CYCLE)
    {
        identity->line |= CORE_LINE_POWER;
    }
    identity->usbVendor = query->usbVendor;
    identity->usbProduct = query->usbProduct;
    identity->usbRelease = query->usbRelease;
    identity->maxBaud = query->maxBaud;
    identity->addressValid = (BOOL)(query->addressValid != 0);
    for (ULONG index = 0; index < CORE_ADDRESS_SIZE; index++)
    {
        identity->address[index] = query->address[index];
    }
}

/**
 * adapter_open() - Open a listed controller and start bringing it up.
 * @stack: the stack
 * @name: the transport device and unit
 *
 * A controller that cannot be opened is passed over; the next scan tries again.
 */
static void adapter_open(struct Stack *stack, const struct HciTransportName *name)
{
    struct ExecBase *SysBase = stack->base->sysBase;
    LONG slot = handle_take(&stack->adapterHandles);

    if (slot == HANDLE_NO_SLOT)
    {
        return;
    }

    struct StackAdapter *adapter = &stack->adapters[slot];
    struct CoreIdentity identity;

    adapter->stack = stack;
    adapter->name = *name;
    adapter->gone = FALSE;
    adapter->discoverySession = STACK_NO_SESSION;
    pairing_adapter_open(adapter);
    adapter->control = CreateIORequest(stack->ioPort, sizeof(*adapter->control));
    if (adapter->control == NULL ||
        OpenDevice((CONST_STRPTR)name->device, name->unit, (struct IORequest *)adapter->control, 0) != 0)
    {
        handle_free(&stack->adapterHandles, (ULONG)slot);
        adapter_free(adapter);
        return;
    }
    adapter->open = TRUE;
    if (!adapter_query(adapter) || !adapter_allocate(adapter))
    {
        Kprintf("[harald] %s unit %ld cannot be used\n", name->device, name->unit);
        CloseDevice((struct IORequest *)adapter->control);
        handle_free(&stack->adapterHandles, (ULONG)slot);
        adapter_free(adapter);
        return;
    }

    adapter_identity(adapter, &identity);
    core_init(adapter->core, &adapterOps, adapter, &identity, stack_now(stack));
    for (ULONG index = 0; index < STACK_READS; index++)
    {
        adapter_queue_read(adapter, index);
    }
    session_notify(stack, STACK_NO_SESSION, HARALD_EVENT_ADAPTER_ADDED, adapter, HARALD_HANDLE_NONE, 0, HARALD_OK,
                   0);
    core_start(adapter->core);
}

/**
 * adapter_is_open() - Whether a listed controller is open already.
 * @stack: the stack
 * @name: the transport device and unit
 *
 * Return: TRUE when an adapter has it.
 */
static BOOL adapter_is_open(const struct Stack *stack, const struct HciTransportName *name)
{
    for (ULONG index = 0; index < STACK_ADAPTERS_MAX; index++)
    {
        const struct StackAdapter *adapter = &stack->adapters[index];

        if (adapter->open && hcit_same_name(name->device, name->unit, &adapter->name))
        {
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * adapter_scan() - Open every controller the transports list that is not open yet.
 * @stack: the stack
 */
void adapter_scan(struct Stack *stack)
{
    struct ExecBase *SysBase = stack->base->sysBase;
    struct HciTransportName names[REGISTRY_NAMES];
    ULONG count = hcit_registry_list(SysBase, names, REGISTRY_NAMES);

    for (ULONG index = 0; index < count && index < REGISTRY_NAMES; index++)
    {
        if (!adapter_is_open(stack, &names[index]))
        {
            adapter_open(stack, &names[index]);
        }
    }
}
