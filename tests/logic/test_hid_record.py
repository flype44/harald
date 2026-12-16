# SPDX-License-Identifier: MPL-2.0
"""The HID host's knowledge of a device: reading its HID service record (hid/record.c; Human Interface Device
Profile 1.1.1, 5.3), the capacities a descriptor must fit, and the block kept with the bond (hid/cache.c), whose
layout the tests build from its description."""
import struct

import pytest

from hidsupport import (APPLICATION, BLOCK_MAX, BLOCK_OVERHEAD, BOOT_KEYBOARD, BOOT_MOUSE, COLLECTION, COMBO,
                        CONSTANT, DATA_ARRAY, DATA_VARIABLE, DESCRIPTOR_MAX, END_COLLECTION, FIRST, GENERIC_DESKTOP,
                        INPUT, KEY_A, KEYBOARD, KEYBOARD_DEVICE, LOGICAL_MAXIMUM, LOGICAL_MINIMUM, PSM_CONTROL,
                        PSM_INTERRUPT, REPORT_COUNT, REPORT_DESCRIPTOR, REPORT_ID, REPORT_SIZE, USAGE, USAGE_MAXIMUM,
                        USAGE_MINIMUM, USAGE_PAGE, answer, block, class_descriptor, flags, incoming, item, items,
                        open_call, opened, present, record, report, services)
from support import SDP_TEXT, SDP_URL, attributes, boolean, element, nil, seq, text, u8, u16, u32, uuid16

pytestmark = pytest.mark.logic

CONTROL, INTERRUPT = FIRST, FIRST + 1
FIELDS_MAX, USAGES_MAX, COLLECTIONS_MAX, REPORTS_MAX = 64, 96, 32, 32     # HID_HOST_FIELDS and the rest
PHYSICAL_DESCRIPTOR = 0x23
KEY_REPORT = bytes([0, 0, KEY_A, 0, 0, 0, 0, 0])
KEY_DOWN = [f"key 1 {KEY_A} down"]


def learnt(hid, *records: bytes):
    """The steps after a new device's answer of @records: the answer's step, and hid_host_device()."""
    steps = hid(present(1), services(1, *records), "device=0")
    return steps[1], steps[2].group("device")


def accepted(step) -> bool:
    """Whether the answer made the device known: the host went on to open its control channel."""
    return step.calls[-1:] == [open_call(1, PSM_CONTROL, CONTROL)] and "notify 1 refused" not in step.calls


def refused(step) -> bool:
    return step.calls == ["notify 1 refused"]


def padded(length: int) -> bytes:
    """A keyboard's descriptor of exactly @length octets: the boot keyboard's, with Usage Page items that change
    nothing before its end."""
    filler = length - len(BOOT_KEYBOARD)
    assert filler >= 2
    wide = item(USAGE_PAGE, KEYBOARD, 2) if filler % 2 else b""          # three octets, to make an odd length
    return BOOT_KEYBOARD[:-1] + item(USAGE_PAGE, KEYBOARD) * ((filler - len(wide)) // 2) + wide + BOOT_KEYBOARD[-1:]


def with_fields(count: int) -> bytes:
    """A descriptor with @count fields: so many one-bit inputs, each an item of its own."""
    return items((USAGE_PAGE, GENERIC_DESKTOP), (USAGE, KEYBOARD_DEVICE), (COLLECTION, APPLICATION),
                 (USAGE_PAGE, KEYBOARD), (LOGICAL_MINIMUM, 0), (LOGICAL_MAXIMUM, 1), (REPORT_SIZE, 1),
                 (REPORT_COUNT, 1)) + items((USAGE, KEY_A), (INPUT, DATA_VARIABLE)) * count + item(END_COLLECTION)


def with_usages(count: int) -> bytes:
    """A descriptor with one field of @count Usage items."""
    return items((USAGE_PAGE, GENERIC_DESKTOP), (USAGE, KEYBOARD_DEVICE), (COLLECTION, APPLICATION),
                 (USAGE_PAGE, KEYBOARD), (LOGICAL_MINIMUM, 0), (LOGICAL_MAXIMUM, 1), (REPORT_SIZE, 1),
                 (REPORT_COUNT, count)) + item(USAGE, KEY_A) * count + items((INPUT, DATA_VARIABLE), (END_COLLECTION,))


def with_collections(count: int) -> bytes:
    """A descriptor of @count collections, one inside the other, around one field."""
    return (items((USAGE_PAGE, GENERIC_DESKTOP), (USAGE, KEYBOARD_DEVICE)) + item(COLLECTION, APPLICATION) * count
            + items((USAGE_PAGE, KEYBOARD), (USAGE, KEY_A), (LOGICAL_MINIMUM, 0), (LOGICAL_MAXIMUM, 1),
                    (REPORT_SIZE, 1), (REPORT_COUNT, 1), (INPUT, DATA_VARIABLE)) + item(END_COLLECTION) * count)


def with_reports(count: int) -> bytes:
    """A descriptor of @count input reports, each with an ID and one field."""
    body = b"".join(items((REPORT_ID, number), (USAGE, KEY_A), (INPUT, DATA_VARIABLE))
                    for number in range(1, count + 1))
    return items((USAGE_PAGE, GENERIC_DESKTOP), (USAGE, KEYBOARD_DEVICE), (COLLECTION, APPLICATION),
                 (USAGE_PAGE, KEYBOARD), (LOGICAL_MINIMUM, 0), (LOGICAL_MAXIMUM, 1), (REPORT_SIZE, 1),
                 (REPORT_COUNT, 1)) + body + item(END_COLLECTION)


# The record's attributes ------------------------------------------------------------------------------------------


@pytest.mark.parametrize("virtual_cable", [False, True])
@pytest.mark.parametrize("reconnect", [False, True])
@pytest.mark.parametrize("connectable", [False, True])
@pytest.mark.parametrize("boot", [False, True])
@pytest.mark.covers("hid_host_services", "hid_host_device")
def test_the_four_flags_of_a_record_are_read(hid, virtual_cable, reconnect, connectable, boot):
    step, device = learnt(hid, record(BOOT_KEYBOARD, virtual_cable=virtual_cable, reconnect=reconnect,
                                      connectable=connectable, boot=boot))
    assert accepted(step)
    assert int(device["flags"]) == flags(virtual_cable, reconnect, connectable, boot)


@pytest.mark.covers("hid_host_services", "hid_host_device")
def test_subclass_country_and_parser_version_are_read(hid):
    _, device = learnt(hid, record(BOOT_KEYBOARD, subclass=0xC0, country=13, parser=0x0100 + 0x23))
    assert (device["subclass"], device["country"], device["parser_version"]) == ("192", "13", str(0x0123))


@pytest.mark.covers("hid_host_services")
def test_a_record_with_nothing_but_its_descriptor_is_an_ordinary_reconnecting_device(hid):
    step, device = learnt(hid, record(BOOT_KEYBOARD, virtual_cable=None, reconnect=None, connectable=None, boot=None,
                                      subclass=None, country=None, parser=None))
    assert accepted(step)
    assert int(device["flags"]) == flags(virtual_cable=False, reconnect=True, connectable=False, boot=False)
    assert (device["subclass"], device["country"], device["parser_version"]) == ("0", "0", str(0x0100))


@pytest.mark.parametrize("value", [u8(1), u16(1), text("true"), nil(), seq(boolean(True)), element(5, b"")],
                         ids=["u8", "u16", "text", "nil", "sequence", "empty-boolean"])
@pytest.mark.covers("hid_host_services")
def test_a_flag_of_another_type_than_a_boolean_has_its_default(hid, value):
    more = tuple((identifier, value) for identifier in (0x0204, 0x0205, 0x020D, 0x020E))
    step, device = learnt(hid, record(BOOT_KEYBOARD, virtual_cable=None, reconnect=None, boot=None, more=more))
    assert accepted(step)
    assert int(device["flags"]) == flags(virtual_cable=False, reconnect=True, connectable=False, boot=False)


@pytest.mark.parametrize("value", [boolean(True), u32(0x10203), text("x"), seq(u8(1))],
                         ids=["boolean", "u32", "text", "sequence"])
@pytest.mark.covers("hid_host_services")
def test_a_number_of_another_type_than_a_short_unsigned_one_has_its_default(hid, value):
    more = ((0x0201, value), (0x0202, value), (0x0203, value))
    step, device = learnt(hid, record(BOOT_KEYBOARD, subclass=None, country=None, parser=None, more=more))
    assert accepted(step)
    assert (device["subclass"], device["country"], device["parser_version"]) == ("0", "0", str(0x0100))


@pytest.mark.covers("hid_host_services")
def test_attributes_the_host_does_not_know_are_passed_over(hid):
    more = ((0x0207, seq(seq(u16(0x0409), u16(0x0100)))), (0x0208, boolean(True)), (0x020C, u16(0x1F40)),
            (0x7777, seq(text("anything"), seq(nil()))))
    step, _ = learnt(hid, record(BOOT_KEYBOARD, more=more))
    assert accepted(step)


# The descriptor list ----------------------------------------------------------------------------------------------


@pytest.mark.covers("hid_host_services", "HidHostOps.store")
def test_the_report_descriptor_is_found_behind_a_physical_descriptor_and_extra_elements_are_passed_over(hid):
    descriptors = seq(class_descriptor(PHYSICAL_DESCRIPTOR, b"\x01\x02\x03"),
                      seq(u8(REPORT_DESCRIPTOR), element(SDP_TEXT, BOOT_KEYBOARD), u16(7), text("more")),
                      class_descriptor(REPORT_DESCRIPTOR, BOOT_MOUSE))
    step, _ = learnt(hid, record(None, descriptors=descriptors))
    assert accepted(step)
    assert step.block == block(BOOT_KEYBOARD)


@pytest.mark.covers("hid_host_services")
def test_the_first_record_with_a_report_descriptor_is_the_one(hid):
    step, device = learnt(hid, attributes((0x0001, seq(uuid16(0x1200)))), record(None, country=9),
                          record(BOOT_MOUSE, country=7), record(BOOT_KEYBOARD, country=8))
    assert accepted(step) and device["country"] == "7"
    assert step.block == block(BOOT_MOUSE, country=7)


@pytest.mark.covers("hid_host_services")
def test_only_the_first_eight_records_of_an_answer_are_looked_at(hid):
    empty = attributes((0x0001, seq(uuid16(0x1124))))
    step, _ = learnt(hid, *[empty] * 7, record(BOOT_MOUSE))
    assert accepted(step)
    step, _ = learnt(hid, *[empty] * 8, record(BOOT_MOUSE))
    assert refused(step)


@pytest.mark.parametrize("descriptors", [
    seq(), nil(), u8(REPORT_DESCRIPTOR), text("descriptor"),
    seq(u8(REPORT_DESCRIPTOR), element(SDP_TEXT, BOOT_KEYBOARD)),
    seq(seq(u8(REPORT_DESCRIPTOR))),
    seq(seq(element(SDP_TEXT, BOOT_KEYBOARD), u8(REPORT_DESCRIPTOR))),
    seq(seq(u16(REPORT_DESCRIPTOR + 0x100), element(SDP_TEXT, BOOT_KEYBOARD))),
    seq(seq(boolean(True), element(SDP_TEXT, BOOT_KEYBOARD))),
    seq(seq(u8(REPORT_DESCRIPTOR), element(SDP_URL, BOOT_KEYBOARD))),
    seq(seq(u8(REPORT_DESCRIPTOR), seq(element(SDP_TEXT, BOOT_KEYBOARD)))),
    seq(seq(u8(REPORT_DESCRIPTOR), element(SDP_TEXT, b""))),
    seq(class_descriptor(PHYSICAL_DESCRIPTOR, BOOT_KEYBOARD)),
    seq(class_descriptor(0x21, BOOT_KEYBOARD), class_descriptor(0x24, BOOT_KEYBOARD)),
], ids=["empty-list", "nil", "no-list", "text", "list-not-nested", "type-only", "data-first", "wrong-type-value",
        "type-no-number", "data-a-url", "data-a-sequence", "empty-descriptor", "physical-only", "reserved-types"])
@pytest.mark.covers("hid_host_services", "HID_HOST_NOTICE_REFUSED")
def test_a_record_without_a_report_descriptor_of_the_profiles_shape_refuses_the_device(hid, descriptors):
    step, device = learnt(hid, record(None, descriptors=descriptors))
    assert refused(step) and device["state"] == "refused"


@pytest.mark.parametrize("lists", [b"", b"\x00", u8(1), text("no records"), seq(), seq(u8(1), u8(2)),
                                   seq(seq()), seq(seq(u16(0x0206))), bytes([0x35, 0xFF]), bytes([0x37, 0xFF, 0xFF]),
                                   bytes(64), bytes([0xFF]) * 64],
                         ids=["nothing", "nil", "a-number", "a-text", "no-record", "records-no-sequences",
                              "empty-record", "id-without-value", "length-past-the-end", "long-length-cut",
                              "zeroes", "ones"])
@pytest.mark.covers("hid_host_services", "HID_HOST_NOTICE_REFUSED")
def test_an_answer_that_is_no_list_of_records_refuses_the_device(hid, lists):
    steps = hid(present(1), f"services=1:{lists.hex()}")
    assert refused(steps[1])


@pytest.mark.covers("hid_host_services")
def test_an_answer_cut_off_anywhere_is_refused_or_read_and_never_read_past(hid):
    whole = answer(record(BOOT_MOUSE, more=((0x0100, text("Mouse")),)))
    script = []
    for length in range(len(whole)):
        script += [present(1), f"services=1:{whole[:length].hex()}", "gone=1"]
    steps = hid(*script, present(1), f"services=1:{whole.hex()}")
    assert all(refused(step) for step in steps[1:-2:3])       # the native build's sanitizers watch every read
    assert accepted(steps[-1])


@pytest.mark.covers("hid_host_services")
def test_an_answer_with_a_trailing_element_behind_its_records_is_read(hid):
    steps = hid(present(1), f"services=1:{(answer(record(BOOT_MOUSE)) + u8(1) + bytes(9)).hex()}")
    assert accepted(steps[1])


# The descriptor ---------------------------------------------------------------------------------------------------


@pytest.mark.parametrize("descriptor", [
    BOOT_KEYBOARD[:-1], BOOT_KEYBOARD + item(END_COLLECTION), BOOT_KEYBOARD[:10], bytes([0xFE]), bytes([0x85, 0x00]),
    items((USAGE_PAGE, KEYBOARD), (USAGE_MINIMUM, 9), (USAGE_MAXIMUM, 4), (REPORT_SIZE, 8), (REPORT_COUNT, 1),
          (INPUT, DATA_ARRAY)),
    items((USAGE_PAGE, KEYBOARD), (USAGE, KEY_A), (LOGICAL_MINIMUM, 5), (LOGICAL_MAXIMUM, 1), (REPORT_SIZE, 8),
          (REPORT_COUNT, 1), (INPUT, DATA_VARIABLE)),
], ids=["collection-left-open", "collection-closed-twice", "cut-inside", "cut-in-a-long-item", "report-id-zero",
        "usage-maximum-below-minimum", "logical-maximum-below-minimum"])
@pytest.mark.covers("hid_host_services", "HID_HOST_NOTICE_REFUSED")
def test_a_descriptor_that_does_not_parse_refuses_the_device(hid, descriptor):
    step, _ = learnt(hid, record(descriptor))
    assert refused(step)


@pytest.mark.parametrize("build, most", [(with_fields, FIELDS_MAX), (with_usages, USAGES_MAX),
                                         (with_collections, COLLECTIONS_MAX), (with_reports, REPORTS_MAX)],
                         ids=["fields", "usages", "collections", "reports"])
@pytest.mark.covers("hid_host_services", "HID_HOST_NOTICE_REFUSED")
def test_a_descriptor_that_fills_a_table_is_taken_and_one_entry_more_refuses_the_device(hid, build, most):
    step, _ = learnt(hid, record(build(most)))
    assert accepted(step)
    step, device = learnt(hid, record(build(most + 1)))
    assert refused(step) and device["state"] == "refused"


@pytest.mark.covers("hid_host_services", "HID_HOST_NOTICE_REFUSED")
def test_the_longest_descriptor_is_taken_and_a_longer_one_refuses_the_device(hid):
    step, _ = learnt(hid, record(padded(DESCRIPTOR_MAX)))
    assert accepted(step)
    step, _ = learnt(hid, record(padded(DESCRIPTOR_MAX + 1)))
    assert refused(step)


@pytest.mark.covers("hid_host_services")
def test_a_descriptor_that_parses_but_has_no_input_the_host_translates_refuses_the_device(hid):
    step = hid(present(1), services(1, record(item(USAGE_PAGE, KEYBOARD))))[1]
    assert refused(step)


@pytest.mark.covers("hid_host_services", "HidHostOps.store")
def test_a_key_arrays_maxima_written_the_wrong_way_round_are_mended_before_parsing_and_keeping(hid):
    swapped = items((USAGE_PAGE, GENERIC_DESKTOP), (USAGE, KEYBOARD_DEVICE), (COLLECTION, APPLICATION),
                    (REPORT_SIZE, 8), (REPORT_COUNT, 6), (USAGE_PAGE, KEYBOARD), (USAGE_MINIMUM, 0))
    swapped += bytes([USAGE_MAXIMUM | 2, 0x00, 0xFF]) + item(LOGICAL_MINIMUM, 0)
    swapped += bytes([LOGICAL_MAXIMUM | 2, 0x00, 0xFF])
    mended = swapped[:-8] + item(USAGE_MAXIMUM, 255, 2) + item(LOGICAL_MINIMUM, 0) + item(LOGICAL_MAXIMUM, 255, 2)
    tail = items((INPUT, DATA_ARRAY), (END_COLLECTION,))
    steps = hid(present(1), services(1, record(swapped + tail)), opened(CONTROL), opened(INTERRUPT),
                report(INTERRUPT, bytes([KEY_A, 0xE1, 0, 0, 0, 0])))
    assert steps[1].block == block(mended + tail)
    assert steps[4].calls == ["key 1 225 down", f"key 1 {KEY_A} down"]


# The block kept with the bond -------------------------------------------------------------------------------------


@pytest.mark.parametrize("descriptor", [BOOT_KEYBOARD, BOOT_MOUSE, COMBO], ids=["keyboard", "mouse", "combo"])
@pytest.mark.covers("HidHostOps.store", "hid_host_services")
def test_what_was_learnt_is_kept_with_the_bond_in_the_blocks_layout(hid, descriptor):
    step, _ = learnt(hid, record(descriptor, virtual_cable=True, reconnect=False, connectable=True, boot=True,
                                 subclass=0x80, country=33, parser=0x0111))
    kept = block(descriptor, flag_bits=flags(True, False, True, True), subclass=0x80, country=33, parser=0x0111)
    assert step.calls[0] == f"store 1 {len(kept)}"
    assert step.block == kept and len(kept) == BLOCK_OVERHEAD + len(descriptor)


@pytest.mark.covers("hid_host_present", "HidHostOps.store")
def test_a_device_is_known_from_the_block_the_host_stored_as_it_was_from_its_record(hid):
    first = hid(present(1), services(1, record(COMBO, connectable=True, boot=True, country=13)), "device=0")
    again = hid(present(1, first[1].block), "device=0", incoming(1, PSM_CONTROL, 7), incoming(1, PSM_INTERRUPT, 8),
                report(8, bytes([1]) + KEY_REPORT))
    assert again[0].calls == []                 # nothing is asked and nothing stored again
    known, recalled = first[2].group("device"), again[1].group("device")
    assert {key: recalled[key] for key in ("flags", "subclass", "country", "parser_version")} == \
           {key: known[key] for key in ("flags", "subclass", "country", "parser_version")}
    assert again[4].calls == KEY_DOWN


@pytest.mark.covers("HidHostOps.store", "hid_host_services")
def test_a_block_that_would_be_larger_than_a_bond_keeps_is_not_kept_and_the_device_works_without(hid):
    fits = BLOCK_MAX - BLOCK_OVERHEAD
    steps = hid(present(1), services(1, record(padded(fits))), "gone=1",
                present(1), services(1, record(padded(fits + 1))), opened(FIRST + 1), opened(FIRST + 2),
                report(FIRST + 2, KEY_REPORT))
    assert steps[1].calls[0] == f"store 1 {BLOCK_MAX}" and len(steps[1].block) == BLOCK_MAX
    assert steps[4].calls == ["store 1 0", open_call(1, PSM_CONTROL, FIRST + 1)]    # a stale block is removed
    assert steps[7].calls == KEY_DOWN


@pytest.mark.covers("hid_host_present")
def test_a_device_whose_block_was_not_kept_is_asked_again_on_every_connection(hid):
    steps = hid(present(1), services(1, record(padded(DESCRIPTOR_MAX))), "gone=1", present(1))
    assert steps[3].calls == ["query 1"]


@pytest.mark.parametrize("position", [0, 1, 2, 3, 4, 5, 6, 7, 8, 30, -5, -4, -3, -2, -1])
@pytest.mark.covers("hid_host_present")
def test_a_block_with_one_octet_changed_is_no_block_and_the_device_is_asked(hid, position):
    damaged = bytearray(block(BOOT_KEYBOARD))
    damaged[position] ^= 0x10
    steps = hid(present(1, bytes(damaged)), services(1, record(BOOT_KEYBOARD)))
    assert steps[0].calls == ["query 1"] and steps[0].wait == 0xFFFFFFFF
    assert steps[1].block == block(BOOT_KEYBOARD)               # and the answer replaces it


@pytest.mark.parametrize("version", [0, 2, 3, 0x7F, 0xFF])
@pytest.mark.covers("hid_host_present")
def test_a_block_of_another_version_is_no_block_though_it_is_sound(hid, version):
    steps = hid(present(1, block(BOOT_KEYBOARD, version=version)))
    assert steps[0].calls == ["query 1"]


@pytest.mark.parametrize("kept", [
    b"", b"\x01", block(BOOT_KEYBOARD)[:BLOCK_OVERHEAD - 1], block(BOOT_KEYBOARD)[:-1], block(BOOT_KEYBOARD) + b"\x00",
    block(BOOT_KEYBOARD, length=len(BOOT_KEYBOARD) - 1), block(BOOT_KEYBOARD, length=len(BOOT_KEYBOARD) + 1),
    block(BOOT_KEYBOARD, length=0xFFFF), block(b"")[:-4] + struct.pack(">I", 0), bytes(BLOCK_MAX),
    bytes([0xFF]) * BLOCK_MAX,
], ids=["empty", "one-octet", "shorter-than-a-header", "one-octet-short", "one-octet-long", "length-too-small",
        "length-too-large", "length-far-off", "wrong-checksum", "zeroes", "ones"])
@pytest.mark.covers("hid_host_present")
def test_a_block_of_the_wrong_length_or_checksum_is_no_block(hid, kept):
    steps = hid(present(1, kept))
    assert steps[0].calls == ["query 1"]


@pytest.mark.parametrize("descriptor", [b"", BOOT_KEYBOARD[:-1], with_fields(FIELDS_MAX + 1), bytes([0x85, 0x00])],
                         ids=["no-descriptor", "open-collection", "too-many-fields", "report-id-zero"])
@pytest.mark.covers("hid_host_present")
def test_a_sound_block_whose_descriptor_cannot_be_used_is_no_block(hid, descriptor):
    steps = hid(present(1, block(descriptor)), services(1, record(BOOT_MOUSE)), "device=0")
    assert steps[0].calls == ["query 1"]
    assert accepted(steps[1]) and steps[2].group("device")["state"] == "connecting"


@pytest.mark.covers("hid_host_present")
def test_the_largest_block_a_bond_keeps_is_read(hid):
    kept = block(padded(BLOCK_MAX - BLOCK_OVERHEAD))
    steps = hid(present(1, kept), incoming(1, PSM_CONTROL, 7), incoming(1, PSM_INTERRUPT, 8), report(8, KEY_REPORT))
    assert len(kept) == BLOCK_MAX and steps[0].calls == [] and steps[3].calls == KEY_DOWN


@pytest.mark.covers("hid_host_present", "hid_host_device")
def test_the_flags_of_a_block_are_the_devices(hid):
    script = []
    for bits in range(16):
        script += [present(1, block(BOOT_MOUSE, flag_bits=bits, subclass=0x80, country=5, parser=0x0100)),
                   "device=0", "gone=1"]
    steps = hid(*script)
    for bits in range(16):
        device = steps[3 * bits + 1].group("device")
        assert (device["flags"], device["subclass"], device["country"], device["parser_version"]) == \
               (str(bits), "128", "5", str(0x0100))
        # one that does not reconnect by itself is connected to at once
        assert (steps[3 * bits].calls == []) == bool(bits & 2)


@pytest.mark.covers("hid_host_present")
def test_constant_fields_and_padding_of_a_descriptor_take_no_part(hid):
    padding = items((USAGE_PAGE, GENERIC_DESKTOP), (USAGE, KEYBOARD_DEVICE), (COLLECTION, APPLICATION),
                    (USAGE_PAGE, KEYBOARD), (USAGE, KEY_A), (LOGICAL_MINIMUM, 0), (LOGICAL_MAXIMUM, 1),
                    (REPORT_SIZE, 1), (REPORT_COUNT, 1), (INPUT, CONSTANT | DATA_VARIABLE),
                    (REPORT_SIZE, 7), (INPUT, CONSTANT), (END_COLLECTION,))
    steps = hid(present(1, block(padding)), incoming(1, PSM_CONTROL, 7), incoming(1, PSM_INTERRUPT, 8),
                report(8, b"\xff"))
    assert steps[2].calls == ["notify 1 ready"] and steps[3].calls == []
