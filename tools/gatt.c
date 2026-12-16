/* SPDX-License-Identifier: MPL-2.0 */
/*
 * harald gatt - list what an LE device's attribute server holds.
 *
 *     harald gatt <address>                every primary service with its characteristics
 *     harald gatt <address> READ=<hex>     the value of the attribute with that handle
 *
 * The address is written as six pairs of hexadecimal digits with colons.
 * The device must be one the stack knows: a paired one, or one a search
 * found since the stack started, because an LE device's address alone
 * does not say how to reach it. It is connected to when it next shows
 * itself, which a device that sleeps does when a key is pressed.
 */

#include <dos/dos.h>
#include <dos/rdargs.h>
#include <libraries/harald.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/harald.h>

#include <string.h>

#include "tools/common.h"

#define HEX_BASE 16          /* READ is written in hexadecimal */
#define HANDLE_LAST 0xFFFFu  /* the last attribute handle there can be */
#define SERVICES_MAX 32u     /* services listed */
#define LINE_OCTETS 16u      /* octets of a value printed on a line */
#define UUID16_AT 2u         /* where the 16 bits sit in the UUID of a 16-bit identifier */


/* The Bluetooth base UUID; a 16-bit identifier replaces its third and fourth octet. */
static const UBYTE baseUuid[HARALD_UUID_SIZE] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
                                                 0x80, 0x00, 0x00, 0x80, 0x5F, 0x9B, 0x34, 0xFB};

/* The command's arguments. */
struct Arguments
{
    STRPTR address; /* ADDRESS/A */
    STRPTR read;    /* READ/K */
};

/* What the command works with. */
struct Listing
{
    struct MsgPort          *port;                   /* the session's events */
    HaraldHandle             session;                /* the session */
    HaraldHandle             device;                 /* the device */
    LONG                     request;                /* the request under way */
    ULONG                    count;                  /* services found */
    ULONG                    next;                   /* the service whose characteristics are asked for next */
    ULONG                    handle;                 /* READ: the attribute, else 0 */
    struct HaraldGattService services[SERVICES_MAX]; /* the services found */
    struct Arguments         arguments;              /* what the user asked for */
};

/**
 * print_uuid() - Print a UUID: a 16-bit identifier as four digits, any other in full.
 * @uuid: the UUID
 */
static void print_uuid(const struct HaraldUUID *uuid)
{
    BOOL based = TRUE;

    for (ULONG index = 0; index < HARALD_UUID_SIZE; index++)
    {
        based = (BOOL)(based && (index == UUID16_AT || index == UUID16_AT + 1 || uuid->octets[index] == baseUuid[index]));
    }
    if (based)
    {
        Printf((STRPTR)"%02lx%02lx", (ULONG)uuid->octets[UUID16_AT], (ULONG)uuid->octets[UUID16_AT + 1]);
        return;
    }
    for (ULONG index = 0; index < HARALD_UUID_SIZE; index++)
    {
        Printf((STRPTR)"%02lx", (ULONG)uuid->octets[index]);
    }
}

/**
 * print_value() - Print a value as lines of hexadecimal octets.
 * @data: the value
 * @length: its length in octets
 */
static void print_value(const UBYTE *data, ULONG length)
{
    Printf((STRPTR)"%ld octets\n", length);
    for (ULONG index = 0; index < length; index++)
    {
        Printf((STRPTR)"%02lx%s", (ULONG)data[index],
               (ULONG)((index % LINE_OCTETS == LINE_OCTETS - 1 || index == length - 1) ? "\n" : " "));
    }
}

/**
 * ask() - Make a request of the device.
 * @listing: the listing
 * @kind: an enum HaraldGattKind
 * @first: the first handle, or the attribute
 * @last: the last handle
 *
 * Return: FALSE when the request was refused; the reason is printed.
 */
static BOOL ask(struct Listing *listing, UBYTE kind, ULONG first, ULONG last)
{
    struct HaraldGattRequest request;

    memset(&request, 0, sizeof(request));
    request.kind = kind;
    request.first = (UWORD)first;
    request.last = (UWORD)last;
    listing->request = HaraldGattRequest(listing->session, listing->device, &request);
    if (listing->request <= 0)
    {
        (void)tool_fail("The device cannot be asked", listing->request);
        return FALSE;
    }

    return TRUE;
}

/**
 * next_service() - Print the next service and ask for its characteristics.
 * @listing: the listing
 *
 * Return: FALSE when every service is done, or the request was refused.
 */
static BOOL next_service(struct Listing *listing)
{
    if (listing->next >= listing->count)
    {
        return FALSE;
    }

    const struct HaraldGattService *service = &listing->services[listing->next++];

    Printf((STRPTR)"Service ");
    print_uuid(&service->uuid);
    Printf((STRPTR)", handles %04lx to %04lx\n", (ULONG)service->first, (ULONG)service->last);

    return ask(listing, HARALD_GATT_CHARACTERISTICS, service->first, service->last);
}

/**
 * take_answer() - Print what the device answered and ask for what comes next.
 * @listing: the listing
 * @event: the request's completion, successful
 *
 * Return: TRUE while another request is under way.
 */
static BOOL take_answer(struct Listing *listing, const struct HaraldEvent *event)
{
    if (listing->handle != 0)
    {
        print_value(event->data, event->length);
        return FALSE;
    }
    if (listing->next == 0 && listing->count == 0)
    {
        listing->count = event->length / sizeof(struct HaraldGattService);
        if (listing->count > SERVICES_MAX)
        {
            listing->count = SERVICES_MAX;
        }
        CopyMem((APTR)event->data, listing->services, listing->count * sizeof(struct HaraldGattService));
        if (listing->count == 0)
        {
            Printf((STRPTR)"The device lists no service.\n");
        }
        return next_service(listing);
    }

    const struct HaraldGattCharacteristic *found = (const struct HaraldGattCharacteristic *)event->data;

    for (ULONG index = 0; index < event->length / sizeof(*found); index++)
    {
        Printf((STRPTR)"    %04lx  value %04lx  properties %02lx  ", (ULONG)found[index].handle,
               (ULONG)found[index].value, (ULONG)found[index].properties);
        print_uuid(&found[index].uuid);
        Printf((STRPTR)"\n");
    }

    return next_service(listing);
}

/**
 * wait_for_answers() - Take the session's events until the listing ends or the user breaks.
 * @listing: the listing, its first request under way
 *
 * Return: the command's return code.
 */
static LONG wait_for_answers(struct Listing *listing)
{
    LONG rc = -1;

    while (rc < 0)
    {
        struct Message *message;

        if (Wait((1UL << listing->port->mp_SigBit) | SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C)
        {
            Printf((STRPTR)"Stopped.\n");
            rc = RETURN_WARN;
        }
        while ((message = GetMsg(listing->port)) != NULL)
        {
            const struct HaraldEvent *event = (const struct HaraldEvent *)message;

            if (event->kind == HARALD_EVENT_REQUEST_COMPLETE && event->request == listing->request && rc < 0)
            {
                if (event->error != HARALD_OK)
                {
                    Printf((STRPTR)"No answer: %s, status %ld, code %ld.\n", (ULONG)tool_error_text(event->error),
                           event->status, event->value);
                    rc = RETURN_WARN;
                }
                else if (!take_answer(listing, event))
                {
                    rc = RETURN_OK;
                }
            }
            ReplyMsg(message);
        }
    }

    return rc;
}

/**
 * run() - Ask the device and print what it answers.
 * @listing: the listing, its session open
 * @address: the device's address
 *
 * Return: the command's return code.
 */
static LONG run(struct Listing *listing, const UBYTE *address)
{
    HaraldHandle adapter = tool_first_adapter(listing->session);
    BOOL asked;

    if (adapter == HARALD_HANDLE_NONE)
    {
        Printf((STRPTR)"No adapter is running.\n");
        return RETURN_WARN;
    }
    listing->device = HaraldFindDevice(listing->session, adapter, address);
    if (listing->device == HARALD_HANDLE_NONE)
    {
        return tool_fail("The device cannot be named", HARALD_ERROR_MEMORY);
    }
    if (listing->handle != 0)
    {
        asked = ask(listing, HARALD_GATT_READ, listing->handle, listing->handle);
    }
    else
    {
        asked = ask(listing, HARALD_GATT_SERVICES, 1, HANDLE_LAST);
    }

    return asked ? wait_for_answers(listing) : RETURN_WARN;
}

/**
 * parse_handle() - Read an attribute handle written in hexadecimal.
 * @text: the digits, or NULL
 * @handle: set to the handle; left alone without text
 *
 * Return: FALSE for text that is no handle.
 */
static BOOL parse_handle(CONST_STRPTR text, ULONG *handle)
{
    ULONG value = 0;
    ULONG digits = 0;

    if (text == NULL)
    {
        return TRUE;
    }
    for (; text[digits] != '\0'; digits++)
    {
        UBYTE character = text[digits];
        ULONG digit = character >= '0' && character <= '9' ? (ULONG)(character - '0')
                                                           : (ULONG)((character | 0x20) - 'a') + 10;

        if (digit >= HEX_BASE)
        {
            return FALSE;
        }
        value = value * HEX_BASE + digit;
    }
    *handle = value;

    return (BOOL)(digits != 0 && value != 0 && value <= HANDLE_LAST);
}

/**
 * command_gatt() - harald gatt: List what an LE device's attribute server holds.
 *
 * Return: RETURN_OK, RETURN_WARN when nothing was listed, RETURN_FAIL.
 */
LONG command_gatt(void)
{
    static struct Listing listing;
    UBYTE address[HARALD_ADDRESS_SIZE];
    struct RDArgs *parsed = tool_read_args("ADDRESS/A,READ/K", (LONG *)&listing.arguments);
    LONG rc = RETURN_FAIL;

    if (parsed == NULL || !tool_parse_address(listing.arguments.address, address) ||
        !parse_handle(listing.arguments.read, &listing.handle))
    {
        Printf((STRPTR)"Usage: harald gatt <aa:bb:cc:dd:ee:ff> [READ=<handle in hex>]\n");
    }
    else if ((listing.port = CreateMsgPort()) != NULL && tool_open())
    {
        listing.session = HaraldOpenSession(listing.port);
        if (listing.session == HARALD_HANDLE_NONE)
        {
            rc = tool_fail("No session", HARALD_ERROR_NOT_RUNNING);
        }
        else
        {
            struct Message *message;

            rc = run(&listing, address);
            HaraldCloseSession(listing.session);
            while ((message = GetMsg(listing.port)) != NULL)
            {
                ReplyMsg(message);
            }
        }
        tool_close();
    }
    if (listing.port != NULL)
    {
        DeleteMsgPort(listing.port);
    }
    if (parsed != NULL)
    {
        tool_free_args(parsed);
    }

    return rc;
}
