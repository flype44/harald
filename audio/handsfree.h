/* SPDX-License-Identifier: MPL-2.0 */
/*
 * handsfree.h - the audio service's Hands-Free side: the sink's battery
 * level, read through a Service Level Connection that is opened for the
 * reading and closed after it.
 *
 * Around three portable parts: the RFCOMM multiplexer (hfp/rfcomm.h), the
 * Audio Gateway (hfp/ag.h) and the reading's schedule (audio/battery.h).
 * The service hands it the session's events and the time, and tells it
 * which device the sink is; it says when what it knows changed.
 */

#ifndef HARALD_AUDIO_HANDSFREE_H
#define HARALD_AUDIO_HANDSFREE_H

#include <exec/types.h>
#include <libraries/harald.h>

#include "audio/battery.h"

struct Rfcomm;
struct Ag;

/* The Hands-Free side's state. */
struct HandsFree
{
    struct Rfcomm *rfcomm;        /* the multiplexer */
    struct Ag     *ag;            /* the gateway */
    struct Battery battery;       /* when the level is read, and the level */
    HaraldHandle   session;       /* the service's session, HARALD_HANDLE_NONE while not started */
    HaraldHandle   listener;      /* the listener on RFCOMM's PSM */
    HaraldHandle   queried;       /* the device whose Hands-Free record is asked for */
    LONG           query;         /* that query's request number, 0 for none */
    BOOL           indicatorTold; /* the level that follows comes from the HF indicator */
    BOOL           changed;       /* what a program is told of changed since handsfree_changed() */
};

BOOL handsfree_open(struct HandsFree *handsFree);
void handsfree_close(struct HandsFree *handsFree);
BOOL handsfree_start(struct HandsFree *handsFree, HaraldHandle session, ULONG now);
void handsfree_stop(struct HandsFree *handsFree);
void handsfree_sink(struct HandsFree *handsFree, HaraldHandle device);
void handsfree_gone(struct HandsFree *handsFree, HaraldHandle device);
BOOL handsfree_event(struct HandsFree *handsFree, const struct HaraldEvent *event);
void handsfree_refresh(struct HandsFree *handsFree);
void handsfree_time(struct HandsFree *handsFree, ULONG now);
ULONG handsfree_wait(const struct HandsFree *handsFree);
BOOL handsfree_changed(struct HandsFree *handsFree);

#endif /* HARALD_AUDIO_HANDSFREE_H */
