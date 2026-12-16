/* SPDX-License-Identifier: MPL-2.0 */
/*
 * HciTest - the hardware tier's rig for an HCI transport (tests/README.md):
 * it drives one unit with ordinary device I/O, as a stack would, and prints
 * what it sees in the suite's grammar.
 *
 *     HciTest DEVICE=<name> UNIT=<n>
 *
 * It opens the unit, asks who the controller is, keeps reads queued, sends
 * HCI Reset and Read Local Version Information, waits for the answer to
 * each, and prints the transport's counters. The stack must not have the
 * unit open.
 */

#include <devices/hcitransport.h>
#include <dos/dos.h>
#include <dos/rdargs.h>
#include <exec/errors.h>
#include <exec/io.h>
#include <proto/dos.h>
#include <proto/exec.h>

#include <stdio.h>
#include <string.h>

#include <emu68test/kv.h>

#define READS 2u              /* reads kept queued */
#define PACKET_SIZE 1030u     /* room for any packet */
#define ANSWER_TICKS 100      /* how long an answer may take: two seconds */
#define POLL_TICKS 1          /* between looks for an answer */
#define SHOWN 48u             /* octets of a packet printed */
#define CHECK_TEXT 64         /* a check's name */
#define DEFAULT_DEVICE "bthci.device"
#define EVENT_COMMAND_COMPLETE 0x0E

/* The command's arguments. */
struct Arguments
{
    STRPTR device; /* DEVICE/K */
    LONG  *unit;   /* UNIT/K/N */
};

/* What the rig works with. */
struct Rig
{
    struct MsgPort  *port;                       /* the requests' reply port */
    struct IOStdReq *control;                    /* the unit's open request, and its writes */
    struct IOStdReq *reads[READS];               /* the queued reads */
    BOOL             queued[READS];              /* the read is with the transport */
    UBYTE            buffers[READS][PACKET_SIZE]; /* their packets */
};

static const UBYTE commandReset[] = {HCIT_PACKET_COMMAND, 0x03, 0x0C, 0x00};
static const UBYTE commandVersion[] = {HCIT_PACKET_COMMAND, 0x01, 0x10, 0x00};

/**
 * print_hex() - Print octets as a fact.
 * @key: the fact's key
 * @data: the octets
 * @length: how many; at most SHOWN are printed
 */
static void print_hex(const char *key, const UBYTE *data, ULONG length)
{
    char text[SHOWN * 2 + 1];
    ULONG shown = length < SHOWN ? length : SHOWN;

    for (ULONG index = 0; index < shown; index++)
    {
        sprintf(text + index * 2, "%02x", data[index]);
    }
    text[shown * 2] = '\0';
    kv_str(key, text);
}

/**
 * queue_read() - Queue one read on the transport.
 * @rig: the rig
 * @index: which read
 */
static void queue_read(struct Rig *rig, ULONG index)
{
    struct IOStdReq *request = rig->reads[index];

    request->io_Command = CMD_READ;
    request->io_Data = rig->buffers[index];
    request->io_Length = PACKET_SIZE;
    rig->queued[index] = TRUE;
    SendIO((struct IORequest *)request);
}

/**
 * take_packet() - Take one received packet, if a read came back, and queue the read again.
 * @rig: the rig
 * @packet: where the packet goes, PACKET_SIZE octets
 * @error: set to the read's io_Error
 *
 * Return: the packet's length, 0 when no read has come back.
 */
static ULONG take_packet(struct Rig *rig, UBYTE *packet, LONG *error)
{
    for (ULONG index = 0; index < READS; index++)
    {
        struct IOStdReq *request = rig->reads[index];

        if (rig->queued[index] && CheckIO((struct IORequest *)request) != NULL)
        {
            ULONG length = request->io_Actual;

            WaitIO((struct IORequest *)request);
            rig->queued[index] = FALSE;
            *error = request->io_Error;
            if (request->io_Error != 0)
            {
                return 1;
            }
            memcpy(packet, request->io_Data, length);
            queue_read(rig, index);

            return length;
        }
    }

    return 0;
}

/**
 * exchange() - Send a command and wait for its Command Complete.
 * @rig: the rig
 * @name: the command's name, for the check
 * @command: the command, type octet first
 * @length: its length
 *
 * Every packet that arrives meanwhile is printed.
 *
 * Return: TRUE when the answer came in time.
 */
static BOOL exchange(struct Rig *rig, const char *name, const UBYTE *command, ULONG length)
{
    static UBYTE packet[PACKET_SIZE];
    struct IOStdReq *request = rig->control;
    char check[CHECK_TEXT];
    BOOL answered = FALSE;
    ULONG seen = 0;
    LONG error = 0;

    request->io_Command = CMD_WRITE;
    request->io_Data = (APTR)command;
    request->io_Length = length;
    DoIO((struct IORequest *)request);
    snprintf(check, sizeof(check), "the transport takes %s", name);
    kv_check(request->io_Error == 0, check, "io_Error %ld, io_Actual %lu", (long)request->io_Error,
             (unsigned long)request->io_Actual);

    for (LONG ticks = 0; ticks < ANSWER_TICKS && !answered && error == 0; ticks += POLL_TICKS)
    {
        ULONG got = take_packet(rig, packet, &error);

        if (got == 0)
        {
            Delay(POLL_TICKS);
            continue;
        }
        if (error == 0)
        {
            print_hex(kv_at(name, seen++, "packet"), packet, got);
            answered = (BOOL)(got >= 6 && packet[0] == HCIT_PACKET_EVENT && packet[1] == EVENT_COMMAND_COMPLETE &&
                              packet[4] == command[1] && packet[5] == command[2]);
        }
    }

    snprintf(check, sizeof(check), "the controller answers %s", name);

    return kv_check(answered, check, "%lu packet(s), read error %ld", (unsigned long)seen, (long)error);
}

/**
 * print_identity() - Ask the transport who the controller is and print it.
 * @rig: the rig
 */
static void print_identity(struct Rig *rig)
{
    struct HciTransportQuery query;
    struct IOStdReq *request = rig->control;

    memset(&query, 0, sizeof(query));
    request->io_Command = HCIT_CMD_QUERY;
    request->io_Data = &query;
    request->io_Length = sizeof(query);
    DoIO((struct IORequest *)request);
    kv_check(request->io_Error == 0 && query.version == HCIT_VERSION, "the transport answers the query",
             "io_Error %ld, version %u", (long)request->io_Error, (unsigned int)query.version);
    kv_unum("query.bus", query.bus);
    kv_hex("query.usb_vendor", query.usbVendor);
    kv_hex("query.usb_product", query.usbProduct);
    kv_hex("query.usb_release", query.usbRelease);
    kv_unum("query.max_command", query.maxPacket[HCIT_PACKET_COMMAND - 1]);
    kv_unum("query.max_acl", query.maxPacket[HCIT_PACKET_ACL - 1]);
    kv_unum("query.max_event", query.maxPacket[HCIT_PACKET_EVENT - 1]);
}

/**
 * print_stats() - Ask the transport for its counters and print them.
 * @rig: the rig
 */
static void print_stats(struct Rig *rig)
{
    struct HciTransportStats stats;
    struct IOStdReq *request = rig->control;

    memset(&stats, 0, sizeof(stats));
    request->io_Command = HCIT_CMD_GET_STATS;
    request->io_Data = &stats;
    request->io_Length = sizeof(stats);
    DoIO((struct IORequest *)request);
    kv_unum("stats.received_events", stats.received[HCIT_PACKET_EVENT - 1]);
    kv_unum("stats.received_acl", stats.received[HCIT_PACKET_ACL - 1]);
    kv_unum("stats.sent_commands", stats.sent[HCIT_PACKET_COMMAND - 1]);
    kv_unum("stats.sent_acl", stats.sent[HCIT_PACKET_ACL - 1]);
    kv_unum("stats.dropped_ring_full", stats.droppedRingFull);
    kv_unum("stats.dropped_read_too_small", stats.droppedReadTooSmall);
    kv_unum("stats.framing_errors", stats.framingErrors);
    kv_unum("stats.bus_errors", stats.busErrors);
}

/**
 * run() - Drive the opened unit.
 * @rig: the rig, the unit open
 */
static void run(struct Rig *rig)
{
    print_identity(rig);
    for (ULONG index = 0; index < READS; index++)
    {
        rig->reads[index]->io_Device = rig->control->io_Device;
        rig->reads[index]->io_Unit = rig->control->io_Unit;
        queue_read(rig, index);
    }
    if (exchange(rig, "reset", commandReset, sizeof(commandReset)))
    {
        exchange(rig, "version", commandVersion, sizeof(commandVersion));
    }
    print_stats(rig);
    for (ULONG index = 0; index < READS; index++)
    {
        if (rig->queued[index])
        {
            AbortIO((struct IORequest *)rig->reads[index]);
            WaitIO((struct IORequest *)rig->reads[index]);
        }
    }
}

/**
 * rig_make() - Make the rig's port and requests.
 * @rig: the rig, cleared
 *
 * Return: FALSE without memory; rig_free() frees what was made.
 */
static BOOL rig_make(struct Rig *rig)
{
    BOOL made = TRUE;

    rig->port = CreateMsgPort();
    if (rig->port == NULL)
    {
        return FALSE;
    }
    rig->control = CreateIORequest(rig->port, sizeof(struct IOStdReq));
    for (ULONG index = 0; index < READS; index++)
    {
        rig->reads[index] = CreateIORequest(rig->port, sizeof(struct IOStdReq));
        made = (BOOL)(made && rig->reads[index] != NULL);
    }

    return (BOOL)(made && rig->control != NULL);
}

/**
 * rig_free() - Free the rig's requests and port.
 * @rig: the rig, its unit closed
 */
static void rig_free(struct Rig *rig)
{
    for (ULONG index = 0; index < READS; index++)
    {
        if (rig->reads[index] != NULL)
        {
            DeleteIORequest((struct IORequest *)rig->reads[index]);
        }
    }
    if (rig->control != NULL)
    {
        DeleteIORequest((struct IORequest *)rig->control);
    }
    if (rig->port != NULL)
    {
        DeleteMsgPort(rig->port);
    }
}

/**
 * main() - Open the unit and drive it.
 *
 * Return: the grammar's return code.
 */
int main(void)
{
    static struct Rig rig;
    struct Arguments arguments = {(STRPTR)DEFAULT_DEVICE, NULL};
    struct RDArgs *parsed = ReadArgs((STRPTR)"DEVICE/K,UNIT/K/N", (LONG *)&arguments, NULL);
    ULONG unit = parsed != NULL && arguments.unit != NULL ? (ULONG)*arguments.unit : 0;

    kv_begin("hcitest");
    if (!rig_make(&rig) || OpenDevice(arguments.device, unit, (struct IORequest *)rig.control, 0) != 0)
    {
        kv_environment("%s unit %lu cannot be opened", (const char *)arguments.device, (unsigned long)unit);
    }
    else
    {
        run(&rig);
        CloseDevice((struct IORequest *)rig.control);
    }
    rig_free(&rig);
    if (parsed != NULL)
    {
        FreeArgs(parsed);
    }

    return kv_end(KV_RC_PASS);
}
