/* SPDX-License-Identifier: MPL-2.0 */
/*
 * timer.h - the core's one timer service.
 *
 * Every state that waits for the peer or the controller arms a timer. Time
 * is a count of milliseconds that the platform passes in and that may wrap;
 * no delay is longer than TIMER_DELAY_MAX.
 */

#ifndef HARALD_CORE_TIMER_H
#define HARALD_CORE_TIMER_H

#include <exec/types.h>

#define TIMER_DELAY_MAX 0x7FFFFFFFu /* the longest delay, in milliseconds */
#define TIMER_NONE 0xFFFFFFFFu      /* timer_next(): no timer is armed */

/* What runs when a timer expires. */
typedef void (*TimerHandler)(APTR context);

/* One timer, embedded in the state that waits. */
struct Timer
{
    struct Timer *next;    /* the next to expire, NULL at the end; valid while armed */
    ULONG         deadline; /* when it expires */
    TimerHandler  expired; /* what to run then */
    APTR          context; /* its argument */
    BOOL          armed;   /* it is in the service's list */
};

/* The service: the armed timers in the order they expire. */
struct TimerService
{
    struct Timer *first; /* the next to expire, NULL when none is armed */
    ULONG         now;   /* the time of the last timer_run() */
};

void timer_service_init(struct TimerService *service, ULONG now);
void timer_arm(struct TimerService *service, struct Timer *timer, ULONG delay, TimerHandler expired, APTR context);
void timer_cancel(struct TimerService *service, struct Timer *timer);
void timer_set_time(struct TimerService *service, ULONG now);
void timer_run(struct TimerService *service, ULONG now);
ULONG timer_next(const struct TimerService *service);

#endif /* HARALD_CORE_TIMER_H */
