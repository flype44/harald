/* SPDX-License-Identifier: MPL-2.0 */
/*
 * control.c - how a program asks the audio service about its sink or changes it (audio/link.h).
 */

#include <proto/exec.h>

#include "audio/link.h"

/**
 * audio_control() - Send the audio service a control message and wait for its answer.
 * @control: the message: its action, and what the action takes; the answer is written into it
 *
 * The service replies at once.
 *
 * Return: FALSE when the service does not run, or there is no memory for a port.
 */
BOOL audio_control(struct AudioLinkControl *control)
{
    struct MsgPort *reply = CreateMsgPort();

    if (reply == NULL)
    {
        return FALSE;
    }
    control->message.mn_ReplyPort = reply;
    control->message.mn_Length = sizeof(*control);
    control->kind = AUDIO_LINK_CONTROL;
    Forbid();

    struct MsgPort *service = FindPort((STRPTR)AUDIO_LINK_PORT);

    if (service != NULL)
    {
        PutMsg(service, &control->message);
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
