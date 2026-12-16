/* SPDX-License-Identifier: MPL-2.0 */
/*
 * amiga_keys.h - HID key usages as Amiga raw key codes.
 *
 * The raw codes are the Amiga keyboard's (0x00 to 0x67) and the ones
 * AmigaOS 3.2 names for keys that keyboard lacks (libraries/keymap.h:
 * F11, F12, Insert, Page Up, Page Down, Home, End, Print Screen, Break,
 * and the media keys of the CDTV and CD32). Left and right GUI are left
 * and right Amiga. The functions are pure: a table, no state.
 */

#ifndef HARALD_HID_AMIGA_KEYS_H
#define HARALD_HID_AMIGA_KEYS_H

#include <exec/types.h>

#define AMIGA_KEY_NONE 0xFFu /* the key has no Amiga raw key code */

/* Qualifier bits of an input event: the values of devices/inputevent.h's IEQUALIFIER_ names. */
enum AmigaQualifier : UWORD
{
    AMIGA_QUALIFIER_LSHIFT = 0x0001,     /* IEQUALIFIER_LSHIFT */
    AMIGA_QUALIFIER_RSHIFT = 0x0002,     /* IEQUALIFIER_RSHIFT */
    AMIGA_QUALIFIER_CAPSLOCK = 0x0004,   /* IEQUALIFIER_CAPSLOCK */
    AMIGA_QUALIFIER_CONTROL = 0x0008,    /* IEQUALIFIER_CONTROL */
    AMIGA_QUALIFIER_LALT = 0x0010,       /* IEQUALIFIER_LALT */
    AMIGA_QUALIFIER_RALT = 0x0020,       /* IEQUALIFIER_RALT */
    AMIGA_QUALIFIER_LCOMMAND = 0x0040,   /* IEQUALIFIER_LCOMMAND */
    AMIGA_QUALIFIER_RCOMMAND = 0x0080,   /* IEQUALIFIER_RCOMMAND */
    AMIGA_QUALIFIER_NUMERICPAD = 0x0100, /* IEQUALIFIER_NUMERICPAD */
};

/* The qualifiers that are set for as long as their key is down; AMIGA_QUALIFIER_NUMERICPAD marks a key's own events. */
#define AMIGA_QUALIFIER_HELD                                                                                   \
    (AMIGA_QUALIFIER_LSHIFT | AMIGA_QUALIFIER_RSHIFT | AMIGA_QUALIFIER_CAPSLOCK | AMIGA_QUALIFIER_CONTROL |    \
     AMIGA_QUALIFIER_LALT | AMIGA_QUALIFIER_RALT | AMIGA_QUALIFIER_LCOMMAND | AMIGA_QUALIFIER_RCOMMAND)

UBYTE amiga_key_code(UWORD usage);
UWORD amiga_key_qualifier(UWORD usage);
UBYTE amiga_consumer_code(UWORD usage);

#endif /* HARALD_HID_AMIGA_KEYS_H */
