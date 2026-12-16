# SPDX-License-Identifier: MPL-2.0
"""HID key usages as Amiga raw key codes (hid/amiga_keys.c). What a key must map to is built here from the two
documents themselves: the usage IDs of the HID Usage Tables 1.5 (section 10, Keyboard/Keypad page; section 15,
Consumer page), and the Amiga keyboard's raw codes row by row with the codes AmigaOS 3.2 names in
libraries/keymap.h for the keys that keyboard lacks."""
import pytest

pytestmark = pytest.mark.logic

NONE = 0xFF                     # AMIGA_KEY_NONE
# devices/inputevent.h: IEQUALIFIER_*.
LSHIFT, RSHIFT, CAPSLOCK, CONTROL, LALT, RALT, LCOMMAND, RCOMMAND, NUMERICPAD = (1 << bit for bit in range(9))

# HID usage IDs of the keys that print something, by what a US keyboard prints on them.
HID_PRINTING = {**{letter: 0x04 + index for index, letter in enumerate("abcdefghijklmnopqrstuvwxyz")},
                **{digit: 0x1E + index for index, digit in enumerate("1234567890")},
                "-": 0x2D, "=": 0x2E, "[": 0x2F, "]": 0x30, "\\": 0x31, ";": 0x33, "'": 0x34, "`": 0x35, ",": 0x36,
                ".": 0x37, "/": 0x38}
# The Amiga keyboard's rows of printing keys: the raw code of the first key of each, and its keys in order.
AMIGA_ROWS = {0x00: "`1234567890-=\\", 0x10: "qwertyuiop[]", 0x20: "asdfghjkl;'", 0x31: "zxcvbnm,./"}

# The other keys: HID usage ID -> (Amiga raw code, qualifier), named as the two documents name them.
OTHERS = {
    0x28: (0x44, 0),            # Return -> RAWKEY_RETURN
    0x29: (0x45, 0),            # Escape -> RAWKEY_ESC
    0x2A: (0x41, 0),            # Backspace -> RAWKEY_BACKSPACE
    0x2B: (0x42, 0),            # Tab -> RAWKEY_TAB
    0x2C: (0x40, 0),            # Space -> RAWKEY_SPACE
    0x32: (0x2B, 0),            # Non-US # -> the international key left of Return
    0x39: (0x62, CAPSLOCK),     # Caps Lock -> RAWKEY_CAPSLOCK
    **{0x3A + index: (0x50 + index, 0) for index in range(10)},     # F1-F10 -> RAWKEY_F1...
    0x44: (0x4B, 0),            # F11 -> RAWKEY_F11
    0x45: (0x6F, 0),            # F12 -> RAWKEY_F12
    0x46: (0x6D, 0),            # Print Screen -> RAWKEY_PRINTSCR
    0x48: (0x6E, 0),            # Pause -> RAWKEY_BREAK
    0x49: (0x47, 0),            # Insert -> RAWKEY_INSERT
    0x4A: (0x70, 0),            # Home -> RAWKEY_HOME
    0x4B: (0x48, 0),            # Page Up -> RAWKEY_PAGEUP
    0x4C: (0x46, 0),            # Delete Forward -> RAWKEY_DEL
    0x4D: (0x71, 0),            # End -> RAWKEY_END
    0x4E: (0x49, 0),            # Page Down -> RAWKEY_PAGEDOWN
    0x4F: (0x4E, 0),            # Right Arrow -> RAWKEY_CRSRRIGHT
    0x50: (0x4F, 0),            # Left Arrow -> RAWKEY_CRSRLEFT
    0x51: (0x4D, 0),            # Down Arrow -> RAWKEY_CRSRDOWN
    0x52: (0x4C, 0),            # Up Arrow -> RAWKEY_CRSRUP
    0x53: (0x5A, NUMERICPAD),   # Num Lock -> the keypad's ( , which is in its place
    0x54: (0x5C, NUMERICPAD),   # Keypad /
    0x55: (0x5D, NUMERICPAD),   # Keypad *
    0x56: (0x4A, NUMERICPAD),   # Keypad -
    0x57: (0x5E, NUMERICPAD),   # Keypad +
    0x58: (0x43, NUMERICPAD),   # Keypad Enter -> RAWKEY_ENTER
    0x59: (0x1D, NUMERICPAD), 0x5A: (0x1E, NUMERICPAD), 0x5B: (0x1F, NUMERICPAD),   # Keypad 1 2 3
    0x5C: (0x2D, NUMERICPAD), 0x5D: (0x2E, NUMERICPAD), 0x5E: (0x2F, NUMERICPAD),   # Keypad 4 5 6
    0x5F: (0x3D, NUMERICPAD), 0x60: (0x3E, NUMERICPAD), 0x61: (0x3F, NUMERICPAD),   # Keypad 7 8 9
    0x62: (0x0F, NUMERICPAD),   # Keypad 0
    0x63: (0x3C, NUMERICPAD),   # Keypad .
    0x64: (0x30, 0),            # Non-US \ -> the international key right of left Shift
    0x75: (0x5F, 0),            # Help -> RAWKEY_HELP
    0xB6: (0x5A, NUMERICPAD),   # Keypad (
    0xB7: (0x5B, NUMERICPAD),   # Keypad )
    0xE0: (0x63, CONTROL),      # Left Control -> RAWKEY_LCTRL
    0xE1: (0x60, LSHIFT),       # Left Shift -> RAWKEY_LSHIFT
    0xE2: (0x64, LALT),         # Left Alt -> RAWKEY_LALT
    0xE3: (0x66, LCOMMAND),     # Left GUI -> RAWKEY_LCOMMAND, left Amiga
    0xE4: (0x63, CONTROL),      # Right Control: the Amiga has one Control key
    0xE5: (0x61, RSHIFT),       # Right Shift -> RAWKEY_RSHIFT
    0xE6: (0x65, RALT),         # Right Alt -> RAWKEY_RALT
    0xE7: (0x67, RCOMMAND),     # Right GUI -> RAWKEY_RCOMMAND, right Amiga
}

# Consumer page usage ID -> the media keys' raw codes (libraries/keymap.h, RAWKEY_MEDIA_*).
MEDIA = {0xB0: 0x73, 0xB1: 0x73, 0xCD: 0x73, 0xB7: 0x72, 0xB6: 0x74, 0xB5: 0x75, 0xB9: 0x76, 0xBC: 0x77}


def expected() -> dict[int, tuple[int, int]]:
    """Every key with an Amiga raw code: usage ID -> (raw code, qualifier)."""
    table = dict(OTHERS)
    for first, row in AMIGA_ROWS.items():
        table.update({HID_PRINTING[key]: (first + index, 0) for index, key in enumerate(row)})
    return table


def looked_up(hid, usages) -> dict[int, tuple[int, int]]:
    """amiga_key_code() and amiga_key_qualifier() of each of @usages."""
    steps = hid(*(f"key={usage}" for usage in usages))
    return {usage: (int(step["key.code"]), int(step["key.qualifier"])) for usage, step in zip(usages, steps)}


@pytest.mark.covers("amiga_key_code", "amiga_key_qualifier")
def test_every_usage_of_the_keyboard_page_maps_to_its_amiga_key_or_to_none(hid):
    table = expected()
    found = looked_up(hid, range(0x100))
    assert {usage: key for usage, key in found.items() if key != (NONE, 0)} == table
    assert len(table) == len(OTHERS) + sum(len(row) for row in AMIGA_ROWS.values())


@pytest.mark.covers("amiga_key_code")
def test_the_letters_and_signs_sit_where_the_amiga_keyboard_has_them(hid):
    found = looked_up(hid, [HID_PRINTING[key] for key in "qay1`\\/"])
    assert [code for code, _ in found.values()] == [0x10, 0x20, 0x15, 0x01, 0x00, 0x0D, 0x3A]


@pytest.mark.parametrize("usage", [0x00, 0x01, 0x02, 0x03, 0x47, 0x65, 0x66, 0x67, 0x68, 0x73, 0x74, 0x76, 0x87,
                                   0x90, 0xA4, 0xDD, 0xE8, 0xFF, 0x100, 0x104, 0x1E0, 0xFFFF])
@pytest.mark.covers("amiga_key_code", "amiga_key_qualifier")
def test_a_key_the_amiga_does_not_have_has_no_code_and_no_qualifier(hid, usage):
    assert looked_up(hid, [usage])[usage] == (NONE, 0)


@pytest.mark.covers("amiga_key_qualifier")
def test_the_gui_keys_are_the_amiga_keys_and_both_control_keys_the_one_control(hid):
    found = looked_up(hid, [0xE3, 0xE7, 0xE0, 0xE4])
    assert found[0xE3] == (0x66, LCOMMAND) and found[0xE7] == (0x67, RCOMMAND)
    assert found[0xE0] == found[0xE4] == (0x63, CONTROL)


@pytest.mark.covers("amiga_key_code")
def test_no_two_keys_share_a_code_but_the_control_keys_and_the_key_in_num_locks_place(hid):
    codes: dict[int, list[int]] = {}
    for usage, (code, _) in looked_up(hid, range(0x100)).items():
        if code != NONE:
            codes.setdefault(code, []).append(usage)
    assert {code: usages for code, usages in codes.items() if len(usages) > 1} == {0x63: [0xE0, 0xE4],
                                                                                    0x5A: [0x53, 0xB6]}
    assert all(code <= 0x77 for code in codes)          # IECODE_KEY_CODE_LAST


@pytest.mark.covers("amiga_consumer_code")
def test_the_transport_keys_of_the_consumer_page_are_the_media_keys_and_nothing_else_has_a_code(hid):
    usages = list(range(0x100)) + [0x0183, 0x018A, 0x0192, 0x0221, 0x0223, 0x0238, 0x02B0, 0x10B0, 0xFFFF]
    steps = hid(*(f"consumer_key={usage}" for usage in usages))
    found = {usage: int(step["consumer_key.code"]) for usage, step in zip(usages, steps)}
    assert {usage: code for usage, code in found.items() if code != NONE} == MEDIA
