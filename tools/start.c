/* SPDX-License-Identifier: MPL-2.0 */
/*
 * harald start - start or stop the stack.
 *
 *     harald start          start it: every adapter present is brought up
 *     harald stop           stop it: every adapter is reset and released (harald start STOP does the same)
 *
 * Starting also runs every program in DEVS:Harald/Services: the services,
 * such as the one for keyboards and mice. Stopping asks them to end and
 * waits a few seconds for that.
 */

#include <dos/dos.h>
#include <dos/rdargs.h>
#include <libraries/harald.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/harald.h>

#include "tools/common.h"

#define STOP_TRIES 25 /* times the stack is asked to stop while sessions close */
#define STOP_PAUSE 10 /* ticks between them: a fifth of a second */


/* The command's arguments. */
struct Arguments
{
    LONG stop; /* STOP/S */
};

/**
 * service_failed() - Say that a service cannot be run.
 * @name: the program's name in the services' drawer
 */
static void service_failed(CONST_STRPTR name)
{
    Printf((STRPTR)"The service %s cannot be run.\n", (ULONG)name);
}

/**
 * stop_stack() - Stop the stack, giving the programs with a session time to close it.
 *
 * Return: HARALD_OK, or the HaraldError the last try ended with.
 */
static LONG stop_stack(void)
{
    LONG error = HaraldStopStack();

    for (LONG tries = 1; error == HARALD_ERROR_BUSY && tries < STOP_TRIES; tries++)
    {
        Delay(STOP_PAUSE);
        error = HaraldStopStack();
    }

    return error;
}

/**
 * command_start() - harald start: Start or stop the stack.
 *
 * Return: RETURN_OK, RETURN_WARN when there was nothing to do, RETURN_FAIL.
 */
LONG command_start(void)
{
    struct Arguments arguments = {0};
    struct RDArgs *parsed = tool_read_args("STOP/S", (LONG *)&arguments);
    LONG rc = RETURN_FAIL;

    if (parsed == NULL)
    {
        PrintFault(IoErr(), (STRPTR)"harald start");
        return RETURN_FAIL;
    }
    if (tool_open())
    {
        LONG error = arguments.stop ? stop_stack() : HaraldStartStack();

        if (error == HARALD_OK)
        {
            rc = RETURN_OK;
            if (!arguments.stop)
            {
                tool_run_services(service_failed);
            }
        }
        else if (error == HARALD_ERROR_RUNNING || error == HARALD_ERROR_NOT_RUNNING)
        {
            Printf((STRPTR)"%s\n", (ULONG)(arguments.stop ? "The stack is not started." : "The stack is started already."));
            rc = RETURN_WARN;
        }
        else
        {
            rc = tool_fail(arguments.stop ? "The stack cannot be stopped" : "The stack cannot be started", error);
        }
        tool_close();
    }
    tool_free_args(parsed);

    return rc;
}
