/* SPDX-License-Identifier: MPL-2.0 */
/*
 * icon.h - HaraldAudioCX's icon as the place of its settings (icon.c):
 * the player chosen and the players known are tool types.
 */

#ifndef HARALD_AUDIOCX_ICON_H
#define HARALD_AUDIOCX_ICON_H

#include <dos/dos.h>
#include <exec/types.h>

#include "audiocx/players.h"

#define ICON_NAME 108u /* a file's name, with its NUL */

/* Where the program's icon is. */
struct IconPlace
{
    BPTR lock;            /* the drawer of the icon; 0 when the program has none */
    char name[ICON_NAME]; /* the icon's name there, without ".info" */
};

void icon_find(struct IconPlace *place, int argc, char **argv);
void icon_done(struct IconPlace *place);
void icon_players(struct Players *players, const char *const *arguments);
BOOL icon_save(const struct IconPlace *place, const char *player, const struct Players *players);

#endif /* HARALD_AUDIOCX_ICON_H */
