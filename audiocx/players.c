/* SPDX-License-Identifier: MPL-2.0 */
/*
 * players.c - the programs that play, and what a button asks of each (audiocx/players.h).
 */

#include <string.h>

#include "audiocx/players.h"

#define WORD_MAX 64u /* the longest word of a line, with its NUL: a key, '=' and a command */

static const char *const keys[PLAYERS_COMMANDS] = {"PLAY", "PAUSE", "STOP", "NEXT", "PREVIOUS", "TOGGLE", "MUTE"};

static const char header[] = "; The players HaraldAudioCX sends the speaker's buttons to, one a line:\n"
                             "; <name> <port> [PLAY=<command>] [PAUSE=<command>] [STOP=<command>]\n"
                             ";               [NEXT=<command>] [PREVIOUS=<command>]\n"
                             ";               [TOGGLE=<command>] [MUTE=<command>]\n"
                             "; With TOGGLE, the speaker's play and pause both send it.\n"
                             "; A command with blanks goes in double quotes.\n";

/**
 * players_defaults() - Know the players that are known without a file.
 * @players: where they go
 *
 * LumiAMP has a command to pause, one to go on and one for either. AmigaAMP's PAUSE goes on when it is
 * paused, so it is its TOGGLE too; it has no command to mute.
 */
void players_defaults(struct Players *players)
{
    static const struct PlayersEntry known[] = {
        {"LumiAMP", "LUMIAMP", {"RESUME", "PAUSE", "STOP", "NEXT", "PREV", "PAUSETOGGLE", "MUTE TOGGLE"}},
        {"AmigaAMP", "AMIGAAMP", {"PLAY", "PAUSE", "STOP", "NEXT", "PREVIOUS", "PAUSE", ""}},
    };

    memset(players, 0, sizeof(*players));
    players->count = sizeof(known) / sizeof(known[0]);
    memcpy(players->entries, known, sizeof(known));
}

/**
 * same_letter() - Whether two characters are the same letter, capital or small.
 * @first: one
 * @second: the other
 *
 * Return: TRUE when they are.
 */
static BOOL same_letter(char first, char second)
{
    char one = first >= 'a' && first <= 'z' ? (char)(first - 'a' + 'A') : first;
    char two = second >= 'a' && second <= 'z' ? (char)(second - 'a' + 'A') : second;

    return (BOOL)(one == two);
}

/**
 * same_word() - Whether a text of a given length is a word, capitals and small letters alike.
 * @text: the text
 * @length: its length
 * @word: the word, NUL-terminated
 *
 * Return: TRUE when it is.
 */
static BOOL same_word(const char *text, ULONG length, const char *word)
{
    for (ULONG index = 0; index < length; index++)
    {
        if (word[index] == '\0' || !same_letter(text[index], word[index]))
        {
            return FALSE;
        }
    }

    return (BOOL)(word[length] == '\0');
}

/**
 * is_blank() - Whether a character parts two words.
 * @character: the character
 *
 * Return: TRUE for a space and a tab.
 */
static BOOL is_blank(char character)
{
    return (BOOL)(character == ' ' || character == '\t');
}

/**
 * take_word() - Take the next word of a line: up to a blank, or between double quotes after a '='.
 * @line: the line
 * @length: its length
 * @at: where to look from; moved behind the word
 * @word: room for WORD_MAX characters; the quotes are left out
 *
 * Return: the word's length; 0 at the line's end, and for a word that does not fit.
 */
static ULONG take_word(const char *line, ULONG length, ULONG *at, char *word)
{
    ULONG count = 0;
    BOOL quoted = FALSE;

    while (*at < length && is_blank(line[*at]))
    {
        (*at)++;
    }
    while (*at < length && (quoted || !is_blank(line[*at])))
    {
        char character = line[(*at)++];

        if (character == '"')
        {
            quoted = (BOOL)!quoted;
        }
        else if (count < WORD_MAX)
        {
            word[count++] = character;
        }
    }
    word[count < WORD_MAX ? count : 0] = '\0';

    return count < WORD_MAX ? count : 0;
}

/**
 * take_command() - Take a KEY=command word into a player.
 * @entry: the player
 * @word: the word
 * @length: its length
 *
 * Return: FALSE when the word is no known key with a command that fits.
 */
static BOOL take_command(struct PlayersEntry *entry, const char *word, ULONG length)
{
    ULONG equals = 0;

    while (equals < length && word[equals] != '=')
    {
        equals++;
    }
    for (ULONG command = 0; command < PLAYERS_COMMANDS && equals < length; command++)
    {
        if (same_word(word, equals, keys[command]) && length - equals - 1u < PLAYERS_COMMAND)
        {
            memcpy(entry->commands[command], word + equals + 1u, length - equals);
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * take_line() - Read one line into a player.
 * @entry: the player, cleared
 * @line: the line, without its end
 * @length: its length
 *
 * Return: TRUE for a player; FALSE for a comment, an empty line and a line that does not read.
 */
static BOOL take_line(struct PlayersEntry *entry, const char *line, ULONG length)
{
    char word[WORD_MAX];
    ULONG at = 0;
    ULONG size = take_word(line, length, &at, word);

    if (size == 0 || size >= PLAYERS_NAME || word[0] == ';')
    {
        return FALSE;
    }
    memcpy(entry->name, word, size + 1u);
    size = take_word(line, length, &at, word);
    if (size == 0 || size >= PLAYERS_PORT)
    {
        return FALSE;
    }
    memcpy(entry->port, word, size + 1u);
    while (at < length)
    {
        size = take_word(line, length, &at, word);
        if (size != 0 && !take_command(entry, word, size))
        {
            return FALSE;
        }
    }

    return TRUE;
}

/**
 * players_parse() - Read the players of a file's text; they take the place of the ones known.
 * @players: where they go
 * @text: the text
 * @length: its length
 *
 * Return: how many players were read.
 */
ULONG players_parse(struct Players *players, const char *text, ULONG length)
{
    ULONG start = 0;

    memset(players, 0, sizeof(*players));
    while (start < length && players->count < PLAYERS_MAX)
    {
        ULONG end = start;

        while (end < length && text[end] != '\n' && text[end] != '\r')
        {
            end++;
        }

        struct PlayersEntry *entry = &players->entries[players->count];

        if (take_line(entry, text + start, end - start))
        {
            players->count++;
        }
        else
        {
            memset(entry, 0, sizeof(*entry));
        }
        start = end + 1u;
    }

    return players->count;
}

/**
 * append() - Add a text to a text being written, and count it even when it does not fit.
 * @text: the text being written
 * @size: the room there
 * @length: its length so far, as if everything fitted
 * @more: what to add
 *
 * Return: the length after it.
 */
static ULONG append(char *text, ULONG size, ULONG length, const char *more)
{
    ULONG added = (ULONG)strlen(more);

    if (length + added < size)
    {
        memcpy(text + length, more, added + 1u);
    }

    return length + added;
}

/**
 * players_write() - Write the players as the text of their file.
 * @players: the players
 * @text: where the text goes, NUL-terminated
 * @size: the room there
 *
 * Return: the text's length, 0 when it does not fit.
 */
ULONG players_write(const struct Players *players, char *text, ULONG size)
{
    ULONG length = append(text, size, 0, header);

    for (ULONG index = 0; index < players->count; index++)
    {
        const struct PlayersEntry *entry = &players->entries[index];

        length = append(text, size, length, entry->name);
        length = append(text, size, length, " ");
        length = append(text, size, length, entry->port);
        for (ULONG command = 0; command < PLAYERS_COMMANDS; command++)
        {
            BOOL blanks = (BOOL)(strchr(entry->commands[command], ' ') != NULL);

            if (entry->commands[command][0] == '\0')
            {
                continue;
            }
            length = append(text, size, length, " ");
            length = append(text, size, length, keys[command]);
            length = append(text, size, length, blanks ? "=\"" : "=");
            length = append(text, size, length, entry->commands[command]);
            length = append(text, size, length, blanks ? "\"" : "");
        }
        length = append(text, size, length, "\n");
    }

    return length < size ? length : 0;
}

/**
 * players_find() - Find a player by its name, capitals and small letters alike.
 * @players: the players
 * @name: the name
 *
 * Return: its number, PLAYERS_NONE when there is none.
 */
UBYTE players_find(const struct Players *players, const char *name)
{
    for (ULONG index = 0; index < players->count; index++)
    {
        if (same_word(name, (ULONG)strlen(name), players->entries[index].name))
        {
            return (UBYTE)index;
        }
    }

    return PLAYERS_NONE;
}

/**
 * players_command() - What a button asks of a player.
 * @operation: the button's AV/C operation
 *
 * Return: an enum PlayersCommand, PLAYERS_COMMANDS for a button that asks nothing.
 */
UBYTE players_command(UBYTE operation)
{
    switch (operation)
    {
    case PLAYERS_OPERATION_PLAY:
        return PLAYERS_PLAY;
    case PLAYERS_OPERATION_PAUSE:
        return PLAYERS_PAUSE;
    case PLAYERS_OPERATION_STOP:
        return PLAYERS_STOP;
    case PLAYERS_OPERATION_FORWARD:
        return PLAYERS_NEXT;
    case PLAYERS_OPERATION_BACKWARD:
        return PLAYERS_PREVIOUS;
    default:
        return PLAYERS_COMMANDS;
    }
}

/**
 * players_action() - The command a player has for something asked of it.
 * @entry: the player
 * @command: an enum PlayersCommand
 *
 * Return: the command, NULL when the player has none for that.
 */
const char *players_action(const struct PlayersEntry *entry, UBYTE command)
{
    if (command >= PLAYERS_COMMANDS || entry->commands[command][0] == '\0')
    {
        return NULL;
    }

    return entry->commands[command];
}

/**
 * players_text() - The command a player is sent for a button of the speaker.
 * @entry: the player
 * @operation: the button's AV/C operation
 *
 * Play and pause are the TOGGLE command of a player that has one (players.h says why).
 *
 * Return: the command, NULL when the button asks nothing of this player.
 */
const char *players_text(const struct PlayersEntry *entry, UBYTE operation)
{
    UBYTE command = players_command(operation);
    BOOL either = (BOOL)(command == PLAYERS_PLAY || command == PLAYERS_PAUSE);

    if (either && players_action(entry, PLAYERS_TOGGLE) != NULL)
    {
        return players_action(entry, PLAYERS_TOGGLE);
    }

    return players_action(entry, command);
}
