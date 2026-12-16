# SPDX-License-Identifier: MPL-2.0
"""The HID host's reading of input reports (hid/input.c): keys, consumer keys, mouse buttons and motion out of
reports laid out by real-shaped descriptors: the USB HID specification's boot keyboard and boot mouse (HID 1.11,
B.1 and B.2), a keyboard with a pointing stick and media keys that uses report IDs, bitmap keyboards, and
descriptors and reports a hostile device might send. Where a report departs from its descriptor the host does
what docs/device-behaviour/hid.md says hosts do."""
import random
import struct

import pytest

from hidsupport import (AC_PAN, APPLICATION, BOOT_KEYBOARD, BOOT_MOUSE, BUTTONS, COLLECTION, COMBO, COMBO_CONSUMER,
                        COMBO_KEYBOARD, COMBO_MOUSE, CONSUMER, CONSUMER_CONTROL, CONSTANT, DATA_ARRAY, DATA_VARIABLE,
                        DATA_VARIABLE_RELATIVE, END_COLLECTION, GAMEPAD, GENERIC_DESKTOP, INPUT, KEY_A, KEY_B,
                        KEY_C, KEYBOARD, KEYBOARD_DEVICE, LEFT_CONTROL, LEFT_SHIFT, LOGICAL_MAXIMUM, LOGICAL_MINIMUM,
                        MOUSE, MUTE, NEXT_TRACK, NULL_STATE, PHYSICAL, PLAY_PAUSE, POINTER, PSM_CONTROL,
                        PSM_INTERRUPT, REPORT_COUNT, REPORT_ID, REPORT_SIZE, RIGHT_GUI, ROLLOVER, USAGE,
                        USAGE_MAXIMUM, USAGE_MINIMUM, USAGE_PAGE, VOLUME, VOLUME_DOWN, VOLUME_UP, WHEEL, X, Y, block,
                        by_device, calls, data, incoming, inputs, items, present, record, report, services)

pytestmark = pytest.mark.logic

CHANNEL = 8                     # the interrupt channel by_device() gives a device
CONSUMER_KEYS_MAX = 8           # HID_HOST_CONSUMER_KEYS
MOTION_MAX = 0x7FFF             # the furthest one report moves anything
VOLUME_TAPS_MAX = 8             # the most volume steps taken from one report

# A keyboard that sends its keys as a bitmap: the modifiers, then one bit for each of the usages 4 to 107.
BITMAP_FIRST, BITMAP_LAST = 4, 107
BITMAP_KEYBOARD = items(
    (USAGE_PAGE, GENERIC_DESKTOP), (USAGE, KEYBOARD_DEVICE), (COLLECTION, APPLICATION),
    (USAGE_PAGE, KEYBOARD), (LOGICAL_MINIMUM, 0), (LOGICAL_MAXIMUM, 1), (REPORT_SIZE, 1),
    (USAGE_MINIMUM, 224), (USAGE_MAXIMUM, 231), (REPORT_COUNT, 8), (INPUT, DATA_VARIABLE),
    (USAGE_MINIMUM, BITMAP_FIRST), (USAGE_MAXIMUM, BITMAP_LAST), (REPORT_COUNT, BITMAP_LAST - BITMAP_FIRST + 1),
    (INPUT, DATA_VARIABLE), (END_COLLECTION,))

# A keyboard that sends the same keys in either of two reports: six keys as an array (ID 1), or a bitmap (ID 2).
EITHER_KEYBOARD = items(
    (USAGE_PAGE, GENERIC_DESKTOP), (USAGE, KEYBOARD_DEVICE), (COLLECTION, APPLICATION),
    (USAGE_PAGE, KEYBOARD), (LOGICAL_MINIMUM, 0), (REPORT_ID, 1),
    (USAGE_MINIMUM, 0), (USAGE_MAXIMUM, 255), (LOGICAL_MAXIMUM, 255), (REPORT_SIZE, 8), (REPORT_COUNT, 6),
    (INPUT, DATA_ARRAY),
    (REPORT_ID, 2), (USAGE_MINIMUM, 4), (USAGE_MAXIMUM, 11), (LOGICAL_MAXIMUM, 1), (REPORT_SIZE, 1), (REPORT_COUNT, 8),
    (INPUT, DATA_VARIABLE), (END_COLLECTION,))

# Media keys as one bit each: volume up, volume down, mute, play/pause, and four bits of padding.
CONSUMER_BITS = items(
    (USAGE_PAGE, CONSUMER), (USAGE, CONSUMER_CONTROL), (COLLECTION, APPLICATION),
    (LOGICAL_MINIMUM, 0), (LOGICAL_MAXIMUM, 1), (REPORT_SIZE, 1), (REPORT_COUNT, 4),
    (USAGE, VOLUME_UP), (USAGE, VOLUME_DOWN), (USAGE, MUTE), (USAGE, PLAY_PAUSE), (INPUT, DATA_VARIABLE),
    (REPORT_COUNT, 4), (INPUT, CONSTANT), (END_COLLECTION,))

# A volume knob: a relative volume, one signed octet.
VOLUME_KNOB = items(
    (USAGE_PAGE, CONSUMER), (USAGE, CONSUMER_CONTROL), (COLLECTION, APPLICATION),
    (USAGE, VOLUME), (LOGICAL_MINIMUM, -127), (LOGICAL_MAXIMUM, 127), (REPORT_SIZE, 8), (REPORT_COUNT, 1),
    (INPUT, DATA_VARIABLE_RELATIVE), (END_COLLECTION,))


def mouse(axes: tuple, application: int = MOUSE) -> bytes:
    """A pointing device's descriptor: eight buttons, then X and Y as the items of @axes lay them out."""
    return items(
        (USAGE_PAGE, GENERIC_DESKTOP), (USAGE, application), (COLLECTION, APPLICATION),
        (USAGE, POINTER), (COLLECTION, PHYSICAL),
        (USAGE_PAGE, BUTTONS), (USAGE_MINIMUM, 1), (USAGE_MAXIMUM, 8), (LOGICAL_MINIMUM, 0), (LOGICAL_MAXIMUM, 1),
        (REPORT_SIZE, 1), (REPORT_COUNT, 8), (INPUT, DATA_VARIABLE),
        (USAGE_PAGE, GENERIC_DESKTOP), (USAGE, X), (USAGE, Y), *axes,
        (END_COLLECTION,), (END_COLLECTION,))


def keys(*usages: int, modifiers: int = 0) -> bytes:
    """A boot keyboard's report: the modifier byte, the reserved byte, six keys."""
    return bytes([modifiers, 0, *usages, *[0] * (6 - len(usages))])


def bitmap(*usages: int, modifiers: int = 0) -> bytes:
    """BITMAP_KEYBOARD's report with the keys @usages down."""
    bits = sum(1 << usage - BITMAP_FIRST for usage in usages)
    return bytes([modifiers]) + bits.to_bytes((BITMAP_LAST - BITMAP_FIRST + 8) // 8, "little")


def down(usage: int, device: int = 1) -> str:
    return f"key {device} {usage} down"


def up(usage: int, device: int = 1) -> str:
    return f"key {device} {usage} up"


def run(hid, descriptor: bytes, *reports: bytes, more: tuple = ()):
    """The steps of @reports sent on the interrupt channel of a device with @descriptor, then of @more."""
    return hid(*by_device(descriptor), *(report(CHANNEL, payload) for payload in reports), *more)[3:]


def balanced(events: list[str]) -> bool:
    """Whether every key and consumer key that went down went up again, none went down twice or up without being
    down, and the buttons ended released."""
    held, buttons = set(), {}
    for event in events:
        kind, device, *rest = event.split()
        if kind in ("key", "consumer"):
            name = (kind, device, rest[0])
            if (rest[1] == "down") == (name in held):
                return False
            held ^= {name}
        elif kind == "buttons":
            buttons[device] = rest[0]
    return not held and all(mask == "0" for mask in buttons.values())


# The boot keyboard ------------------------------------------------------------------------------------------------


@pytest.mark.covers("HidHostOps.key", "hid_host_channel_data")
def test_a_key_goes_down_once_and_up_once_however_often_its_report_is_repeated(hid):
    steps = run(hid, BOOT_KEYBOARD, keys(KEY_A), keys(KEY_A), keys(KEY_A), keys(), keys())
    assert [step.calls for step in steps] == [[down(KEY_A)], [], [], [up(KEY_A)], []]


@pytest.mark.parametrize("bit", range(8))
@pytest.mark.covers("HidHostOps.key")
def test_each_bit_of_the_modifier_byte_is_its_modifier_key(hid, bit):
    steps = run(hid, BOOT_KEYBOARD, keys(modifiers=1 << bit), keys())
    assert steps[0].calls == [down(LEFT_CONTROL + bit)] and steps[1].calls == [up(LEFT_CONTROL + bit)]


@pytest.mark.covers("HidHostOps.key")
def test_a_modifier_goes_down_before_the_key_of_its_report_and_up_after_it(hid):
    steps = run(hid, BOOT_KEYBOARD, keys(KEY_A, KEY_B, modifiers=0x82), keys())
    assert steps[0].calls == [down(LEFT_SHIFT), down(RIGHT_GUI), down(KEY_A), down(KEY_B)]
    assert steps[1].calls == [up(KEY_A), up(KEY_B), up(LEFT_SHIFT), up(RIGHT_GUI)]


@pytest.mark.covers("HidHostOps.key")
def test_key_ups_go_before_key_downs(hid):
    steps = run(hid, BOOT_KEYBOARD, keys(KEY_B, KEY_C), keys(KEY_A, KEY_C, modifiers=0x01))
    assert steps[1].calls == [up(KEY_B), down(LEFT_CONTROL), down(KEY_A)]


@pytest.mark.covers("HidHostOps.key")
def test_the_place_of_a_key_in_the_array_means_nothing(hid):
    steps = run(hid, BOOT_KEYBOARD, keys(KEY_A, KEY_B, KEY_C), keys(KEY_C, KEY_A, KEY_B),
                keys(0, 0, 0, KEY_B, KEY_A, KEY_C), keys(KEY_A, KEY_A, KEY_B, KEY_B, KEY_C, KEY_C))
    assert [step.calls for step in steps[1:]] == [[], [], []]


@pytest.mark.covers("HidHostOps.key")
def test_a_key_named_twice_in_one_report_goes_down_once(hid):
    steps = run(hid, BOOT_KEYBOARD, keys(KEY_A, KEY_A, KEY_A), keys())
    assert steps[0].calls == [down(KEY_A)] and steps[1].calls == [up(KEY_A)]


@pytest.mark.covers("HidHostOps.key")
def test_a_rollover_report_keeps_the_keys_as_they_were_and_applies_its_modifiers(hid):
    steps = run(hid, BOOT_KEYBOARD, keys(KEY_A, KEY_B), keys(*[ROLLOVER] * 6, modifiers=0x02),
                keys(*[ROLLOVER] * 6), keys(KEY_B))
    assert steps[1].calls == [down(LEFT_SHIFT)]
    assert steps[2].calls == [up(LEFT_SHIFT)]
    assert steps[3].calls == [up(KEY_A)]


@pytest.mark.parametrize("place", range(6))
@pytest.mark.covers("HidHostOps.key")
def test_a_rollover_error_anywhere_in_the_array_makes_the_host_ignore_the_array(hid, place):
    rolled = [KEY_C] * 6
    rolled[place] = ROLLOVER
    steps = run(hid, BOOT_KEYBOARD, keys(KEY_A), keys(*rolled), keys(KEY_A))
    assert steps[1].calls == [] and steps[2].calls == []


@pytest.mark.covers("HidHostOps.key")
def test_the_error_usages_below_the_first_key_are_no_keys(hid):
    steps = run(hid, BOOT_KEYBOARD, keys(0, 2, 3, 2, 3, 0), keys(3, KEY_A, 2))
    assert steps[0].calls == [] and steps[1].calls == [down(KEY_A)]


@pytest.mark.parametrize("length", range(1, 8))
@pytest.mark.covers("hid_host_channel_data", "HidHostOps.key")
def test_a_report_that_is_too_short_is_read_as_far_as_it_goes_and_the_rest_is_zero(hid, length):
    whole = keys(KEY_A, KEY_B, KEY_C, modifiers=0x03)
    steps = run(hid, BOOT_KEYBOARD, whole, whole[:length])
    present_keys = [usage for usage in (KEY_A, KEY_B, KEY_C) if usage in whole[2:length]]
    released = [up(usage) for usage in (KEY_A, KEY_B, KEY_C) if usage not in present_keys]
    assert steps[1].calls == released           # the modifier byte is there in each: both modifiers stay down


@pytest.mark.parametrize("extra", [1, 2, 38, 663], ids=lambda extra: f"{extra}-more")
@pytest.mark.covers("hid_host_channel_data", "HidHostOps.key")
def test_what_a_report_has_beyond_its_descriptors_length_is_not_looked_at(hid, extra):
    steps = run(hid, BOOT_KEYBOARD, keys(KEY_A) + bytes([KEY_B]) * extra, keys() + bytes([0xFF]) * extra)
    assert steps[0].calls == [down(KEY_A)] and steps[1].calls == [up(KEY_A)]


@pytest.mark.parametrize("value", [165, 200, 255])
@pytest.mark.covers("HidHostOps.key")
def test_an_array_value_outside_its_logical_extents_names_no_key(hid, value):
    steps = run(hid, COMBO, bytes([COMBO_KEYBOARD, 0, 0, value, KEY_A, 164, 0, 0, 0]))
    assert steps[0].calls == [down(KEY_A), down(164)]


# Keys as a bitmap, and in several reports -------------------------------------------------------------------------


@pytest.mark.covers("HidHostOps.key")
def test_a_bitmap_keyboard_tells_each_key_by_its_bit(hid):
    steps = run(hid, BITMAP_KEYBOARD, bitmap(KEY_A, 50, BITMAP_LAST, modifiers=0x40), bitmap(50, KEY_B), bitmap())
    assert steps[0].calls == [down(0xE6), down(KEY_A), down(50), down(BITMAP_LAST)]
    assert steps[1].calls == [up(KEY_A), up(BITMAP_LAST), up(0xE6), down(KEY_B)]
    assert steps[2].calls == [up(KEY_B), up(50)]


@pytest.mark.covers("HidHostOps.key")
def test_a_bitmap_keyboard_can_hold_every_key_down_at_once(hid):
    everything = list(range(BITMAP_FIRST, BITMAP_LAST + 1))
    steps = run(hid, BITMAP_KEYBOARD, bitmap(*everything, modifiers=0xFF), bitmap())
    assert steps[0].calls == [down(usage) for usage in list(range(224, 232)) + everything]
    assert steps[1].calls == [up(usage) for usage in everything + list(range(224, 232))]


@pytest.mark.covers("HidHostOps.key", "HidHostOps.consumer", "HidHostOps.buttons")
def test_a_report_leaves_alone_what_only_another_report_can_speak_of(hid):
    steps = run(hid, COMBO, bytes([COMBO_KEYBOARD]) + keys(KEY_A, modifiers=0x02),
                bytes([COMBO_MOUSE, 0x01, 0, 0, 0, 0, 0, 0]), struct.pack("<BHH", COMBO_CONSUMER, MUTE, 0),
                bytes([COMBO_MOUSE, 0x01, 5, 0, 0, 0, 0, 0]), bytes([COMBO_KEYBOARD]) + keys(),
                struct.pack("<BHH", COMBO_CONSUMER, 0, 0), bytes([COMBO_MOUSE, 0, 0, 0, 0, 0, 0, 0]))
    assert [step.calls for step in steps] == [
        [down(LEFT_SHIFT), down(KEY_A)], ["buttons 1 1"], [f"consumer 1 {MUTE} down"], ["motion 1 5 0 0 0"],
        [up(KEY_A), up(LEFT_SHIFT)], [f"consumer 1 {MUTE} up"], ["buttons 1 0"]]


@pytest.mark.covers("HidHostOps.key")
def test_a_key_that_two_reports_can_speak_of_is_what_the_last_of_them_said(hid):
    array, bits = 1, 2
    steps = run(hid, EITHER_KEYBOARD, bytes([array, KEY_A, 20, 0, 0, 0, 0]), bytes([bits, 0x03]),
                bytes([bits, 0x00]), bytes([array, 0, 0, 0, 0, 0, 0]))
    assert steps[0].calls == [down(KEY_A), down(20)]
    assert steps[1].calls == [down(KEY_B)]      # A is down in both; key 20 is not the bitmap's to release
    assert steps[2].calls == [up(KEY_A), up(KEY_B)]
    assert steps[3].calls == [up(20)]


# The mouse --------------------------------------------------------------------------------------------------------


@pytest.mark.covers("HidHostOps.buttons", "HidHostOps.motion")
def test_the_boot_mouse_tells_its_buttons_when_they_change_and_its_motion_once_a_report(hid):
    steps = run(hid, BOOT_MOUSE, bytes([0x01, 0, 0]), bytes([0x01, 3, 0xFE]), bytes([0x05, 0, 0]), bytes([0x05, 0, 0]),
                bytes([0x02, 0x81, 0x7F]), bytes([0, 0, 0]))
    assert [step.calls for step in steps] == [
        ["buttons 1 1"], ["motion 1 3 -2 0 0"], ["buttons 1 5"], [], ["buttons 1 2", "motion 1 -127 127 0 0"],
        ["buttons 1 0"]]


@pytest.mark.parametrize("mask", range(8))
@pytest.mark.covers("HidHostOps.buttons")
def test_button_n_is_bit_n_minus_one_of_the_mask(hid, mask):
    steps = run(hid, BOOT_MOUSE, bytes([mask | 0xF8, 0, 0]))        # the five bits above are padding
    assert steps[0].calls == ([f"buttons 1 {mask}"] if mask else [])


@pytest.mark.covers("HidHostOps.motion")
def test_a_boot_mouse_that_appends_a_wheel_byte_its_descriptor_does_not_have_moves_as_without_it(hid):
    steps = run(hid, BOOT_MOUSE, bytes([0, 1, 2, 0x7F]))
    assert steps[0].calls == ["motion 1 1 2 0 0"]


@pytest.mark.covers("HidHostOps.motion", "HidHostOps.buttons")
def test_sixteen_bit_axes_both_wheels_and_five_buttons_come_out_of_a_report_with_an_id(hid):
    steps = run(hid, COMBO, struct.pack("<BBhhbb", COMBO_MOUSE, 0x11 | 0xE0, -300, 1000, -1, 3),
                struct.pack("<BBhhbb", COMBO_MOUSE, 0x11, 0, 0, 5, 0),
                struct.pack("<BBhhbb", COMBO_MOUSE, 0x11, 0, 0, 0, -7))
    assert steps[0].calls == ["buttons 1 17", "motion 1 -300 1000 -1 3"]
    assert steps[1].calls == ["motion 1 0 0 5 0"] and steps[2].calls == ["motion 1 0 0 0 -7"]


@pytest.mark.parametrize("length", [1, 2, 3, 4, 5, 6])
@pytest.mark.covers("HidHostOps.motion", "hid_host_channel_data")
def test_a_mouse_report_that_is_too_short_moves_only_what_is_whole(hid, length):
    whole = struct.pack("<BBhhbb", COMBO_MOUSE, 0x01, 10, 20, 30, 40)
    steps = run(hid, COMBO, whole[:length + 1])
    moved = [10 if length >= 3 else 0, 20 if length >= 5 else 0, 30 if length >= 6 else 0, 0]
    assert steps[0].calls == ["buttons 1 1"] + ([f"motion 1 {moved[0]} {moved[1]} {moved[2]} 0"] if any(moved) else [])


@pytest.mark.covers("HidHostOps.motion")
def test_a_value_outside_its_logical_extents_is_the_nearest_extent(hid):
    steps = run(hid, BOOT_MOUSE, bytes([0, 0x80, 0x80]))            # -128 where -127 is the least
    assert steps[0].calls == ["motion 1 -127 -127 0 0"]
    narrow = mouse(((LOGICAL_MINIMUM, 2), (LOGICAL_MAXIMUM, 100), (REPORT_SIZE, 8), (REPORT_COUNT, 2),
                    (INPUT, DATA_VARIABLE_RELATIVE)))
    steps = run(hid, narrow, bytes([0, 1, 200]))
    assert steps[0].calls == ["motion 1 2 100 0 0"]


@pytest.mark.covers("HidHostOps.motion")
def test_a_value_outside_the_extents_of_a_field_with_a_null_state_is_no_value(hid):
    nullable = mouse(((LOGICAL_MINIMUM, -100), (LOGICAL_MAXIMUM, 100), (REPORT_SIZE, 8), (REPORT_COUNT, 2),
                      (INPUT, DATA_VARIABLE_RELATIVE | NULL_STATE)))
    steps = run(hid, nullable, bytes([0, 0x80, 7]), bytes([0, 101, 0x9B]))
    assert steps[0].calls == ["motion 1 0 7 0 0"] and steps[1].calls == []


@pytest.mark.covers("HidHostOps.motion")
def test_a_field_that_declares_no_extents_is_taken_as_it_is(hid):
    undeclared = mouse(((LOGICAL_MINIMUM, 0), (LOGICAL_MAXIMUM, 0), (REPORT_SIZE, 8), (REPORT_COUNT, 2),
                        (INPUT, DATA_VARIABLE_RELATIVE)))
    steps = run(hid, undeclared, bytes([0, 9, 200]))
    assert steps[0].calls == ["motion 1 9 200 0 0"]


@pytest.mark.covers("HidHostOps.motion")
def test_what_one_report_moves_is_kept_within_sixteen_bits(hid):
    wide = mouse(((LOGICAL_MINIMUM, -0x80000000), (LOGICAL_MAXIMUM, 0x7FFFFFFF), (REPORT_SIZE, 32), (REPORT_COUNT, 2),
                  (INPUT, DATA_VARIABLE_RELATIVE), (USAGE, X), (USAGE, Y), (INPUT, DATA_VARIABLE_RELATIVE),
                  (USAGE, X), (USAGE, Y), (INPUT, DATA_VARIABLE_RELATIVE)))
    steps = run(hid, wide, struct.pack("<Biiiiii", 0, 0x7FFFFFFF, -0x80000000, 0x7FFFFFFF, -0x80000000, 5, -5),
                struct.pack("<Biiiiii", 0, 20000, -20000, 20000, -20000, -30000, 30000))
    assert steps[0].calls == [f"motion 1 {MOTION_MAX} {-MOTION_MAX} 0 0"]
    assert steps[1].calls == [f"motion 1 {MOTION_MAX - 30000} {30000 - MOTION_MAX} 0 0"]


@pytest.mark.covers("HidHostOps.buttons")
def test_of_more_buttons_than_a_mask_holds_the_first_thirty_two_count(hid):
    many = items((USAGE_PAGE, GENERIC_DESKTOP), (USAGE, MOUSE), (COLLECTION, APPLICATION),
                 (USAGE_PAGE, BUTTONS), (USAGE_MINIMUM, 1), (USAGE_MAXIMUM, 48), (LOGICAL_MINIMUM, 0),
                 (LOGICAL_MAXIMUM, 1), (REPORT_SIZE, 1), (REPORT_COUNT, 48), (INPUT, DATA_VARIABLE), (END_COLLECTION,))
    steps = run(hid, many, bytes([0xFF] * 6), bytes([0, 0, 0, 0, 0xFF, 0xFF]), bytes([0, 0, 0, 0x80, 0, 0]))
    assert [step.calls for step in steps] == [["buttons 1 4294967295"], ["buttons 1 0"], ["buttons 1 2147483648"]]


@pytest.mark.covers("HidHostOps.buttons")
def test_buttons_reported_as_an_array_are_buttons_too(hid):
    array = items((USAGE_PAGE, GENERIC_DESKTOP), (USAGE, MOUSE), (COLLECTION, APPLICATION),
                  (USAGE_PAGE, BUTTONS), (USAGE_MINIMUM, 1), (USAGE_MAXIMUM, 5), (LOGICAL_MINIMUM, 1),
                  (LOGICAL_MAXIMUM, 5), (REPORT_SIZE, 8), (REPORT_COUNT, 2), (INPUT, DATA_ARRAY), (END_COLLECTION,))
    steps = run(hid, array, bytes([1, 3]), bytes([3, 0]), bytes([0, 9]))
    assert [step.calls for step in steps] == [["buttons 1 5"], ["buttons 1 4"], ["buttons 1 0"]]


@pytest.mark.covers("HidHostOps.buttons", "HidHostOps.motion")
def test_the_buttons_and_axes_of_a_gamepad_are_not_a_mouses(hid):
    relative = ((LOGICAL_MINIMUM, -127), (LOGICAL_MAXIMUM, 127), (REPORT_SIZE, 8), (REPORT_COUNT, 2),
                (INPUT, DATA_VARIABLE_RELATIVE))
    steps = run(hid, mouse(relative, application=GAMEPAD), bytes([0xFF, 5, 5]))
    assert steps[0].calls == []
    steps = run(hid, mouse(relative, application=MOUSE), bytes([0xFF, 5, 5]))
    assert steps[0].calls == ["buttons 1 255", "motion 1 5 5 0 0"]


@pytest.mark.covers("HidHostOps.motion")
def test_absolute_axes_move_nothing(hid):
    absolute = mouse(((LOGICAL_MINIMUM, 0), (LOGICAL_MAXIMUM, 255), (REPORT_SIZE, 8), (REPORT_COUNT, 2),
                      (INPUT, DATA_VARIABLE)))
    steps = run(hid, absolute, bytes([0x01, 100, 100]))
    assert steps[0].calls == ["buttons 1 1"]


# Consumer keys ----------------------------------------------------------------------------------------------------


@pytest.mark.covers("HidHostOps.consumer")
def test_consumer_keys_of_an_array_go_down_and_up_ups_first(hid):
    def consumer(first: int, second: int = 0) -> bytes:
        return struct.pack("<BHH", COMBO_CONSUMER, first, second)

    steps = run(hid, COMBO, consumer(VOLUME_UP), consumer(VOLUME_UP), consumer(PLAY_PAUSE, VOLUME_UP),
                consumer(NEXT_TRACK, PLAY_PAUSE), consumer(0, 0x3FF), consumer(0x400, 0xFFFF), consumer(0))
    assert [step.calls for step in steps] == [
        [f"consumer 1 {VOLUME_UP} down"], [], [f"consumer 1 {PLAY_PAUSE} down"],
        [f"consumer 1 {VOLUME_UP} up", f"consumer 1 {NEXT_TRACK} down"],
        [f"consumer 1 {PLAY_PAUSE} up", f"consumer 1 {NEXT_TRACK} up", f"consumer 1 {0x3FF} down"],
        [f"consumer 1 {0x3FF} up"], []]


@pytest.mark.covers("HidHostOps.consumer")
def test_consumer_keys_of_one_bit_each_go_down_and_up(hid):
    steps = run(hid, CONSUMER_BITS, bytes([0x05]), bytes([0xFA]), bytes([0xF0]))
    assert steps[0].calls == [f"consumer 1 {VOLUME_UP} down", f"consumer 1 {MUTE} down"]
    assert steps[1].calls == [f"consumer 1 {VOLUME_UP} up", f"consumer 1 {MUTE} up", f"consumer 1 {VOLUME_DOWN} down",
                              f"consumer 1 {PLAY_PAUSE} down"]
    assert steps[2].calls == [f"consumer 1 {VOLUME_DOWN} up", f"consumer 1 {PLAY_PAUSE} up"]


@pytest.mark.parametrize("change, usage, taps", [(1, VOLUME_UP, 1), (3, VOLUME_UP, 3), (-2, VOLUME_DOWN, 2),
                                                 (127, VOLUME_UP, VOLUME_TAPS_MAX),
                                                 (-127, VOLUME_DOWN, VOLUME_TAPS_MAX), (0, VOLUME_UP, 0)])
@pytest.mark.covers("HidHostOps.consumer")
def test_a_relative_volume_is_so_many_taps_of_a_volume_key(hid, change, usage, taps):
    steps = run(hid, VOLUME_KNOB, struct.pack("<b", change))
    assert steps[0].calls == [f"consumer 1 {usage} down", f"consumer 1 {usage} up"] * taps


@pytest.mark.covers("HidHostOps.consumer")
def test_of_more_consumer_keys_than_the_host_follows_the_first_eight_go_down_and_all_of_them_up(hid):
    twelve = items((USAGE_PAGE, CONSUMER), (USAGE, CONSUMER_CONTROL), (COLLECTION, APPLICATION),
                   (USAGE_MINIMUM, 0), (USAGE_MAXIMUM, 0x3FF), (LOGICAL_MINIMUM, 0), (LOGICAL_MAXIMUM, 0x3FF),
                   (REPORT_SIZE, 16), (REPORT_COUNT, 12), (INPUT, DATA_ARRAY), (END_COLLECTION,))
    usages = list(range(0x100, 0x10C))
    steps = run(hid, twelve, struct.pack("<12H", *usages), struct.pack("<12H", *usages[4:], 0, 0, 0, 0),
                struct.pack("<12H", *[0] * 12))
    assert steps[0].calls == [f"consumer 1 {usage} down" for usage in usages[:CONSUMER_KEYS_MAX]]
    assert steps[1].calls == ([f"consumer 1 {usage} up" for usage in usages[:4]]
                              + [f"consumer 1 {usage} down" for usage in usages[8:]])
    assert steps[2].calls == [f"consumer 1 {usage} up" for usage in usages[4:]]


@pytest.mark.covers("HidHostOps.motion")
def test_a_horizontal_wheel_outside_a_mouse_collection_still_pans(hid):
    panel = items((USAGE_PAGE, CONSUMER), (USAGE, CONSUMER_CONTROL), (COLLECTION, APPLICATION), (USAGE, AC_PAN),
                  (LOGICAL_MINIMUM, -127), (LOGICAL_MAXIMUM, 127), (REPORT_SIZE, 8), (REPORT_COUNT, 1),
                  (INPUT, DATA_VARIABLE_RELATIVE), (USAGE_PAGE, GENERIC_DESKTOP), (USAGE, WHEEL),
                  (INPUT, DATA_VARIABLE_RELATIVE), (END_COLLECTION,))
    steps = run(hid, panel, struct.pack("<bb", -4, 9))
    assert steps[0].calls == ["motion 1 0 0 0 -4"]     # the wheel is no mouse's here


# Report IDs -------------------------------------------------------------------------------------------------------


@pytest.mark.parametrize("identifier", [0, 4, 5, 0x7F, 0xFF])
@pytest.mark.covers("hid_host_channel_data")
def test_a_report_with_an_id_the_descriptor_does_not_have_is_dropped(hid, identifier):
    steps = run(hid, COMBO, bytes([COMBO_KEYBOARD]) + keys(KEY_A), bytes([identifier]) + keys(KEY_B),
                bytes([COMBO_KEYBOARD]) + keys())
    assert steps[1].calls == [] and steps[2].calls == [up(KEY_A)]


@pytest.mark.covers("hid_host_channel_data")
def test_a_report_that_is_its_id_and_nothing_more_is_dropped(hid):
    steps = run(hid, COMBO, bytes([COMBO_KEYBOARD]) + keys(KEY_A), bytes([COMBO_KEYBOARD]), bytes([COMBO_MOUSE]),
                bytes([COMBO_CONSUMER]))
    assert calls(steps[1:]) == []


@pytest.mark.covers("hid_host_channel_data")
def test_a_device_without_report_ids_has_its_first_octet_read_as_data(hid):
    steps = run(hid, BOOT_KEYBOARD, bytes([0x01, 0, 0, 0, 0, 0, 0, 0]))
    assert steps[0].calls == [down(LEFT_CONTROL)]


@pytest.mark.covers("hid_host_channel_data")
def test_fields_declared_before_the_first_report_id_are_report_zero_and_carry_the_id_octet(hid):
    early = items((USAGE_PAGE, GENERIC_DESKTOP), (USAGE, KEYBOARD_DEVICE), (COLLECTION, APPLICATION),
                  (USAGE_PAGE, KEYBOARD), (LOGICAL_MINIMUM, 0), (LOGICAL_MAXIMUM, 1), (REPORT_SIZE, 1),
                  (REPORT_COUNT, 8), (USAGE_MINIMUM, 4), (USAGE_MAXIMUM, 11), (INPUT, DATA_VARIABLE),
                  (REPORT_ID, 1), (USAGE_MINIMUM, 12), (USAGE_MAXIMUM, 19), (INPUT, DATA_VARIABLE), (END_COLLECTION,))
    steps = run(hid, early, bytes([0, 0x01]), bytes([1, 0x01]))
    assert steps[0].calls == [down(4)] and steps[1].calls == [down(12)]


# Everything is released -------------------------------------------------------------------------------------------


@pytest.mark.parametrize("end", ["gone=1", "stop", "unplug=1", f"closed={CHANNEL}", "closed=7"])
@pytest.mark.covers("hid_host_gone", "hid_host_stop", "hid_host_unplug", "hid_host_channel_closed")
def test_whatever_ends_a_connection_releases_keys_then_consumer_keys_then_buttons(hid, end):
    steps = run(hid, COMBO, bytes([COMBO_KEYBOARD]) + keys(KEY_B, KEY_A, modifiers=0x11),
                struct.pack("<BHH", COMBO_CONSUMER, MUTE, PLAY_PAUSE), bytes([COMBO_MOUSE, 0x03, 0, 0, 0, 0, 0, 0]),
                more=(end, "stop"))
    assert inputs(steps[3:]) == [up(KEY_A), up(KEY_B), up(LEFT_CONTROL), up(0xE4), f"consumer 1 {MUTE} up",
                                 f"consumer 1 {PLAY_PAUSE} up", "buttons 1 0"]
    assert balanced(inputs(steps))


@pytest.mark.covers("hid_host_channel_incoming")
def test_a_device_that_connects_again_starts_with_nothing_held(hid):
    steps = hid(*by_device(BOOT_KEYBOARD), report(CHANNEL, keys(KEY_A)), f"closed={CHANNEL}",
                incoming(1, PSM_CONTROL, 17), incoming(1, PSM_INTERRUPT, 18), report(18, keys(KEY_A)),
                report(18, keys()))
    assert steps[-2].calls == [down(KEY_A)] and steps[-1].calls == [up(KEY_A)]


# What a hostile device might send --------------------------------------------------------------------------------


@pytest.mark.covers("hid_host_channel_data")
def test_of_a_field_with_more_elements_than_the_host_looks_at_the_first_count(hid):
    huge = items((USAGE_PAGE, GENERIC_DESKTOP), (USAGE, KEYBOARD_DEVICE), (COLLECTION, APPLICATION),
                 (USAGE_PAGE, KEYBOARD), (USAGE_MINIMUM, 0), (USAGE_MAXIMUM, 0xFFFF), (LOGICAL_MINIMUM, 0),
                 (LOGICAL_MAXIMUM, 1), (REPORT_SIZE, 1), (REPORT_COUNT, 0xFFFF), (INPUT, DATA_VARIABLE),
                 (END_COLLECTION,))
    steps = run(hid, huge, bytes([0xFF]) * 8192, bytes([0xFF]) * 3, b"\x00", more=("stop",))
    assert steps[0].calls == [down(usage) for usage in [*range(LEFT_CONTROL, 256), *range(KEY_A, LEFT_CONTROL)]]
    assert steps[1].calls == [up(usage) for usage in range(24, 256)]            # the modifiers and what follows last
    assert steps[2].calls == [up(usage) for usage in range(KEY_A, 24)]


@pytest.mark.covers("hid_host_channel_data")
def test_an_array_of_wide_elements_and_a_huge_logical_range_names_only_the_usages_it_has(hid):
    wide = items((USAGE_PAGE, GENERIC_DESKTOP), (USAGE, KEYBOARD_DEVICE), (COLLECTION, APPLICATION),
                 (USAGE_PAGE, KEYBOARD), (USAGE_MINIMUM, 0), (USAGE_MAXIMUM, 0xFFFF), (LOGICAL_MINIMUM, 0),
                 (LOGICAL_MAXIMUM, 0xFFFFFFFF, 4), (REPORT_SIZE, 32), (REPORT_COUNT, 4), (INPUT, DATA_ARRAY),
                 (END_COLLECTION,))
    steps = run(hid, wide, struct.pack("<4I", KEY_A, 0xFFFFFFFF, 0x10000, 0x100),
                struct.pack("<4I", 255, 0x80000000, 0, 1))
    assert steps[0].calls == [down(KEY_A)]
    assert steps[1].calls == []                 # the last element is the rollover error: the array says nothing


@pytest.mark.covers("hid_host_channel_data")
def test_keys_on_the_keyboard_page_beyond_its_two_hundred_and_fifty_six_are_not_followed(hid):
    beyond = items((USAGE_PAGE, GENERIC_DESKTOP), (USAGE, KEYBOARD_DEVICE), (COLLECTION, APPLICATION),
                   (USAGE_PAGE, KEYBOARD), (USAGE_MINIMUM, 250), (USAGE_MAXIMUM, 265), (LOGICAL_MINIMUM, 0),
                   (LOGICAL_MAXIMUM, 1), (REPORT_SIZE, 1), (REPORT_COUNT, 16), (INPUT, DATA_VARIABLE),
                   (END_COLLECTION,))
    steps = run(hid, beyond, b"\xff\xff", b"\x00\x00")
    assert steps[0].calls == [down(usage) for usage in range(250, 256)]
    assert steps[1].calls == [up(usage) for usage in range(250, 256)]


@pytest.mark.parametrize("length", [1, 2, 9, 47, 671, 4096, 8192])
@pytest.mark.covers("hid_host_channel_data")
def test_a_message_of_any_length_on_either_channel_is_read_within_its_octets(hid, length):
    payload = bytes((index * 37 + length) & 0xFF for index in range(length))
    steps = hid(*by_device(COMBO), *(data(channel, header + payload.hex()) for channel in (7, CHANNEL)
                                     for header in ("a1", "a101", "a102", "a103", "00", "a0")), "stop")
    assert steps[-1].devices == 0 and balanced(inputs(steps))


@pytest.mark.covers("hid_host_channel_data", "hid_host_stop")
def test_random_messages_never_leave_a_key_down_that_did_not_go_down_or_a_key_held_after_the_end(hid):
    source = random.Random(1124)
    script = by_device(COMBO) + by_device(BOOT_KEYBOARD, device=2, control=17, interrupt=18)
    script += by_device(BOOT_MOUSE, device=3, control=27, interrupt=28)
    for _ in range(400):
        channel = source.choice([7, CHANNEL, CHANNEL, 17, 18, 18, 27, 28, 28])
        header = source.choice(["a1", "a1", "a1", "a1", "a101", "a102", "a103", "%02x" % source.randrange(256)])
        script.append(data(channel, header + source.randbytes(source.randrange(12)).hex()))
    steps = hid(*script, "leds=5", "stop")
    events = inputs(steps)
    assert len(events) > 400 and balanced(events)
    assert steps[-1].devices == 0


@pytest.mark.covers("hid_host_services", "hid_host_channel_data")
def test_descriptors_with_random_octets_changed_are_refused_or_read_and_reports_for_them_stay_in_bounds(hid):
    source = random.Random(0x1124)
    script, connected = [], 0
    for _ in range(120):
        descriptor = bytearray(source.choice([COMBO, BOOT_KEYBOARD, BOOT_MOUSE, BITMAP_KEYBOARD]))
        for _ in range(source.randrange(1, 4)):
            descriptor[source.randrange(len(descriptor))] = source.randrange(256)
        script += [present(1), incoming(1, PSM_CONTROL, 7), incoming(1, PSM_INTERRUPT, CHANNEL),
                   services(1, record(bytes(descriptor)))]
        script += [report(CHANNEL, source.randbytes(source.randrange(1, 20))) for _ in range(6)]
        script += ["leds=%d" % source.randrange(32), "gone=1"]
    steps = hid(*script)
    for index in range(0, len(steps), 12):
        answered = steps[index + 3].calls
        assert ("notify 1 refused" in answered) != ("notify 1 ready" in answered)
        connected += "notify 1 ready" in answered
        assert balanced(inputs(steps[index:index + 12]))
    assert 10 < connected < 120                 # both ends were met


@pytest.mark.covers("hid_host_present")
def test_blocks_with_random_octets_changed_and_their_checksum_made_right_are_refused_or_read(hid):
    source = random.Random(0x13)
    script = []
    for _ in range(80):
        descriptor = bytearray(COMBO)
        for _ in range(source.randrange(1, 4)):
            descriptor[source.randrange(len(descriptor))] = source.randrange(256)
        script += [present(1, block(bytes(descriptor))), incoming(1, PSM_CONTROL, 7),
                   incoming(1, PSM_INTERRUPT, CHANNEL)]
        script += [report(CHANNEL, source.randbytes(source.randrange(1, 12))) for _ in range(4)]
        script += ["gone=1"]
    steps = hid(*script)
    for index in range(0, len(steps), 8):
        asked = steps[index].calls == ["query 1"]
        assert asked != ("notify 1 ready" in steps[index + 2].calls)
        assert balanced(inputs(steps[index:index + 8]))
