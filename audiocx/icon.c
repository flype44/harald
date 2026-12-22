/* SPDX-License-Identifier: MPL-2.0 */
/*
 * icon.c - HaraldAudioCX's settings are its icon's tool types: what a
 * commodity's user looks at and changes with the Workbench's Information.
 * Nothing is kept in a file of the program's own.
 *
 * Decided here:
 *
 * - The players are tool types APP=<line>, one a player, the line as
 *   audiocx/players.h reads it:
 *
 *       APP=LumiAMP LUMIAMP PLAY=RESUME PAUSE=PAUSE NEXT=NEXT ...
 *
 *   Without any, the players known without one are used
 *   (players_defaults()).
 * - Saving the settings writes the player chosen as PLAYER=<name>, and no
 *   PLAYER at all for "Auto". Every other tool type stays as it is and
 *   where it is, the disabled ones in parentheses too. An icon without an
 *   APP tool type gets the players known, so that the user finds
 *   something to change.
 * - The icon is the one the Workbench started the program from. Started
 *   from a Shell it is the program's own, in its drawer, if it has one.
 *   Without an icon there is nothing to save to, and icon_save() says so.
 */

#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/icon.h>
#include <workbench/startup.h>
#include <workbench/workbench.h>

#include <string.h>

#include "audiocx/icon.h"

#define KEY_PLAYER "PLAYER="   /* the tool type of the player chosen */
#define KEY_APP "APP="         /* the tool type of a player known */
#define TOOLTYPES_MAX 64u      /* tool types an icon is written with */
#define TEXT_MAX 2048u         /* room for the players as text, and for the tool types made */
#define COMMENT ';'            /* what a comment line of the players' text begins with */

/**
 * same_key() - Whether a tool type has a key, capitals and small letters alike.
 * @tooltype: the tool type
 * @key: the key with its '=', in capitals
 *
 * Return: TRUE when it begins with the key.
 */
static BOOL same_key(const char *tooltype, const char *key)
{
    for (ULONG index = 0; key[index] != '\0'; index++)
    {
        char letter = tooltype[index];

        if (letter >= 'a' && letter <= 'z')
        {
            letter = (char)(letter - 'a' + 'A');
        }
        if (letter != key[index])
        {
            return FALSE;
        }
    }

    return TRUE;
}

/**
 * icon_find() - Find the program's icon: the one it was started from, else its own.
 * @place: where it is; without one its lock is 0
 * @argc: main()'s: 0 when the Workbench started the program
 * @argv: main()'s: then the Workbench's message
 */
void icon_find(struct IconPlace *place, int argc, char **argv)
{
    memset(place, 0, sizeof(*place));
    if (argc == 0)
    {
        const struct WBStartup *startup = (const struct WBStartup *)argv;

        place->lock = DupLock(startup->sm_ArgList[0].wa_Lock);
        strncpy(place->name, (const char *)startup->sm_ArgList[0].wa_Name, ICON_NAME - 1u);
        return;
    }
    if (GetProgramName((STRPTR)place->name, ICON_NAME))
    {
        const char *file = (const char *)FilePart((STRPTR)place->name);

        memmove(place->name, file, strlen(file) + 1u);
        place->lock = Lock((STRPTR) "PROGDIR:", SHARED_LOCK);
    }
}

/**
 * icon_done() - Give back what icon_find() took.
 * @place: the place
 */
void icon_done(struct IconPlace *place)
{
    if (place->lock != 0)
    {
        UnLock(place->lock);
        place->lock = 0;
    }
}

/**
 * icon_players() - Read the players from the program's arguments: every APP=<line>.
 * @players: where they go; the players known without any when there is none that reads
 * @arguments: the tool types, or the command line's words, ending with NULL
 */
void icon_players(struct Players *players, const char *const *arguments)
{
    static char text[TEXT_MAX];
    ULONG length = 0;

    for (ULONG index = 0; arguments != NULL && arguments[index] != NULL; index++)
    {
        const char *line = arguments[index] + sizeof(KEY_APP) - 1u;

        if (same_key(arguments[index], KEY_APP) && length + strlen(line) + 1u < sizeof(text))
        {
            memcpy(text + length, line, strlen(line));
            length += (ULONG)strlen(line);
            text[length++] = '\n';
        }
    }
    if (players_parse(players, text, length) == 0)
    {
        players_defaults(players);
    }
}

/**
 * add_players() - Add the players known to tool types being made, as APP=<line>.
 * @made: the tool types being made
 * @count: how many there are
 * @players: the players
 * @room: where the new tool types' text goes
 * @size: the room there
 *
 * Return: how many there are after it.
 */
static ULONG add_players(const char **made, ULONG count, const struct Players *players, char *room, ULONG size)
{
    static char text[TEXT_MAX];
    ULONG length = players_write(players, text, sizeof(text));
    ULONG used = 0;
    ULONG start = 0;

    for (ULONG index = 0; index < length; index++)
    {
        ULONG line = index - start;

        if (text[index] != '\n')
        {
            continue;
        }
        if (text[start] != COMMENT && count < TOOLTYPES_MAX && used + sizeof(KEY_APP) + line < size)
        {
            made[count++] = room + used;
            memcpy(room + used, KEY_APP, sizeof(KEY_APP) - 1u);
            memcpy(room + used + sizeof(KEY_APP) - 1u, text + start, line);
            room[used + sizeof(KEY_APP) - 1u + line] = '\0';
            used += (ULONG)sizeof(KEY_APP) + line;
        }
        start = index + 1u;
    }

    return count;
}

/**
 * make_tooltypes() - Make an icon's new tool types from its old ones.
 * @made: where they go, TOOLTYPES_MAX + 1 of them, ending with NULL
 * @old: the icon's, ending with NULL; may be NULL
 * @player: the player chosen, NULL for none
 * @players: the players known
 *
 * The old ones stay but PLAYER; the player chosen follows them; the players follow when the icon named
 * none.
 */
static void make_tooltypes(const char **made, const char *const *old, const char *player, const struct Players *players)
{
    static char chosen[sizeof(KEY_PLAYER) + PLAYERS_NAME];
    static char room[TEXT_MAX];
    BOOL named = FALSE;
    ULONG count = 0;

    for (ULONG index = 0; old != NULL && old[index] != NULL && count < TOOLTYPES_MAX - 1u; index++)
    {
        named = (BOOL)(named || same_key(old[index], KEY_APP));
        if (!same_key(old[index], KEY_PLAYER))
        {
            made[count++] = old[index];
        }
    }
    if (player != NULL)
    {
        strcpy(chosen, KEY_PLAYER);
        strncat(chosen, player, PLAYERS_NAME - 1u);
        made[count++] = chosen;
    }
    if (!named)
    {
        count = add_players(made, count, players, room, sizeof(room));
    }
    made[count] = NULL;
}

/**
 * icon_save() - Write the settings to the icon's tool types.
 * @place: where the icon is
 * @player: the player chosen, NULL for "Auto"
 * @players: the players known
 *
 * Return: FALSE when there is no icon or it could not be written.
 */
BOOL icon_save(const struct IconPlace *place, const char *player, const struct Players *players)
{
    static const char *made[TOOLTYPES_MAX + 1u];
    struct DiskObject *icon;
    BPTR before;
    BOOL saved = FALSE;

    if (place->lock == 0)
    {
        return FALSE;
    }
    before = CurrentDir(place->lock);
    icon = GetDiskObject((STRPTR)place->name);
    if (icon != NULL)
    {
        STRPTR *kept = (STRPTR *)icon->do_ToolTypes;

        make_tooltypes(made, (const char *const *)kept, player, players);
        icon->do_ToolTypes = (STRPTR *)made;
        saved = (BOOL)(PutDiskObject((STRPTR)place->name, icon) != 0);
        icon->do_ToolTypes = (APTR)kept;
        FreeDiskObject(icon);
    }
    (void)CurrentDir(before);

    return saved;
}
