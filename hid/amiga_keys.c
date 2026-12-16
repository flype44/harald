/* SPDX-License-Identifier: MPL-2.0 */
/*
 * amiga_keys.c - HID key usages as Amiga raw key codes: two tables.
 *
 * The usages are those of the HID Usage Tables 1.5 (Keyboard/Keypad page,
 * section 10; Consumer page, section 15); the raw codes those of the
 * Amiga keyboard and of AmigaOS 3.2's libraries/keymap.h. A usage that is
 * in neither table has no Amiga key: Scroll Lock, the Application key
 * (its raw code is reserved), F13 to F24, the keys of Japanese and Korean
 * keyboards, and every consumer key that is no media key (the volume
 * keys among them).
 */

#include "hid/amiga_keys.h"

/* One key. */
struct AmigaKey
{
    UBYTE usage;     /* its usage ID on the Keyboard/Keypad page */
    UBYTE code;      /* its Amiga raw key code */
    UWORD qualifier; /* the enum AmigaQualifier bit that goes with it, 0 for none */
};

/* One consumer key. */
struct AmigaConsumerKey
{
    UWORD usage; /* its usage ID on the Consumer page */
    UBYTE code;  /* its Amiga raw key code */
};

/* The keys: usage ID, raw key code, qualifier. */
static const struct AmigaKey keys[] = {
    {0x04, 0x20, 0}, /* A */
    {0x05, 0x35, 0}, /* B */
    {0x06, 0x33, 0}, /* C */
    {0x07, 0x22, 0}, /* D */
    {0x08, 0x12, 0}, /* E */
    {0x09, 0x23, 0}, /* F */
    {0x0A, 0x24, 0}, /* G */
    {0x0B, 0x25, 0}, /* H */
    {0x0C, 0x17, 0}, /* I */
    {0x0D, 0x26, 0}, /* J */
    {0x0E, 0x27, 0}, /* K */
    {0x0F, 0x28, 0}, /* L */
    {0x10, 0x37, 0}, /* M */
    {0x11, 0x36, 0}, /* N */
    {0x12, 0x18, 0}, /* O */
    {0x13, 0x19, 0}, /* P */
    {0x14, 0x10, 0}, /* Q */
    {0x15, 0x13, 0}, /* R */
    {0x16, 0x21, 0}, /* S */
    {0x17, 0x14, 0}, /* T */
    {0x18, 0x16, 0}, /* U */
    {0x19, 0x34, 0}, /* V */
    {0x1A, 0x11, 0}, /* W */
    {0x1B, 0x32, 0}, /* X */
    {0x1C, 0x15, 0}, /* Y */
    {0x1D, 0x31, 0}, /* Z */
    {0x1E, 0x01, 0}, /* 1 */
    {0x1F, 0x02, 0}, /* 2 */
    {0x20, 0x03, 0}, /* 3 */
    {0x21, 0x04, 0}, /* 4 */
    {0x22, 0x05, 0}, /* 5 */
    {0x23, 0x06, 0}, /* 6 */
    {0x24, 0x07, 0}, /* 7 */
    {0x25, 0x08, 0}, /* 8 */
    {0x26, 0x09, 0}, /* 9 */
    {0x27, 0x0A, 0}, /* 0 */
    {0x28, 0x44, 0}, /* Return */
    {0x29, 0x45, 0}, /* Escape */
    {0x2A, 0x41, 0}, /* Backspace */
    {0x2B, 0x42, 0}, /* Tab */
    {0x2C, 0x40, 0}, /* Space */
    {0x2D, 0x0B, 0}, /* - and _ */
    {0x2E, 0x0C, 0}, /* = and + */
    {0x2F, 0x1A, 0}, /* [ and { */
    {0x30, 0x1B, 0}, /* ] and } */
    {0x31, 0x0D, 0}, /* \ and | */
    {0x32, 0x2B, 0}, /* Non-US # and ~: the key left of Return on international keyboards */
    {0x33, 0x29, 0}, /* ; and : */
    {0x34, 0x2A, 0}, /* ' and " */
    {0x35, 0x00, 0}, /* ` and ~ */
    {0x36, 0x38, 0}, /* , and < */
    {0x37, 0x39, 0}, /* . and > */
    {0x38, 0x3A, 0}, /* / and ? */
    {0x39, 0x62, AMIGA_QUALIFIER_CAPSLOCK}, /* Caps Lock */
    {0x3A, 0x50, 0}, /* F1 */
    {0x3B, 0x51, 0}, /* F2 */
    {0x3C, 0x52, 0}, /* F3 */
    {0x3D, 0x53, 0}, /* F4 */
    {0x3E, 0x54, 0}, /* F5 */
    {0x3F, 0x55, 0}, /* F6 */
    {0x40, 0x56, 0}, /* F7 */
    {0x41, 0x57, 0}, /* F8 */
    {0x42, 0x58, 0}, /* F9 */
    {0x43, 0x59, 0}, /* F10 */
    {0x44, 0x4B, 0}, /* F11 */
    {0x45, 0x6F, 0}, /* F12 */
    {0x46, 0x6D, 0}, /* Print Screen */
    {0x48, 0x6E, 0}, /* Pause: Break */
    {0x49, 0x47, 0}, /* Insert */
    {0x4A, 0x70, 0}, /* Home */
    {0x4B, 0x48, 0}, /* Page Up */
    {0x4C, 0x46, 0}, /* Delete */
    {0x4D, 0x71, 0}, /* End */
    {0x4E, 0x49, 0}, /* Page Down */
    {0x4F, 0x4E, 0}, /* Right Arrow */
    {0x50, 0x4F, 0}, /* Left Arrow */
    {0x51, 0x4D, 0}, /* Down Arrow */
    {0x52, 0x4C, 0}, /* Up Arrow */
    {0x53, 0x5A, AMIGA_QUALIFIER_NUMERICPAD}, /* Num Lock: the key in its place on the Amiga keypad, ( */
    {0x54, 0x5C, AMIGA_QUALIFIER_NUMERICPAD}, /* Keypad / */
    {0x55, 0x5D, AMIGA_QUALIFIER_NUMERICPAD}, /* Keypad * */
    {0x56, 0x4A, AMIGA_QUALIFIER_NUMERICPAD}, /* Keypad - */
    {0x57, 0x5E, AMIGA_QUALIFIER_NUMERICPAD}, /* Keypad + */
    {0x58, 0x43, AMIGA_QUALIFIER_NUMERICPAD}, /* Keypad Enter */
    {0x59, 0x1D, AMIGA_QUALIFIER_NUMERICPAD}, /* Keypad 1 */
    {0x5A, 0x1E, AMIGA_QUALIFIER_NUMERICPAD}, /* Keypad 2 */
    {0x5B, 0x1F, AMIGA_QUALIFIER_NUMERICPAD}, /* Keypad 3 */
    {0x5C, 0x2D, AMIGA_QUALIFIER_NUMERICPAD}, /* Keypad 4 */
    {0x5D, 0x2E, AMIGA_QUALIFIER_NUMERICPAD}, /* Keypad 5 */
    {0x5E, 0x2F, AMIGA_QUALIFIER_NUMERICPAD}, /* Keypad 6 */
    {0x5F, 0x3D, AMIGA_QUALIFIER_NUMERICPAD}, /* Keypad 7 */
    {0x60, 0x3E, AMIGA_QUALIFIER_NUMERICPAD}, /* Keypad 8 */
    {0x61, 0x3F, AMIGA_QUALIFIER_NUMERICPAD}, /* Keypad 9 */
    {0x62, 0x0F, AMIGA_QUALIFIER_NUMERICPAD}, /* Keypad 0 */
    {0x63, 0x3C, AMIGA_QUALIFIER_NUMERICPAD}, /* Keypad . */
    {0x64, 0x30, 0}, /* Non-US \ and |: the key right of left Shift on international keyboards */
    {0x75, 0x5F, 0}, /* Help */
    {0xB6, 0x5A, AMIGA_QUALIFIER_NUMERICPAD}, /* Keypad ( */
    {0xB7, 0x5B, AMIGA_QUALIFIER_NUMERICPAD}, /* Keypad ) */
    {0xE0, 0x63, AMIGA_QUALIFIER_CONTROL}, /* Left Control */
    {0xE1, 0x60, AMIGA_QUALIFIER_LSHIFT}, /* Left Shift */
    {0xE2, 0x64, AMIGA_QUALIFIER_LALT}, /* Left Alt */
    {0xE3, 0x66, AMIGA_QUALIFIER_LCOMMAND}, /* Left GUI: left Amiga */
    {0xE4, 0x63, AMIGA_QUALIFIER_CONTROL}, /* Right Control: the Amiga has one Control key */
    {0xE5, 0x61, AMIGA_QUALIFIER_RSHIFT}, /* Right Shift */
    {0xE6, 0x65, AMIGA_QUALIFIER_RALT}, /* Right Alt */
    {0xE7, 0x67, AMIGA_QUALIFIER_RCOMMAND}, /* Right GUI: right Amiga */
};

/* The consumer keys: usage ID, raw key code (the media keys of libraries/keymap.h). */
static const struct AmigaConsumerKey consumerKeys[] = {
    {0x00B0, 0x73}, /* Play: RAWKEY_MEDIA_PLAY_PAUSE */
    {0x00B1, 0x73}, /* Pause: RAWKEY_MEDIA_PLAY_PAUSE */
    {0x00B5, 0x75}, /* Scan Next Track: RAWKEY_MEDIA_NEXT_TRACK */
    {0x00B6, 0x74}, /* Scan Previous Track: RAWKEY_MEDIA_PREV_TRACK */
    {0x00B7, 0x72}, /* Stop: RAWKEY_MEDIA_STOP */
    {0x00B9, 0x76}, /* Random Play: RAWKEY_MEDIA_SHUFFLE */
    {0x00BC, 0x77}, /* Repeat: RAWKEY_MEDIA_REPEAT */
    {0x00CD, 0x73}, /* Play/Pause: RAWKEY_MEDIA_PLAY_PAUSE */
};

/**
 * amiga_key_find() - Find a key in the table.
 * @usage: its usage ID on the Keyboard/Keypad page
 *
 * Return: its row, NULL for a key without an Amiga raw key code.
 */
static const struct AmigaKey *amiga_key_find(UWORD usage)
{
    for (ULONG index = 0; index < sizeof(keys) / sizeof(keys[0]); index++)
    {
        if (keys[index].usage == usage)
        {
            return &keys[index];
        }
    }

    return NULL;
}

/**
 * amiga_key_code() - The Amiga raw key code of a key.
 * @usage: the key's usage ID on the Keyboard/Keypad page
 *
 * Return: the key-down code (the key-up code has IECODE_UP_PREFIX set); AMIGA_KEY_NONE for a key without one.
 */
UBYTE amiga_key_code(UWORD usage)
{
    const struct AmigaKey *key = amiga_key_find(usage);

    return key != NULL ? key->code : AMIGA_KEY_NONE;
}

/**
 * amiga_key_qualifier() - The qualifier bit that goes with a key.
 * @usage: the key's usage ID on the Keyboard/Keypad page
 *
 * A bit of AMIGA_QUALIFIER_HELD is set in every event for as long as the
 * key is down. Caps Lock is among them as the Amiga keyboard has it: that
 * keyboard holds the key down while the lock is on, so the caller turns
 * each press into a key-down or a key-up in turn. AMIGA_QUALIFIER_NUMERICPAD
 * goes into the events of the keypad key itself only.
 *
 * Return: an enum AmigaQualifier bit, 0 for a key with none.
 */
UWORD amiga_key_qualifier(UWORD usage)
{
    const struct AmigaKey *key = amiga_key_find(usage);

    return key != NULL ? key->qualifier : 0;
}

/**
 * amiga_consumer_code() - The Amiga raw key code of a consumer key.
 * @usage: the key's usage ID on the Consumer page
 *
 * Return: the key-down code; AMIGA_KEY_NONE for a key without one.
 */
UBYTE amiga_consumer_code(UWORD usage)
{
    for (ULONG index = 0; index < sizeof(consumerKeys) / sizeof(consumerKeys[0]); index++)
    {
        if (consumerKeys[index].usage == usage)
        {
            return consumerKeys[index].code;
        }
    }

    return AMIGA_KEY_NONE;
}
