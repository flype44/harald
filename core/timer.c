/* SPDX-License-Identifier: MPL-2.0 */
/*
 * timer.c - the core's one timer service.
 */

#include "core/timer.h"

/**
 * timer_remaining() - How long until a deadline.
 * @service: the service
 * @deadline: the deadline
 *
 * Return: the milliseconds left, 0 or less when it has passed.
 */
static LONG timer_remaining(const struct TimerService *service, ULONG deadline)
{
    return (LONG)(deadline - service->now);
}

/**
 * timer_service_init() - Start a service with no timer armed.
 * @service: the service
 * @now: the time
 */
void timer_service_init(struct TimerService *service, ULONG now)
{
    service->first = NULL;
    service->now = now;
}

/**
 * timer_cancel() - Disarm a timer; harmless when it is not armed.
 * @service: the service
 * @timer: the timer
 */
void timer_cancel(struct TimerService *service, struct Timer *timer)
{
    if (!timer->armed)
    {
        return;
    }

    struct Timer **link = &service->first;

    while (*link != NULL && *link != timer)
    {
        link = &(*link)->next;
    }
    if (*link == timer)
    {
        *link = timer->next;
    }
    timer->armed = FALSE;
}

/**
 * timer_arm() - Arm a timer, or arm it anew when it is running.
 * @service: the service
 * @timer: the timer
 * @delay: milliseconds from the service's time, at most TIMER_DELAY_MAX
 * @expired: what to run when it expires
 * @context: its argument
 */
void timer_arm(struct TimerService *service, struct Timer *timer, ULONG delay, TimerHandler expired, APTR context)
{
    timer_cancel(service, timer);

    timer->deadline = service->now + delay;
    timer->expired = expired;
    timer->context = context;
    timer->armed = TRUE;

    struct Timer **link = &service->first;

    while (*link != NULL && timer_remaining(service, (*link)->deadline) <= (LONG)delay)
    {
        link = &(*link)->next;
    }
    timer->next = *link;
    *link = timer;
}

/**
 * timer_set_time() - Move the time on without running anything.
 * @service: the service
 * @now: the time
 *
 * A timer armed from here on counts from this time. The timers that have
 * expired run with the next timer_run().
 */
void timer_set_time(struct TimerService *service, ULONG now)
{
    service->now = now;
}

/**
 * timer_run() - Move the time on and run every timer that has expired.
 * @service: the service
 * @now: the time
 *
 * A handler may arm and cancel timers, its own included.
 */
void timer_run(struct TimerService *service, ULONG now)
{
    service->now = now;

    while (service->first != NULL && timer_remaining(service, service->first->deadline) <= 0)
    {
        struct Timer *timer = service->first;

        service->first = timer->next;
        timer->armed = FALSE;
        timer->expired(timer->context);
    }
}

/**
 * timer_next() - How long until the next timer expires.
 * @service: the service
 *
 * Return: the milliseconds from the service's time, 0 when one is due,
 * TIMER_NONE when none is armed.
 */
ULONG timer_next(const struct TimerService *service)
{
    if (service->first == NULL)
    {
        return TIMER_NONE;
    }

    LONG remaining = timer_remaining(service, service->first->deadline);

    return remaining > 0 ? (ULONG)remaining : 0;
}
