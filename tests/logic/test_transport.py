# SPDX-License-Identifier: MPL-2.0
"""btuart.device's portable parts: the receive framing of the UART transport layer
(transport/btuart/h4.c; Core Specification Volume 4 Part A, and the packet layouts of Part E 5.4)
and the ring of whole packets (transport/btuart/ring.c). The chip's own packet types are those of
docs/device-behaviour/controllers.md, 4.2."""
import pytest

from emu68test.vamos import listed

pytestmark = pytest.mark.logic

ACL, SYNCHRONOUS, EVENT, ISO = 2, 3, 4, 5
PAYLOAD_MAX = 1024              # H4_PAYLOAD_MAX
ERRORS_MAX = 64                 # H4_ERRORS_MAX
LENGTH_SIZE = 2                 # RING_LENGTH_SIZE
EVENT_RESET_COMPLETE = bytes.fromhex("040e0401030c00")


def acl(payload: bytes, handle: int = 0x2001) -> bytes:
    """An ACL data packet as the line carries it."""
    return bytes([ACL]) + handle.to_bytes(2, "little") + len(payload).to_bytes(2, "little") + payload


def event(code: int, parameters: bytes) -> bytes:
    """An event as the line carries it."""
    return bytes([EVENT, code, len(parameters)]) + parameters


def packets(step) -> list[bytes]:
    """The packets the framer delivered in a step."""
    return [bytes.fromhex(text) for text in listed(step.facts, "packet")]


@pytest.mark.covers("h4_init", "h4_feed")
def test_a_whole_event_is_delivered_with_its_type_octet(transport):
    step = transport(f"feed={EVENT_RESET_COMPLETE.hex()}")[0]
    assert packets(step) == [EVENT_RESET_COMPLETE] and step["errors"] == "0"


def test_packets_that_arrive_together_are_delivered_one_by_one_in_order(transport):
    first, second, third = event(0x0E, b"\x01\x03\x0c\x00"), acl(bytes(range(20))), event(0x13, b"\x01\x01\x20\x01\x00")
    step = transport(f"feed={(first + second + third).hex()}")[0]
    assert packets(step) == [first, second, third]


@pytest.mark.parametrize("cut", [1, 2, 3, 4, 5, 9])
def test_a_packet_split_anywhere_is_delivered_when_its_last_octet_arrives(transport, cut):
    packet = acl(bytes(range(10)))
    steps = transport(f"feed={packet[:cut].hex()}", f"feed={packet[cut:].hex()}")
    assert packets(steps[0]) == [] and packets(steps[1]) == [packet]


def test_a_packet_that_arrives_an_octet_at_a_time_is_delivered_once(transport):
    packet = event(0x0E, bytes(range(12)))
    steps = transport(*[f"feed={octet:02x}" for octet in packet])
    assert [len(packets(step)) for step in steps] == [0] * (len(packet) - 1) + [1]
    assert packets(steps[-1]) == [packet]


def test_packets_without_parameters_are_delivered(transport):
    empty_event, empty_acl = bytes([EVENT, 0x0F, 0]), acl(b"")
    assert packets(transport(f"feed={(empty_event + empty_acl).hex()}")[0]) == [empty_event, empty_acl]


@pytest.mark.parametrize("kind,header", [(SYNCHRONOUS, bytes.fromhex("0100")), (ISO, bytes.fromhex("0100"))])
def test_synchronous_and_isochronous_packets_are_framed_by_their_own_headers(transport, kind, header):
    payload = bytes(range(7))
    length = bytes([len(payload)]) if kind == SYNCHRONOUS else len(payload).to_bytes(2, "little")
    packet = bytes([kind]) + header + length + payload
    assert packets(transport(f"feed={(packet + EVENT_RESET_COMPLETE).hex()}")[0]) == [packet, EVENT_RESET_COMPLETE]


def test_the_longest_data_packet_is_taken_and_a_run_of_them_stays_in_step(transport):
    step = transport(f"run={ACL},{PAYLOAD_MAX},4")[0]
    assert step["packets"] == "4" and step["intact"] == "4" and step["errors"] == "0"


def test_a_length_no_packet_may_have_is_an_error(transport):
    oversized = bytes([ACL, 0x01, 0x20]) + (PAYLOAD_MAX + 1).to_bytes(2, "little")
    step = transport(f"feed={oversized.hex()}")[0]
    assert packets(step) == [] and step["errors"] == "1"


@pytest.mark.parametrize("octet", [0x01, 0x06, 0x08, 0x80, 0xFF])
def test_an_octet_that_is_no_packet_type_is_an_error_and_the_next_octet_is_tried(transport, octet):
    step = transport(f"feed={(bytes([octet]) + EVENT_RESET_COMPLETE).hex()}")[0]
    assert packets(step) == [EVENT_RESET_COMPLETE] and step["errors"] == "1" and step["lost"] == "no"


def test_the_chip_s_own_packet_types_are_passed_over_without_an_error(transport):
    diagnostics = bytes([0x07]) + bytes(range(63))
    stream = diagnostics + b"\x00" + EVENT_RESET_COMPLETE + b"\x31\x34" + EVENT_RESET_COMPLETE
    step = transport(f"feed={stream.hex()}")[0]
    assert packets(step) == [EVENT_RESET_COMPLETE] * 2 and step["errors"] == "0"


def test_a_passed_over_packet_may_arrive_in_pieces(transport):
    diagnostics = bytes([0x07]) + bytes([0x04] * 63)        # its octets look like packet types
    steps = transport(f"feed={diagnostics[:30].hex()}", f"feed={(diagnostics[30:] + EVENT_RESET_COMPLETE).hex()}")
    assert packets(steps[1]) == [EVENT_RESET_COMPLETE] and steps[1]["errors"] == "0"


@pytest.mark.covers("h4_lost", "h4_errors")
def test_a_run_of_errors_means_the_stream_is_lost_and_a_packet_in_between_does_not(transport):
    garbage = "ff" * (ERRORS_MAX - 1)
    steps = transport(f"feed={garbage}", f"feed={EVENT_RESET_COMPLETE.hex()}", f"feed={garbage}", "feed=ff")
    assert [step["lost"] for step in steps] == ["no", "no", "no", "yes"]
    assert steps[-1]["errors"] == str(2 * ERRORS_MAX - 1)


@pytest.mark.covers("h4_reset")
def test_a_reset_drops_the_partial_packet_and_forgets_the_run_of_errors(transport):
    partial = acl(bytes(range(10)))[:6]
    steps = transport("feed=" + "ff" * ERRORS_MAX, f"feed={partial.hex()}", "reset",
                      f"feed={EVENT_RESET_COMPLETE.hex()}")
    assert steps[1]["lost"] == "yes" and steps[2]["lost"] == "no"
    assert packets(steps[3]) == [EVENT_RESET_COMPLETE]
    assert steps[3]["errors"] == str(ERRORS_MAX)            # the count of all errors stays


@pytest.mark.covers("ring_init", "ring_put", "ring_next", "ring_take")
def test_packets_come_out_of_the_ring_whole_and_in_the_order_they_went_in(transport):
    first, second = EVENT_RESET_COMPLETE, acl(bytes(range(5)))
    steps = transport(f"put={first.hex()}", f"put={second.hex()}", "take", "take", "take")
    assert steps[0]["put"] == "yes" and steps[0]["next"] == str(len(first))
    assert bytes.fromhex(steps[2]["taken"]) == first and steps[2]["next"] == str(len(second))
    assert bytes.fromhex(steps[3]["taken"]) == second and steps[3]["next"] == "0"
    assert steps[4]["length"] == "0"


def test_a_packet_that_does_not_fit_whole_is_refused_and_the_ring_is_as_it_was(transport):
    steps = transport("ring=32", "fill=20", "fill=9", "fill=8", "take", "take")
    assert [steps[index]["put"] for index in (1, 2, 3)] == ["yes", "no", "yes"]     # 22 + 10 of 32 octets
    assert [steps[index]["length"] for index in (4, 5)] == ["20", "8"]
    assert steps[4]["counting"] == "yes" and steps[5]["counting"] == "yes"


def test_an_empty_packet_is_refused(transport):
    assert transport("put=")[0]["put"] == "no"


def test_packets_wrap_around_the_end_of_the_storage_intact(transport):
    script = ["ring=64"]
    for _ in range(40):                                     # 23 octets a turn through 64: every offset is crossed
        script += ["fill=21", "take"]
    steps = transport(*script)
    taken = steps[2::2]
    assert all(step["length"] == "21" and step["counting"] == "yes" for step in taken)
    assert all(step["put"] == "yes" for step in steps[1::2])


def test_the_ring_takes_exactly_what_its_storage_holds(transport):
    steps = transport("ring=64", f"fill={64 - LENGTH_SIZE}", "fill=1", "take", f"fill={64 - LENGTH_SIZE + 1}")
    assert steps[1]["put"] == "yes" and steps[2]["put"] == "no" and steps[3]["counting"] == "yes"
    assert steps[4]["put"] == "no"


@pytest.mark.covers("ring_clear")
def test_a_packet_can_be_dropped_and_the_ring_cleared(transport):
    steps = transport("fill=10", "fill=12", "drop", "take", "fill=5", "fill=6", "clear", "take")
    assert steps[2]["length"] == "10" and steps[3]["length"] == "12"
    assert steps[6]["next"] == "0" and steps[7]["length"] == "0"
