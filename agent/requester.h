/* SPDX-License-Identifier: MPL-2.0 */
/*
 * requester.h - a requester that does not block: a small window with one
 * or two lines of text, a place to type when the answer is typed, and one
 * or two buttons. Its owner waits for its signal with its other signals
 * and may close it at any time.
 */

#ifndef HARALD_AGENT_REQUESTER_H
#define HARALD_AGENT_REQUESTER_H

#include <exec/types.h>
#include <intuition/intuition.h>

#define REQUESTER_LINES 2u      /* the lines of text of a requester */
#define REQUESTER_LINE_SIZE 96u /* a line with its NUL */

/* What a requester asks. */
struct RequesterAsk
{
    const char *lines[REQUESTER_LINES]; /* the text; NULL for a line that is not there */
    const char *accept;                 /* the label of the button that accepts */
    const char *refuse;                 /* the label of the button that refuses, NULL for none */
    ULONG       entry;                  /* how many characters the user may type; 0: nothing is typed */
};

/* What the user did with a requester. */
enum RequesterAnswer : UBYTE
{
    REQUESTER_NOTHING, /* nothing yet */
    REQUESTER_ACCEPT,  /* chose the button that accepts, or pressed Return in what was typed */
    REQUESTER_REFUSE,  /* chose the button that refuses, or closed the window */
};

/* A requester (Intuition has a struct Requester of its own). All zero when it is not open. */
struct AskWindow
{
    struct Window *window;                                       /* its window, NULL when it is not open */
    struct Gadget *gadgets;                                      /* its gadgets, GadTools' list */
    struct Gadget *entry;                                        /* where the user types, NULL without */
    APTR           visual;                                       /* GadTools' visual info of its screen */
    char           lines[REQUESTER_LINES][REQUESTER_LINE_SIZE];  /* its text: the gadgets show it from here */
};

BOOL requester_open(struct AskWindow *requester, const struct RequesterAsk *ask);
void requester_close(struct AskWindow *requester);
ULONG requester_signals(const struct AskWindow *requester);
UBYTE requester_take(struct AskWindow *requester);
const char *requester_typed(const struct AskWindow *requester);
void requester_beep(const struct AskWindow *requester);

#endif /* HARALD_AGENT_REQUESTER_H */
