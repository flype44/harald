/* SPDX-License-Identifier: MPL-2.0 */
/*
 * control.c - a program's side of the audio service's port (audio/link.h): asking about the sink,
 * changing it, and subscribing to its events.
 */

#include <proto/exec.h>

#include <string.h>

#include "audio/link.h"

/**
 * audio_ask() - Send the audio service a message and wait for its answer.
 * @message: the message, its kind set
 * @length: its length in octets
 *
 * The service replies at once.
 *
 * Return: FALSE when the service does not run, or there is no memory for a port.
 */
static BOOL audio_ask(struct Message *message, ULONG length)
{
    struct MsgPort *reply = CreateMsgPort();

    if (reply == NULL)
    {
        return FALSE;
    }
    message->mn_ReplyPort = reply;
    message->mn_Length = (UWORD)length;
    Forbid();

    struct MsgPort *service = FindPort((STRPTR)AUDIO_LINK_PORT);

    if (service != NULL)
    {
        PutMsg(service, message);
    }
    Permit();
    if (service != NULL)
    {
        (void)WaitPort(reply);
        (void)GetMsg(reply);
    }
    DeleteMsgPort(reply);

    return (BOOL)(service != NULL);
}

/**
 * audio_control() - Send the audio service a control message and wait for its answer.
 * @control: the message: its action, and what the action takes; the answer is written into it
 *
 * Return: FALSE when the service does not run, or there is no memory for a port.
 */
BOOL audio_control(struct AudioLinkControl *control)
{
    control->kind = AUDIO_LINK_CONTROL;

    return audio_ask(&control->message, sizeof(*control));
}

/**
 * audio_request() - Send the audio service a request and wait for its answer.
 * @request: the request: what is asked, and what that takes; the answer is written into it
 *
 * Return: FALSE when the service does not run, or there is no memory for a port. The request's
 * result says what the service made of it.
 */
BOOL audio_request(struct AudioLinkRequest *request)
{
    request->kind = AUDIO_LINK_REQUEST;
    request->result = AUDIO_LINK_UNKNOWN;

    return audio_ask(&request->message, sizeof(*request));
}

/**
 * audio_subscribe() - Have the audio service send a port its events from now on.
 * @port: the program's port for the struct AudioLinkEvent messages; each is replied
 * @events: the events wanted, a mask of enum AudioLinkEventKind
 * @status: where the sink's status as it is now goes, or NULL
 *
 * Called again for the same port, it changes the events wanted.
 *
 * Return: FALSE when the service does not run or has no room for another subscriber.
 */
BOOL audio_subscribe(struct MsgPort *port, ULONG events, struct AudioLinkStatus *status)
{
    struct AudioLinkRequest request;

    memset(&request, 0, sizeof(request));
    request.ask = AUDIO_LINK_SUBSCRIBE;
    request.events = events;
    request.port = port;
    if (!audio_request(&request) || request.result != AUDIO_LINK_DONE)
    {
        return FALSE;
    }
    if (status != NULL)
    {
        *status = request.status;
    }

    return TRUE;
}

/**
 * audio_unsubscribe() - Have the audio service send a port nothing more, and reply what is left on it.
 * @port: the port given to audio_subscribe()
 *
 * To be called before the port is deleted, unless the service said AUDIO_LINK_EVENT_CLOSING.
 */
void audio_unsubscribe(struct MsgPort *port)
{
    struct AudioLinkRequest request;
    struct Message *message;

    memset(&request, 0, sizeof(request));
    request.ask = AUDIO_LINK_UNSUBSCRIBE;
    request.port = port;
    (void)audio_request(&request);
    while ((message = GetMsg(port)) != NULL)
    {
        ReplyMsg(message);
    }
}
