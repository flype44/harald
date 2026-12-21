/* SPDX-License-Identifier: MPL-2.0 */
/*
 * HaraldHFP - the hands-free service, as far as a proof of concept goes:
 * the Audio Gateway's Service Level Connection with a paired hands-free
 * device (a speaker, a headset), for the battery level it reports.
 *
 * A client of harald.library around two portable parts: the RFCOMM
 * multiplexer (hfp/rfcomm.h) and the gateway (hfp/ag.h). One loop takes the
 * session's events and the timer.
 *
 * Decided here:
 *
 * - The gateway's record is published and its server channel served, so a
 *   device may connect to us. A paired device with the Hands-Free service
 *   that is connected (SERVICE_PRESENT) is asked for its record, and given
 *   HFP_DELAY_MS to connect first; then we connect to its server channel.
 * - What happens is written to the program's output, one line an event, so
 *   that it can be read in a file (Run >RAM:HaraldHFP.log HaraldHFP). The
 *   last battery level of a device is also kept in ENV:Harald/battery as
 *   one line: the device's address and the level in percent. The level
 *   comes from the HF indicator of HFP 1.10 or from Apple's report, which
 *   the gateway takes alike (hfp/ag.h).
 * - Built, not installed: an experiment run by hand.
 */

#include <devices/timer.h>
#include <dos/dos.h>
#include <exec/memory.h>
#include <libraries/harald.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/harald.h>
#include <proto/timer.h>

#include "hfp/ag.h"
#include "hfp/rfcomm.h"

#define MILLISECONDS 1000u          /* in a second; microseconds in a millisecond */
#define HFP_DELAY_MS 3000u          /* how long a device is given to connect to us first; a working value */
#define QUERY_NONE 0                /* no query of a device's service records is under way */
#define RECORD_ROOM AG_RECORD_MAX   /* room for our record */
#define BATTERY_DIRECTORY "ENV:Harald"        /* where the battery file goes */
#define BATTERY_FILE "ENV:Harald/battery"     /* the battery level last told */
#define LINE_SHOWN 120u             /* characters of a command line logged */
#define ADDRESS_TEXT (3u * HARALD_ADDRESS_SIZE) /* an address as text: two digits and a colon an octet, the last a NUL */
#define NIBBLE_SHIFT 4u             /* the high digit of an octet */
#define NIBBLE_MASK 0x0Fu           /* the low digit */

static const char version[] __attribute__((used)) = "$VER: HaraldHFP " TOOL_VERSION;

struct Library *HaraldBase;
struct Device *TimerBase;

/* What the program works with. */
struct Service
{
    struct MsgPort     *port;        /* the session's events */
    struct MsgPort     *replies;     /* the timer request's replies */
    struct timerequest *timer;       /* the timer request */
    struct Rfcomm      *rfcomm;      /* the multiplexer */
    struct Ag          *ag;          /* the gateway */
    HaraldHandle        session;     /* the session */
    HaraldHandle        listener;    /* the listener on RFCOMM's PSM */
    HaraldHandle        queried;     /* the device whose records are asked for */
    LONG                query;       /* that query's request number, QUERY_NONE for none */
    HaraldHandle        pending;     /* the device to connect to when the delay ends, HARALD_HANDLE_NONE for none */
    UBYTE               server;      /* its server channel */
    ULONG               due;         /* when the delay ends */
    BOOL                timerArmed;  /* the timer request is under way */
    BOOL                quit;        /* the program was told to end */
};

/**
 * service_now() - The time.
 *
 * Return: milliseconds; the number wraps.
 */
static ULONG service_now(void)
{
    struct timeval now;

    GetSysTime(&now);

    return now.tv_secs * MILLISECONDS + now.tv_micro / MILLISECONDS;
}

/**
 * service_address() - Write a device's address as text.
 * @device: the device
 * @text: room for ADDRESS_TEXT characters
 */
static void service_address(HaraldHandle device, char *text)
{
    static const char digits[] = "0123456789ABCDEF";
    struct HaraldDeviceInfo info;
    ULONG at = 0;

    if (HaraldGetDeviceInfo(device, &info, sizeof(info)) != HARALD_OK)
    {
        for (ULONG index = 0; index < HARALD_ADDRESS_SIZE; index++)
        {
            info.address[index] = 0;
        }
    }
    for (ULONG index = 0; index < HARALD_ADDRESS_SIZE; index++)
    {
        text[at++] = digits[info.address[index] >> NIBBLE_SHIFT];
        text[at++] = digits[info.address[index] & NIBBLE_MASK];
        text[at++] = index + 1u < HARALD_ADDRESS_SIZE ? ':' : '\0';
    }
}

/**
 * service_log() - Write one line of the log: the device's address, then the text.
 * @device: the device
 * @text: a format of Printf()'s, with at most two numbers
 * @first: the first number
 * @second: the second
 */
static void service_log(HaraldHandle device, const char *text, ULONG first, ULONG second)
{
    char address[ADDRESS_TEXT];

    service_address(device, address);
    Printf((STRPTR) "hfp: %s ", (ULONG)address);
    Printf((STRPTR)text, first, second);
    Printf((STRPTR) "\n");
    (void)Flush(Output());
}

/**
 * service_device_of() - The device of a port the gateway serves.
 * @service: the program
 * @port: the port
 *
 * Return: the device, HARALD_HANDLE_NONE when the port is not served.
 */
static HaraldHandle service_device_of(const struct Service *service, ULONG port)
{
    struct AgPortInfo info;

    for (ULONG index = 0; ag_port(service->ag, index, &info); index++)
    {
        if (info.port == port)
        {
            return info.device;
        }
    }

    return HARALD_HANDLE_NONE;
}

/**
 * op_open() - struct RfcommOps.open: open a channel to a device.
 * @context: the program
 * @device: the device
 * @psm: the PSM
 * @security: an enum HaraldSecurity
 *
 * Return: the channel, 0 when it cannot be opened.
 */
static ULONG op_open(APTR context, ULONG device, UWORD psm, UBYTE security)
{
    struct Service *service = context;
    const struct HaraldChannelSpec spec = {psm, security, 0};
    LONG channel = HaraldOpenChannel(service->session, device, &spec);

    return channel > 0 ? (ULONG)channel : HARALD_HANDLE_NONE;
}

/**
 * op_close() - struct RfcommOps.close: close a channel.
 * @context: the program, unused
 * @channel: the channel
 */
static void op_close(APTR context, ULONG channel)
{
    (void)context;
    (void)HaraldCloseChannel(channel);
}

/**
 * op_send() - struct RfcommOps.send: send one frame on a channel.
 * @context: the program, unused
 * @channel: the channel
 * @data: the frame
 * @length: its length in octets
 *
 * Return: an enum RfcommSend.
 */
static UBYTE op_send(APTR context, ULONG channel, const UBYTE *data, ULONG length)
{
    LONG result = HaraldSend(channel, data, length);

    (void)context;
    if (result == HARALD_OK)
    {
        return RFCOMM_SEND_DONE;
    }

    return result == HARALD_ERROR_FULL ? RFCOMM_SEND_FULL : RFCOMM_SEND_FAILED;
}

/**
 * service_port_info() - Describe a port of the multiplexer.
 * @service: the program
 * @port: the port
 * @info: where its description goes; left as it is for a port not in use
 */
static void service_port_info(const struct Service *service, ULONG port, struct RfcommPortInfo *info)
{
    struct RfcommPortInfo found;

    for (ULONG index = 0; rfcomm_port(service->rfcomm, index, &found); index++)
    {
        if (found.port == port)
        {
            *info = found;
            return;
        }
    }
}

/**
 * op_notify() - struct RfcommOps.notify: a port opened, closed or failed; the gateway is told.
 * @context: the program
 * @device: the device
 * @port: the port
 * @server: its server channel
 * @notice: an enum RfcommNotice
 */
static void op_notify(APTR context, ULONG device, ULONG port, UBYTE server, UBYTE notice)
{
    struct Service *service = context;

    if (notice == RFCOMM_NOTICE_OPEN)
    {
        struct RfcommPortInfo info = {.frameSize = 0, .credits = 0};

        service_port_info(service, port, &info);
        service_log(device, "rfcomm open, server channel %lu, dlci %lu", server, info.dlci);
        service_log(device, "frame size %lu, credits %lu", info.frameSize, info.credits);
        if (!ag_open(service->ag, port, device))
        {
            service_log(device, "no room for another hands-free device", 0, 0);
        }
        return;
    }
    service_log(device, notice == RFCOMM_NOTICE_CLOSED ? "rfcomm closed, server channel %lu"
                                                       : "rfcomm failed, server channel %lu",
                server, 0);
    ag_closed(service->ag, port);
}

/**
 * op_data() - struct RfcommOps.data: data on a port goes to the gateway.
 * @context: the program
 * @port: the port
 * @data: the data
 * @length: its length
 */
static void op_data(APTR context, ULONG port, const UBYTE *data, ULONG length)
{
    struct Service *service = context;

    ag_data(service->ag, port, data, length);
}

static const struct RfcommOps rfcommOps = {op_open, op_close, op_send, op_notify, op_data};

/**
 * op_write() - struct AgOps.write: the gateway's answer goes out on its port.
 * @context: the program
 * @port: the port
 * @data: the answer
 * @length: its length
 *
 * Return: FALSE when the port cannot take it.
 */
static BOOL op_write(APTR context, ULONG port, const UBYTE *data, ULONG length)
{
    struct Service *service = context;

    return rfcomm_write(service->rfcomm, port, data, length);
}

/**
 * op_ag_notify() - struct AgOps.notify: the Service Level Connection is established or ended.
 * @context: the program
 * @port: the port
 * @notice: an enum AgNotice
 */
static void op_ag_notify(APTR context, ULONG port, UBYTE notice)
{
    struct Service *service = context;

    service_log(service_device_of(service, port),
                notice == AG_NOTICE_ESTABLISHED ? "service level connection established" : "service level connection ended",
                0, 0);
}

/**
 * op_features() - struct AgOps.features: the HF's features are logged.
 * @context: the program
 * @port: the port
 * @features: the bit map of AT+BRSF
 */
static void op_features(APTR context, ULONG port, ULONG features)
{
    struct Service *service = context;

    service_log(service_device_of(service, port), (features & AG_HF_FEATURE_INDICATORS) != 0
                                                      ? "features 0x%lx: HF indicators yes"
                                                      : "features 0x%lx: HF indicators no",
                features, 0);
}

/**
 * service_save() - Keep a device's battery level in ENV:.
 * @device: the device
 * @level: the level, in percent
 */
static void service_save(HaraldHandle device, ULONG level)
{
    char address[ADDRESS_TEXT];
    BPTR lock = CreateDir((STRPTR)BATTERY_DIRECTORY);

    if (lock != 0)
    {
        UnLock(lock);
    }

    BPTR file = Open((STRPTR)BATTERY_FILE, MODE_NEWFILE);

    if (file == 0)
    {
        return;
    }
    service_address(device, address);
    (void)FPrintf(file, (STRPTR) "%s %lu\n", (ULONG)address, level);
    Close(file);
}

/**
 * op_indicator() - struct AgOps.indicator: an HF indicator is logged.
 * @context: the program
 * @port: the port
 * @number: the indicator
 * @value: its value
 */
static void op_indicator(APTR context, ULONG port, UWORD number, ULONG value)
{
    struct Service *service = context;

    service_log(service_device_of(service, port), "hf indicator %lu: %lu", number, value);
}

/**
 * op_battery() - struct AgOps.battery: the battery level is logged and kept.
 * @context: the program
 * @port: the port
 * @percent: the level
 */
static void op_battery(APTR context, ULONG port, UBYTE percent)
{
    struct Service *service = context;
    HaraldHandle device = service_device_of(service, port);

    service_log(device, "battery %lu %%", percent, 0);
    service_save(device, percent);
}

/**
 * op_line() - struct AgOps.line: every command line of the HF is logged.
 * @context: the program
 * @port: the port
 * @line: the line
 * @known: FALSE for one answered ERROR
 */
static void op_line(APTR context, ULONG port, const char *line, BOOL known)
{
    struct Service *service = context;
    char shown[LINE_SHOWN + 1];
    ULONG length = 0;

    while (line[length] != '\0' && length < LINE_SHOWN)
    {
        shown[length] = line[length];
        length++;
    }
    shown[length] = '\0';
    service_log(service_device_of(service, port), known ? "< %s" : "? %s", (ULONG)shown, 0);
}

static const struct AgOps agOps = {op_write, op_ag_notify, op_features, op_indicator, op_battery, op_line};

/**
 * service_present() - A paired device with the Hands-Free service is connected: ask it for its record.
 * @service: the program
 * @device: the device
 */
static void service_present(struct Service *service, HaraldHandle device)
{
    const struct HaraldUUID uuid = HARALD_UUID16(AG_UUID_HANDS_FREE);

    service_log(device, "hands-free device connected", 0, 0);
    if (service->query != QUERY_NONE || rfcomm_session(service->rfcomm, device))
    {
        return;
    }

    LONG request = HaraldQueryServices(service->session, device, &uuid);

    if (request > 0)
    {
        service->query = request;
        service->queried = device;
    }
}

/**
 * service_answer() - A request ended: the device's record gives its server channel, connected to after the delay.
 * @service: the program
 * @event: the HARALD_EVENT_REQUEST_COMPLETE
 */
static void service_answer(struct Service *service, const struct HaraldEvent *event)
{
    if (service->query == QUERY_NONE || event->request != service->query)
    {
        return;
    }

    LONG length = event->error == HARALD_OK ? HaraldGetServices(service->session, event->request, NULL, 0) : 0;
    UBYTE *answer = length > 0 ? AllocVec((ULONG)length, MEMF_ANY) : NULL;
    UBYTE server = 0;

    service->query = QUERY_NONE;
    if (answer != NULL)
    {
        (void)HaraldGetServices(service->session, event->request, answer, (ULONG)length);
        server = ag_record_channel(answer, (ULONG)length);
    }
    FreeVec(answer);
    service_log(service->queried, "hands-free server channel %lu", server, 0);
    if (server != 0)
    {
        service->pending = service->queried;
        service->server = server;
        service->due = service_now() + HFP_DELAY_MS;
    }
}

/**
 * service_due() - The delay ended: connect to the device unless it connected to us.
 * @service: the program
 */
static void service_due(struct Service *service)
{
    if (service->pending == HARALD_HANDLE_NONE || (LONG)(service_now() - service->due) < 0)
    {
        return;
    }

    HaraldHandle device = service->pending;

    service->pending = HARALD_HANDLE_NONE;
    if (!rfcomm_session(service->rfcomm, device))
    {
        service_log(device, "connecting to server channel %lu", service->server, 0);
        if (rfcomm_connect(service->rfcomm, device, service->server) == RFCOMM_PORT_NONE)
        {
            service_log(device, "cannot connect", 0, 0);
        }
    }
}

/**
 * service_gone() - A device changed: one that is no longer connected is gone for the multiplexer.
 * @service: the program
 * @device: the device
 */
static void service_gone(struct Service *service, HaraldHandle device)
{
    struct HaraldDeviceInfo info;

    if (HaraldGetDeviceInfo(device, &info, sizeof(info)) == HARALD_OK && (info.flags & HARALD_DEVICE_CONNECTED))
    {
        return;
    }
    rfcomm_gone(service->rfcomm, device);
    if (device == service->pending)
    {
        service->pending = HARALD_HANDLE_NONE;
    }
}

/**
 * service_channel() - Take an event of a channel.
 * @service: the program
 * @event: the event
 */
static void service_channel(struct Service *service, const struct HaraldEvent *event)
{
    switch (event->kind)
    {
    case HARALD_EVENT_CHANNEL_OPEN:
        if (event->listener == HARALD_HANDLE_NONE)
        {
            rfcomm_channel_opened(service->rfcomm, event->channel, event->value);
        }
        else
        {
            service_log(event->device, "the device opened an rfcomm channel", 0, 0);
            rfcomm_channel_incoming(service->rfcomm, event->device, RFCOMM_PSM, event->channel, event->value);
        }
        break;
    case HARALD_EVENT_CHANNEL_CLOSED:
        rfcomm_channel_closed(service->rfcomm, event->channel);
        break;
    case HARALD_EVENT_CHANNEL_DATA:
        rfcomm_channel_data(service->rfcomm, event->channel, event->data, event->length);
        break;
    case HARALD_EVENT_CHANNEL_WRITABLE:
        rfcomm_channel_writable(service->rfcomm, event->channel);
        break;
    default:
        break;
    }
}

/**
 * service_take() - Take one event of the session's.
 * @service: the program
 * @event: the event
 */
static void service_take(struct Service *service, const struct HaraldEvent *event)
{
    switch (event->kind)
    {
    case HARALD_EVENT_SERVICE_PRESENT:
        service_present(service, event->device);
        break;
    case HARALD_EVENT_DEVICE_CHANGED:
        service_gone(service, event->device);
        break;
    case HARALD_EVENT_REQUEST_COMPLETE:
        service_answer(service, event);
        break;
    case HARALD_EVENT_STACK_STOPPING:
        service->quit = TRUE;
        break;
    default:
        service_channel(service, event);
        break;
    }
}

/**
 * service_arm() - Ask the timer for the next timeout: the multiplexer's, or the delay's.
 * @service: the program
 */
static void service_arm(struct Service *service)
{
    ULONG wait = rfcomm_wait(service->rfcomm);

    if (service->pending != HARALD_HANDLE_NONE)
    {
        LONG left = (LONG)(service->due - service_now());
        ULONG delay = left > 0 ? (ULONG)left : 0;

        wait = delay < wait ? delay : wait;
    }
    if (service->timerArmed)
    {
        AbortIO((struct IORequest *)service->timer);
        (void)WaitIO((struct IORequest *)service->timer);
        (void)SetSignal(0, 1UL << service->replies->mp_SigBit);
        service->timerArmed = FALSE;
    }
    if (wait != RFCOMM_WAIT_FOREVER)
    {
        service->timer->tr_node.io_Command = TR_ADDREQUEST;
        service->timer->tr_time.tv_secs = wait / MILLISECONDS;
        service->timer->tr_time.tv_micro = (wait % MILLISECONDS) * MILLISECONDS;
        SendIO((struct IORequest *)service->timer);
        service->timerArmed = TRUE;
    }
}

/**
 * service_loop() - Serve until the stack stops or the user breaks.
 * @service: the program, its session open
 */
static void service_loop(struct Service *service)
{
    ULONG events = 1UL << service->port->mp_SigBit;
    ULONG timer = 1UL << service->replies->mp_SigBit;

    while (!service->quit)
    {
        service_arm(service);

        ULONG signals = Wait(events | timer | SIGBREAKF_CTRL_C);
        struct Message *message;

        if ((signals & timer) && service->timerArmed && CheckIO((struct IORequest *)service->timer) != NULL)
        {
            (void)WaitIO((struct IORequest *)service->timer);
            service->timerArmed = FALSE;
        }
        rfcomm_time(service->rfcomm, service_now());
        service_due(service);
        while ((message = GetMsg(service->port)) != NULL)
        {
            service_take(service, (const struct HaraldEvent *)message);
            ReplyMsg(message);
        }
        service->quit = (BOOL)(service->quit || (signals & SIGBREAKF_CTRL_C));
    }
}

/**
 * service_start() - Listen on RFCOMM's PSM, serve our channel, publish the record, watch the Hands-Free service.
 * @service: the program, its session open
 *
 * Return: FALSE when the PSM is another program's.
 */
static BOOL service_start(struct Service *service)
{
    const struct HaraldUUID uuid = HARALD_UUID16(AG_UUID_HANDS_FREE);
    const struct HaraldChannelSpec spec = {RFCOMM_PSM, RFCOMM_SECURITY, 0};
    UBYTE record[RECORD_ROOM];
    LONG listener = HaraldListen(service->session, &spec);

    if (listener <= 0)
    {
        return FALSE;
    }
    service->listener = (HaraldHandle)listener;
    rfcomm_init(service->rfcomm, &rfcommOps, service, service_now());
    ag_init(service->ag, &agOps, service);
    (void)rfcomm_serve(service->rfcomm, AG_SERVER_CHANNEL);

    ULONG length = ag_record(record, sizeof(record), AG_SERVER_CHANNEL);

    if (length != 0)
    {
        (void)HaraldPublishService(service->session, record, length);
    }
    (void)HaraldWatchService(service->session, &uuid);

    return TRUE;
}

/**
 * service_serve() - Open the session, serve, and close it.
 * @service: the program, its ports and timer open
 *
 * Return: RETURN_OK, RETURN_WARN when the stack is not started or the PSM is another program's.
 */
static LONG service_serve(struct Service *service)
{
    struct Message *message;
    LONG rc = RETURN_WARN;

    service->session = HaraldOpenSession(service->port);
    if (service->session == HARALD_HANDLE_NONE)
    {
        Printf((STRPTR) "hfp: the stack is not started\n");
        return RETURN_WARN;
    }
    if (service_start(service))
    {
        Printf((STRPTR) "hfp: serving, rfcomm server channel %lu\n", (ULONG)AG_SERVER_CHANNEL);
        (void)Flush(Output());
        service_loop(service);
        rfcomm_stop(service->rfcomm);
        rc = RETURN_OK;
    }
    else
    {
        Printf((STRPTR) "hfp: the rfcomm psm is taken\n");
    }
    HaraldCloseSession(service->session);
    while ((message = GetMsg(service->port)) != NULL)
    {
        ReplyMsg(message);
    }

    return rc;
}

/**
 * service_close() - Give back what service_open() took.
 * @service: the program
 */
static void service_close(struct Service *service)
{
    if (service->timerArmed)
    {
        AbortIO((struct IORequest *)service->timer);
        (void)WaitIO((struct IORequest *)service->timer);
    }
    if (TimerBase != NULL)
    {
        CloseDevice((struct IORequest *)service->timer);
    }
    DeleteIORequest((struct IORequest *)service->timer);
    DeleteMsgPort(service->replies);
    DeleteMsgPort(service->port);
    FreeVec(service->ag);
    FreeVec(service->rfcomm);
    CloseLibrary(HaraldBase);
}

/**
 * service_open() - Take what the program needs: the library, its ports, timer.device, the parts' memory.
 * @service: the program, cleared
 *
 * Return: FALSE when something is missing; service_close() gives back what was taken.
 */
static BOOL service_open(struct Service *service)
{
    HaraldBase = OpenLibrary((STRPTR)HARALD_NAME, 0);
    service->port = CreateMsgPort();
    service->replies = CreateMsgPort();
    service->rfcomm = AllocVec(rfcomm_size(), MEMF_ANY | MEMF_CLEAR);
    service->ag = AllocVec(ag_size(), MEMF_ANY | MEMF_CLEAR);
    if (HaraldBase == NULL || service->port == NULL || service->replies == NULL || service->rfcomm == NULL ||
        service->ag == NULL)
    {
        return FALSE;
    }
    service->timer = (struct timerequest *)CreateIORequest(service->replies, sizeof(struct timerequest));
    if (service->timer == NULL ||
        OpenDevice((STRPTR)TIMERNAME, UNIT_VBLANK, (struct IORequest *)service->timer, 0) != 0)
    {
        return FALSE;
    }
    TimerBase = service->timer->tr_node.io_Device;

    return TRUE;
}

/**
 * main() - Serve hands-free devices until the stack stops or the user breaks.
 *
 * Return: RETURN_OK, RETURN_WARN when the stack is not started, RETURN_FAIL.
 */
int main(void)
{
    static struct Service service;
    LONG rc = RETURN_FAIL;

    if (service_open(&service))
    {
        rc = service_serve(&service);
    }
    service_close(&service);

    return rc;
}
