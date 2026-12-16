/* SPDX-License-Identifier: MPL-2.0 */
/*
 * handles.h - handles: what a client holds instead of a pointer.
 *
 * A handle names a slot of a table and carries the slot's generation. A
 * slot that is freed and used again gets a new generation, so a handle
 * kept past its object's end is refused instead of naming the newcomer.
 * No handle is 0.
 */

#ifndef HARALD_HANDLES_H
#define HARALD_HANDLES_H

#include <exec/types.h>

#define HANDLE_SLOTS_MAX 4096u /* slots one table can have */
#define HANDLE_NO_SLOT (-1)    /* handle_slot(): the handle names nothing */

/* One slot's bookkeeping. */
struct HandleSlot
{
    UWORD generation; /* counts the slot's uses */
    BOOL  used;       /* the slot holds an object */
};

/* A table of one kind of object. The objects themselves are the owner's. */
struct HandleTable
{
    struct HandleSlot *slots; /* one per object slot */
    UWORD              count; /* how many, at most HANDLE_SLOTS_MAX */
    UBYTE              kind;  /* 1 to 15: tells this table's handles from another's */
};

void handle_table_init(struct HandleTable *table, struct HandleSlot *slots, ULONG count, UBYTE kind);
LONG handle_take(struct HandleTable *table);
void handle_free(struct HandleTable *table, ULONG slot);
ULONG handle_of(const struct HandleTable *table, ULONG slot);
LONG handle_slot(const struct HandleTable *table, ULONG handle);

#endif /* HARALD_HANDLES_H */
