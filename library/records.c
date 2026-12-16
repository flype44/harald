/* SPDX-License-Identifier: MPL-2.0 */
/*
 * records.c - the service records the sessions publish.
 *
 * The protocol is the core's: its SDP server answers the devices that
 * ask. A record here is a session's: it has a handle, and the library
 * keeps the client's copy of it, so that it is published on every adapter
 * that runs, and again on one that comes up later or comes up again after
 * a failure, as a core that stops forgets its records (core/core.h). A
 * record is withdrawn from every adapter when its session closes.
 */

#include <string.h>

#include "library/harald_private.h"

_Static_assert(HARALD_SERVICE_RECORD_SIZE == CORE_SDP_RECORD_MAX, "a client's record fits a core");

/**
 * record_put() - Publish a record on an adapter that does not have it yet.
 * @adapter: the adapter
 * @slot: the record's slot
 *
 * A core that is not running refuses it; the record is published there
 * when it runs.
 */
static void record_put(struct StackAdapter *adapter, ULONG slot)
{
    struct Stack *stack = adapter->stack;
    ULONG index = (ULONG)(adapter - stack->adapters);
    struct StackRecord *record = &stack->records[slot];

    if (record->numbers[index] == STACK_NO_RECORD)
    {
        LONG number = core_sdp_publish(adapter->core, record->data, record->length);

        record->numbers[index] = number >= 0 ? number : STACK_NO_RECORD;
    }
}

/**
 * record_publish() - HaraldPublishService(): keep a copy of a record and publish it on every adapter.
 * @stack: the stack
 * @session: the session
 * @data: the record, the client's
 * @length: its length in octets
 *
 * Return: the record's handle, or a HaraldError.
 */
static LONG record_publish(struct Stack *stack, ULONG session, const UBYTE *data, ULONG length)
{
    LONG owner = session_slot(stack, session);

    if (owner == HANDLE_NO_SLOT)
    {
        return HARALD_ERROR_HANDLE;
    }
    if (data == NULL || !core_sdp_valid(data, length))
    {
        return HARALD_ERROR_ARGUMENT;
    }

    LONG slot = handle_take(&stack->recordHandles);

    if (slot == HANDLE_NO_SLOT)
    {
        return HARALD_ERROR_MEMORY;
    }

    struct StackRecord *record = &stack->records[slot];

    record->session = owner;
    record->length = length;
    memcpy(record->data, data, length);
    for (ULONG index = 0; index < STACK_ADAPTERS_MAX; index++)
    {
        record->numbers[index] = STACK_NO_RECORD;
        if (stack->adapters[index].open)
        {
            record_put(&stack->adapters[index], (ULONG)slot);
        }
    }

    return (LONG)handle_of(&stack->recordHandles, (ULONG)slot);
}

/**
 * record_drop() - Withdraw a record from every adapter and free its slot.
 * @stack: the stack
 * @slot: the record's slot
 */
static void record_drop(struct Stack *stack, ULONG slot)
{
    struct StackRecord *record = &stack->records[slot];

    for (ULONG index = 0; index < STACK_ADAPTERS_MAX; index++)
    {
        if (stack->adapters[index].open && record->numbers[index] != STACK_NO_RECORD)
        {
            (void)core_sdp_withdraw(stack->adapters[index].core, (ULONG)record->numbers[index]);
        }
        record->numbers[index] = STACK_NO_RECORD;
    }
    handle_free(&stack->recordHandles, slot);
}

/**
 * record_withdraw() - HaraldWithdrawService(): withdraw a record the session published.
 * @stack: the stack
 * @session: the session
 * @service: the record's handle
 *
 * Return: HARALD_OK, or HARALD_ERROR_HANDLE for anything but a record of the session's.
 */
static LONG record_withdraw(struct Stack *stack, ULONG session, ULONG service)
{
    LONG owner = session_slot(stack, session);
    LONG slot = handle_slot(&stack->recordHandles, service);

    if (owner == HANDLE_NO_SLOT || slot == HANDLE_NO_SLOT || stack->records[slot].session != owner)
    {
        return HARALD_ERROR_HANDLE;
    }
    record_drop(stack, (ULONG)slot);

    return HARALD_OK;
}

/**
 * records_call() - Do the work of one of the record calls.
 * @stack: the stack
 * @call: the call
 *
 * Return: the call's result; HARALD_ERROR_ARGUMENT for a function that is none.
 */
LONG records_call(struct Stack *stack, struct StackCall *call)
{
    const ULONG *arguments = call->arguments;

    switch (call->function)
    {
    case STACK_PUBLISH_SERVICE:
        return record_publish(stack, arguments[0], (const UBYTE *)arguments[1], arguments[2]);
    case STACK_WITHDRAW_SERVICE:
        return record_withdraw(stack, arguments[0], arguments[1]);
    default:
        return HARALD_ERROR_ARGUMENT;
    }
}

/**
 * records_adapter_state() - An adapter's state changed: when it runs, publish what it lacks; else it has nothing.
 * @adapter: the adapter
 * @state: its enum CoreState
 *
 * A core that leaves the running state has dropped its records, and the
 * numbers it gave for them name nothing; one that runs again gets them
 * all anew.
 */
void records_adapter_state(struct StackAdapter *adapter, UBYTE state)
{
    struct Stack *stack = adapter->stack;
    ULONG index = (ULONG)(adapter - stack->adapters);

    for (ULONG slot = 0; slot < STACK_RECORDS_MAX; slot++)
    {
        if (!stack->recordSlots[slot].used)
        {
            continue;
        }
        if (state == CORE_STATE_RUNNING)
        {
            record_put(adapter, slot);
        }
        else
        {
            stack->records[slot].numbers[index] = STACK_NO_RECORD;
        }
    }
}

/**
 * records_adapter_removed() - An adapter's controller is gone: its slot has no records.
 * @adapter: the adapter, about to be closed
 */
void records_adapter_removed(struct StackAdapter *adapter)
{
    records_adapter_state(adapter, CORE_STATE_DOWN);
}

/**
 * records_session_closed() - A session closes: its records are withdrawn.
 * @stack: the stack
 * @session: the session's slot
 */
void records_session_closed(struct Stack *stack, LONG session)
{
    for (ULONG slot = 0; slot < STACK_RECORDS_MAX; slot++)
    {
        if (stack->recordSlots[slot].used && stack->records[slot].session == session)
        {
            record_drop(stack, slot);
        }
    }
}
