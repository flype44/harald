/* SPDX-License-Identifier: MPL-2.0 */
/*
 * command.c - the HCI command queue.
 *
 * One command is in flight at a time. The controller's Command Complete or
 * Command Status for it ends it and returns the credit for the next. An
 * event that follows a Command Status (Connection Complete after Create
 * Connection) belongs to the state machine that sent the command, which
 * times it itself: the queue is free again as soon as the status is in.
 */

#include "core/core_private.h"

#define OCTET_BITS 8u /* bits in an octet */

/**
 * command_head() - The oldest queued command.
 * @queue: the queue, not empty
 *
 * Return: the command.
 */
static struct Command *command_head(struct CommandQueue *queue)
{
    return &queue->slots[queue->head];
}

/**
 * command_opcode() - A queued command's opcode.
 * @command: the command
 *
 * Return: the opcode.
 */
static UWORD command_opcode(const struct Command *command)
{
    const struct HciCommandHeader *header = (const struct HciCommandHeader *)(command->packet + 1);

    return le16(header->opcode);
}

/**
 * command_new() - Start a command in the next free slot.
 * @core: the core
 * @opcode: the command
 * @length: its parameters' length in octets, at most HCI_PARAMETERS_MAX
 *
 * The command is not queued until command_send(); a command begun and not
 * sent is simply forgotten.
 *
 * Return: its parameters, zeroed, to fill in; NULL when the queue is full.
 */
APTR command_new(struct Core *core, UWORD opcode, ULONG length)
{
    struct CommandQueue *queue = &core->commands;

    if (queue->count == CORE_COMMANDS_MAX || length > HCI_PARAMETERS_MAX)
    {
        return NULL;
    }

    struct Command *command = &queue->slots[(queue->head + queue->count) % CORE_COMMANDS_MAX];
    struct HciCommandHeader *header = (struct HciCommandHeader *)(command->packet + 1);

    command->packet[0] = HCI_PACKET_COMMAND;
    header->opcode = le16(opcode);
    header->length = (UBYTE)length;
    command->length = (UWORD)(1u + sizeof(*header) + length);
    command->timeout = core->adapter.state == CORE_STATE_RUNNING ? CORE_COMMAND_TIMEOUT
                                                                 : CORE_COMMAND_TIMEOUT_BRINGUP;
    command->unanswered = FALSE;
    core_clear(header + 1, length);

    return header + 1;
}

/**
 * command_set_timeout() - Give the command begun its own timeout.
 * @core: the core
 * @timeout: milliseconds the controller has to answer
 */
void command_set_timeout(struct Core *core, ULONG timeout)
{
    struct CommandQueue *queue = &core->commands;

    queue->slots[(queue->head + queue->count) % CORE_COMMANDS_MAX].timeout = timeout;
}

/**
 * command_set_unanswered() - Mark the command begun as one the controller sends no event for.
 * @core: the core
 *
 * It ends, successfully, the moment it is handed to the transport.
 */
void command_set_unanswered(struct Core *core)
{
    struct CommandQueue *queue = &core->commands;

    queue->slots[(queue->head + queue->count) % CORE_COMMANDS_MAX].unanswered = TRUE;
}

/**
 * command_send() - Queue the command begun with command_new().
 * @core: the core
 * @done: what runs when it ends, or NULL
 * @context: its argument
 */
void command_send(struct Core *core, CommandDone done, APTR context)
{
    struct CommandQueue *queue = &core->commands;
    struct Command *command = &queue->slots[(queue->head + queue->count) % CORE_COMMANDS_MAX];

    command->done = done;
    command->context = context;
    queue->count++;
    command_pump(core);
}

/**
 * command_send_address() - Queue a command whose only parameter is a device address.
 * @core: the core
 * @opcode: the command
 * @address: the address
 *
 * Nobody is told how it ends.
 *
 * Return: FALSE when the queue is full.
 */
BOOL command_send_address(struct Core *core, UWORD opcode, const UBYTE *address)
{
    UBYTE *parameters = command_new(core, opcode, HCI_ADDRESS_SIZE);

    if (parameters == NULL)
    {
        return FALSE;
    }
    core_copy(parameters, address, HCI_ADDRESS_SIZE);
    command_send(core, NULL, NULL);

    return TRUE;
}

/**
 * command_send_handle() - Queue a command whose only parameter is a connection handle.
 * @core: the core
 * @opcode: the command
 * @handle: the Connection_Handle
 * @done: what runs when it ends, or NULL
 * @context: its argument
 *
 * Return: FALSE when the queue is full.
 */
BOOL command_send_handle(struct Core *core, UWORD opcode, UWORD handle, CommandDone done, APTR context)
{
    UBYTE *parameters = command_new(core, opcode, sizeof(UWORD));

    if (parameters == NULL)
    {
        return FALSE;
    }
    parameters[0] = (UBYTE)handle;
    parameters[1] = (UBYTE)(handle >> OCTET_BITS);
    command_send(core, done, context);

    return TRUE;
}

/**
 * command_finish() - End the oldest command and send the next.
 * @core: the core
 * @status: an HCI status, or an enum CommandStatus
 * @parameters: the return parameters, or NULL
 * @length: their length in octets
 */
static void command_finish(struct Core *core, UWORD status, const UBYTE *parameters, ULONG length)
{
    struct CommandQueue *queue = &core->commands;
    struct Command *command = command_head(queue);
    struct CommandResult result = {command_opcode(command), status, parameters, length};
    CommandDone done = command->done;
    APTR context = command->context;

    timer_cancel(&core->timers, &queue->timer);
    if (result.opcode == HCI_RESET)
    {
        queue->resetPending = FALSE;
        queue->credits = 1;
    }
    queue->head = (UBYTE)((queue->head + 1u) % CORE_COMMANDS_MAX);
    queue->count--;
    queue->inFlight = FALSE;

    if (done != NULL)
    {
        done(core, context, &result);
    }
    command_pump(core);
}

/**
 * command_timed_out() - The command in flight was not answered.
 * @context: the core
 *
 * The command fails and the queue carries on with one credit. Several in a
 * row while the controller runs mean it is dead.
 */
static void command_timed_out(APTR context)
{
    struct Core *core = context;
    struct CommandQueue *queue = &core->commands;

    queue->credits = 1;
    queue->timeouts++;
    if (core->adapter.state == CORE_STATE_RUNNING && queue->timeouts >= CORE_COMMAND_TIMEOUTS_MAX)
    {
        core_controller_failed(core);
        return;
    }
    command_finish(core, COMMAND_TIMEOUT, NULL, 0);
}

/**
 * command_no_credit() - The controller allowed no command for too long.
 * @context: the core
 */
static void command_no_credit(APTR context)
{
    core_controller_failed(context);
}

/**
 * command_pump() - Send the oldest command when the controller takes one.
 * @core: the core
 */
void command_pump(struct Core *core)
{
    struct CommandQueue *queue = &core->commands;

    if (queue->count == 0 || queue->inFlight || queue->credits == 0)
    {
        return;
    }

    struct Command *command = command_head(queue);

    if (!core->ops->send(core->context, command->packet, command->length))
    {
        return;
    }
    if (command->unanswered)
    {
        command_finish(core, HCI_SUCCESS, NULL, 0);
        return;
    }
    queue->inFlight = TRUE;
    queue->credits = 0;
    queue->resetPending = (BOOL)(command_opcode(command) == HCI_RESET);
    timer_arm(&core->timers, &queue->timer, command->timeout, command_timed_out, core);
}

/**
 * command_flush() - Forget every command; nobody is told.
 * @core: the core
 *
 * For a teardown, where the commands' owners are reset as well.
 */
void command_flush(struct Core *core)
{
    struct CommandQueue *queue = &core->commands;

    timer_cancel(&core->timers, &queue->timer);
    timer_cancel(&core->timers, &queue->creditTimer);
    queue->head = 0;
    queue->count = 0;
    queue->credits = 1;
    queue->timeouts = 0;
    queue->inFlight = FALSE;
    queue->resetPending = FALSE;
}

/**
 * command_credit() - Take the credit an event carries.
 * @core: the core
 * @allowed: Num_HCI_Command_Packets
 * @opcode: the event's Command_Opcode
 *
 * Only one credit is ever used. While a Reset is in flight only its own
 * completion counts. No credit for too long means a dead controller.
 */
static void command_credit(struct Core *core, UBYTE allowed, UWORD opcode)
{
    struct CommandQueue *queue = &core->commands;

    if (queue->resetPending && opcode != HCI_RESET)
    {
        return;
    }
    if (allowed > 0)
    {
        queue->credits = 1;
        timer_cancel(&core->timers, &queue->creditTimer);
    }
    else
    {
        queue->credits = 0;
        timer_arm(&core->timers, &queue->creditTimer, CORE_CREDIT_TIMEOUT, command_no_credit, core);
    }
}

/**
 * command_answers() - Whether an event's opcode answers the command in flight.
 * @core: the core
 * @opcode: the event's Command_Opcode
 *
 * Return: TRUE when it does.
 */
static BOOL command_answers(struct Core *core, UWORD opcode)
{
    struct CommandQueue *queue = &core->commands;

    return (BOOL)(queue->inFlight && command_opcode(command_head(queue)) == opcode);
}

/**
 * command_event_complete() - Command Complete event.
 * @core: the core
 * @parameters: struct HciCommandComplete, then the return parameters
 * @length: their length in octets
 *
 * Without return parameters the status is taken as Unspecified Error.
 */
void command_event_complete(struct Core *core, const UBYTE *parameters, ULONG length)
{
    const struct HciCommandComplete *complete = (const struct HciCommandComplete *)parameters;
    UWORD opcode = le16(complete->opcode);
    const UBYTE *returned = parameters + sizeof(*complete);
    ULONG returnedLength = length - (ULONG)sizeof(*complete);

    command_credit(core, complete->commands, opcode);
    if (command_answers(core, opcode))
    {
        core->commands.timeouts = 0;
        command_finish(core, returnedLength > 0 ? returned[0] : HCI_UNSPECIFIED_ERROR, returned, returnedLength);
    }
    else
    {
        command_pump(core);
    }
}

/**
 * command_event_status() - Command Status event.
 * @core: the core
 * @parameters: struct HciCommandStatus
 * @length: its length in octets
 */
void command_event_status(struct Core *core, const UBYTE *parameters, ULONG length)
{
    const struct HciCommandStatus *status = (const struct HciCommandStatus *)parameters;
    UWORD opcode = le16(status->opcode);

    (void)length;
    command_credit(core, status->commands, opcode);
    if (command_answers(core, opcode))
    {
        core->commands.timeouts = 0;
        command_finish(core, status->status, NULL, 0);
    }
    else
    {
        command_pump(core);
    }
}
