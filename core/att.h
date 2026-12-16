/* SPDX-License-Identifier: MPL-2.0 */
/*
 * att.h - the attribute protocol on an LE link (att.c) and the GATT client
 * procedures over it (gatt.c): what the rest of the core sees of them, what
 * the two share, and their state on a link.
 */

#ifndef HARALD_CORE_ATT_H
#define HARALD_CORE_ATT_H

#include <exec/types.h>

#include "core/core.h"
#include "core/limits.h"
#include "core/timer.h"

struct Buffer;
struct Core;
struct Link;

#define ATT_ANSWER_MAX 5u /* the longest answer to a device's request: an Error Response */

/* Where the client is with a core_gatt_request(). */
enum AttState : UBYTE
{
    ATT_IDLE,    /* none under way */
    ATT_QUEUED,  /* accepted; it starts when the MTU exchange ends */
    ATT_RUNNING, /* its requests are being made */
};

/* How a response leaves a procedure (gatt.c): an enum CoreGattStatus, or this. */
enum GattOutcome : UBYTE
{
    GATT_AGAIN = 0x80, /* not done: the next request follows */
};

/* The attribute protocol's state on one link. */
struct AttLink
{
    struct Timer   timer;                       /* the request out is not answered */
    struct Buffer *valuesFirst;                 /* notifications and indications for the platform, oldest first */
    struct Buffer *valuesLast;                  /* the newest */
    ULONG          next;                        /* a search: the first handle not covered yet, past ATT_HANDLE_MAX at the end */
    UWORD          mtu;                         /* ATT_MTU */
    UWORD          first;                       /* the request's attribute, or the first handle of its range */
    UWORD          last;                        /* the last handle of its range */
    UWORD          length;                      /* a write: the value's length; the value waits in request */
    UWORD          requestLength;               /* octets of request to send */
    UWORD          resultLength;                /* octets of result */
    UBYTE          state;                       /* enum AttState */
    UBYTE          kind;                        /* the enum CoreGattKind of the last request */
    UBYTE          outstanding;                 /* the opcode of the request out, 0 when none */
    UBYTE          error;                       /* the error code that ended the last request, 0 when none */
    UBYTE          answerLength;                /* octets of answer */
    UBYTE          values;                      /* notifications and indications queued */
    BOOL           filtered;                    /* CORE_GATT_SERVICES: only those with uuid */
    BOOL           exchanging;                  /* our Exchange MTU Request waits to be sent or is out */
    BOOL           sendExchange;                /* it waits for a free buffer */
    BOOL           sendAnswer;                  /* answer waits for a free buffer */
    BOOL           sendRequest;                 /* request waits for a free buffer */
    BOOL           sendConfirmation;            /* a Handle Value Confirmation waits for a free buffer */
    BOOL           dead;                        /* a transaction timed out: nothing more is sent or taken */
    UBYTE          uuid[CORE_UUID_SIZE];        /* CORE_GATT_SERVICES when filtered: the service, most significant octet first */
    UBYTE          answer[ATT_ANSWER_MAX];      /* the answer to the device's request */
    UBYTE          request[CORE_ATT_MTU];       /* the next request's PDU */
    alignas(ULONG) UBYTE result[CORE_GATT_RESULT_MAX]; /* what the last request returned */
};

/* att.c */
void att_link_up(struct Core *core, struct Link *link);
void att_link_down(struct Core *core, struct Link *link);
void att_receive(struct Core *core, struct Link *link, const UBYTE *data, ULONG length);
void att_room(struct Core *core);
BOOL att_busy(const struct Link *link);
void att_send_request(struct Core *core, struct Link *link, ULONG length);
void att_finish(struct Core *core, struct Link *link, UBYTE status);

/* gatt.c */
void gatt_start(struct Core *core, struct Link *link);
void gatt_response(struct Core *core, struct Link *link, const UBYTE *data, ULONG length);
void gatt_error(struct Core *core, struct Link *link, UBYTE code);

#endif /* HARALD_CORE_ATT_H */
