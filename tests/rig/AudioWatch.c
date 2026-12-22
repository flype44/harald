/* SPDX-License-Identifier: MPL-2.0 */
/*
 * AudioWatch - print what the audio service tells its subscribers (audio/link.h): the sink's status
 * when the program starts, then every event until Ctrl-C. A rig, and the shortest subscriber there is.
 *
 *     AudioWatch          watch
 *     AudioWatch READ     ask for the battery level to be read now, then watch
 */

#include <dos/dos.h>
#include <proto/dos.h>
#include <proto/exec.h>

#include <string.h>

#include "audio/link.h"

/**
 * print_status() - Print a status on one line.
 * @status: the status
 */
static void print_status(const struct AudioLinkStatus *status)
{
    const UBYTE *address = status->address;

    Printf((STRPTR) "  sink %02lx:%02lx:%02lx:%02lx:%02lx:%02lx", (ULONG)address[0], (ULONG)address[1], (ULONG)address[2],
           (ULONG)address[3], (ULONG)address[4], (ULONG)address[5]);
    Printf((STRPTR) " can 0x%02lx state 0x%02lx volume %lu signal %lu", (ULONG)status->capabilities, (ULONG)status->state,
           (ULONG)status->volume, (ULONG)status->signal);
    Printf((STRPTR) " battery %lu%% source %lu age %lus", (ULONG)status->battery, (ULONG)status->batterySource,
           status->batteryAge);
    Printf((STRPTR) " rate %lu bitpool %lu buttons %lu\n", status->rate, (ULONG)status->bitpool, status->buttonCount);
}

/**
 * watch() - Print the events on a port until Ctrl-C or until the service ends.
 * @port: the subscribed port
 */
static void watch(struct MsgPort *port)
{
    BOOL running = TRUE;

    while (running)
    {
        ULONG signals = Wait((1UL << port->mp_SigBit) | SIGBREAKF_CTRL_C);
        struct AudioLinkEvent *event;

        while ((event = (struct AudioLinkEvent *)GetMsg(port)) != NULL)
        {
            Printf((STRPTR) "event 0x%02lx button 0x%02lx down %lu\n", event->events, (ULONG)event->button,
                   (ULONG)event->down);
            print_status(&event->status);
            running = (BOOL)(running && (event->events & AUDIO_LINK_EVENT_CLOSING) == 0);
            ReplyMsg(&event->message);
        }
        (void)Flush(Output());
        if (signals & SIGBREAKF_CTRL_C)
        {
            audio_unsubscribe(port);
            running = FALSE;
        }
    }
}

/**
 * main() - Subscribe to everything and print it.
 * @argc: the number of arguments
 * @argv: READ asks for the battery level first
 *
 * Return: RETURN_OK, RETURN_WARN when the audio service does not run.
 */
int main(int argc, char **argv)
{
    struct MsgPort *port = CreateMsgPort();
    struct AudioLinkStatus status;
    LONG rc = RETURN_WARN;

    (void)argv;
    if (port != NULL && audio_subscribe(port, AUDIO_LINK_EVENT_ALL, &status))
    {
        Printf((STRPTR) "subscribed\n");
        print_status(&status);
        if (argc > 1)
        {
            struct AudioLinkRequest request;

            memset(&request, 0, sizeof(request));
            request.ask = AUDIO_LINK_READ_BATTERY;
            (void)audio_request(&request);
        }
        watch(port);
        rc = RETURN_OK;
    }
    else
    {
        Printf((STRPTR) "the audio service does not run, or has no room\n");
    }
    DeleteMsgPort(port);

    return rc;
}
