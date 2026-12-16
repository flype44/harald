# SPDX-License-Identifier: MPL-2.0
"""The bond file's format (library/bonds.c): a table of bonds to a file image and back. LogicBonds
(tests/logic/bonds.c) holds the table; the expected octets are built here from the format's description in
library/bonds.h: the mark "HBND", the version, the record count, records of tagged fields, an Adler-32
checksum, all big-endian."""
import struct
import zlib
from dataclasses import dataclass

import pytest

pytestmark = pytest.mark.logic

MARK = b"HBND"
VERSION = 1
HEADER_SIZE = 8
CHECKSUM_SIZE = 4
EMPTY_SIZE = HEADER_SIZE + CHECKSUM_SIZE
BONDS_MAX = 16                  # CORE_BONDS_MAX
NAME_MAX = 248                  # a name without its NUL
ADDRESS, KEY, KEY_TYPE, PIN_LENGTH, ADAPTER, NAME, CLASS = range(1, 8)      # enum BondField
SIZES = {ADDRESS: 6, KEY: 16, KEY_TYPE: 1, PIN_LENGTH: 1, ADAPTER: 6, CLASS: 3}


@dataclass
class Bond:
    """What one bond holds, as the file keeps it."""
    address: bytes = bytes.fromhex("010203040506")
    key: bytes = bytes(range(0x10, 0x20))
    key_type: int = 4
    pin_length: int = 0
    adapter: bytes = bytes.fromhex("a1a2a3a4a5a6")
    device_class: bytes = bytes.fromhex("040540")
    name: bytes = b"Keyboard"

    def step(self) -> str:
        """The add= step that puts it in the table."""
        return (f"add={self.address.hex()},{self.key.hex()},{self.key_type},{self.pin_length},"
                f"{self.adapter.hex()},{self.device_class.hex()},{self.name.hex()}")

    def fields(self) -> list[bytes]:
        """Its fields, in the order the encoder writes them."""
        return [field(ADDRESS, self.address), field(KEY, self.key), field(KEY_TYPE, bytes([self.key_type])),
                field(PIN_LENGTH, bytes([self.pin_length])), field(ADAPTER, self.adapter), field(NAME, self.name),
                field(CLASS, self.device_class)]

    def record(self) -> bytes:
        return record(*self.fields())


def field(tag: int, value: bytes) -> bytes:
    """One field: tag, length (16 bits), value."""
    return bytes([tag]) + struct.pack(">H", len(value)) + value


def record(*fields: bytes, length: int | None = None) -> bytes:
    """One record: its length (16 bits; @length when it is to be wrong), then its fields."""
    body = b"".join(fields)
    return struct.pack(">H", len(body) if length is None else length) + body


def sealed(body: bytes) -> bytes:
    """@body with its Adler-32 checksum, so that only what is in the body can be wrong."""
    return body + struct.pack(">I", zlib.adler32(body))


def image(*records: bytes, version: int = VERSION, count: int | None = None, mark: bytes = MARK,
          trailing: bytes = b"") -> bytes:
    """A file image: mark, version, record count (@count when it is to be wrong), the records, @trailing, and
    the checksum over all of it."""
    return sealed(mark + struct.pack(">HH", version, len(records) if count is None else count) + b"".join(records)
                  + trailing)


def bond_image(*bonds: Bond) -> bytes:
    """The image of a table of @bonds, as the format describes it."""
    return image(*(bond.record() for bond in bonds))


def table(step) -> list[Bond]:
    """The bonds a `table` step printed."""
    found = []
    for number in range(int(step["bonds"])):
        prefix = f"bond.{number}"
        pieces = []
        while f"{prefix}.name.{len(pieces)}" in step:
            pieces.append(bytes.fromhex(step[f"{prefix}.name.{len(pieces)}"]))
        name = b"".join(pieces)
        assert int(step[f"{prefix}.name_length"]) == len(name)
        found.append(Bond(bytes.fromhex(step[f"{prefix}.address"]), bytes.fromhex(step[f"{prefix}.key"]),
                          int(step[f"{prefix}.type"]), int(step[f"{prefix}.pin_length"]),
                          bytes.fromhex(step[f"{prefix}.adapter"]), bytes.fromhex(step[f"{prefix}.class"]), name))
    return found


def encoded(step) -> bytes:
    """The image an `encode` step printed."""
    pieces = []
    while f"image.{len(pieces)}" in step:
        pieces.append(bytes.fromhex(step[f"image.{len(pieces)}"]))
    data = b"".join(pieces)
    assert len(data) == int(step["length"])
    assert step["sum"] == str(zlib.adler32(data))
    return data


def decode(data: bytes) -> str:
    return f"decode={data.hex()}"


BONDS = [
    Bond(),
    Bond(bytes.fromhex("ffeeddccbbaa"), bytes(range(0xF0, 0x100)), 5, 0, bytes.fromhex("112233445566"),
         bytes.fromhex("000000"), b""),
    Bond(bytes.fromhex("000000000001"), bytes(16), 0, 16, bytes.fromhex("000000000000"), bytes.fromhex("ffffff"),
         b"x"),
]


def numbered(count: int) -> list[Bond]:
    """@count different bonds."""
    return [Bond(address=bytes([number] * 6), key=bytes([number ^ 0x5A] * 16), key_type=number % 8,
                 pin_length=number % 17, adapter=bytes([0xA0 + number] * 6), device_class=bytes([number, 5, 0x40]),
                 name=f"Device {number}".encode()) for number in range(count)]


# The image ---------------------------------------------------------------------------------------------------------


@pytest.mark.covers("bond file")
def test_an_empty_table_is_a_header_and_a_checksum_of_12_octets(bonds):
    steps = bonds("encode")
    assert steps[-1]["size"] == "12" and steps[-1]["length"] == "12"
    assert encoded(steps[-1]) == MARK + struct.pack(">HH", 1, 0) + struct.pack(">I", zlib.adler32(MARK + b"\0\x01\0\0"))
    assert encoded(steps[-1]) == image()
    assert len(image()) == EMPTY_SIZE


@pytest.mark.covers("bond file")
def test_an_empty_image_decodes_to_an_empty_table_and_clears_what_was_there(bonds):
    steps = bonds(BONDS[0].step(), BONDS[1].step(), decode(image()), "table")
    assert steps[1]["used"] == "2"
    assert steps[-2]["decoded"] == "yes" and steps[-2]["used"] == "0"
    assert steps[-1]["bonds"] == "0"
    assert steps[-2]["table.sum"] == bonds("clear")[-1]["table.sum"]


@pytest.mark.covers("bond file")
def test_one_bond_is_written_as_one_record_of_seven_fields_in_the_documented_order(bonds):
    bond = Bond()
    steps = bonds(bond.step(), "encode")
    expected = (MARK + struct.pack(">HH", 1, 1)
                + struct.pack(">H", 7 * 3 + 6 + 16 + 1 + 1 + 6 + len(bond.name) + 3)
                + b"\x01\x00\x06" + bond.address + b"\x02\x00\x10" + bond.key + b"\x03\x00\x01" + bytes([bond.key_type])
                + b"\x04\x00\x01" + bytes([bond.pin_length]) + b"\x05\x00\x06" + bond.adapter
                + b"\x06\x00\x08" + b"Keyboard" + b"\x07\x00\x03" + bond.device_class)
    assert encoded(steps[-1]) == sealed(expected)
    assert steps[-1]["size"] == str(len(expected) + CHECKSUM_SIZE)


@pytest.mark.covers("bond file")
def test_the_image_of_a_small_table_is_the_octets_the_format_describes(bonds):
    steps = bonds(*(bond.step() for bond in BONDS), "encode")
    assert encoded(steps[-1]) == bond_image(*BONDS)
    assert steps[-1]["size"] == str(len(bond_image(*BONDS)))


@pytest.mark.parametrize("count", [1, 2, 7, BONDS_MAX])
@pytest.mark.covers("bond file")
def test_a_table_written_and_read_back_is_the_same_table(bonds, count):
    original = numbered(count)
    steps = bonds(*(bond.step() for bond in original), "table", "encode", "clear", "table")
    assert table(steps[count]) == original
    data = encoded(steps[count + 1])
    assert steps[count + 3]["bonds"] == "0"
    steps = bonds("clear", decode(data), "table", "encode")
    assert steps[1]["decoded"] == "yes"
    assert table(steps[2]) == original
    assert encoded(steps[3]) == data


@pytest.mark.covers("bond file")
def test_every_field_of_a_bond_survives_with_its_extreme_values(bonds):
    extreme = Bond(bytes([0xFF] * 6), bytes([0xFF] * 16), 255, 255, bytes([0xFF] * 6), bytes([0xFF] * 3), b"\xff" * 10)
    zero = Bond(bytes(6), bytes(16), 0, 0, bytes(6), bytes(3), b"")
    steps = bonds(extreme.step(), zero.step(), "encode", "clear", "table")
    assert encoded(steps[2]) == bond_image(extreme, zero)
    steps = bonds(decode(bond_image(extreme, zero)), "table")
    assert table(steps[-1]) == [extreme, zero]


@pytest.mark.parametrize("name", [b"", b"A", "Müller's Maus".encode(), "名前のキーボード".encode(), "😀 Pad".encode(),
                                  b"x" * NAME_MAX, ("é" * (NAME_MAX // 2)).encode(), b"x" * (NAME_MAX - 1),
                                  bytes(range(1, 0x100))[:NAME_MAX]],
                         ids=["empty", "one", "umlaut", "japanese", "emoji", "248", "248-utf8", "247", "all-octets"])
@pytest.mark.covers("bond file")
def test_names_of_any_length_up_to_248_octets_round_trip_as_utf8_octets(bonds, name):
    original = Bond(name=name)
    steps = bonds(original.step(), "encode")
    data = encoded(steps[-1])
    assert data == bond_image(original)
    assert steps[-1]["size"] == str(len(data))
    steps = bonds(decode(data), "table")
    assert table(steps[-1]) == [original]


@pytest.mark.covers("bond file")
def test_a_name_is_written_up_to_its_first_nul(bonds):
    steps = bonds(Bond(name=b"Key\0board").step(), "encode")
    assert encoded(steps[1]) == bond_image(Bond(name=b"Key"))


@pytest.mark.covers("bond file")
def test_a_full_table_of_16_bonds_with_the_longest_names_round_trips(bonds):
    original = [Bond(address=bytes([number] * 6), name=bytes([0x41 + number]) * NAME_MAX) for number in range(BONDS_MAX)]
    steps = bonds(*(bond.step() for bond in original), "encode")
    data = encoded(steps[-1])
    assert len(data) == EMPTY_SIZE + BONDS_MAX * (2 + 7 * 3 + 6 + 16 + 1 + 1 + 6 + NAME_MAX + 3) == 4876
    assert data == bond_image(*original)
    steps = bonds(decode(data), "table")
    assert steps[0]["decoded"] == "yes" and table(steps[1]) == original


@pytest.mark.covers("bond file")
def test_a_table_with_holes_is_written_with_the_bonds_in_use_in_slot_order(bonds):
    original = numbered(5)
    steps = bonds(*(bond.step() for bond in original), "drop=1", "drop=3", "encode")
    assert encoded(steps[-1]) == bond_image(original[0], original[2], original[4])
    assert steps[-1]["size"] == str(len(bond_image(original[0], original[2], original[4])))


@pytest.mark.covers("bond file")
def test_a_table_read_back_fills_the_first_slots_and_empties_the_rest(bonds):
    steps = bonds(*(bond.step() for bond in numbered(5)), decode(bond_image(*BONDS[:2])), "table")
    assert steps[-2]["used"] == "2"
    assert steps[-1]["bond.0.slot"] == "0" and steps[-1]["bond.1.slot"] == "1" and steps[-1]["bonds"] == "2"
    assert table(steps[-1]) == BONDS[:2]


@pytest.mark.covers("bond file")
def test_the_slots_given_limit_what_is_written_and_read(bonds):
    steps = bonds(*(bond.step() for bond in numbered(4)), "slots=2", "encode", "slots=16", "encode")
    assert encoded(steps[-3]) == bond_image(*numbered(2)[:2])
    assert encoded(steps[-1]) == bond_image(*numbered(4))


# Too small a buffer -------------------------------------------------------------------------------------------------


@pytest.mark.parametrize("shortfall", [1, 2, 5, 12, 71, 1000], ids=lambda value: f"{value}-short")
@pytest.mark.covers("bond file")
def test_encoding_into_a_buffer_that_is_too_small_gives_0(bonds, shortfall):
    steps = bonds(BONDS[0].step(), BONDS[1].step(), "encode")
    size = int(steps[-1]["size"])
    steps = bonds(BONDS[0].step(), BONDS[1].step(), f"small={max(size - shortfall, 0)}")
    assert steps[-1]["length"] == "0"


@pytest.mark.parametrize("size", [0, 1, 4, 8, 11])
@pytest.mark.covers("bond file")
def test_not_even_an_empty_table_is_written_into_less_than_12_octets(bonds, size):
    steps = bonds(f"small={size}")
    assert steps[-1]["length"] == "0"


@pytest.mark.covers("bond file")
def test_a_buffer_of_exactly_the_size_is_enough_and_gets_the_whole_image(bonds):
    steps = bonds(*(bond.step() for bond in BONDS), "encode")
    size = int(steps[-1]["size"])
    steps = bonds(*(bond.step() for bond in BONDS), f"small={size}", f"small={size + 100}", "small=12")
    assert [step["length"] for step in steps[-3:]] == [str(size), str(size), "0"]
    assert steps[-3]["sum"] == steps[-2]["sum"] == str(zlib.adler32(bond_image(*BONDS)))


@pytest.mark.covers("bond file")
def test_an_empty_table_fits_exactly_12_octets(bonds):
    steps = bonds("small=12", "small=11")
    assert steps[0]["length"] == "12" and steps[0]["sum"] == str(zlib.adler32(image()))
    assert steps[1]["length"] == "0"


# What decoding refuses ------------------------------------------------------------------------------------------


def assert_refused(bonds, *images: bytes, setup=(BONDS[0], BONDS[1])) -> None:
    """Every image is refused and the table is as it was."""
    steps = bonds(*(bond.step() for bond in setup), *(decode(data) for data in images))
    before, steps = steps[len(setup) - 1], steps[len(setup):]
    assert [step["decoded"] for step in steps] == ["no"] * len(images)
    assert all(step["table.sum"] == before["table.sum"] and step["used"] == before["used"] for step in steps)


GOOD = bond_image(Bond(name=b"Pad"))


@pytest.mark.parametrize("mark", [b"hbnd", b"HBNE", b"IBND", b"\0\0\0\0", b"HBN", b"DNBH"])
@pytest.mark.covers("bond file")
def test_a_wrong_mark_is_refused_with_the_table_as_it_was(bonds, mark):
    assert_refused(bonds, image(Bond(name=b"Pad").record(), mark=mark))


@pytest.mark.parametrize("version", [0, 2, 3, 0x0100, 0xFFFF])
@pytest.mark.covers("bond file")
def test_a_wrong_version_is_refused_with_the_table_as_it_was(bonds, version):
    assert_refused(bonds, image(Bond(name=b"Pad").record(), version=version))


@pytest.mark.covers("bond file")
def test_a_wrong_checksum_is_refused_with_the_table_as_it_was(bonds):
    sums = [GOOD[:-4] + struct.pack(">I", zlib.adler32(GOOD[:-4]) ^ mask) for mask in (1, 0x10000, 0x80000000)]
    assert_refused(bonds, *sums, GOOD[:-4] + bytes(4), GOOD[:-4] + b"\xff" * 4)


@pytest.mark.covers("bond file")
def test_the_good_image_of_these_tests_is_taken(bonds):
    steps = bonds(BONDS[1].step(), decode(GOOD), "table")
    assert steps[1]["decoded"] == "yes"
    assert table(steps[2]) == [Bond(name=b"Pad")]


@pytest.mark.covers("bond file")
def test_every_single_flipped_bit_of_an_image_is_refused_with_the_table_as_it_was(bonds):
    flipped = [bytes(GOOD[position] ^ (1 << bit) if index == position else GOOD[index] for index in range(len(GOOD)))
               for position in range(len(GOOD)) for bit in range(8)]
    assert len(flipped) == len(GOOD) * 8
    assert_refused(bonds, *flipped)


@pytest.mark.covers("bond file")
def test_an_image_cut_to_any_shorter_length_is_refused_with_the_table_as_it_was(bonds):
    assert_refused(bonds, *(GOOD[:length] for length in range(len(GOOD))))


@pytest.mark.covers("bond file")
def test_an_image_cut_short_and_sealed_again_is_refused_for_what_is_missing(bonds):
    body = GOOD[:-CHECKSUM_SIZE]
    assert_refused(bonds, *(sealed(body[:length]) for length in range(len(body))))


@pytest.mark.covers("bond file")
def test_an_image_with_octets_added_at_the_end_is_refused(bonds):
    assert_refused(bonds, GOOD + b"\0", GOOD[:-4] + b"\0" + GOOD[-4:], GOOD + bytes(4))


@pytest.mark.covers("bond file")
def test_a_record_count_larger_than_the_table_is_refused(bonds):
    assert_refused(bonds, bond_image(*numbered(BONDS_MAX + 1)))
    assert_refused(bonds, image(numbered(1)[0].record(), count=BONDS_MAX + 1))
    steps = bonds(BONDS[0].step(), "slots=1", decode(bond_image(*numbered(2))), "table")
    assert steps[-2]["decoded"] == "no" and steps[-2]["table.sum"] == steps[1]["table.sum"]
    assert table(steps[-1]) == [BONDS[0]]


@pytest.mark.covers("bond file")
def test_a_table_of_exactly_16_bonds_is_taken(bonds):
    steps = bonds(decode(bond_image(*numbered(BONDS_MAX))), "table")
    assert steps[0]["decoded"] == "yes" and table(steps[1]) == numbered(BONDS_MAX)


@pytest.mark.parametrize("count", [1, 2, 3, 0xFFFF], ids=["one", "two", "three", "all-ones"])
@pytest.mark.covers("bond file")
def test_a_record_count_that_is_not_the_number_of_records_is_refused(bonds, count):
    records = [Bond().record(), Bond(address=bytes(6)).record()]
    assert_refused(bonds, image(*records, count=count) if count != 2 else image(*records[:1], count=count))


@pytest.mark.covers("bond file")
def test_a_record_count_of_zero_over_a_file_that_has_records_is_refused_as_trailing_octets(bonds):
    assert_refused(bonds, image(Bond().record(), count=0))


@pytest.mark.covers("bond file")
def test_a_record_without_an_address_is_refused(bonds):
    fields = Bond().fields()
    assert_refused(bonds, image(record(*fields[1:])), image(record(fields[1])), image(record()),
                   image(record(field(0x20, b"ab"), fields[1])))


@pytest.mark.covers("bond file")
def test_a_record_without_a_key_is_refused(bonds):
    fields = Bond().fields()
    assert_refused(bonds, image(record(fields[0], *fields[2:])), image(record(fields[0])),
                   image(record(fields[0], field(0x20, b"ab"))))


@pytest.mark.covers("bond file")
def test_one_bad_record_among_good_ones_refuses_the_whole_file(bonds):
    fields = Bond().fields()
    good = [bond.record() for bond in numbered(3)]
    assert_refused(bonds, image(*good, record(*fields[1:])), image(record(*fields[1:]), *good),
                   image(good[0], record(*fields[:1], *fields[2:]), good[2]))


WRONG_SIZES = {
    "address-5": (ADDRESS, 5), "address-7": (ADDRESS, 7), "address-0": (ADDRESS, 0),
    "key-15": (KEY, 15), "key-17": (KEY, 17), "key-0": (KEY, 0),
    "key-type-0": (KEY_TYPE, 0), "key-type-2": (KEY_TYPE, 2),
    "pin-length-0": (PIN_LENGTH, 0), "pin-length-2": (PIN_LENGTH, 2),
    "adapter-5": (ADAPTER, 5), "adapter-7": (ADAPTER, 7),
    "class-2": (CLASS, 2), "class-4": (CLASS, 4), "class-0": (CLASS, 0),
    "name-249": (NAME, 249), "name-250": (NAME, 250), "name-1000": (NAME, 1000),
}


@pytest.mark.parametrize("case", WRONG_SIZES)
@pytest.mark.covers("bond file")
def test_a_known_field_of_the_wrong_length_is_refused(bonds, case):
    tag, size = WRONG_SIZES[case]
    fields = [field(tag, bytes(size)) if field_[0] == tag else field_ for field_ in Bond().fields()]
    assert_refused(bonds, image(record(*fields)))


@pytest.mark.covers("bond file")
def test_a_name_of_248_octets_is_taken_and_one_of_249_is_not(bonds):
    steps = bonds(decode(bond_image(Bond(name=b"n" * NAME_MAX))), "table")
    assert steps[0]["decoded"] == "yes" and table(steps[1])[0].name == b"n" * NAME_MAX
    assert_refused(bonds, bond_image(Bond(name=b"n" * (NAME_MAX + 1))))


@pytest.mark.parametrize("delta", [1, 2, 100, 0xFFFF - 100], ids=["one", "two", "hundred", "far"])
@pytest.mark.covers("bond file")
def test_a_record_longer_than_what_is_left_of_the_file_is_refused(bonds, delta):
    body = b"".join(Bond().fields())
    assert_refused(bonds, image(record(*Bond().fields(), length=len(body) + delta)))
    assert_refused(bonds, image(Bond().record(), record(*Bond(address=bytes(6)).fields(), length=len(body) + delta)))


@pytest.mark.covers("bond file")
def test_a_record_shorter_than_its_fields_is_refused(bonds):
    body = b"".join(Bond().fields())
    assert_refused(bonds, *(image(record(*Bond().fields(), length=length)) for length in (0, 1, 2, 3, 9, len(body) - 1)))


@pytest.mark.covers("bond file")
def test_a_field_that_runs_past_the_end_of_its_record_is_refused(bonds):
    fields = Bond().fields()
    assert_refused(bonds, image(record(*fields[:2], b"\x06\x00\x20ab")), image(record(*fields, b"\x09\x00\x05ab")),
                   image(record(*fields[:2], b"\x09")), image(record(*fields[:2], b"\x09\x00")),
                   image(record(*fields[:2], b"\x09\xff\xff")))


@pytest.mark.covers("bond file")
def test_octets_after_the_last_record_are_refused_even_with_a_right_checksum(bonds):
    assert_refused(bonds, image(Bond().record(), trailing=b"\0"), image(Bond().record(), trailing=b"\x01\x02\x03"),
                   image(Bond().record(), trailing=bytes(100)), image(trailing=b"\0"), image(trailing=bytes(8)))


@pytest.mark.covers("bond file")
def test_a_record_that_leaves_octets_in_its_own_length_unaccounted_for_is_refused(bonds):
    fields = Bond().fields()
    assert_refused(bonds, image(record(*fields, b"\x00")), image(record(*fields, b"\x00\x00")))


@pytest.mark.covers("bond file")
def test_a_refused_image_leaves_an_empty_table_empty_and_a_full_one_full(bonds):
    steps = bonds(decode(GOOD[:-1]), *(bond.step() for bond in numbered(BONDS_MAX)), decode(GOOD[:-1]), "table")
    assert steps[0]["decoded"] == "no" and steps[0]["used"] == "0"
    assert steps[-2]["decoded"] == "no" and steps[-2]["used"] == str(BONDS_MAX)
    assert table(steps[-1]) == numbered(BONDS_MAX)


@pytest.mark.covers("bond file")
def test_a_refused_image_does_not_stop_the_next_good_one(bonds):
    steps = bonds(decode(GOOD[:-1]), decode(GOOD), "table")
    assert [steps[0]["decoded"], steps[1]["decoded"]] == ["no", "yes"]
    assert table(steps[2]) == [Bond(name=b"Pad")]


# What decoding takes -------------------------------------------------------------------------------------------


@pytest.mark.parametrize("tag", [0, 12, 13, 100, 200, 255])
@pytest.mark.covers("bond file")
def test_a_field_with_an_unknown_tag_is_passed_over(bonds, tag):
    fields = Bond().fields()
    data = image(record(fields[0], field(tag, b"later version"), *fields[1:], field(tag, b"")))
    steps = bonds(decode(data), "table")
    assert steps[0]["decoded"] == "yes" and table(steps[1]) == [Bond()]


@pytest.mark.covers("bond file")
def test_an_unknown_field_as_large_as_a_record_can_be_is_passed_over(bonds):
    fields = Bond().fields()
    big = field(200, bytes(range(256)) * 200)
    steps = bonds(decode(image(record(*fields, big))), "table")
    assert steps[0]["decoded"] == "yes" and table(steps[1]) == [Bond()]


@pytest.mark.covers("bond file")
def test_a_record_with_only_unknown_fields_and_the_two_that_count_is_taken_with_the_rest_empty(bonds):
    fields = Bond().fields()
    data = image(record(fields[0], fields[1], field(200, b"x")))
    steps = bonds(decode(data), "table")
    assert steps[0]["decoded"] == "yes"
    assert table(steps[1]) == [Bond(key_type=0, pin_length=0, adapter=bytes(6), device_class=bytes(3), name=b"")]


@pytest.mark.parametrize("order", ["reversed", "rotated", "swapped-ends", "name-first", "class-first"])
@pytest.mark.covers("bond file")
def test_the_fields_of_a_record_may_come_in_any_order(bonds, order):
    fields = Bond().fields()
    arranged = {"reversed": fields[::-1], "rotated": fields[3:] + fields[:3],
                "swapped-ends": [fields[-1], *fields[1:-1], fields[0]],
                "name-first": [fields[5], *fields[:5], fields[6]], "class-first": [fields[6], *fields[:6]]}[order]
    steps = bonds(decode(image(record(*arranged))), "table")
    assert steps[0]["decoded"] == "yes" and table(steps[1]) == [Bond()]


@pytest.mark.covers("bond file")
def test_each_record_takes_its_own_fields_whatever_order_the_others_use(bonds):
    first, second = numbered(2)
    steps = bonds(decode(image(record(*first.fields()), record(*second.fields()[::-1]))), "table")
    assert table(steps[1]) == [first, second]


@pytest.mark.parametrize("missing", [KEY_TYPE, PIN_LENGTH, ADAPTER, NAME, CLASS])
@pytest.mark.covers("bond file")
def test_a_record_may_leave_out_any_field_but_the_address_and_the_key(bonds, missing):
    fields = [field_ for field_ in Bond().fields() if field_[0] != missing]
    steps = bonds(decode(image(record(*fields))), "table")
    expected = Bond(**{{KEY_TYPE: "key_type", PIN_LENGTH: "pin_length", ADAPTER: "adapter", NAME: "name",
                        CLASS: "device_class"}[missing]: {KEY_TYPE: 0, PIN_LENGTH: 0, ADAPTER: bytes(6), NAME: b"",
                                                          CLASS: bytes(3)}[missing]})
    assert steps[0]["decoded"] == "yes" and table(steps[1]) == [expected]


@pytest.mark.covers("bond file")
def test_a_record_of_nothing_but_an_empty_name_and_the_required_fields_is_a_bond_with_no_name(bonds):
    fields = Bond().fields()
    steps = bonds(decode(image(record(fields[0], fields[1], field(NAME, b"")))), "table")
    assert table(steps[1])[0].name == b""


@pytest.mark.covers("bond file")
def test_what_the_encoder_writes_the_decoder_reads_for_every_bond_of_a_full_table(bonds):
    original = numbered(BONDS_MAX)
    steps = bonds(*(bond.step() for bond in original), "encode")
    data = encoded(steps[-1])
    steps = bonds(decode(data), "encode")
    assert encoded(steps[-1]) == data


@pytest.mark.covers("bond file")
def test_a_second_name_in_one_record_replaces_the_first_whole(bonds):
    data = image(record(*Bond(name=b"ABCDEF").fields(), field(NAME, b"xy")))
    steps = bonds(decode(data), "table")
    assert steps[0]["decoded"] == "yes" and table(steps[1]) == [Bond(name=b"xy")]


SERVICE, DATA = 8, 9            # enum BondField: a service asked for, a service's data
SERVICES_MAX, DATA_MAX, DATA_SIZE = 8, 2, 1024


def service(uuid: int, present: bool) -> bytes:
    """A service field: the 16-bit UUID, then whether the device has it."""
    return field(SERVICE, struct.pack(">HB", uuid, 1 if present else 0))


def data(tag: int, octets: bytes) -> bytes:
    """A data field: the 16-bit tag, then the data."""
    return field(DATA, struct.pack(">H", tag) + octets)


@pytest.mark.covers("bond file")
def test_the_services_asked_for_and_the_services_data_round_trip_after_the_seven_fields(bonds):
    extras = [service(0x1124, True), service(0x110B, False), data(0x1124, bytes(range(200))), data(0x1200, b"\x01")]
    original = image(record(*Bond().fields(), *extras))
    steps = bonds(decode(original), "encode", "table")
    assert steps[0]["decoded"] == "yes" and encoded(steps[1]) == original
    assert table(steps[2]) == [Bond()]


@pytest.mark.covers("bond file")
def test_a_full_set_of_services_and_the_largest_data_blocks_round_trip(bonds):
    extras = [service(0x1100 + number, number % 2 == 0) for number in range(SERVICES_MAX)]
    extras += [data(0x1124 + number, bytes([number + 1]) * DATA_SIZE) for number in range(DATA_MAX)]
    original = image(record(*Bond().fields(), *extras))
    steps = bonds(decode(original), "encode")
    assert steps[0]["decoded"] == "yes" and encoded(steps[1]) == original


@pytest.mark.covers("bond file")
def test_a_service_or_a_data_tag_given_twice_keeps_the_later_one(bonds):
    twice = image(record(*Bond().fields(), service(0x1124, False), service(0x1124, True), data(7, b"old"),
                         data(7, b"newer")))
    once = image(record(*Bond().fields(), service(0x1124, True), data(7, b"newer")))
    steps = bonds(decode(twice), "encode")
    assert steps[0]["decoded"] == "yes" and encoded(steps[1]) == once


@pytest.mark.parametrize("extras", [
    [field(SERVICE, b"\x11\x24")],                                          # no "present" octet
    [field(SERVICE, b"\x11\x24\x01\x00")],                                  # one octet too many
    [service(0x1100 + number, True) for number in range(SERVICES_MAX + 1)],  # more than a bond remembers
    [field(DATA, b"\x11\x24")],                                             # a tag and no data
    [field(DATA, b"\x11")],                                                 # not even a tag
    [data(1, bytes(DATA_SIZE + 1))],                                         # more than a block holds
    [data(number + 1, b"x") for number in range(DATA_MAX + 1)],              # more blocks than a bond holds
], ids=["service-short", "service-long", "services-9", "data-empty", "data-no-tag", "data-1025", "data-3"])
@pytest.mark.covers("bond file")
def test_a_service_or_data_field_that_does_not_fit_refuses_the_whole_file(bonds, extras):
    steps = bonds(Bond(name=b"kept").step(), decode(image(record(*Bond().fields(), *extras))), "table")
    assert steps[1]["decoded"] == "no" and table(steps[2]) == [Bond(name=b"kept")]


# An LE device's bond -------------------------------------------------------------------------------------------

LE = 10                         # BOND_FIELD_LE
LE_RANDOM_KIND = 2              # CORE_ADDRESS_LE_RANDOM
RANDOM = bytes(range(0x30, 0x38))
IDENTITY = bytes(range(0x40, 0x50))
KEYBOARD = 0x03C1


def le_field(kind=LE_RANDOM_KIND, flags=3, key_size=16, diversifier=0x1234, appearance=KEYBOARD) -> bytes:
    """The LE field as the format describes it."""
    return field(LE, bytes([kind, flags, key_size]) + struct.pack(">H", diversifier) + RANDOM + IDENTITY +
                 struct.pack(">H", appearance))


def le_step(slot=0, kind=LE_RANDOM_KIND, flags=3) -> str:
    return f"le={slot},{kind},{flags},16,{0x1234},{KEYBOARD},{RANDOM.hex()},{IDENTITY.hex()}"


@pytest.mark.covers("bond file")
def test_the_bond_of_an_le_device_carries_its_keys_in_a_field_of_its_own_after_the_seven(bonds):
    steps = bonds(BONDS[0].step(), le_step(), "encode", "clear", "table")
    assert encoded(steps[2]) == image(record(*BONDS[0].fields(), le_field()))
    back = bonds(decode(encoded(steps[2])), "table")[1]
    assert table(back) == [BONDS[0]]
    assert back.group("bond.0") | {"kind": str(LE_RANDOM_KIND), "flags": "3", "key_size": "16",
                                   "diversifier": str(0x1234), "appearance": str(KEYBOARD), "random": RANDOM.hex(),
                                   "identity": IDENTITY.hex()} == back.group("bond.0")


@pytest.mark.covers("bond file")
def test_the_wish_to_reconnect_is_not_written_with_an_le_bond(bonds):
    steps = bonds(BONDS[0].step(), le_step(flags=7), "encode")
    assert encoded(steps[2]) == image(record(*BONDS[0].fields(), le_field(flags=3)))


@pytest.mark.covers("bond file")
def test_that_the_device_refused_its_key_is_written_with_an_le_bond_and_read_back(bonds):
    steps = bonds(BONDS[0].step(), le_step(flags=15), "encode")
    assert encoded(steps[2]) == image(record(*BONDS[0].fields(), le_field(flags=11)))
    assert bonds(decode(encoded(steps[2])), "table")[1]["bond.0.flags"] == "11"


@pytest.mark.covers("bond file")
def test_a_bond_without_the_le_field_is_a_classic_device(bonds):
    steps = bonds(decode(bond_image(BONDS[0])), "table")
    assert "bond.0.kind" not in steps[1]


@pytest.mark.parametrize("data", [le_field()[3:-1], le_field()[3:] + b"\0", bytes([0]) + le_field()[4:],
                                  bytes([3]) + le_field()[4:]], ids=["short", "long", "classic-kind", "unknown-kind"])
@pytest.mark.covers("bond file")
def test_an_le_field_of_the_wrong_size_or_kind_is_refused(bonds, data):
    assert_refused(bonds, image(record(*BONDS[0].fields(), field(LE, data))))
