/* SPDX-License-Identifier: MPL-2.0 */
/*
 * notify.c - who is told of what: the audio service's subscribers (audio/notify.h).
 */

#include <string.h>

#include "audio/notify.h"

/**
 * notify_init() - Start with no subscriber.
 * @notify: the part
 * @ops: what it calls
 * @context: for them
 * @closing: the event that goes to every subscriber and ends its subscription
 */
void notify_init(struct Notify *notify, const struct NotifyOps *ops, APTR context, ULONG closing)
{
    memset(notify, 0, sizeof(*notify));
    notify->ops = ops;
    notify->context = context;
    notify->closing = closing;
}

/**
 * free_slot() - A message of a subscriber's that is not out.
 * @subscriber: the subscriber
 *
 * Return: its number, NOTIFY_HELD when all are out.
 */
static ULONG free_slot(const struct NotifySubscriber *subscriber)
{
    for (ULONG slot = 0; slot < NOTIFY_HELD; slot++)
    {
        if ((subscriber->busy & (1u << slot)) == 0)
        {
            return slot;
        }
    }

    return NOTIFY_HELD;
}

/**
 * notify_flush() - Send a subscriber what is kept for it, as far as it has messages free.
 * @notify: the part
 * @index: the subscriber's number
 *
 * Buttons first, in their order, then the changes as one event. A place whose subscriber
 * left is freed once nothing of its is out.
 */
static void notify_flush(struct Notify *notify, ULONG index)
{
    struct NotifySubscriber *subscriber = &notify->subscribers[index];
    ULONG slot;

    while ((subscriber->count != 0 || subscriber->pending != 0) && (slot = free_slot(subscriber)) != NOTIFY_HELD)
    {
        subscriber->busy |= (UBYTE)(1u << slot);
        if (subscriber->count != 0)
        {
            struct NotifyButton button = subscriber->buttons[subscriber->first];

            subscriber->first = (UBYTE)((subscriber->first + 1u) % NOTIFY_BUTTONS);
            subscriber->count--;
            notify->ops->send(notify->context, index, slot, subscriber->buttonEvent, button.operation, button.down);
            continue;
        }

        ULONG events = subscriber->pending;

        subscriber->pending = 0;
        notify->ops->send(notify->context, index, slot, events, 0, FALSE);
    }
    if (subscriber->leaving && subscriber->busy == 0 && subscriber->pending == 0)
    {
        memset(subscriber, 0, sizeof(*subscriber));
    }
}

/**
 * notify_find() - Find a subscriber that has not left.
 * @notify: the part
 * @key: its key
 *
 * Return: its number, NOTIFY_SUBSCRIBERS when there is none.
 */
static ULONG notify_find(const struct Notify *notify, ULONG key)
{
    for (ULONG index = 0; index < NOTIFY_SUBSCRIBERS; index++)
    {
        if (notify->subscribers[index].key == key && !notify->subscribers[index].leaving)
        {
            return index;
        }
    }

    return NOTIFY_SUBSCRIBERS;
}

/**
 * notify_subscribe() - A program subscribes, or changes what it asked for.
 * @notify: the part
 * @key: the platform's name for it, never 0
 * @events: the events it wants
 *
 * Return: its number, NOTIFY_NONE when NOTIFY_SUBSCRIBERS places are taken.
 */
UBYTE notify_subscribe(struct Notify *notify, ULONG key, ULONG events)
{
    ULONG index = notify_find(notify, key);

    if (index == NOTIFY_SUBSCRIBERS)
    {
        index = notify_find(notify, 0);
    }
    if (index == NOTIFY_SUBSCRIBERS || key == 0)
    {
        return NOTIFY_NONE;
    }
    notify->subscribers[index].key = key;
    notify->subscribers[index].events = events;

    return (UBYTE)index;
}

/**
 * notify_leave() - End a subscription: nothing more is kept or sent, but what the caller keeps for it.
 * @notify: the part
 * @index: the subscriber's number
 * @last: the changes it is still to be told, 0 for none
 */
static void notify_leave(struct Notify *notify, ULONG index, ULONG last)
{
    struct NotifySubscriber *subscriber = &notify->subscribers[index];

    subscriber->events = 0;
    subscriber->count = 0;
    subscriber->pending = last;
    subscriber->leaving = TRUE;
    notify_flush(notify, index);
}

/**
 * notify_unsubscribe() - A program unsubscribes: it is sent nothing more.
 * @notify: the part
 * @key: its key
 *
 * Its place is free once its messages are back.
 *
 * Return: FALSE when it was not subscribed.
 */
BOOL notify_unsubscribe(struct Notify *notify, ULONG key)
{
    ULONG index = key != 0 ? notify_find(notify, key) : NOTIFY_SUBSCRIBERS;

    if (index == NOTIFY_SUBSCRIBERS)
    {
        return FALSE;
    }
    notify_leave(notify, index, 0);

    return TRUE;
}

/**
 * notify_changed() - Something changed: tell the subscribers that asked for it.
 * @notify: the part
 * @events: what changed, a mask
 *
 * The closing event is told to every subscriber and ends its subscription.
 */
void notify_changed(struct Notify *notify, ULONG events)
{
    for (ULONG index = 0; index < NOTIFY_SUBSCRIBERS; index++)
    {
        struct NotifySubscriber *subscriber = &notify->subscribers[index];

        if (subscriber->key == 0 || subscriber->leaving)
        {
            continue;
        }
        if ((events & notify->closing) != 0)
        {
            notify_leave(notify, index, notify->closing);
            continue;
        }
        subscriber->pending |= events & subscriber->events;
        notify_flush(notify, index);
    }
}

/**
 * notify_button() - A button went down or up: tell the subscribers that asked for buttons, each in order.
 * @notify: the part
 * @operation: the button
 * @down: it went down
 * @event: the event buttons are asked for by, and told as
 */
void notify_button(struct Notify *notify, UBYTE operation, BOOL down, ULONG event)
{
    for (ULONG index = 0; index < NOTIFY_SUBSCRIBERS; index++)
    {
        struct NotifySubscriber *subscriber = &notify->subscribers[index];

        if (subscriber->key == 0 || (subscriber->events & event) == 0)
        {
            continue;
        }
        if (subscriber->count == NOTIFY_BUTTONS)
        {
            subscriber->first = (UBYTE)((subscriber->first + 1u) % NOTIFY_BUTTONS);
            subscriber->count--;
        }

        struct NotifyButton *kept = &subscriber->buttons[(subscriber->first + subscriber->count) % NOTIFY_BUTTONS];

        kept->operation = operation;
        kept->down = down;
        subscriber->count++;
        subscriber->buttonEvent = event;
        notify_flush(notify, index);
    }
}

/**
 * notify_returned() - A message came back from its subscriber: what was kept meanwhile goes out on it.
 * @notify: the part
 * @subscriber: the subscriber's number
 * @slot: the message's
 */
void notify_returned(struct Notify *notify, ULONG subscriber, ULONG slot)
{
    if (subscriber >= NOTIFY_SUBSCRIBERS || slot >= NOTIFY_HELD)
    {
        return;
    }
    notify->subscribers[subscriber].busy &= (UBYTE)~(1u << slot);
    notify_flush(notify, subscriber);
}

/**
 * notify_out() - How many messages are with their subscribers.
 * @notify: the part
 *
 * Return: the number; the service waits for 0 before it ends.
 */
ULONG notify_out(const struct Notify *notify)
{
    ULONG out = 0;

    for (ULONG index = 0; index < NOTIFY_SUBSCRIBERS; index++)
    {
        for (ULONG slot = 0; slot < NOTIFY_HELD; slot++)
        {
            out += (notify->subscribers[index].busy >> slot) & 1u;
        }
    }

    return out;
}

/**
 * notify_wanted() - Which events any subscriber asked for.
 * @notify: the part
 *
 * Return: the mask; the service need not watch for what nobody wants.
 */
ULONG notify_wanted(const struct Notify *notify)
{
    ULONG wanted = 0;

    for (ULONG index = 0; index < NOTIFY_SUBSCRIBERS; index++)
    {
        wanted |= notify->subscribers[index].events;
    }

    return wanted;
}
