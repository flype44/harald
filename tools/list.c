/* SPDX-License-Identifier: MPL-2.0 */
/*
 * harald list - list the adapters, and the devices near them.
 *
 *     harald list             the adapters and the devices known: paired, connected, or found before
 *     harald list DISCOVER    and the devices each running adapter finds; Ctrl-C stops the search
 */

#include <dos/dos.h>
#include <dos/rdargs.h>
#include <libraries/harald.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/harald.h>

#include "tools/common.h"

#define ADAPTERS_MAX 8u /* adapters listed */
#define DEVICES_MAX 64u /* devices listed */


/* The command's arguments. */
struct Arguments
{
    LONG discover; /* DISCOVER/S */
};

/* What the command works with. */
struct Listing
{
    struct MsgPort *port;                   /* the session's events */
    HaraldHandle    session;                /* the session */
    HaraldHandle    adapters[ADAPTERS_MAX]; /* the adapters */
    LONG            count;                  /* how many */
    ULONG           searching;              /* discoveries under way */
    ULONG           starting;               /* adapters still being brought up */
};

/**
 * print_adapter() - Print one adapter.
 * @listing: the listing
 * @adapter: the adapter
 *
 * Return: its state, an enum HaraldAdapterState; HARALD_ADAPTER_DOWN when it is gone.
 */
static UBYTE print_adapter(const struct Listing *listing, HaraldHandle adapter)
{
    static const char *const states[] = {"down", "starting", "running", "failed", "stopping"};
    struct HaraldAdapterInfo info;

    (void)listing;
    if (HaraldGetAdapterInfo(adapter, &info, sizeof(info)) != HARALD_OK)
    {
        return HARALD_ADAPTER_DOWN;
    }
    Printf((STRPTR)"%s unit %ld: %s", (ULONG)info.transport, info.unit, (ULONG)states[info.state]);
    if (info.usbVendor != 0)
    {
        Printf((STRPTR)", USB %04lx:%04lx", (ULONG)info.usbVendor, (ULONG)info.usbProduct);
    }
    if (info.state == HARALD_ADAPTER_RUNNING)
    {
        Printf((STRPTR)"\n  address %02lx:%02lx:%02lx:%02lx:%02lx:%02lx, HCI %ld.%04lx, LMP %ld.%04lx, maker %04lx",
               (ULONG)info.address[0], (ULONG)info.address[1], (ULONG)info.address[2], (ULONG)info.address[3],
               (ULONG)info.address[4], (ULONG)info.address[5], (ULONG)info.hciVersion, (ULONG)info.hciRevision,
               (ULONG)info.lmpVersion, (ULONG)info.lmpSubversion, (ULONG)info.manufacturer);
        if (info.setup[0] != '\0')
        {
            Printf((STRPTR)", %s setup", (ULONG)info.setup);
        }
        if (info.flags & HARALD_ADAPTER_NO_FIRMWARE)
        {
            Printf((STRPTR)"\n  runs without its firmware file (DEVS:Firmware): expect less of it");
        }
        if (info.flags & HARALD_ADAPTER_NO_ADDRESS)
        {
            Printf((STRPTR)"\n  has no address of its own");
        }
    }
    Printf((STRPTR)"\n");

    return info.state;
}

/**
 * print_via() - Say which adapter a device belongs to, when there is more than one to tell apart.
 * @listing: the listing
 * @adapter: the device's adapter
 */
static void print_via(const struct Listing *listing, HaraldHandle adapter)
{
    struct HaraldAdapterInfo info;

    if (listing->count > 1 && HaraldGetAdapterInfo(adapter, &info, sizeof(info)) == HARALD_OK)
    {
        Printf((STRPTR)"  (%s unit %ld)", (ULONG)info.transport, info.unit);
    }
}

/**
 * print_marks() - Print what is known of a device beyond its address and kind.
 * @info: the device
 *
 * Its signal strength and name, and whether it is paired, refused its key or is connected.
 */
static void print_marks(const struct HaraldDeviceInfo *info)
{
    if (info->flags & HARALD_DEVICE_RSSI)
    {
        Printf((STRPTR)"  %ld dBm", (LONG)info->rssi);
    }
    if (info->flags & HARALD_DEVICE_NAME)
    {
        Printf((STRPTR)"  %s", (ULONG)info->name);
    }
    if (info->flags & HARALD_DEVICE_BONDED)
    {
        Printf((STRPTR)"  [paired]");
    }
    if (info->flags & HARALD_DEVICE_KEY_REFUSED)
    {
        Printf((STRPTR)"  [key refused]");
    }
    if (info->flags & HARALD_DEVICE_CONNECTED)
    {
        Printf((STRPTR)"  [connected]");
    }
}

/**
 * print_device() - Print one device.
 * @listing: the listing
 * @device: the device
 * @changed: more is known about a device printed before
 * @adapter: print it only if it belongs to this adapter, under which it is listed;
 *           HARALD_HANDLE_NONE for a device a search reports, which is printed with
 *           its adapter's name when there are several
 */
static void print_device(const struct Listing *listing, HaraldHandle device, BOOL changed, HaraldHandle adapter)
{
    struct HaraldDeviceInfo info;

    if (HaraldGetDeviceInfo(device, &info, sizeof(info)) != HARALD_OK ||
        (adapter != HARALD_HANDLE_NONE && info.adapter != adapter))
    {
        return;
    }
    Printf((STRPTR)"%s %02lx:%02lx:%02lx:%02lx:%02lx:%02lx", (ULONG)(changed ? " " : "+"), (ULONG)info.address[0],
           (ULONG)info.address[1], (ULONG)info.address[2], (ULONG)info.address[3], (ULONG)info.address[4],
           (ULONG)info.address[5]);
    if (info.flags & HARALD_DEVICE_LE)
    {
        Printf((STRPTR)"  LE %s appearance %04lx", (ULONG)((info.flags & HARALD_DEVICE_RANDOM) ? "random" : "public"),
               (ULONG)info.appearance);
    }
    else
    {
        Printf((STRPTR)"  class %02lx%02lx%02lx", (ULONG)info.classOfDevice[0], (ULONG)info.classOfDevice[1],
               (ULONG)info.classOfDevice[2]);
    }
    print_marks(&info);
    if (adapter == HARALD_HANDLE_NONE)
    {
        print_via(listing, info.adapter);
    }
    Printf((STRPTR)"\n");
}

/**
 * print_devices() - Print the devices the stack knows already that belong to an adapter.
 * @listing: the listing
 * @adapter: the adapter, just printed
 *
 * A device belongs to the adapter it is paired through, is connected to or was found by.
 */
static void print_devices(const struct Listing *listing, HaraldHandle adapter)
{
    static HaraldHandle devices[DEVICES_MAX];
    LONG count = HaraldGetDevices(listing->session, devices, DEVICES_MAX);

    for (LONG index = 0; index < count && index < (LONG)DEVICES_MAX; index++)
    {
        print_device(listing, devices[index], TRUE, adapter);
    }
}

/**
 * start_search() - Start a discovery on an adapter that runs.
 * @listing: the listing
 * @adapter: the adapter
 */
static void start_search(struct Listing *listing, HaraldHandle adapter)
{
    LONG request = HaraldStartDiscovery(listing->session, adapter, HARALD_DISCOVER_ALL);

    if (request > 0)
    {
        listing->searching++;
    }
    else
    {
        (void)tool_fail("The search cannot be started", request);
    }
}

/**
 * adapter_changed() - An adapter that was being brought up changed: print it, and search with it if it runs.
 * @listing: the listing
 * @adapter: the adapter
 */
static void adapter_changed(struct Listing *listing, HaraldHandle adapter)
{
    if (listing->starting == 0)
    {
        return;
    }

    UBYTE state = print_adapter(listing, adapter);

    if (state != HARALD_ADAPTER_STARTING)
    {
        listing->starting--;
    }
    if (state == HARALD_ADAPTER_RUNNING)
    {
        start_search(listing, adapter);
    }
}

/**
 * take_event() - Act on one event of the session.
 * @listing: the listing
 * @event: the event
 */
static void take_event(struct Listing *listing, const struct HaraldEvent *event)
{
    switch (event->kind)
    {
    case HARALD_EVENT_ADAPTER_CHANGED:
        adapter_changed(listing, event->adapter);
        break;
    case HARALD_EVENT_DEVICE_FOUND:
        print_device(listing, event->device, FALSE, HARALD_HANDLE_NONE);
        break;
    case HARALD_EVENT_DEVICE_CHANGED:
        print_device(listing, event->device, TRUE, HARALD_HANDLE_NONE);
        break;
    case HARALD_EVENT_REQUEST_COMPLETE:
        if (event->error == HARALD_ERROR_CONTROLLER)
        {
            Printf((STRPTR)"The search ended with the controller's status %02lx.\n", event->status);
        }
        if (listing->searching > 0)
        {
            listing->searching--;
        }
        break;
    default:
        break;
    }
}

/**
 * take_events() - Take and reply every event waiting on the session's port.
 * @listing: the listing
 * @act: act on them; FALSE to only reply them
 */
static void take_events(struct Listing *listing, BOOL act)
{
    struct Message *message;

    while ((message = GetMsg(listing->port)) != NULL)
    {
        if (act)
        {
            take_event(listing, (const struct HaraldEvent *)message);
        }
        ReplyMsg(message);
    }
}

/**
 * search() - Search with every adapter that runs, until all searches end.
 * @listing: the listing, the adapters listed
 * @states: the adapters' states
 *
 * An adapter that is still being brought up is waited for. Ctrl-C stops
 * the searches; the command then waits for them to end.
 */
static void search(struct Listing *listing, const UBYTE *states)
{
    ULONG port = 1UL << listing->port->mp_SigBit;

    for (LONG index = 0; index < listing->count && index < (LONG)ADAPTERS_MAX; index++)
    {
        if (states[index] == HARALD_ADAPTER_RUNNING)
        {
            start_search(listing, listing->adapters[index]);
        }
        else if (states[index] == HARALD_ADAPTER_STARTING)
        {
            listing->starting++;
        }
    }
    while (listing->searching > 0 || listing->starting > 0)
    {
        ULONG signals = Wait(port | SIGBREAKF_CTRL_C);

        if (signals & SIGBREAKF_CTRL_C)
        {
            listing->starting = 0;
            for (LONG index = 0; index < listing->count && index < (LONG)ADAPTERS_MAX; index++)
            {
                (void)HaraldStopDiscovery(listing->session, listing->adapters[index]);
            }
        }
        take_events(listing, TRUE);
    }
}

/**
 * list() - List the adapters, each with its devices, and search when asked to.
 * @listing: the listing, its session open
 * @discover: search for devices too
 *
 * Return: RETURN_OK, RETURN_WARN without an adapter.
 */
static LONG list(struct Listing *listing, BOOL discover)
{
    UBYTE states[ADAPTERS_MAX];

    take_events(listing, FALSE);
    listing->count = HaraldGetAdapters(listing->session, listing->adapters, ADAPTERS_MAX);
    if (listing->count <= 0)
    {
        Printf((STRPTR)"No adapter.\n");
        return RETURN_WARN;
    }
    for (LONG index = 0; index < listing->count && index < (LONG)ADAPTERS_MAX; index++)
    {
        states[index] = print_adapter(listing, listing->adapters[index]);
        print_devices(listing, listing->adapters[index]);
    }
    if (discover)
    {
        search(listing, states);
    }

    return RETURN_OK;
}

/**
 * command_list() - harald list: List the adapters and, with DISCOVER, the devices near them.
 *
 * Return: RETURN_OK, RETURN_WARN without an adapter, RETURN_FAIL.
 */
LONG command_list(void)
{
    static struct Listing listing;
    struct Arguments arguments = {0};
    struct RDArgs *parsed = tool_read_args("DISCOVER/S", (LONG *)&arguments);
    LONG rc = RETURN_FAIL;

    if (parsed == NULL)
    {
        PrintFault(IoErr(), (STRPTR)"harald list");
        return RETURN_FAIL;
    }
    listing.port = CreateMsgPort();
    if (listing.port != NULL && tool_open())
    {
        listing.session = HaraldOpenSession(listing.port);
        if (listing.session == HARALD_HANDLE_NONE)
        {
            rc = tool_fail("No session", HARALD_ERROR_NOT_RUNNING);
        }
        else
        {
            rc = list(&listing, (BOOL)(arguments.discover != 0));
            HaraldCloseSession(listing.session);
            take_events(&listing, FALSE);
        }
        tool_close();
    }
    if (listing.port != NULL)
    {
        DeleteMsgPort(listing.port);
    }
    tool_free_args(parsed);

    return rc;
}
