/* SPDX-License-Identifier: MPL-2.0 */
/*
 * api.c - the client calls of harald.library.
 *
 * Every call but the two that start and stop the stack is a message to the
 * stack process and waits for its reply: the stack answers at once, so the
 * call returns at once, and it is the only context that touches the stack's
 * state. The library's lock is held shared across the round trip, which
 * keeps the stack from ending under a call.
 */

#include <exec/memory.h>
#include <proto/exec.h>

#include "library/harald_private.h"

/**
 * stack_round_trip() - Send a call to the stack and wait for its reply.
 * @base: the library base, with the stack running and kept from ending
 * @call: the call, its function and arguments set
 *
 * The reply comes to a port on the caller's stack with a signal of its own.
 *
 * Return: the call's result, HARALD_ERROR_MEMORY when the task has no signal left.
 */
LONG stack_round_trip(struct HaraldBase *base, struct StackCall *call)
{
    struct ExecBase *SysBase = base->sysBase;
    struct MsgPort port;
    BYTE signal = AllocSignal(-1);

    if (signal < 0)
    {
        return HARALD_ERROR_MEMORY;
    }
    port.mp_Node.ln_Type = NT_MSGPORT;
    port.mp_Node.ln_Name = NULL;
    port.mp_Flags = PA_SIGNAL;
    port.mp_SigBit = (UBYTE)signal;
    port.mp_SigTask = FindTask(NULL);
    port.mp_MsgList.lh_Head = (struct Node *)&port.mp_MsgList.lh_Tail;
    port.mp_MsgList.lh_Tail = NULL;
    port.mp_MsgList.lh_TailPred = (struct Node *)&port.mp_MsgList.lh_Head;

    call->message.mn_Node.ln_Type = NT_MESSAGE;
    call->message.mn_ReplyPort = &port;
    call->message.mn_Length = sizeof(*call);
    PutMsg(base->stack->callPort, &call->message);
    WaitPort(&port);
    (void)GetMsg(&port);
    FreeSignal(signal);

    return call->result;
}

/**
 * api_call_many() - Make a call of the running stack.
 * @base: the library base
 * @function: an enum StackFunction
 * @arguments: its arguments
 * @count: how many
 *
 * Return: the call's result, HARALD_ERROR_NOT_RUNNING while the stack is not started.
 */
static LONG api_call_many(struct HaraldBase *base, UWORD function, const ULONG *arguments, ULONG count)
{
    struct ExecBase *SysBase = base->sysBase;
    struct StackCall call;
    LONG result = HARALD_ERROR_NOT_RUNNING;

    call.function = function;
    for (ULONG index = 0; index < STACK_ARGUMENTS; index++)
    {
        call.arguments[index] = index < count ? arguments[index] : 0;
    }

    ObtainSemaphoreShared(&base->lock);
    if (base->stack != NULL)
    {
        result = stack_round_trip(base, &call);
    }
    ReleaseSemaphore(&base->lock);

    return result;
}

/**
 * api_call() - Make a call of the running stack with up to three arguments.
 * @base: the library base
 * @function: an enum StackFunction
 * @first: the first argument
 * @second: the second
 * @third: the third
 *
 * Return: the call's result, HARALD_ERROR_NOT_RUNNING while the stack is not started.
 */
static LONG api_call(struct HaraldBase *base, UWORD function, ULONG first, ULONG second, ULONG third)
{
    const ULONG arguments[] = {first, second, third};

    return api_call_many(base, function, arguments, sizeof(arguments) / sizeof(arguments[0]));
}

/**
 * HaraldStartStack() - Start the stack: its process opens every controller the transports list.
 * @base: the library base (A6)
 *
 * Return: HARALD_OK, HARALD_ERROR_RUNNING when it runs already, HARALD_ERROR_MEMORY.
 */
LONG HaraldStartStack(struct HaraldBase *base asm("a6"))
{
    return stack_start(base);
}

/**
 * HaraldStopStack() - Stop the stack: every controller is reset and closed.
 * @base: the library base (A6)
 *
 * While a session is open the stack does not stop: every session is sent
 * HARALD_EVENT_STACK_STOPPING, and the caller tries again once they closed.
 *
 * Return: HARALD_OK, HARALD_ERROR_NOT_RUNNING, HARALD_ERROR_BUSY while a session is open.
 */
LONG HaraldStopStack(struct HaraldBase *base asm("a6"))
{
    return stack_stop(base);
}

/**
 * HaraldOpenSession() - Open a session.
 * @eventPort: the client's port for struct HaraldEvent messages (A0)
 * @base: the library base (A6)
 *
 * An event for each adapter there is follows at once.
 *
 * Return: the session, HARALD_HANDLE_NONE when the stack is not started or has no room.
 */
HaraldHandle HaraldOpenSession(struct MsgPort *eventPort asm("a0"), struct HaraldBase *base asm("a6"))
{
    LONG result = api_call(base, STACK_OPEN_SESSION, (ULONG)eventPort, 0, 0);

    return result < 0 ? HARALD_HANDLE_NONE : (HaraldHandle)result;
}

/**
 * HaraldCloseSession() - Close a session and release what was made through it.
 * @session: the session (D0)
 * @base: the library base (A6)
 *
 * Events already sent stay the client's to reply.
 */
VOID HaraldCloseSession(HaraldHandle session asm("d0"), struct HaraldBase *base asm("a6"))
{
    (void)api_call(base, STACK_CLOSE_SESSION, session, 0, 0);
}

/**
 * HaraldGetAdapters() - List the adapters.
 * @session: the session (D0)
 * @adapters: where their handles go (A0)
 * @max: how many fit there (D1)
 * @base: the library base (A6)
 *
 * Return: how many adapters there are, which may be more than @max; a HaraldError.
 */
LONG HaraldGetAdapters(HaraldHandle session asm("d0"), HaraldHandle *adapters asm("a0"), ULONG max asm("d1"),
                       struct HaraldBase *base asm("a6"))
{
    return api_call(base, STACK_GET_ADAPTERS, session, (ULONG)adapters, max);
}

/**
 * HaraldGetAdapterInfo() - Copy out what is known about an adapter.
 * @adapter: the adapter (D0)
 * @info: where to (A0)
 * @size: the size of the caller's structure (D1)
 * @base: the library base (A6)
 *
 * Return: HARALD_OK or a HaraldError.
 */
LONG HaraldGetAdapterInfo(HaraldHandle adapter asm("d0"), struct HaraldAdapterInfo *info asm("a0"),
                          ULONG size asm("d1"), struct HaraldBase *base asm("a6"))
{
    return api_call(base, STACK_GET_ADAPTER_INFO, adapter, (ULONG)info, size);
}

/**
 * HaraldStartDiscovery() - Look for nearby devices.
 * @session: the session (D0)
 * @adapter: the adapter to look with (D1)
 * @kinds: enum HaraldDiscover flags (D2)
 * @base: the library base (A6)
 *
 * HARALD_EVENT_DEVICE_FOUND and HARALD_EVENT_DEVICE_CHANGED follow, then
 * HARALD_EVENT_REQUEST_COMPLETE with the request number returned.
 *
 * Return: the request number, or a HaraldError.
 */
LONG HaraldStartDiscovery(HaraldHandle session asm("d0"), HaraldHandle adapter asm("d1"), ULONG kinds asm("d2"),
                          struct HaraldBase *base asm("a6"))
{
    return api_call(base, STACK_START_DISCOVERY, session, adapter, kinds);
}

/**
 * HaraldStopDiscovery() - Stop this session's discovery; its request completes.
 * @session: the session (D0)
 * @adapter: the adapter (D1)
 * @base: the library base (A6)
 *
 * Return: HARALD_OK or a HaraldError.
 */
LONG HaraldStopDiscovery(HaraldHandle session asm("d0"), HaraldHandle adapter asm("d1"),
                         struct HaraldBase *base asm("a6"))
{
    return api_call(base, STACK_STOP_DISCOVERY, session, adapter, 0);
}

/**
 * HaraldGetDeviceInfo() - Copy out what is known about a device.
 * @device: the device (D0)
 * @info: where to (A0)
 * @size: the size of the caller's structure (D1)
 * @base: the library base (A6)
 *
 * Return: HARALD_OK or a HaraldError.
 */
LONG HaraldGetDeviceInfo(HaraldHandle device asm("d0"), struct HaraldDeviceInfo *info asm("a0"),
                         ULONG size asm("d1"), struct HaraldBase *base asm("a6"))
{
    return api_call(base, STACK_GET_DEVICE_INFO, device, (ULONG)info, size);
}

/**
 * HaraldSetTrace() - Write every HCI packet to a file in the btsnoop format, or stop doing so.
 * @file: the file's name with its full path, NULL to stop (A0)
 * @base: the library base (A6)
 *
 * Return: HARALD_OK or a HaraldError.
 */
LONG HaraldSetTrace(CONST_STRPTR file asm("a0"), struct HaraldBase *base asm("a6"))
{
    return api_call(base, STACK_SET_TRACE, (ULONG)file, 0, 0);
}

/**
 * HaraldGetDevices() - List the devices the stack knows: found, connected or paired.
 * @session: the session (D0)
 * @devices: where their handles go (A0)
 * @max: how many fit there (D1)
 * @base: the library base (A6)
 *
 * Return: how many devices there are, which may be more than @max; a HaraldError.
 */
LONG HaraldGetDevices(HaraldHandle session asm("d0"), HaraldHandle *devices asm("a0"), ULONG max asm("d1"),
                      struct HaraldBase *base asm("a6"))
{
    return api_call(base, STACK_GET_DEVICES, session, (ULONG)devices, max);
}

/**
 * HaraldFindDevice() - Get the handle of the device with an address, known before or not.
 * @session: the session (D0)
 * @adapter: the adapter to reach it with (D1)
 * @address: its address, six octets, most significant first (A0)
 * @base: the library base (A6)
 *
 * Return: the device, HARALD_HANDLE_NONE when a handle is bad or the stack is not started.
 */
HaraldHandle HaraldFindDevice(HaraldHandle session asm("d0"), HaraldHandle adapter asm("d1"),
                              const UBYTE *address asm("a0"), struct HaraldBase *base asm("a6"))
{
    LONG result = api_call(base, STACK_FIND_DEVICE, session, adapter, (ULONG)address);

    return result < 0 ? HARALD_HANDLE_NONE : (HaraldHandle)result;
}

/**
 * HaraldRegisterAgent() - Make this session the one that answers pairing questions.
 * @session: the session (D0)
 * @base: the library base (A6)
 *
 * The questions arrive as HARALD_EVENT_PAIRING_QUESTION. The session is the
 * agent until it closes.
 *
 * Return: HARALD_OK, HARALD_ERROR_BUSY when another session is the agent, or a HaraldError.
 */
LONG HaraldRegisterAgent(HaraldHandle session asm("d0"), struct HaraldBase *base asm("a6"))
{
    return api_call(base, STACK_REGISTER_AGENT, session, 0, 0);
}

/**
 * HaraldPair() - Pair with a device and store its key.
 * @session: the session (D0)
 * @device: the device (D1)
 * @base: the library base (A6)
 *
 * The device is connected to first when it is not. HARALD_EVENT_REQUEST_COMPLETE
 * follows with the request number returned.
 *
 * Return: the request number, or a HaraldError.
 */
LONG HaraldPair(HaraldHandle session asm("d0"), HaraldHandle device asm("d1"), struct HaraldBase *base asm("a6"))
{
    return api_call(base, STACK_PAIR, session, device, 0);
}

/**
 * HaraldAnswerPairing() - Answer the pairing question asked about a device.
 * @session: the session, the agent (D0)
 * @device: the device (D1)
 * @accept: the user said yes, or typed what was asked for (D2)
 * @number: for HARALD_QUESTION_PASSKEY: the number typed (D3)
 * @pin: for HARALD_QUESTION_PIN: the PIN typed, 1 to 16 characters (A0)
 * @base: the library base (A6)
 *
 * Return: HARALD_OK or a HaraldError; HARALD_ERROR_BUSY when nothing is asked.
 */
LONG HaraldAnswerPairing(HaraldHandle session asm("d0"), HaraldHandle device asm("d1"), LONG accept asm("d2"),
                         ULONG number asm("d3"), CONST_STRPTR pin asm("a0"), struct HaraldBase *base asm("a6"))
{
    const ULONG arguments[] = {session, device, (ULONG)accept, number, (ULONG)pin};

    return api_call_many(base, STACK_ANSWER_PAIRING, arguments, sizeof(arguments) / sizeof(arguments[0]));
}

/**
 * HaraldForget() - Forget a paired device: its key is removed and its connection ended.
 * @session: the session (D0)
 * @device: the device (D1)
 * @base: the library base (A6)
 *
 * Return: HARALD_OK or a HaraldError.
 */
LONG HaraldForget(HaraldHandle session asm("d0"), HaraldHandle device asm("d1"), struct HaraldBase *base asm("a6"))
{
    return api_call(base, STACK_FORGET, session, device, 0);
}

/**
 * HaraldWatchService() - Be told of the paired devices that have a service.
 * @session: the session (D0)
 * @service: the service's UUID; one of the 16-bit Bluetooth identifiers (A0)
 * @base: the library base (A6)
 *
 * HARALD_EVENT_SERVICE_PRESENT arrives for each such device that is
 * connected now, and whenever one is connected later. The watch lasts
 * until the session closes.
 *
 * Return: HARALD_OK or a HaraldError.
 */
LONG HaraldWatchService(HaraldHandle session asm("d0"), const struct HaraldUUID *service asm("a0"),
                        struct HaraldBase *base asm("a6"))
{
    return api_call(base, STACK_WATCH_SERVICE, session, (ULONG)service, 0);
}

/**
 * HaraldQueryServices() - Ask a device for the service records of a service.
 * @session: the session (D0)
 * @device: the device (D1)
 * @service: the UUID of a service class or a protocol; one of the 16-bit Bluetooth identifiers (A0)
 * @base: the library base (A6)
 *
 * The device is connected to first when it is not. HARALD_EVENT_REQUEST_COMPLETE
 * follows with the request number returned; with HARALD_ERROR_DEVICE its
 * status is an enum HaraldQueryStatus. HaraldGetServices() then has the answer.
 *
 * Return: the request number, or a HaraldError.
 */
LONG HaraldQueryServices(HaraldHandle session asm("d0"), HaraldHandle device asm("d1"),
                         const struct HaraldUUID *service asm("a0"), struct HaraldBase *base asm("a6"))
{
    return api_call(base, STACK_QUERY_SERVICES, session, device, (ULONG)service);
}

/**
 * HaraldGetServices() - Copy out the answer to the session's last service query.
 * @session: the session (D0)
 * @request: the query's request number (D1)
 * @data: where the answer goes, or NULL to only learn its length (A0)
 * @size: how much fits there (D2)
 * @base: the library base (A6)
 *
 * The answer is a Service Discovery data element sequence that holds one
 * attribute list for each matching record. It is kept until the session's
 * next query completes.
 *
 * Return: the answer's whole length in octets, or a HaraldError.
 */
LONG HaraldGetServices(HaraldHandle session asm("d0"), LONG request asm("d1"), UBYTE *data asm("a0"),
                       ULONG size asm("d2"), struct HaraldBase *base asm("a6"))
{
    const ULONG arguments[] = {session, (ULONG)request, (ULONG)data, size};

    return api_call_many(base, STACK_GET_SERVICES, arguments, sizeof(arguments) / sizeof(arguments[0]));
}

/**
 * HaraldOpenChannel() - Open a channel to a device.
 * @session: the session (D0)
 * @device: the device (D1)
 * @spec: which channel (A0)
 * @base: the library base (A6)
 *
 * The device is connected to first when it is not, and the connection's
 * security raised to what the spec asks. HARALD_EVENT_CHANNEL_OPEN or
 * HARALD_EVENT_CHANNEL_CLOSED follows.
 *
 * Return: the channel's handle, or a HaraldError.
 */
LONG HaraldOpenChannel(HaraldHandle session asm("d0"), HaraldHandle device asm("d1"),
                       const struct HaraldChannelSpec *spec asm("a0"), struct HaraldBase *base asm("a6"))
{
    return api_call(base, STACK_OPEN_CHANNEL, session, device, (ULONG)spec);
}

/**
 * HaraldListen() - Take the channels that devices open on a PSM.
 * @session: the session (D0)
 * @spec: which channels (A0)
 * @base: the library base (A6)
 *
 * HARALD_EVENT_CHANNEL_OPEN tells of each, with a new channel's handle
 * and this listener's.
 *
 * Return: the listener's handle, HARALD_ERROR_BUSY when the PSM is listened on, or a HaraldError.
 */
LONG HaraldListen(HaraldHandle session asm("d0"), const struct HaraldChannelSpec *spec asm("a0"),
                  struct HaraldBase *base asm("a6"))
{
    return api_call(base, STACK_LISTEN, session, (ULONG)spec, 0);
}

/**
 * HaraldSend() - Send a payload on an open channel.
 * @channel: the channel (D0)
 * @data: the payload (A0)
 * @length: its length in octets, at most what HARALD_EVENT_CHANNEL_OPEN said (D1)
 * @base: the library base (A6)
 *
 * "Sent" means handed to the controller.
 *
 * Return: HARALD_OK, HARALD_ERROR_FULL when there is no room now (HARALD_EVENT_CHANNEL_WRITABLE
 * follows), or a HaraldError.
 */
LONG HaraldSend(HaraldHandle channel asm("d0"), const UBYTE *data asm("a0"), ULONG length asm("d1"),
                struct HaraldBase *base asm("a6"))
{
    return api_call(base, STACK_SEND, channel, (ULONG)data, length);
}

/**
 * HaraldCloseChannel() - Close a channel, or end a listener.
 * @channel: the channel or the listener (D0)
 * @base: the library base (A6)
 *
 * The handle names nothing from now on; no event follows. The channels a
 * listener took stay open.
 *
 * Return: HARALD_OK or HARALD_ERROR_HANDLE.
 */
LONG HaraldCloseChannel(HaraldHandle channel asm("d0"), struct HaraldBase *base asm("a6"))
{
    return api_call(base, STACK_CLOSE_CHANNEL, channel, 0, 0);
}

/**
 * HaraldSetDeviceData() - Keep a block of data with a paired device.
 * @session: the session (D0)
 * @device: the device, paired (D1)
 * @tag: names the block; by convention the 16-bit identifier of the service it belongs to (D2)
 * @data: the data (A0)
 * @length: its length in octets, at most HARALD_DEVICE_DATA_SIZE; 0 removes the block (D3)
 * @base: the library base (A6)
 *
 * The block is stored with the device's key and forgotten with it: the
 * place for what a service must know of a device before it can ask it.
 *
 * Return: HARALD_OK or a HaraldError.
 */
LONG HaraldSetDeviceData(HaraldHandle session asm("d0"), HaraldHandle device asm("d1"), ULONG tag asm("d2"),
                         const UBYTE *data asm("a0"), ULONG length asm("d3"), struct HaraldBase *base asm("a6"))
{
    const ULONG arguments[] = {session, device, tag, (ULONG)data, length};

    return api_call_many(base, STACK_SET_DEVICE_DATA, arguments, sizeof(arguments) / sizeof(arguments[0]));
}

/**
 * HaraldGetDeviceData() - Copy out a block of data kept with a paired device.
 * @session: the session (D0)
 * @device: the device, paired (D1)
 * @tag: names the block (D2)
 * @data: where it goes, or NULL to only learn its length (A0)
 * @size: how much fits there (D3)
 * @base: the library base (A6)
 *
 * Return: the block's whole length in octets, 0 when there is none, or a HaraldError.
 */
LONG HaraldGetDeviceData(HaraldHandle session asm("d0"), HaraldHandle device asm("d1"), ULONG tag asm("d2"),
                         UBYTE *data asm("a0"), ULONG size asm("d3"), struct HaraldBase *base asm("a6"))
{
    const ULONG arguments[] = {session, device, tag, (ULONG)data, size};

    return api_call_many(base, STACK_GET_DEVICE_DATA, arguments, sizeof(arguments) / sizeof(arguments[0]));
}

/**
 * HaraldGattRequest() - Ask an LE device's attribute server for something.
 * @session: the session (D0)
 * @device: the device (D1)
 * @request: what to ask (A0)
 * @base: the library base (A6)
 *
 * The requests to one device run one after the other, in the order they
 * were made. A device that is not connected is connected first, which for
 * an LE device means waiting until it shows itself. The outcome arrives as
 * HARALD_EVENT_REQUEST_COMPLETE; when it is HARALD_OK the event's data and
 * length are what the device answered: an array of struct
 * HaraldGattService, HaraldGattCharacteristic or HaraldGattDescriptor, or
 * the value read.
 *
 * Return: the request number, or a HaraldError; HARALD_ERROR_ARGUMENT for a device that is no LE device.
 */
LONG HaraldGattRequest(HaraldHandle session asm("d0"), HaraldHandle device asm("d1"),
                       const struct HaraldGattRequest *request asm("a0"), struct HaraldBase *base asm("a6"))
{
    return api_call(base, STACK_GATT_REQUEST, session, device, (ULONG)request);
}

/**
 * HaraldGattNotify() - Take the values an LE device sends from a range of attribute handles.
 * @session: the session (D0)
 * @device: the device (D1)
 * @first: the first attribute handle; 0 to take none any more (D2)
 * @last: the last attribute handle (D3)
 * @base: the library base (A6)
 *
 * Each notification or indication from the range arrives as
 * HARALD_EVENT_GATT_VALUE. A session has one range per device. While any
 * session has one, the device's connection is kept. Whether the device
 * sends anything is up to what the service wrote to it.
 *
 * Return: HARALD_OK or a HaraldError.
 */
LONG HaraldGattNotify(HaraldHandle session asm("d0"), HaraldHandle device asm("d1"), ULONG first asm("d2"),
                      ULONG last asm("d3"), struct HaraldBase *base asm("a6"))
{
    const ULONG arguments[] = {session, device, first, last};

    return api_call_many(base, STACK_GATT_NOTIFY, arguments, sizeof(arguments) / sizeof(arguments[0]));
}

/**
 * HaraldConnect() - Connect to a paired device now.
 * @session: the session (D0)
 * @device: the device (D1)
 * @base: the library base (A6)
 *
 * The services that watch for the device take the connection; one that
 * nothing uses ends by itself. HARALD_EVENT_DEVICE_CHANGED tells when the
 * device is connected, and when the attempt is over without that. A
 * device that HaraldDisconnect() set apart is connected to by itself
 * again from now on.
 *
 * Return: HARALD_OK when it is connected or on its way, or a HaraldError; HARALD_ERROR_NOT_PAIRED for a
 * device that is not paired.
 */
LONG HaraldConnect(HaraldHandle session asm("d0"), HaraldHandle device asm("d1"), struct HaraldBase *base asm("a6"))
{
    return api_call(base, STACK_CONNECT, session, device, 0);
}

/**
 * HaraldDisconnect() - End a device's connection, and keep it apart.
 * @session: the session (D0)
 * @device: the device (D1)
 * @base: the library base (A6)
 *
 * The stack does not connect to the device by itself again until
 * HaraldConnect(), a new pairing or the stack's next start.
 *
 * Return: HARALD_OK or a HaraldError.
 */
LONG HaraldDisconnect(HaraldHandle session asm("d0"), HaraldHandle device asm("d1"), struct HaraldBase *base asm("a6"))
{
    return api_call(base, STACK_DISCONNECT, session, device, 0);
}

/**
 * HaraldPublishService() - Offer a service of this machine's to the devices that look for it.
 * @session: the session (D0)
 * @record: the service record: its attribute list, one data element sequence of attribute ID (a 16-bit
 *          unsigned integer) and value in turn, the IDs ascending, the ServiceClassIDList first, without the
 *          ServiceRecordHandle; copied by the call (A0)
 * @length: its length in octets, at most HARALD_SERVICE_RECORD_SIZE (D1)
 * @base: the library base (A6)
 *
 * The stack's service discovery server gives the record a handle of its
 * own and answers for it on every adapter that runs, and on one that
 * starts later. It is offered until HaraldWithdrawService() or until the
 * session closes.
 *
 * Return: the service's handle, or a HaraldError; HARALD_ERROR_ARGUMENT for a record that does not hold together,
 * HARALD_ERROR_MEMORY when as many are published as the stack holds.
 */
LONG HaraldPublishService(HaraldHandle session asm("d0"), const UBYTE *record asm("a0"), ULONG length asm("d1"),
                          struct HaraldBase *base asm("a6"))
{
    return api_call(base, STACK_PUBLISH_SERVICE, session, (ULONG)record, length);
}

/**
 * HaraldWithdrawService() - Offer a published service no more.
 * @session: the session that published it (D0)
 * @service: what HaraldPublishService() returned (D1)
 * @base: the library base (A6)
 *
 * Return: HARALD_OK or a HaraldError.
 */
LONG HaraldWithdrawService(HaraldHandle session asm("d0"), LONG service asm("d1"), struct HaraldBase *base asm("a6"))
{
    return api_call(base, STACK_WITHDRAW_SERVICE, session, (ULONG)service, 0);
}
