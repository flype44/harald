/* SPDX-License-Identifier: MPL-2.0 */
/*
 * notify.h - who is told of what: the audio service's subscribers
 * (audio/link.h), kept apart from exec so that the logic tests can drive
 * it. Portable.
 *
 * The service keeps NOTIFY_HELD messages a subscriber. This part says
 * which of them goes out with what, and when:
 *
 *     a program subscribes          notify_subscribe()
 *     it unsubscribes               notify_unsubscribe()
 *     something changed             notify_changed(), a mask of events
 *     a button went down or up      notify_button()
 *     a message came back           notify_returned()
 *     the service ends              notify_changed() with the closing
 *                                   event, then notify_out() until 0
 *
 * Decided here:
 *
 * - A subscriber is named by a key of the platform's: its port.
 * - A change goes out at once on a free message. With none free it is
 *   kept, one mask a subscriber, and goes out as one event when a message
 *   is back: the platform fills in the status as it is then, so nothing
 *   stale is told.
 * - Buttons are not merged: each is one event, in order, before the
 *   changes kept. With NOTIFY_BUTTONS kept and one more, the oldest is
 *   dropped.
 * - A subscriber that unsubscribes is sent nothing more; its place is
 *   free once its messages are back, and the platform's
 *   notify_unsubscribe() answers before that.
 * - The closing event goes to every subscriber, whatever it asked for,
 *   and ends its subscription as unsubscribing does.
 */

#ifndef HARALD_AUDIO_NOTIFY_H
#define HARALD_AUDIO_NOTIFY_H

#include <exec/types.h>

#define NOTIFY_SUBSCRIBERS 4u /* subscribers at once: AUDIO_LINK_SUBSCRIBERS */
#define NOTIFY_HELD 4u        /* messages a subscriber: AUDIO_LINK_EVENTS_HELD */
#define NOTIFY_BUTTONS 8u     /* buttons kept a subscriber: AUDIO_LINK_BUTTONS_HELD */
#define NOTIFY_NONE 0xFFu     /* notify_subscribe(): no room */

/* A button kept for a subscriber. */
struct NotifyButton
{
    UBYTE operation; /* the button */
    BOOL  down;      /* it went down */
};

/* What the part calls: from inside any of its functions but notify_init() and notify_out(). */
struct NotifyOps
{
    /* Send a subscriber its message number slot: events is what changed; for a
     * button event, button and down say which. notify_returned() follows. */
    void (*send)(APTR context, ULONG subscriber, ULONG slot, ULONG events, UBYTE button, BOOL down);
};

/* One subscriber. */
struct NotifySubscriber
{
    ULONG key;       /* the platform's name for it, 0 when the place is free */
    ULONG events;    /* the events it asked for; 0 once it left */
    ULONG pending;   /* the changes kept for it */
    ULONG buttonEvent; /* the event its buttons are told as */
    UBYTE busy;      /* its messages that are out, a bit each */
    UBYTE first;     /* the oldest button kept */
    UBYTE count;     /* buttons kept */
    BOOL  leaving;   /* it unsubscribed or was told the service ends: the place is free once busy is 0 */
    struct NotifyButton buttons[NOTIFY_BUTTONS]; /* the buttons kept, a ring */
};

/* The part's state: the platform's to keep, this part's to read and write. */
struct Notify
{
    const struct NotifyOps *ops;     /* what it calls */
    APTR                    context; /* for them */
    ULONG                   closing; /* the event that ends every subscription */
    struct NotifySubscriber subscribers[NOTIFY_SUBSCRIBERS]; /* the subscribers */
};

void notify_init(struct Notify *notify, const struct NotifyOps *ops, APTR context, ULONG closing);
UBYTE notify_subscribe(struct Notify *notify, ULONG key, ULONG events);
BOOL notify_unsubscribe(struct Notify *notify, ULONG key);
void notify_changed(struct Notify *notify, ULONG events);
void notify_button(struct Notify *notify, UBYTE operation, BOOL down, ULONG event);
void notify_returned(struct Notify *notify, ULONG subscriber, ULONG slot);
ULONG notify_out(const struct Notify *notify);
ULONG notify_wanted(const struct Notify *notify);

#endif /* HARALD_AUDIO_NOTIFY_H */
