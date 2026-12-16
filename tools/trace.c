/* SPDX-License-Identifier: MPL-2.0 */
/*
 * harald trace - write every HCI packet to a file that Wireshark reads.
 *
 *     harald trace <file>   start tracing into the file (the btsnoop format)
 *     harald trace OFF      stop tracing
 */

#include <dos/dos.h>
#include <dos/rdargs.h>
#include <libraries/harald.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/harald.h>

#include "tools/common.h"

#define PATH_SIZE 512 /* the trace file's full path */


/* The command's arguments. */
struct Arguments
{
    STRPTR file; /* FILE */
    LONG   off;  /* OFF/S */
};

/**
 * full_path() - Make the file and find its full path: the stack has no current drawer of ours.
 * @name: the file as the user named it
 * @path: where its full path goes, PATH_SIZE characters
 *
 * Return: FALSE when the file cannot be made.
 */
static BOOL full_path(CONST_STRPTR name, STRPTR path)
{
    BPTR file = Open(name, MODE_NEWFILE);
    BOOL found = FALSE;

    if (file != 0)
    {
        found = (BOOL)(NameFromFH(file, path, PATH_SIZE) != 0);
        Close(file);
    }

    return found;
}

/**
 * command_trace() - harald trace: Start or stop the packet trace.
 *
 * Return: RETURN_OK or RETURN_FAIL.
 */
LONG command_trace(void)
{
    static char path[PATH_SIZE];
    struct Arguments arguments = {NULL, 0};
    struct RDArgs *parsed = tool_read_args("FILE,OFF/S", (LONG *)&arguments);
    LONG rc = RETURN_FAIL;

    if (parsed == NULL || (arguments.file == NULL) == (arguments.off == 0))
    {
        Printf((STRPTR)"Usage: harald trace <file> | OFF\n");
    }
    else if (arguments.file != NULL && !full_path(arguments.file, (STRPTR)path))
    {
        PrintFault(IoErr(), arguments.file);
    }
    else if (tool_open())
    {
        LONG error = HaraldSetTrace(arguments.file != NULL ? (CONST_STRPTR)path : NULL);

        rc = error == HARALD_OK ? RETURN_OK : tool_fail("The trace cannot be changed", error);
        tool_close();
    }
    if (parsed != NULL)
    {
        tool_free_args(parsed);
    }

    return rc;
}
