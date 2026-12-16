/* SPDX-License-Identifier: MPL-2.0 */
/*
 * common.c - what Harald's commands share: the library, errors in words, and
 * the running of the services.
 */

#include <dos/dos.h>
#include <dos/dostags.h>
#include <libraries/harald.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/harald.h>

#include <dos/rdargs.h>

#include "tools/common.h"

#define TOOL_ARGUMENTS_TEXT 512u /* the longest command line behind a command's name, with its line feed and NUL */

#define ADAPTERS_MAX 8u /* adapters looked at */
#define HEX_BASE 16      /* an address is written in hexadecimal */
#define COMMAND_SIZE 160u /* a service's command line */

struct Library *HaraldBase;

/**
 * tool_open() - Open harald.library; says so when it cannot.
 *
 * Return: FALSE without the library.
 */
BOOL tool_open(void)
{
    HaraldBase = OpenLibrary((STRPTR)HARALD_NAME, HARALD_LIBRARY_VERSION);
    if (HaraldBase == NULL)
    {
        Printf((STRPTR)"%s cannot be opened\n", (ULONG)HARALD_NAME);
    }

    return (BOOL)(HaraldBase != NULL);
}

/**
 * tool_close() - Close harald.library.
 */
void tool_close(void)
{
    CloseLibrary(HaraldBase);
    HaraldBase = NULL;
}

/**
 * tool_error_text() - An error of the library in words.
 * @error: an enum HaraldError
 *
 * Return: the words.
 */
const char *tool_error_text(LONG error)
{
    static const char *const texts[] = {
        "no error",
        "the stack is not started (harald start starts it)",
        "the handle names nothing",
        "out of memory",
        "busy",
        "an argument is not usable",
        "the adapter is not running",
        "the file cannot be written",
        "the controller refused",
        "the stack is started already",
        "no room to send",
        "the device refused, failed or did not answer",
        "the device is not paired",
    };
    ULONG index = (ULONG)-error;

    return error <= 0 && index < sizeof(texts) / sizeof(texts[0]) ? texts[index] : "unknown error";
}

/**
 * tool_fail() - Say what failed and why.
 * @what: what was attempted
 * @error: an enum HaraldError
 *
 * Return: RETURN_FAIL, for the command to end with.
 */
LONG tool_fail(const char *what, LONG error)
{
    Printf((STRPTR)"%s: %s\n", (ULONG)what, (ULONG)tool_error_text(error));

    return RETURN_FAIL;
}

/**
 * hex_digit() - The value of a hexadecimal digit.
 * @digit: the character
 *
 * Return: 0 to 15, -1 for a character that is no hexadecimal digit.
 */
static LONG hex_digit(char digit)
{
    if (digit >= '0' && digit <= '9')
    {
        return digit - '0';
    }
    if (digit >= 'a' && digit <= 'f')
    {
        return digit - 'a' + 10;
    }
    if (digit >= 'A' && digit <= 'F')
    {
        return digit - 'A' + 10;
    }

    return -1;
}

/**
 * tool_parse_address() - Read a device address as people write it.
 * @text: six pairs of hexadecimal digits with colons between them
 * @address: where the six octets go, most significant first
 *
 * Return: FALSE for text that is no address.
 */
BOOL tool_parse_address(CONST_STRPTR text, UBYTE *address)
{
    for (ULONG index = 0; index < HARALD_ADDRESS_SIZE; index++)
    {
        LONG high = hex_digit((char)text[index * 3]);
        LONG low = high >= 0 ? hex_digit((char)text[index * 3 + 1]) : -1;
        char after = low >= 0 ? (char)text[index * 3 + 2] : 'x';

        if (low < 0 || after != (index + 1 < HARALD_ADDRESS_SIZE ? ':' : '\0'))
        {
            return FALSE;
        }
        address[index] = (UBYTE)(high * HEX_BASE + low);
    }

    return TRUE;
}

/**
 * tool_first_adapter() - Find an adapter to work with.
 * @session: the session
 *
 * Return: the first running adapter, HARALD_HANDLE_NONE when there is none.
 */
HaraldHandle tool_first_adapter(HaraldHandle session)
{
    HaraldHandle adapters[ADAPTERS_MAX];
    LONG count = HaraldGetAdapters(session, adapters, ADAPTERS_MAX);

    for (LONG index = 0; index < count && index < (LONG)ADAPTERS_MAX; index++)
    {
        struct HaraldAdapterInfo info;

        if (HaraldGetAdapterInfo(adapters[index], &info, sizeof(info)) == HARALD_OK &&
            info.state == HARALD_ADAPTER_RUNNING)
        {
            return adapters[index];
        }
    }

    return HARALD_HANDLE_NONE;
}

/**
 * run_service() - Run one service, detached from this program.
 * @name: the program's name in the services' drawer
 *
 * Return: FALSE when it cannot be run.
 */
static BOOL run_service(CONST_STRPTR name)
{
    static const char prefix[] = "\"" TOOL_SERVICES "/";
    char command[COMMAND_SIZE];
    ULONG length = sizeof(prefix) - 1;
    BPTR input = Open((STRPTR)"NIL:", MODE_OLDFILE);
    BPTR output = Open((STRPTR)"NIL:", MODE_NEWFILE);

    CopyMem((APTR)prefix, command, length);
    while (*name != '\0' && length < COMMAND_SIZE - 2)
    {
        command[length++] = (char)*name++;
    }
    command[length++] = '"';
    command[length] = '\0';
    if (input == 0 || output == 0 ||
        SystemTags((STRPTR)command, SYS_Asynch, TRUE, SYS_Input, input, SYS_Output, output, TAG_DONE) == -1)
    {
        Close(input);
        Close(output);
        return FALSE;
    }

    return TRUE;
}

/**
 * tool_run_services() - Run every program in the services' drawer, as is done when the stack was started.
 * @failed: called with the name of each service that cannot be run; NULL to pass over them
 *
 * No drawer means no services.
 */
void tool_run_services(ToolServiceFailed failed)
{
    BPTR lock = Lock((STRPTR)TOOL_SERVICES, ACCESS_READ);
    struct FileInfoBlock *info = AllocDosObject(DOS_FIB, NULL);

    if (lock != 0 && info != NULL && Examine(lock, info))
    {
        while (ExNext(lock, info))
        {
            if (info->fib_DirEntryType < 0 && !run_service((CONST_STRPTR)info->fib_FileName) && failed != NULL)
            {
                failed((CONST_STRPTR)info->fib_FileName);
            }
        }
    }
    FreeDosObject(DOS_FIB, info);
    UnLock(lock);
}

/* What a command's arguments are read from: the command line behind the command's name. */
static struct
{
    char  text[TOOL_ARGUMENTS_TEXT]; /* the arguments, ending in a line feed as ReadArgs() wants them */
    ULONG length;                    /* their length with the line feed */
} toolArguments = {"\n", 1};

/**
 * tool_set_arguments() - Say what the command that runs next is to read as its arguments.
 * @arguments: the command line behind the command's name
 *
 * What does not fit is cut off.
 */
void tool_set_arguments(const char *arguments)
{
    ULONG length = 0;

    while (arguments[length] != '\0' && arguments[length] != '\n' && length < TOOL_ARGUMENTS_TEXT - 2)
    {
        toolArguments.text[length] = arguments[length];
        length++;
    }
    toolArguments.text[length++] = '\n';
    toolArguments.text[length] = '\0';
    toolArguments.length = length;
}

/**
 * tool_read_args() - ReadArgs() of the running command's arguments.
 * @template: the command's template
 * @array: where the arguments go
 *
 * Return: what tool_free_args() takes, NULL when the arguments do not fit the template (IoErr() says why).
 */
struct RDArgs *tool_read_args(const char *template, LONG *array)
{
    struct RDArgs *source = AllocDosObject(DOS_RDARGS, NULL);

    if (source == NULL)
    {
        return NULL;
    }
    source->RDA_Source.CS_Buffer = (STRPTR)toolArguments.text;
    source->RDA_Source.CS_Length = (LONG)toolArguments.length;
    source->RDA_Source.CS_CurChr = 0;
    if (ReadArgs((STRPTR)template, array, source) == NULL)
    {
        LONG error = IoErr();

        FreeDosObject(DOS_RDARGS, source);
        SetIoErr(error);
        return NULL;
    }

    return source;
}

/**
 * tool_free_args() - Free what tool_read_args() gave.
 * @parsed: what it gave
 */
void tool_free_args(struct RDArgs *parsed)
{
    FreeArgs(parsed);
    FreeDosObject(DOS_RDARGS, parsed);
}
