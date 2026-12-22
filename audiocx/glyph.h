/* SPDX-License-Identifier: MPL-2.0 */
/*
 * glyph.h - the pictures on HaraldAudioCX's buttons for the player
 * (glyph.c): a small MUI class, made once for the program.
 */

#ifndef HARALD_AUDIOCX_GLYPH_H
#define HARALD_AUDIOCX_GLYPH_H

#include <exec/types.h>
#include <intuition/classusr.h>

/* The pictures. */
enum GlyphKind : UBYTE
{
    GLYPH_PREVIOUS, /* the piece before: a bar and two arrowheads to the left */
    GLYPH_PLAY,     /* play or pause: an arrowhead and two bars */
    GLYPH_NEXT,     /* the next piece: two arrowheads to the right and a bar */
    GLYPH_MUTE,     /* mute: a loudspeaker and a cross */
    GLYPH_KINDS,    /* how many */
};

BOOL glyph_open(void);
void glyph_close(void);
Object *glyph_new(UBYTE kind, const char *help);

#endif /* HARALD_AUDIOCX_GLYPH_H */
