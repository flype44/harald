/* SPDX-License-Identifier: MPL-2.0 */
/*
 * harald - Harald's command: the stack from the Shell.
 *
 *     harald start                 start the stack and its services
 *     harald stop                  stop it
 *     harald list [DISCOVER]       the adapters and the devices; DISCOVER searches for more
 *     harald pair <address> ...    pair with a device, or forget one
 *     harald services <address>    what a device offers
 *     harald gatt <address> ...    what an LE device's attribute server holds
 *     harald trace <file> | OFF    write every HCI packet to a file
 *
 * The first word names the command (tools/start.c, list.c, pair.c,
 * services.c, gatt.c, trace.c); what follows it are the command's own
 * arguments, which it reads with its template.
 */

#include <dos/dos.h>
#include <proto/dos.h>

#include "tools/common.h"

#define NAME_TEXT 16u /* the longest command name, with its NUL */

static const char version[] __attribute__((used)) = "$VER: harald " TOOL_VERSION;

/* One command. */
struct Command
{
    const char *name;      /* its name: the first word of the command line */
    LONG (*run)(void);     /* what does it */
    const char *arguments; /* arguments it is always given, or NULL */
    const char *help;      /* its line of the list of commands */
};

static const struct Command commands[] = {
    {"start", command_start, NULL, "start                      start the stack and its services"},
    {"stop", command_start, "STOP", "stop                       stop the stack"},
    {"list", command_list, NULL, "list [DISCOVER]            the adapters and the devices; DISCOVER searches"},
    {"pair", command_pair, NULL, "pair <address> [FORGET] [YES] [PIN=<code>]   pair with a device, or forget it"},
    {"services", command_services, NULL, "services <address> [SERVICE=<hex>]   what a device offers"},
    {"gatt", command_gatt, NULL, "gatt <address> [READ=<handle>]   what an LE device's attribute server holds"},
    {"trace", command_trace, NULL, "trace <file> | OFF         write every HCI packet to a file"},
};

#define COMMANDS (sizeof(commands) / sizeof(commands[0])) /* how many commands there are */

/**
 * harald_lower() - A character as a small letter.
 * @character: the character
 *
 * Return: the small letter of an ASCII capital, else the character.
 */
static char harald_lower(char character)
{
    return character >= 'A' && character <= 'Z' ? (char)(character - 'A' + 'a') : character;
}

/**
 * harald_blank() - Whether a character separates words.
 * @character: the character
 *
 * Return: TRUE for a blank and a tab.
 */
static BOOL harald_blank(char character)
{
    return (BOOL)(character == ' ' || character == '\t');
}

/**
 * harald_word() - Take the first word off a command line, in small letters.
 * @line: the command line
 * @word: room for NAME_TEXT characters; a longer word is cut
 *
 * Return: where the rest of the line starts, behind the blanks after the word.
 */
static const char *harald_word(const char *line, char *word)
{
    ULONG length = 0;

    while (harald_blank(*line))
    {
        line++;
    }
    while (*line != '\0' && *line != '\n' && !harald_blank(*line))
    {
        if (length < NAME_TEXT - 1)
        {
            word[length++] = harald_lower(*line);
        }
        line++;
    }
    word[length] = '\0';
    while (harald_blank(*line))
    {
        line++;
    }

    return line;
}

/**
 * harald_same() - Whether two words are the same.
 * @first: one word
 * @second: the other
 *
 * Return: TRUE when they are.
 */
static BOOL harald_same(const char *first, const char *second)
{
    while (*first != '\0' && *first == *second)
    {
        first++;
        second++;
    }

    return (BOOL)(*first == *second);
}

/**
 * harald_usage() - Say what the commands are.
 *
 * Return: RETURN_FAIL: the command line named none of them.
 */
static LONG harald_usage(void)
{
    Printf((STRPTR)"Usage: harald <command> [arguments]\n");
    for (ULONG index = 0; index < COMMANDS; index++)
    {
        Printf((STRPTR)"  harald %s\n", (ULONG)commands[index].help);
    }

    return RETURN_FAIL;
}

/**
 * main() - Run the command the first word of the command line names.
 *
 * Return: the command's return code, RETURN_FAIL for a word that names none.
 */
int main(void)
{
    char word[NAME_TEXT];
    const char *rest = harald_word((const char *)GetArgStr(), word);

    for (ULONG index = 0; index < COMMANDS; index++)
    {
        if (harald_same(word, commands[index].name))
        {
            tool_set_arguments(commands[index].arguments != NULL ? commands[index].arguments : rest);
            return (int)commands[index].run();
        }
    }

    return (int)harald_usage();
}
