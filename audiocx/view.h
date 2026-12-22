/* SPDX-License-Identifier: MPL-2.0 */
/*
 * view.h - what HaraldAudioCX makes of the figures it shows: a volume and
 * a signal level in percent, and what its lamp says.
 *
 * Portable: no operating-system calls, so the host tests run it
 * (tests/logic/audiocx.c).
 */

#ifndef HARALD_AUDIOCX_VIEW_H
#define HARALD_AUDIOCX_VIEW_H

#include <exec/types.h>

#define VIEW_PERCENT 100u    /* a whole, in percent */
#define VIEW_VOLUME_MAX 127u /* the loudest volume of a sink (audio/link.h) */

/* What the lamp shows: the Lamp class's colours by their meaning. */
enum ViewLamp : UBYTE
{
    VIEW_LAMP_OFF,  /* no device, or not connected */
    VIEW_LAMP_OK,   /* sound goes to the device */
    VIEW_LAMP_BUSY, /* connected, and nothing plays */
    VIEW_LAMPS,     /* how many there are */
};

ULONG view_signal_percent(ULONG level);
ULONG view_volume_percent(ULONG volume);
ULONG view_volume_from_percent(ULONG percent);

#endif /* HARALD_AUDIOCX_VIEW_H */
