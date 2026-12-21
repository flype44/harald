/* SPDX-License-Identifier: MPL-2.0 */
/*
 * ag_private.h - the map of the gateway.
 *
 *     ag.c          the ports, the lines, the commands and their answers
 *     ag_line.c     the text: matching a command, reading numbers, framing results
 *     ag_record.c   our service record, and the server channel of the HF's
 */

#ifndef HARALD_HFP_AG_PRIVATE_H
#define HARALD_HFP_AG_PRIVATE_H

#include "hfp/ag.h"

#define AG_REPLY_MAX 256u         /* the longest answer to one command */
#define AG_NUMBER_DIGITS 9u       /* the most digits a number read has */
#define AG_DECIMAL 10u            /* the base of the numbers */
#define AG_CR '\r'                /* ends a command line (HFP 5.1) */
#define AG_LF '\n'                /* dropped between command lines */
#define AG_BLANK ' '              /* dropped before a command */

/* One port. */
struct AgPort
{
    ULONG port;          /* the platform's number for it */
    ULONG device;        /* the device */
    ULONG features;      /* the HF's features */
    ULONG length;        /* octets in line */
    UBYTE state;         /* enum AgState */
    UBYTE battery;       /* the battery level last told */
    BOOL  used;          /* the slot is in use */
    BOOL  featuresKnown; /* features is valid */
    BOOL  batteryKnown;  /* battery is valid */
    BOOL  overflow;      /* the line ran past AG_LINE_MAX */
    char  line[AG_LINE_MAX + 1]; /* the line being read */
};

/* The gateway. */
struct Ag
{
    const struct AgOps *ops;       /* the platform */
    APTR context;                  /* its context */
    struct AgPort ports[AG_PORTS]; /* the ports */
};

/* An answer being built. */
struct AgReply
{
    ULONG length;               /* octets in text */
    BOOL  failed;               /* it ran past AG_REPLY_MAX */
    char  text[AG_REPLY_MAX];   /* the answer */
};

const char *ag_match(const char *line, const char *name, BOOL exact);
BOOL ag_number(const char **text, ULONG *value);
void ag_reply_text(struct AgReply *reply, const char *text);
void ag_reply_number(struct AgReply *reply, ULONG value);
void ag_reply_result(struct AgReply *reply, const char *text);

#endif /* HARALD_HFP_AG_PRIVATE_H */
