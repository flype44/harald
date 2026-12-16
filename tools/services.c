/* SPDX-License-Identifier: MPL-2.0 */
/*
 * harald services - list what a device offers.
 *
 *     harald services <address>                 every public service record
 *     harald services <address> SERVICE=<hex>   the records of one service class or protocol
 *
 * The address is written as six pairs of hexadecimal digits with colons.
 * SERVICE is a 16-bit Bluetooth identifier in hexadecimal, such as 1124 for
 * a keyboard or mouse. The device is connected to if it is not; it need
 * not be paired. Each record is printed as its attributes: the attribute's
 * number, then its value as Service Discovery data elements.
 */

#include <dos/dos.h>
#include <dos/rdargs.h>
#include <exec/memory.h>
#include <libraries/harald.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/harald.h>

#include "core/reader.h"
#include "core/sdp.h"
#include "tools/common.h"

#define PUBLIC_BROWSE_ROOT 0x1002u /* the service class every public record belongs to */
#define HEX_BASE 16                /* SERVICE is written in hexadecimal */
#define UUID16_MAX 0xFFFFu         /* the largest 16-bit identifier */
#define DEPTH_MAX 8u               /* data elements nested deeper are not printed */
#define NUMBER_SIZE 4u             /* the largest integer printed as a number, in octets */
#define TEXT_FIRST 0x20            /* the first printable character */
#define TEXT_LAST 0x7E             /* the last */


/* The command's arguments. */
struct Arguments
{
    STRPTR address; /* ADDRESS/A */
    STRPTR service; /* SERVICE/K */
};

/* What the command works with. */
struct Query
{
    struct MsgPort  *port;      /* the session's events */
    HaraldHandle     session;   /* the session */
    HaraldHandle     device;    /* the device */
    LONG             request;   /* the query's request number */
    ULONG            service;   /* the 16-bit identifier asked for */
    struct Arguments arguments; /* what the user asked for */
};

/**
 * parse_service() - Read a 16-bit identifier written in hexadecimal.
 * @text: the digits, or NULL
 * @service: set to the identifier; left alone without text
 *
 * Return: FALSE for text that is no such number.
 */
static BOOL parse_service(CONST_STRPTR text, ULONG *service)
{
    ULONG value = 0;

    if (text == NULL)
    {
        return TRUE;
    }
    if (*text == '\0')
    {
        return FALSE;
    }
    for (; *text != '\0'; text++)
    {
        char digit = (char)(*text | 0x20);
        LONG number = digit >= '0' && digit <= '9' ? digit - '0' : (digit >= 'a' && digit <= 'f' ? digit - 'a' + 10 : -1);

        value = value * HEX_BASE + (ULONG)number;
        if (number < 0 || value > UUID16_MAX)
        {
            return FALSE;
        }
    }
    *service = value;

    return TRUE;
}

/**
 * print_octets() - Print octets in hexadecimal.
 * @data: the octets
 * @length: how many
 */
static void print_octets(const UBYTE *data, ULONG length)
{
    for (ULONG index = 0; index < length; index++)
    {
        Printf((STRPTR)"%02lx", (ULONG)data[index]);
    }
}

/**
 * print_text() - Print a text value in quotes, with a dot for what cannot be printed.
 * @data: the characters
 * @length: how many
 */
static void print_text(const UBYTE *data, ULONG length)
{
    Printf((STRPTR)"\"");
    for (ULONG index = 0; index < length; index++)
    {
        ULONG character = data[index] >= TEXT_FIRST && data[index] <= TEXT_LAST ? data[index] : '.';

        Printf((STRPTR)"%lc", character);
    }
    Printf((STRPTR)"\"");
}

static void print_element(const struct SdpElement *element, ULONG depth);

/**
 * print_list() - Print the elements inside a sequence or an alternative.
 * @element: the sequence or alternative
 * @depth: how deep it is nested
 */
static void print_list(const struct SdpElement *element, ULONG depth)
{
    struct Reader inside;
    struct SdpElement member;

    Printf((STRPTR)(element->type == SDP_SEQUENCE ? "{ " : "< "));
    if (depth >= DEPTH_MAX || !sdp_enter(element, &inside))
    {
        Printf((STRPTR)"... ");
    }
    else
    {
        while (reader_left(&inside) > 0 && sdp_element(&inside, &member))
        {
            print_element(&member, depth + 1);
            Printf((STRPTR)" ");
        }
    }
    Printf((STRPTR)(element->type == SDP_SEQUENCE ? "}" : ">"));
}

/**
 * print_element() - Print one data element.
 * @element: the element
 * @depth: how deep it is nested
 */
static void print_element(const struct SdpElement *element, ULONG depth)
{
    switch (element->type)
    {
    case SDP_NIL:
        Printf((STRPTR)"nil");
        break;
    case SDP_UNSIGNED:
    case SDP_SIGNED:
    case SDP_BOOLEAN:
        Printf((STRPTR)"0x");
        print_octets(element->value, element->length);
        break;
    case SDP_UUID:
        Printf((STRPTR)"uuid:");
        print_octets(element->value, element->length);
        break;
    case SDP_TEXT:
    case SDP_URL:
        print_text(element->value, element->length);
        break;
    case SDP_SEQUENCE:
    case SDP_ALTERNATIVE:
        print_list(element, depth);
        break;
    default:
        Printf((STRPTR)"?");
        break;
    }
}

/**
 * print_records() - Print every record of an answer.
 * @data: the answer: a sequence of attribute lists
 * @length: its length in octets
 *
 * Return: how many records it has.
 */
static ULONG print_records(const UBYTE *data, ULONG length)
{
    struct Reader record;
    ULONG count = 0;

    while (sdp_record(data, length, count, &record))
    {
        struct SdpElement attribute;
        struct SdpElement value;

        Printf((STRPTR)"Record %ld:\n", count + 1);
        while (reader_left(&record) > 0 && sdp_element(&record, &attribute) && sdp_element(&record, &value))
        {
            Printf((STRPTR)"  %04lx: ", sdp_number(&attribute));
            print_element(&value, 0);
            Printf((STRPTR)"\n");
        }
        count++;
    }

    return count;
}

/**
 * show_answer() - Fetch the query's answer and print it.
 * @query: the query, completed
 *
 * Return: RETURN_OK, RETURN_WARN when the device has no such record, RETURN_FAIL.
 */
static LONG show_answer(const struct Query *query)
{
    LONG length = HaraldGetServices(query->session, query->request, NULL, 0);
    UBYTE *data = length > 0 ? AllocVec((ULONG)length, MEMF_ANY) : NULL;
    ULONG records = 0;

    if (length < 0)
    {
        return tool_fail("The answer cannot be read", length);
    }
    if (data != NULL)
    {
        (void)HaraldGetServices(query->session, query->request, data, (ULONG)length);
        records = print_records(data, (ULONG)length);
        FreeVec(data);
    }
    if (records == 0)
    {
        Printf((STRPTR)"The device has no record of service %04lx.\n", query->service);
    }

    return records != 0 ? RETURN_OK : RETURN_WARN;
}

/**
 * wait_for_answer() - Take the session's events until the query ends or the user breaks.
 * @query: the query, its request under way
 *
 * Return: the command's return code.
 */
static LONG wait_for_answer(const struct Query *query)
{
    LONG rc = -1;

    while (rc < 0)
    {
        struct Message *message;

        if (Wait((1UL << query->port->mp_SigBit) | SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C)
        {
            Printf((STRPTR)"Stopped.\n");
            rc = RETURN_WARN;
        }
        while ((message = GetMsg(query->port)) != NULL)
        {
            const struct HaraldEvent *event = (const struct HaraldEvent *)message;

            if (event->kind == HARALD_EVENT_REQUEST_COMPLETE && event->request == query->request && rc < 0)
            {
                if (event->error == HARALD_OK)
                {
                    rc = show_answer(query);
                }
                else
                {
                    Printf((STRPTR)"No answer: %s, status %ld.\n", (ULONG)tool_error_text(event->error), event->status);
                    rc = RETURN_WARN;
                }
            }
            ReplyMsg(message);
        }
    }

    return rc;
}

/**
 * run() - Ask the device and print what it answers.
 * @query: the query, its session open
 * @address: the device's address
 *
 * Return: the command's return code.
 */
static LONG run(struct Query *query, const UBYTE *address)
{
    HaraldHandle adapter = tool_first_adapter(query->session);
    struct HaraldUUID uuid = HARALD_UUID16(query->service);

    if (adapter == HARALD_HANDLE_NONE)
    {
        Printf((STRPTR)"No adapter is running.\n");
        return RETURN_WARN;
    }
    query->device = HaraldFindDevice(query->session, adapter, address);
    if (query->device == HARALD_HANDLE_NONE)
    {
        return tool_fail("The device cannot be named", HARALD_ERROR_MEMORY);
    }
    query->request = HaraldQueryServices(query->session, query->device, &uuid);
    if (query->request <= 0)
    {
        return tool_fail("The device cannot be asked", query->request);
    }

    return wait_for_answer(query);
}

/**
 * command_services() - harald services: List what a device offers.
 *
 * Return: RETURN_OK, RETURN_WARN when nothing was listed, RETURN_FAIL.
 */
LONG command_services(void)
{
    static struct Query query;
    UBYTE address[HARALD_ADDRESS_SIZE];
    struct RDArgs *parsed = tool_read_args("ADDRESS/A,SERVICE/K", (LONG *)&query.arguments);
    LONG rc = RETURN_FAIL;

    query.service = PUBLIC_BROWSE_ROOT;
    if (parsed == NULL || !tool_parse_address(query.arguments.address, address) ||
        !parse_service(query.arguments.service, &query.service))
    {
        Printf((STRPTR)"Usage: harald services <aa:bb:cc:dd:ee:ff> [SERVICE=<hex>]\n");
    }
    else if ((query.port = CreateMsgPort()) != NULL && tool_open())
    {
        query.session = HaraldOpenSession(query.port);
        if (query.session == HARALD_HANDLE_NONE)
        {
            rc = tool_fail("No session", HARALD_ERROR_NOT_RUNNING);
        }
        else
        {
            struct Message *message;

            rc = run(&query, address);
            HaraldCloseSession(query.session);
            while ((message = GetMsg(query.port)) != NULL)
            {
                ReplyMsg(message);
            }
        }
        tool_close();
    }
    if (query.port != NULL)
    {
        DeleteMsgPort(query.port);
    }
    if (parsed != NULL)
    {
        tool_free_args(parsed);
    }

    return rc;
}
