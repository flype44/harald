/* SPDX-License-Identifier: MPL-2.0 */
/*
 * handles.c - handles: what a client holds instead of a pointer.
 *
 * A handle is the table's kind in bits 28-31, the slot's generation in
 * bits 12-27 and the slot's number in bits 0-11.
 */

#include "library/handles.h"

#define HANDLE_KIND_SHIFT 28u       /* where the kind sits */
#define HANDLE_GENERATION_SHIFT 12u /* where the generation sits */
#define HANDLE_GENERATION_MASK 0xFFFFu
#define HANDLE_SLOT_MASK 0xFFFu

/**
 * handle_table_init() - Make a table with every slot free.
 * @table: the table
 * @slots: the bookkeeping, one for each of the owner's object slots
 * @count: how many, at most HANDLE_SLOTS_MAX
 * @kind: 1 to 15, unlike any other table's
 */
void handle_table_init(struct HandleTable *table, struct HandleSlot *slots, ULONG count, UBYTE kind)
{
    table->slots = slots;
    table->count = (UWORD)count;
    table->kind = kind;
    for (ULONG slot = 0; slot < count; slot++)
    {
        slots[slot].generation = 0;
        slots[slot].used = FALSE;
    }
}

/**
 * handle_take() - Take a free slot.
 * @table: the table
 *
 * Return: the slot's number, HANDLE_NO_SLOT when every slot is used.
 */
LONG handle_take(struct HandleTable *table)
{
    for (ULONG slot = 0; slot < table->count; slot++)
    {
        if (!table->slots[slot].used)
        {
            table->slots[slot].used = TRUE;
            table->slots[slot].generation++;
            return (LONG)slot;
        }
    }

    return HANDLE_NO_SLOT;
}

/**
 * handle_free() - Free a slot: every handle to it is stale from now on.
 * @table: the table
 * @slot: the slot's number
 */
void handle_free(struct HandleTable *table, ULONG slot)
{
    table->slots[slot].used = FALSE;
}

/**
 * handle_of() - The handle that names a used slot now.
 * @table: the table
 * @slot: the slot's number
 *
 * Return: the handle.
 */
ULONG handle_of(const struct HandleTable *table, ULONG slot)
{
    return ((ULONG)table->kind << HANDLE_KIND_SHIFT) |
           ((ULONG)table->slots[slot].generation << HANDLE_GENERATION_SHIFT) | slot;
}

/**
 * handle_slot() - Find the slot a handle names.
 * @table: the table
 * @handle: the handle a client gave
 *
 * Return: the slot's number; HANDLE_NO_SLOT for a handle of another kind,
 * out of range, or to a slot that was freed since.
 */
LONG handle_slot(const struct HandleTable *table, ULONG handle)
{
    ULONG slot = handle & HANDLE_SLOT_MASK;

    if ((handle >> HANDLE_KIND_SHIFT) != table->kind || slot >= table->count || !table->slots[slot].used ||
        ((handle >> HANDLE_GENERATION_SHIFT) & HANDLE_GENERATION_MASK) != table->slots[slot].generation)
    {
        return HANDLE_NO_SLOT;
    }

    return (LONG)slot;
}
