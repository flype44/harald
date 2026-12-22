/* SPDX-License-Identifier: MPL-2.0 */
/*
 * players.h - the programs that play: what HaraldAudioCX sends each when
 * a button of the speaker is pressed. Portable.
 *
 * A player is a program with an ARexx port. The players are listed as a
 * text, one a line; HaraldAudioCX keeps each line as a tool type APP= of
 * its icon (audiocx/icon.h):
 *
 *     ; a comment
 *     <name> <port> [PLAY=<command>] [PAUSE=<command>] [STOP=<command>]
 *                   [NEXT=<command>] [PREVIOUS=<command>]
 *                   [TOGGLE=<command>] [MUTE=<command>]
 *
 * TOGGLE pauses a player that plays and goes on with one that is paused;
 * MUTE silences it or ends the silence. HaraldAudioCX's own buttons send
 * them.
 *
 * A command with blanks goes in double quotes. A button whose command is
 * left out does nothing with that player. Without any line the players of
 * players_defaults() are known, and players_write() gives the text for
 * them, so that the user has something to change.
 *
 * Decided here:
 *
 * - The speaker's buttons arrive as AV/C operations (AVRCP 1.6.2, 24.2):
 *   play, stop, pause, forward and backward have a command; the volume
 *   keys are the audio service's and the others have none.
 * - A speaker with one play/pause button keeps count itself and sends play
 *   and pause in turn. It loses count when the player was paused some other
 *   way, and its next press would ask for what already is. So for a player
 *   with a TOGGLE command, play and pause both send that command: a press
 *   always does something. A player without one gets PLAY and PAUSE as they
 *   come, which is what a device with a button for each needs.
 * - A line that does not read (no port, a word that is no KEY=command) is
 *   left out, and the lines after it are still read. At most PLAYERS_MAX
 *   players are kept.
 */

#ifndef HARALD_AUDIOCX_PLAYERS_H
#define HARALD_AUDIOCX_PLAYERS_H

#include <exec/types.h>

#define PLAYERS_MAX 8u       /* players known at once */
#define PLAYERS_NAME 24u     /* a player's name, with its NUL */
#define PLAYERS_PORT 32u     /* its port's name, with its NUL */
#define PLAYERS_COMMAND 48u  /* a command, with its NUL */
#define PLAYERS_NONE 0xFFu   /* players_find(): no such player */

/* What a button asks of a player. */
enum PlayersCommand : UBYTE
{
    PLAYERS_PLAY,     /* play, or go on after a pause */
    PLAYERS_PAUSE,    /* pause */
    PLAYERS_STOP,     /* stop */
    PLAYERS_NEXT,     /* the next piece */
    PLAYERS_PREVIOUS, /* the piece before */
    PLAYERS_TOGGLE,   /* pause, or go on after a pause, whichever applies */
    PLAYERS_MUTE,     /* silence, or end the silence */
    PLAYERS_COMMANDS, /* how many; also: no command */
};

/* The AV/C operations that have a command (AVRCP 1.6.2, 24.2). */
enum PlayersOperation : UBYTE
{
    PLAYERS_OPERATION_PLAY = 0x44,     /* play */
    PLAYERS_OPERATION_STOP = 0x45,     /* stop */
    PLAYERS_OPERATION_PAUSE = 0x46,    /* pause */
    PLAYERS_OPERATION_FORWARD = 0x4B,  /* forward: the next piece */
    PLAYERS_OPERATION_BACKWARD = 0x4C, /* backward: the piece before */
};

/* One player. */
struct PlayersEntry
{
    char name[PLAYERS_NAME];                           /* what the user calls it */
    char port[PLAYERS_PORT];                           /* its ARexx port */
    char commands[PLAYERS_COMMANDS][PLAYERS_COMMAND];  /* by enum PlayersCommand; "" for none */
};

/* The players known. */
struct Players
{
    ULONG               count;                /* how many */
    struct PlayersEntry entries[PLAYERS_MAX]; /* the players */
};

void players_defaults(struct Players *players);
ULONG players_parse(struct Players *players, const char *text, ULONG length);
ULONG players_write(const struct Players *players, char *text, ULONG size);
UBYTE players_find(const struct Players *players, const char *name);
UBYTE players_command(UBYTE operation);
const char *players_action(const struct PlayersEntry *entry, UBYTE command);
const char *players_text(const struct PlayersEntry *entry, UBYTE operation);

#endif /* HARALD_AUDIOCX_PLAYERS_H */
