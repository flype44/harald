/* SPDX-License-Identifier: MPL-2.0 */
/*
 * events.h - the audio service's subscribers as exec sees them: their
 * ports, the event messages kept for each, and the port the messages come
 * back on (audio/link.h). Who is told of what is audio/notify.h's.
 */

#ifndef HARALD_AUDIO_EVENTS_H
#define HARALD_AUDIO_EVENTS_H

#include <exec/ports.h>
#include <exec/types.h>

#include "audio/link.h"
#include "audio/notify.h"

/* The subscribers. Allocated, since a subscriber that keeps a message outlives the service's own data. */
struct AudioEvents
{
    struct Notify          notify;  /* who is told of what */
    struct MsgPort        *replies; /* where the event messages come back */
    struct MsgPort        *ports[NOTIFY_SUBSCRIBERS]; /* the subscribers' ports */
    struct AudioLinkStatus status;  /* how the sink stands, as last handed in */
    struct AudioLinkEvent  messages[NOTIFY_SUBSCRIBERS][NOTIFY_HELD]; /* the messages */
};

struct AudioEvents *audio_events_open(void);
void audio_events_close(struct AudioEvents *events);
ULONG audio_events_signals(const struct AudioEvents *events);
void audio_events_request(struct AudioEvents *events, struct AudioLinkRequest *request);
void audio_events_status(struct AudioEvents *events, const struct AudioLinkStatus *status);
void audio_events_button(struct AudioEvents *events, UBYTE operation, BOOL down);
void audio_events_returned(struct AudioEvents *events);
ULONG audio_events_wanted(const struct AudioEvents *events);

#endif /* HARALD_AUDIO_EVENTS_H */
