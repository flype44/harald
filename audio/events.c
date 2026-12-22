/* SPDX-License-Identifier: MPL-2.0 */
/*
 * events.c - the audio service's subscribers as exec sees them (audio/events.h).
 *
 * Decided here:
 *
 * - What changed is found by comparing the status handed in with the one
 *   before it, a group of fields an event. The age of the battery level
 *   is no change: it is told with whatever else is.
 * - When the service ends, every subscriber is told and its messages are
 *   waited for, CLOSE_WAIT_TICKS at most. If a program still holds one
 *   then, the messages and their port are left in memory with the port
 *   set to ignore replies: a few hundred octets lost, instead of a reply
 *   into freed memory.
 */

#include <exec/memory.h>
#include <proto/dos.h>
#include <proto/exec.h>

#include <string.h>

#include "audio/events.h"

#define CLOSE_WAIT_TICKS 100 /* how long the subscribers' replies are waited for at the end: two seconds */
#define CLOSE_STEP_TICKS 5   /* how often they are looked for meanwhile */

_Static_assert(NOTIFY_SUBSCRIBERS == AUDIO_LINK_SUBSCRIBERS, "subscribers");
_Static_assert(NOTIFY_HELD == AUDIO_LINK_EVENTS_HELD, "messages held");
_Static_assert(NOTIFY_BUTTONS == AUDIO_LINK_BUTTONS_HELD, "buttons held");

/**
 * op_send() - struct NotifyOps.send: fill a subscriber's message and send it.
 * @context: the subscribers
 * @subscriber: the subscriber's number
 * @slot: the message's
 * @events: what changed
 * @button: for a button event, the button
 * @down: and whether it went down
 */
static void op_send(APTR context, ULONG subscriber, ULONG slot, ULONG events, UBYTE button, BOOL down)
{
    struct AudioEvents *audioEvents = context;
    struct AudioLinkEvent *event = &audioEvents->messages[subscriber][slot];

    event->message.mn_Node.ln_Type = NT_MESSAGE;
    event->message.mn_ReplyPort = audioEvents->replies;
    event->message.mn_Length = sizeof(*event);
    event->kind = AUDIO_LINK_EVENT;
    event->button = button;
    event->down = down ? 1 : 0;
    event->pad = 0;
    event->events = events;
    event->status = audioEvents->status;
    PutMsg(audioEvents->ports[subscriber], &event->message);
}

static const struct NotifyOps notifyOps = {op_send};

/**
 * audio_events_open() - Take the subscribers' memory and the port their messages come back on.
 *
 * Return: the subscribers, NULL when there is no memory.
 */
struct AudioEvents *audio_events_open(void)
{
    struct AudioEvents *events = AllocVec(sizeof(*events), MEMF_PUBLIC | MEMF_CLEAR);

    if (events == NULL)
    {
        return NULL;
    }
    events->replies = CreateMsgPort();
    if (events->replies == NULL)
    {
        FreeVec(events);
        return NULL;
    }
    notify_init(&events->notify, &notifyOps, events, AUDIO_LINK_EVENT_CLOSING);

    return events;
}

/**
 * audio_events_close() - Tell every subscriber that the service ends, take the messages back, and free them.
 * @events: the subscribers, or NULL
 *
 * What a program does not give back in time is left in memory, its port set to ignore the reply.
 */
void audio_events_close(struct AudioEvents *events)
{
    if (events == NULL)
    {
        return;
    }
    notify_changed(&events->notify, AUDIO_LINK_EVENT_CLOSING);
    for (LONG waited = 0; waited < CLOSE_WAIT_TICKS; waited += CLOSE_STEP_TICKS)
    {
        audio_events_returned(events);
        if (notify_out(&events->notify) == 0)
        {
            break;
        }
        Delay(CLOSE_STEP_TICKS);
    }
    Forbid();
    audio_events_returned(events);
    if (notify_out(&events->notify) != 0)
    {
        events->replies->mp_Flags = PA_IGNORE;
        Permit();
        return;
    }
    Permit();
    DeleteMsgPort(events->replies);
    FreeVec(events);
}

/**
 * audio_events_signals() - The signal that says a message came back.
 * @events: the subscribers
 *
 * Return: the signal's mask.
 */
ULONG audio_events_signals(const struct AudioEvents *events)
{
    return 1UL << events->replies->mp_SigBit;
}

/**
 * audio_events_request() - A program subscribes or unsubscribes: do it, and say how it went.
 * @events: the subscribers
 * @request: the request; its result is written
 */
void audio_events_request(struct AudioEvents *events, struct AudioLinkRequest *request)
{
    if (request->ask == AUDIO_LINK_UNSUBSCRIBE)
    {
        request->result = notify_unsubscribe(&events->notify, (ULONG)request->port) ? AUDIO_LINK_DONE : AUDIO_LINK_UNKNOWN;
        return;
    }

    UBYTE index = request->port != NULL ? notify_subscribe(&events->notify, (ULONG)request->port,
                                                           request->events & AUDIO_LINK_EVENT_ALL)
                                        : NOTIFY_NONE;

    request->result = AUDIO_LINK_FULL;
    if (index != NOTIFY_NONE)
    {
        events->ports[index] = request->port;
        request->result = AUDIO_LINK_DONE;
    }
}

/**
 * sink_changed() - Whether two statuses differ in which device the sink is and what it can do.
 * @before: the earlier one
 * @now: the later one
 *
 * Return: TRUE when they do.
 */
static BOOL sink_changed(const struct AudioLinkStatus *before, const struct AudioLinkStatus *now)
{
    const UBYTE sink = AUDIO_LINK_IS_SINK | AUDIO_LINK_IS_CONNECTED;

    return (BOOL)(((before->state ^ now->state) & sink) != 0 || before->capabilities != now->capabilities ||
                  memcmp(before->address, now->address, AUDIO_LINK_ADDRESS_SIZE) != 0 ||
                  memcmp(before->name, now->name, AUDIO_LINK_NAME_SIZE) != 0);
}

/**
 * stream_changed() - Whether two statuses differ in the stream.
 * @before: the earlier one
 * @now: the later one
 *
 * Return: TRUE when they do.
 */
static BOOL stream_changed(const struct AudioLinkStatus *before, const struct AudioLinkStatus *now)
{
    const UBYTE stream = AUDIO_LINK_IS_STREAMING | AUDIO_LINK_HAS_CODEC;

    return (BOOL)(((before->state ^ now->state) & stream) != 0 || before->rate != now->rate ||
                  before->bitpool != now->bitpool || before->mode != now->mode);
}

/**
 * battery_changed() - Whether two statuses differ in the battery level or its reading.
 * @before: the earlier one
 * @now: the later one
 *
 * Return: TRUE when they do.
 */
static BOOL battery_changed(const struct AudioLinkStatus *before, const struct AudioLinkStatus *now)
{
    const UBYTE battery = AUDIO_LINK_HAS_BATTERY | AUDIO_LINK_BATTERY_READING;

    return (BOOL)(((before->state ^ now->state) & battery) != 0 || before->battery != now->battery ||
                  before->batterySource != now->batterySource);
}

/**
 * status_changes() - What differs between two statuses, as events.
 * @before: the earlier one
 * @now: the later one
 *
 * Return: a mask of enum AudioLinkEventKind.
 */
static ULONG status_changes(const struct AudioLinkStatus *before, const struct AudioLinkStatus *now)
{
    BOOL volume = (BOOL)(((before->state ^ now->state) & AUDIO_LINK_HAS_VOLUME) != 0 || before->volume != now->volume);
    ULONG events = sink_changed(before, now) ? AUDIO_LINK_EVENT_SINK : 0;

    events |= stream_changed(before, now) ? AUDIO_LINK_EVENT_STREAM : 0;
    events |= volume ? AUDIO_LINK_EVENT_VOLUME : 0;
    events |= battery_changed(before, now) ? AUDIO_LINK_EVENT_BATTERY : 0;

    return events | (before->signal != now->signal ? AUDIO_LINK_EVENT_SIGNAL : 0);
}

/**
 * audio_events_status() - Hand in how the sink stands: the subscribers are told of what changed.
 * @events: the subscribers
 * @status: the status
 */
void audio_events_status(struct AudioEvents *events, const struct AudioLinkStatus *status)
{
    ULONG changes = status_changes(&events->status, status);

    events->status = *status;
    if (changes != 0)
    {
        notify_changed(&events->notify, changes);
    }
}

/**
 * audio_events_button() - A button of the sink went down or up: the subscribers are told, each button in order.
 * @events: the subscribers
 * @operation: the button
 * @down: it went down
 */
void audio_events_button(struct AudioEvents *events, UBYTE operation, BOOL down)
{
    events->status.button = operation;
    events->status.buttonCount += down ? 1u : 0u;
    notify_button(&events->notify, operation, down, AUDIO_LINK_EVENT_BUTTON);
}

/**
 * audio_events_returned() - Take the messages that came back; what was kept for their subscribers goes out.
 * @events: the subscribers
 */
void audio_events_returned(struct AudioEvents *events)
{
    struct Message *message;

    while ((message = GetMsg(events->replies)) != NULL)
    {
        ULONG number = (ULONG)((struct AudioLinkEvent *)message - &events->messages[0][0]);

        notify_returned(&events->notify, number / NOTIFY_HELD, number % NOTIFY_HELD);
    }
}

/**
 * audio_events_wanted() - Which events any subscriber asked for.
 * @events: the subscribers
 *
 * Return: a mask of enum AudioLinkEventKind.
 */
ULONG audio_events_wanted(const struct AudioEvents *events)
{
    return notify_wanted(&events->notify);
}
