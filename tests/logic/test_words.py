# SPDX-License-Identifier: MPL-2.0
"""What Harald's programs say of a device (tools/words.c), through LogicWords (tests/logic/words.c). A class of
device is built here from its fields as Assigned Numbers section 2.8 lays them out: 11 bits of service classes,
5 bits of major class, 6 bits of minor class, 2 format bits. The status codes are the controller's error codes
(Core specification, Volume 1, Part F)."""
import pytest

pytestmark = pytest.mark.logic

# Major device classes (Assigned Numbers 2.8.2).
MISCELLANEOUS, COMPUTER, PHONE, NETWORK, AUDIO_VIDEO, PERIPHERAL, IMAGING, WEARABLE, TOY, HEALTH = range(10)
UNCATEGORIZED = 0x1F
ADDRESS = bytes.fromhex("001a7dda7113")


def class_of_device(major: int, minor: int = 0, services: int = 0) -> str:
    """A class of device as its three octets, most significant first, in hexadecimal."""
    return ((services << 13) | (major << 8) | (minor << 2)).to_bytes(3, "big").hex()


def text(step) -> str:
    """The Latin-1 text a step printed as .hex."""
    return bytes.fromhex(step["hex"]).decode("latin-1")


def typed(what: str) -> str:
    """A typed text as a step takes it."""
    return what.encode("latin-1").hex()


# Addresses and names -----------------------------------------------------------------------------------------------


@pytest.mark.covers("words")
def test_an_address_is_written_as_six_pairs_of_capital_hexadecimal_digits_with_colons(words):
    steps = words(f"address={ADDRESS.hex()}", "address=000000000000", "address=ffffffffffff")
    assert [step["text"] for step in steps] == ["00:1A:7D:DA:71:13", "00:00:00:00:00:00", "FF:FF:FF:FF:FF:FF"]


@pytest.mark.covers("words")
def test_a_name_of_ascii_and_latin_1_characters_is_shown_as_it_is(words):
    name = "Björn's Tastatur ©"
    steps = words(f"latin1=64,{name.encode('utf-8').hex()}")
    assert text(steps[0]) == name
    assert steps[0]["length"] == str(len(name))


@pytest.mark.covers("words")
def test_a_character_latin_1_lacks_becomes_one_question_mark_whatever_its_length_in_utf_8(words):
    name = "aŁb€c\U0001F600d"         # two, three and four octets
    steps = words(f"latin1=64,{name.encode('utf-8').hex()}")
    assert text(steps[0]) == "a?b?c?d"


@pytest.mark.covers("words")
def test_control_characters_become_question_marks_so_a_name_cannot_carry_escape_sequences(words):
    escapes = b"a\x1bb\nc\x7fd"
    upper = "x\u0085y".encode("utf-8")           # a control character of the upper half
    steps = words(f"latin1=64,{escapes.hex()}", f"latin1=64,{upper.hex()}")
    assert text(steps[0]) == "a?b?c?d"
    assert text(steps[1]) == "x?y"


@pytest.mark.covers("words")
def test_octets_that_are_no_utf_8_become_question_marks_and_the_text_goes_on_behind_them(words):
    steps = words("latin1=64,6180ff62",         # a following octet and 0xFF where a character must start
                  "latin1=64,61c362",           # a two-octet character cut short by a letter
                  "latin1=64,61e282")           # a three-octet character cut short by the text's end
    assert text(steps[0]) == "a??b"
    assert text(steps[1]) == "a?b"
    assert text(steps[2]) == "a?"


@pytest.mark.covers("words")
def test_a_name_longer_than_the_room_is_cut_and_still_ends(words):
    steps = words(f"latin1=5,{b'Keyboard'.hex()}", f"latin1=1,{b'Keyboard'.hex()}",
                  f"latin1=4,{'äöüß'.encode('utf-8').hex()}")
    assert (text(steps[0]), steps[0]["length"]) == ("Keyb", "4")
    assert (text(steps[1]), steps[1]["length"]) == ("", "0")
    assert (text(steps[2]), steps[2]["length"]) == ("äöü", "3")


@pytest.mark.covers("words")
def test_a_device_is_called_by_its_name_and_without_one_by_its_address(words):
    steps = words(f"device={ADDRESS.hex()},{b'Mouse M720'.hex()}", f"device={ADDRESS.hex()}",
                  f"device={ADDRESS.hex()},")
    assert text(steps[0]) == "Mouse M720"
    assert text(steps[1]) == "00:1A:7D:DA:71:13"
    assert text(steps[2]) == "00:1A:7D:DA:71:13"


@pytest.mark.covers("words")
def test_text_is_added_to_a_text_as_far_as_the_room_goes(words):
    steps = words(f"append=32,{b'Paired with '.hex()},{b'Keyboard.'.hex()}",
                  f"append=8,{b'hello'.hex()},{b'world'.hex()}",
                  f"append=6,{b'hello'.hex()},{b'world'.hex()}",
                  f"append=4,,{b'world'.hex()}")
    assert [(text(step), step["length"]) for step in steps] == [("Paired with Keyboard.", "21"), ("hellowo", "7"),
                                                                ("hello", "5"), ("wor", "3")]


@pytest.mark.covers("words")
def test_a_number_is_added_to_a_text_in_decimal_as_far_as_the_room_goes(words):
    steps = words("count=32,0", "count=32,7", "count=32,4294967295", "count=6,12345")
    assert [(text(step), step["length"]) for step in steps] == [("n=0", "3"), ("n=7", "3"), ("n=4294967295", "12"),
                                                                ("n=123", "5")]


# The kind of device -----------------------------------------------------------------------------------------------


@pytest.mark.covers("words")
@pytest.mark.parametrize("appearance, kind", [
    (0x0000, ""), (0x0040, "phone"), (0x0080, "computer"), (0x00C1, "watch"), (0x0180, "remote control"),
    (0x03C0, "input device"), (0x03C1, "keyboard"), (0x03C2, "mouse"), (0x03C4, "gamepad"), (0x03C9, "touchpad"),
    (0x03FF, "input device"), (0x0841, "speaker"), (0x0941, "headphones"), (0x0A80, "game controller"),
    (0x0400, ""), (0xFFFF, "")])
def test_an_le_device_is_named_by_its_appearance(words, appearance, kind):
    steps = words(f"appearance={appearance}")
    assert steps[0]["text"] == kind


@pytest.mark.covers("words")
@pytest.mark.parametrize("major, kind", [
    (MISCELLANEOUS, ""), (COMPUTER, "computer"), (PHONE, "phone"), (NETWORK, "network access point"),
    (AUDIO_VIDEO, "audio"), (PERIPHERAL, "input device"), (IMAGING, "imaging device"), (WEARABLE, "wearable"),
    (TOY, "toy"), (HEALTH, "health device"), (UNCATEGORIZED, ""), (10, "")])
def test_a_major_class_alone_gives_the_kind_of_device(words, major, kind):
    steps = words(f"kind={class_of_device(major)}")
    assert steps[0]["text"] == kind


@pytest.mark.covers("words")
def test_the_service_classes_and_the_format_bits_do_not_change_the_kind(words):
    steps = words(f"kind={class_of_device(PHONE, 3, services=0x7FF)}", "kind=ffe203", "kind=000000")
    assert [step["text"] for step in steps] == ["phone", "phone", ""]


@pytest.mark.covers("words")
@pytest.mark.parametrize("minor, kind", [
    (0b010000, "keyboard"), (0b100000, "mouse"), (0b110000, "keyboard and mouse"),
    (0b000001, "joystick"), (0b000010, "gamepad"), (0b000011, "remote control"), (0b000101, "drawing tablet"),
    (0b000000, "input device"), (0b000100, "input device"),
    (0b010010, "keyboard"), (0b100001, "mouse")])           # a keyboard that is a gamepad too is a keyboard
def test_a_peripheral_is_named_by_its_keyboard_and_pointer_bits_and_else_by_what_else_it_is(words, minor, kind):
    steps = words(f"kind={class_of_device(PERIPHERAL, minor, services=0x001)}")
    assert steps[0]["text"] == kind


@pytest.mark.covers("words")
@pytest.mark.parametrize("minor, kind", [
    (1, "headset"), (2, "hands-free set"), (4, "microphone"), (5, "speaker"), (6, "headphones"),
    (8, "car audio"), (10, "hi-fi"), (0, "audio"), (3, "audio"), (15, "audio")])
def test_an_audio_device_is_named_by_its_minor_class(words, minor, kind):
    steps = words(f"kind={class_of_device(AUDIO_VIDEO, minor, services=0x100)}")
    assert steps[0]["text"] == kind


@pytest.mark.covers("words")
@pytest.mark.parametrize("minor, kind", [
    (0b100000, "printer"), (0b010000, "scanner"), (0b001000, "camera"), (0b000100, "display"),
    (0b110000, "printer"), (0b001100, "camera"), (0b000000, "imaging device")])
def test_an_imaging_device_is_named_by_the_first_of_printer_scanner_camera_and_display_it_is(words, minor, kind):
    steps = words(f"kind={class_of_device(IMAGING, minor)}")
    assert steps[0]["text"] == kind


@pytest.mark.covers("words")
def test_a_signal_is_strong_from_minus_60_dbm_good_from_minus_75_and_weak_below(words):
    steps = words("signal=-30", "signal=-60", "signal=-61", "signal=-75", "signal=-76", "signal=-127", "signal=20")
    assert [step["text"] for step in steps] == ["strong", "strong", "good", "good", "weak", "weak", "strong"]


# A pairing's outcome and what the user types -----------------------------------------------------------------------


@pytest.mark.covers("words")
def test_a_page_timeout_asks_whether_the_device_is_in_pairing_mode_and_near(words):
    steps = words("status=0x04")
    assert steps[0]["known"] == "yes"
    assert steps[0]["text"] == "the device did not answer. Is it in pairing mode and near?"
    assert steps[0]["failed"] == "Not paired: the device did not answer. Is it in pairing mode and near?"


@pytest.mark.covers("words")
def test_an_authentication_failure_and_pairing_not_allowed_say_that_the_device_or_the_user_refused(words):
    steps = words("status=0x05", "status=0x18")
    assert steps[0]["text"].startswith("the device or you refused")
    assert steps[1]["text"] == "the device or you refused."


@pytest.mark.covers("words")
@pytest.mark.parametrize("status", [0x04, 0x05, 0x06, 0x08, 0x09, 0x0D, 0x0E, 0x0F, 0x10, 0x13, 0x14, 0x15, 0x16,
                                    0x17, 0x18, 0x1F, 0x22])
def test_every_status_a_user_can_cause_or_mend_has_a_sentence_that_ends_as_one(words, status):
    steps = words(f"status={status:#x}")
    assert steps[0]["known"] == "yes"
    assert steps[0]["text"][0].islower() and steps[0]["text"][-1] in ".?"
    assert steps[0]["failed"] == "Not paired: " + steps[0]["text"]


@pytest.mark.covers("words")
@pytest.mark.parametrize("status, shown", [(0x01, "01"), (0x0C, "0C"), (0x2A, "2A"), (0xFF, "FF"), (0x00, "00")])
def test_any_other_status_is_given_as_its_number_in_hexadecimal(words, status, shown):
    steps = words(f"status={status:#x}")
    assert steps[0]["known"] == "no"
    assert steps[0]["failed"] == f"Not paired: status {shown}."


@pytest.mark.covers("words")
def test_a_pairing_number_is_written_with_all_its_six_digits(words):
    steps = words("number=123456", "number=42", "number=0", "number=999999")
    assert [step["text"] for step in steps] == ["123456", "000042", "000000", "999999"]


@pytest.mark.covers("words")
def test_one_to_six_digits_are_a_passkey(words):
    steps = words(f"passkey={typed('123456')}", f"passkey={typed('7')}", f"passkey={typed('000042')}")
    assert [(step["valid"], step["number"]) for step in steps] == [("yes", "123456"), ("yes", "7"), ("yes", "42")]


@pytest.mark.covers("words")
@pytest.mark.parametrize("what", ["", "1234567", "12a4", " 123", "123 ", "-1", "12.5"])
def test_anything_else_is_no_passkey(words, what):
    steps = words(f"passkey={typed(what)}")
    assert steps[0]["valid"] == "no"


@pytest.mark.covers("words")
def test_a_pin_code_is_1_to_16_characters_of_any_kind(words):
    steps = words(f"pin={typed('0000')}", f"pin={typed('x')}", f"pin={typed('a' * 16)}", f"pin={typed('a' * 17)}",
                  f"pin={typed('')}", f"pin={typed('pass word ä')}")
    assert [step["valid"] for step in steps] == ["yes", "yes", "yes", "no", "no", "yes"]


# The list of the Prefs program -------------------------------------------------------------------------------------

IDLE, PAIRING, CONNECTING = range(3)        # enum WordsDoing
NOT_HEARD = 0xFFFFFFFF                      # WORDS_NOT_HEARD


def listed(name: str, address: str, rssi: int | None = None, flags: str = "-") -> str:
    """A device of a list step: its name, address, signal strength (None for none) and flags (p paired, c connected,
    s stale)."""
    return f"{name.encode('latin-1').hex()}:{address.replace(':', '')}:{'x' if rssi is None else rssi}:{flags}"


def order(words, *devices: str, unnamed: bool = False) -> list[int]:
    """The numbers of the devices the list shows, in the list's order."""
    step = words("list=" + ",".join([str(int(unnamed)), *devices]))[0]
    found = [int(number) for number in step["order"].split()]
    assert int(step["count"]) == len(found)
    return found


@pytest.mark.covers("words")
def test_a_device_is_of_the_type_classic_or_le(words):
    steps = words("type=0", "type=1")
    assert [step["text"] for step in steps] == ["Classic", "LE"]


@pytest.mark.covers("words")
def test_a_signal_has_one_of_three_levels_with_the_bounds_of_its_words(words):
    steps = words("level=-127", "level=-76", "level=-75", "level=-61", "level=-60", "level=20")
    assert [step["level"] for step in steps] == ["0", "0", "1", "1", "2", "2"]


@pytest.mark.covers("words")
@pytest.mark.parametrize("connected, paired, refused, guest, doing, text", [
    (0, 0, 0, 0, IDLE, ""), (0, 1, 0, 0, IDLE, "Paired"), (1, 1, 0, 0, IDLE, "Connected"),
    (1, 0, 0, 0, IDLE, "Connected"), (1, 0, 0, 1, IDLE, "Paired until disconnect"),
    (0, 0, 0, 1, IDLE, ""),                             # a guest that is gone is nothing
    (0, 0, 0, 0, PAIRING, "Pairing..."), (1, 0, 0, 0, PAIRING, "Pairing..."),
    (0, 1, 0, 0, CONNECTING, "Connecting..."),
    (0, 1, 1, 0, IDLE, "Key refused"), (1, 1, 1, 0, CONNECTING, "Key refused")])
def test_a_devices_state_names_what_the_user_must_act_on_then_what_is_under_way_then_what_is(
        words, connected, paired, refused, guest, doing, text):
    assert words(f"state={connected},{paired},{refused},{guest},{doing}")[0]["text"] == text


@pytest.mark.covers("words")
def test_the_services_harald_serves_have_words_and_an_unknown_service_has_none(words):
    steps = words(f"service={0x1124}", f"service={0x1812}", f"service={0x110B}", f"service={0x1101}")
    assert steps[0]["text"] == "keyboard and mouse input (HID)" and steps[0]["known"] == "yes"
    assert steps[1]["text"] == "keyboard and mouse input (HID over GATT)"
    assert steps[2]["text"] == "sound (speaker or headphones)"
    assert steps[3]["known"] == "no"


@pytest.mark.covers("words")
def test_when_a_device_was_last_heard_is_said_in_seconds_then_minutes(words):
    steps = words("heard=0", "heard=4", "heard=5", "heard=59", "heard=60", "heard=150", f"heard={NOT_HEARD}")
    assert [step["text"] for step in steps] == ["just now", "just now", "5 s ago", "59 s ago", "1 min ago",
                                                "2 min ago", "not since the stack was started"]


@pytest.mark.covers("words")
def test_connected_devices_are_listed_first_then_paired_ones_then_the_rest(words):
    devices = [listed("Speaker", "00:00:00:00:00:01", -40), listed("Mouse", "00:00:00:00:00:02", -90, "p"),
               listed("Keyboard", "00:00:00:00:00:03", -90, "pc"), listed("Phone", "00:00:00:00:00:04", -90, "c")]
    assert order(words, *devices) == [2, 3, 1, 0]       # the connected ones by name


@pytest.mark.covers("words")
def test_within_a_group_the_better_signal_level_comes_first_and_the_strength_within_a_level_does_not_count(words):
    devices = [listed("B", "00:00:00:00:00:01", -74), listed("A", "00:00:00:00:00:02", -61),
               listed("D", "00:00:00:00:00:03", -30), listed("C", "00:00:00:00:00:04", -80),
               listed("E", "00:00:00:00:00:05")]
    assert order(words, *devices) == [2, 1, 0, 3, 4]    # strong; good: A before B by name; weak; no signal


@pytest.mark.covers("words")
def test_names_are_ordered_without_regard_to_case_and_equal_names_by_address(words):
    devices = [listed("zeta", "00:00:00:00:00:01"), listed("Alpha", "00:00:00:00:00:02"),
               listed("alpha", "00:00:00:00:00:01"), listed("Beta", "00:00:00:00:00:09")]
    assert order(words, *devices) == [2, 1, 3, 0]


@pytest.mark.covers("words")
def test_devices_without_a_name_are_listed_only_on_request_and_then_after_the_named_of_their_level(words):
    devices = [listed("", "00:00:00:00:00:01", -50), listed("Named", "00:00:00:00:00:02", -50),
               listed("", "00:00:00:00:00:00", -50), listed("", "00:00:00:00:00:03", -50, "p")]
    assert order(words, *devices) == [3, 1]             # a paired device is listed whatever it lacks
    assert order(words, *devices, unnamed=True) == [3, 1, 2, 0]


@pytest.mark.covers("words")
def test_a_device_the_last_search_did_not_hear_leaves_the_list_unless_it_is_paired_or_connected(words):
    devices = [listed("Gone", "00:00:00:00:00:01", -50, "s"), listed("Paired", "00:00:00:00:00:02", None, "ps"),
               listed("Linked", "00:00:00:00:00:03", None, "cs"), listed("Here", "00:00:00:00:00:04", -50)]
    assert order(words, *devices, unnamed=True) == [2, 1, 3]


@pytest.mark.covers("words")
def test_an_empty_list_and_the_most_devices_a_step_takes_are_ordered(words):
    assert order(words) == []
    devices = [listed(f"N{number:02d}", "00:00:00:00:00:00") for number in reversed(range(12))]
    assert order(words, *devices) == list(reversed(range(12)))
