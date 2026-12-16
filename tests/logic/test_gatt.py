# SPDX-License-Identifier: MPL-2.0
"""The attribute protocol (core/att.c) and the GATT client (core/gatt.c): the MTU exchange both ways, the
searches for services, characteristics and descriptors over as many responses as the device needs, long reads,
writes, every way a request ends badly, the device's notifications and indications, a request that waits for a
free buffer, and what our server, which holds no attributes, answers the device."""
import struct
import zlib

import pytest

from gattsupport import (ARGUMENT, ATTRIBUTE_NOT_FOUND, ATTRIBUTE_NOT_LONG, BUSY, CHARACTERISTIC, CHARACTERISTICS,
                         COMMAND, CONFIRMATION, DESCRIPTORS, EXCHANGE_MTU_REQ, EXECUTE_WRITE_REQ,
                         FIND_BY_TYPE_VALUE_REQ, FIND_INFORMATION_REQ, FORMAT_16, FORMAT_128,
                         INSUFFICIENT_AUTHENTICATION, INVALID_HANDLE, INVALID_OFFSET, INVALID_PDU, MTU,
                         MULTIPLE_NOTIFICATION, OK, PREPARE_WRITE_REQ, PRIMARY_SERVICE, READ, READ_BLOB_REQ,
                         READ_BY_GROUP_TYPE_REQ, READ_BY_TYPE_REQ, READ_MULTIPLE_REQ, READ_MULTIPLE_RSP,
                         READ_MULTIPLE_VARIABLE_REQ, READ_REQ, REQUEST_NOT_SUPPORTED, SERVICES, SIGNED_WRITE_CMD,
                         STATUS_ERROR, STATUS_LINK_LOST, STATUS_MALFORMED, STATUS_OK, STATUS_TIMEOUT,
                         STATUS_TOO_LARGE, UNKNOWN, WRITE, WRITE_CMD, WRITE_REQ, alias, ask, att_out, att_rx,
                         characteristic, characteristics_response, confirmation, descriptor, done, entries,
                         error_response, exchange_request, exchange_response, find_by_type_value_request,
                         find_by_type_value_response, find_information_request, find_information_response,
                         gatt_linked, indication, notification, read_blob_request, read_blob_response,
                         read_by_group_type_request, read_by_group_type_response, read_by_type_request,
                         read_request, read_response, roomy, service, value_event, wire128, wire16, write,
                         write_command, write_request, write_response)
from support import DISCONNECT, LE_HANDLE, disconnection_complete, le_linked, linked, opcodes

pytestmark = pytest.mark.logic

RESPONSE_TIME = 30000                   # CORE_ATT_RESPONSE_TIME
RESULT_MAX = 1024                       # CORE_GATT_RESULT_MAX
VALUE_QUEUE = 8                         # CORE_GATT_VALUE_QUEUE
SERVICE_SIZE = 20                       # struct CoreGattService
CUSTOM = bytes.fromhex("6e400001b5a3f393e0a9e50e24dcca9e")    # a 128-bit UUID, most significant octet first
BATTERY, GAP = 0x180F, 0x1800           # 16-bit service UUIDs (Assigned Numbers)
LEVEL, CCCD, USER_DESCRIPTION = 0x2A19, 0x2902, 0x2901
SHOWN = 64                              # octets of a value LogicCore prints


def value_of(length: int) -> bytes:
    """A value of @length octets, counting up from 0."""
    return bytes(index % 256 for index in range(length))


@pytest.mark.covers("core_gatt_request", "core_gatt_result", "CORE_EVENT_GATT_DONE")
def test_the_link_offers_our_mtu_as_it_comes_up(core):
    steps = core(*le_linked(controller=roomy()))
    up = next(step for step in steps if "link_up=0,0x00" in step.events)
    assert up.sent == [att_out(bytes([EXCHANGE_MTU_REQ, MTU, 0]))]       # Client Rx MTU 247


@pytest.mark.covers("core_gatt_request", "core_gatt_result", "CORE_EVENT_GATT_DONE")
@pytest.mark.parametrize("peer, mtu", [(100, 100), (300, MTU), (23, 23), (10, 23)],
                         ids=["smaller", "larger", "default", "below-default"])
def test_the_mtu_is_the_smaller_of_the_two_and_never_below_the_default(core, peer, mtu):
    steps = core(*gatt_linked(ask(READ, 0x0030), att_rx(read_response(value_of(mtu - 1))),
                              att_rx(read_blob_response(b"")), "gatt_result=0",
                              write(0x0031, value_of(mtu - 3)), att_rx(write_response()),
                              write(0x0031, value_of(mtu - 2)), mtu=peer))
    read, full, short, result, fits, written, too_long = steps[-7:]
    assert read.sent == [att_out(read_request(0x0030))]
    assert full.sent == [att_out(read_blob_request(0x0030, mtu - 1))]    # a part of ATT_MTU - 1 may have more
    assert short.events == [done(STATUS_OK)]
    assert result["gatt.length"] == str(mtu - 1)
    assert fits["result"] == OK and fits.sent == [att_out(write_request(0x0031, value_of(mtu - 3)))]
    assert written.events == [done(STATUS_OK)]
    assert too_long["result"] == ARGUMENT and too_long.sent == []


@pytest.mark.covers("core_gatt_request")
def test_an_error_to_our_mtu_exchange_leaves_the_default(core):
    steps = core(*le_linked(att_rx(error_response(EXCHANGE_MTU_REQ, 0, REQUEST_NOT_SUPPORTED)), ask(READ, 0x0030),
                            att_rx(read_response(value_of(22))), controller=roomy()))
    assert steps[-1].sent == [att_out(read_blob_request(0x0030, 22))]


@pytest.mark.covers("core_gatt_request", "CORE_EVENT_GATT_DONE")
def test_a_request_made_during_the_mtu_exchange_waits_for_it(core):
    steps = core(*le_linked(ask(SERVICES), ask(SERVICES), att_rx(exchange_response(64)),
                            att_rx(read_by_group_type_response((0x0001, 0xFFFF, wire16(GAP)))), controller=roomy()))
    accepted, again, exchanged, found = steps[-4:]
    assert accepted["result"] == OK and accepted.sent == []
    assert again["result"] == BUSY
    assert exchanged.sent == [att_out(read_by_group_type_request(0x0001, 0xFFFF))]
    assert found.events == [done(STATUS_OK)]


@pytest.mark.covers("core_gatt_request")
def test_the_devices_own_mtu_exchange_is_answered_and_counts(core):
    steps = core(*le_linked(att_rx(exchange_request(50)), att_rx(error_response(EXCHANGE_MTU_REQ, 0, 0x06)),
                            ask(READ, 0x0030), att_rx(read_response(value_of(49))), controller=roomy()))
    answered = steps[-4]
    assert answered.sent == [att_out(exchange_response(MTU))]
    assert steps[-1].sent == [att_out(read_blob_request(0x0030, 49))]

    low = core(*le_linked(att_rx(exchange_request(10)), att_rx(exchange_response(MTU)), ask(READ, 0x0030),
                          att_rx(read_response(value_of(MTU - 1))), controller=roomy()))
    assert low[-4].sent == [att_out(exchange_response(MTU))]
    assert low[-1].sent == [att_out(read_blob_request(0x0030, MTU - 1))]   # a value below the default changes nothing

    cut = core(*le_linked(att_rx(bytes([EXCHANGE_MTU_REQ, 50])), controller=roomy()))
    assert cut[-1].sent == [att_out(error_response(EXCHANGE_MTU_REQ, 0, INVALID_PDU))]


@pytest.mark.covers("core_gatt_request", "core_gatt_result", "core_gatt_error", "CORE_EVENT_GATT_DONE")
def test_all_primary_services_are_found_over_several_responses(core):
    steps = core(*gatt_linked(ask(SERVICES),
                              att_rx(read_by_group_type_response((0x0001, 0x0005, wire16(GAP)),
                                                                 (0x0006, 0x0009, wire16(BATTERY)))),
                              att_rx(read_by_group_type_response((0x0010, 0x0020, wire128(CUSTOM)))),
                              att_rx(error_response(READ_BY_GROUP_TYPE_REQ, 0x0021, ATTRIBUTE_NOT_FOUND)),
                              "gatt_result=0"))
    start, first, second, end, result = steps[-5:]
    assert start["result"] == OK
    assert start.sent == [att_out(read_by_group_type_request(0x0001, 0xFFFF))]
    assert first.sent == [att_out(read_by_group_type_request(0x000A, 0xFFFF))]
    assert second.sent == [att_out(read_by_group_type_request(0x0021, 0xFFFF))]
    assert end.sent == [] and end.events == [done(STATUS_OK)]
    assert result["gatt.length"] == str(3 * SERVICE_SIZE) and result["gatt.error"] == "0"
    assert entries(result) == [service(0x0001, 0x0005, alias(GAP)), service(0x0006, 0x0009, alias(BATTERY)),
                               service(0x0010, 0x0020, CUSTOM)]


@pytest.mark.covers("core_gatt_request", "core_gatt_result")
def test_a_search_ends_with_a_group_that_reaches_the_last_handle_or_the_end_of_its_range(core):
    steps = core(*gatt_linked(ask(SERVICES), att_rx(read_by_group_type_response((0x0001, 0xFFFF, wire16(GAP)))),
                              "gatt_result=0", ask(SERVICES, 0x0001, 0x0010),
                              att_rx(read_by_group_type_response((0x0001, 0x0010, wire16(GAP))))))
    assert steps[-4].sent == [] and steps[-4].events == [done(STATUS_OK)]
    assert entries(steps[-3]) == [service(0x0001, 0xFFFF, alias(GAP))]
    assert steps[-2].sent == [att_out(read_by_group_type_request(0x0001, 0x0010))]
    assert steps[-1].sent == [] and steps[-1].events == [done(STATUS_OK)]


@pytest.mark.covers("core_gatt_request", "core_gatt_result")
@pytest.mark.parametrize("uuid, value", [(alias(BATTERY), wire16(BATTERY)), (CUSTOM, wire128(CUSTOM)),
                                         (alias(0x1234ABCD), wire128(alias(0x1234ABCD)))],
                         ids=["16-bit", "128-bit", "32-bit"])
def test_services_with_a_uuid_are_found_by_their_value(core, uuid, value):
    steps = core(*gatt_linked(ask(SERVICES, uuid=uuid), att_rx(find_by_type_value_response((0x0010, 0x001F))),
                              att_rx(find_by_type_value_response((0x0030, 0x0038), (0x0040, 0xFFFF))),
                              "gatt_result=0"))
    start, first, last, result = steps[-4:]
    assert start.sent == [att_out(find_by_type_value_request(0x0001, 0xFFFF, value))]
    assert first.sent == [att_out(find_by_type_value_request(0x0020, 0xFFFF, value))]
    assert last.sent == [] and last.events == [done(STATUS_OK)]
    assert entries(result) == [service(0x0010, 0x001F, uuid), service(0x0030, 0x0038, uuid),
                               service(0x0040, 0xFFFF, uuid)]


@pytest.mark.covers("core_gatt_request", "core_gatt_result", "CORE_EVENT_GATT_DONE")
@pytest.mark.parametrize("kind, opcode", [(SERVICES, READ_BY_GROUP_TYPE_REQ), (CHARACTERISTICS, READ_BY_TYPE_REQ),
                                          (DESCRIPTORS, FIND_INFORMATION_REQ)],
                         ids=["services", "characteristics", "descriptors"])
def test_a_search_that_finds_nothing_ends_well_with_nothing(core, kind, opcode):
    steps = core(*gatt_linked(ask(kind, 0x0010, 0x0020), att_rx(error_response(opcode, 0x0010, ATTRIBUTE_NOT_FOUND)),
                              "gatt_result=0"))
    assert steps[-2].events == [done(STATUS_OK)]
    assert steps[-1].group("gatt") == {"length": "0", "error": "0", "count": "0"}


@pytest.mark.covers("core_gatt_request", "core_gatt_result")
def test_the_characteristics_of_a_service_are_found_until_its_last_handle(core):
    steps = core(*gatt_linked(ask(CHARACTERISTICS, 0x0010, 0x0020),
                              att_rx(characteristics_response((0x0011, 0x02, 0x0012, wire16(LEVEL)),
                                                              (0x0013, 0x12, 0x0014, wire16(0x2A1A)))),
                              att_rx(characteristics_response((0x0015, 0x1A, 0x0016, wire128(CUSTOM)))),
                              att_rx(characteristics_response((0x0020, 0x04, 0x0021, wire16(0x2A1B)))),
                              "gatt_result=0"))
    start, first, second, last, result = steps[-5:]
    assert start.sent == [att_out(read_by_type_request(0x0010, 0x0020, wire16(CHARACTERISTIC)))]
    assert first.sent == [att_out(read_by_type_request(0x0014, 0x0020))]
    assert second.sent == [att_out(read_by_type_request(0x0016, 0x0020))]
    assert last.sent == [] and last.events == [done(STATUS_OK)]
    assert entries(result) == [characteristic(0x0011, 0x0012, 0x02, alias(LEVEL)),
                               characteristic(0x0013, 0x0014, 0x12, alias(0x2A1A)),
                               characteristic(0x0015, 0x0016, 0x1A, CUSTOM),
                               characteristic(0x0020, 0x0021, 0x04, alias(0x2A1B))]


@pytest.mark.covers("core_gatt_request", "core_gatt_result")
def test_the_descriptors_of_a_characteristic_are_found_in_both_formats(core):
    steps = core(*gatt_linked(ask(DESCRIPTORS, 0x0013, 0x0018),
                              att_rx(find_information_response(FORMAT_16, (0x0013, wire16(CCCD)),
                                                               (0x0014, wire16(USER_DESCRIPTION)))),
                              att_rx(find_information_response(FORMAT_128, (0x0015, wire128(CUSTOM)))),
                              att_rx(error_response(FIND_INFORMATION_REQ, 0x0016, ATTRIBUTE_NOT_FOUND)),
                              "gatt_result=0"))
    start, first, second, end, result = steps[-5:]
    assert start.sent == [att_out(find_information_request(0x0013, 0x0018))]
    assert first.sent == [att_out(find_information_request(0x0015, 0x0018))]
    assert second.sent == [att_out(find_information_request(0x0016, 0x0018))]
    assert end.events == [done(STATUS_OK)]
    assert entries(result) == [descriptor(0x0013, alias(CCCD)), descriptor(0x0014, alias(USER_DESCRIPTION)),
                               descriptor(0x0015, CUSTOM)]


@pytest.mark.covers("core_gatt_request", "core_gatt_result")
def test_a_long_value_is_read_in_parts_until_a_short_one(core):
    value = value_of(50)
    steps = core(*gatt_linked(ask(READ, 0x0030), att_rx(read_response(value[:22])),
                              att_rx(read_blob_response(value[22:44])), att_rx(read_blob_response(value[44:])),
                              "gatt_result=0", mtu=23))
    start, first, second, last, result = steps[-5:]
    assert start.sent == [att_out(read_request(0x0030))]
    assert first.sent == [att_out(read_blob_request(0x0030, 22))]
    assert second.sent == [att_out(read_blob_request(0x0030, 44))]
    assert last.sent == [] and last.events == [done(STATUS_OK)]
    assert result.group("gatt") == {"length": "50", "error": "0", "hex": value.hex(), "sum": str(zlib.adler32(value))}


@pytest.mark.covers("core_gatt_request", "core_gatt_result", "core_gatt_error")
@pytest.mark.parametrize("code", [ATTRIBUTE_NOT_LONG, INVALID_OFFSET], ids=["not-long", "invalid-offset"])
def test_a_read_blob_refused_as_not_long_or_past_the_end_ends_the_read_well(core, code):
    steps = core(*gatt_linked(ask(READ, 0x0030), att_rx(read_response(value_of(22))),
                              att_rx(error_response(READ_BLOB_REQ, 0x0030, code)), "gatt_result=0", mtu=23))
    assert steps[-2].events == [done(STATUS_OK)]
    assert steps[-1]["gatt.length"] == "22" and steps[-1]["gatt.error"] == "0"


@pytest.mark.covers("core_gatt_request", "core_gatt_result")
def test_a_short_or_empty_value_is_read_with_one_request(core):
    steps = core(*gatt_linked(ask(READ, 0x0030), att_rx(read_response(b"\x64")), "gatt_result=0",
                              ask(READ, 0x0031), att_rx(read_response(b"")), "gatt_result=0"))
    assert steps[-5].events == [done(STATUS_OK)] and steps[-5].sent == []
    assert steps[-4]["gatt.hex"] == "64"
    assert steps[-2].events == [done(STATUS_OK)] and steps[-1]["gatt.length"] == "0"


@pytest.mark.covers("core_gatt_request", "core_gatt_result", "CORE_EVENT_GATT_DONE")
def test_a_write_waits_for_its_response_and_a_command_ends_when_it_is_sent(core):
    steps = core(*gatt_linked(write(0x0040, b"\x01\x00"), att_rx(write_response()), "gatt_result=0",
                              write(0x0041, b"abc", answered=False), write(0x0042, b"", answered=False),
                              ask(READ, 0x0030)))
    asked, answered, result, command, empty, read = steps[-6:]
    assert asked["result"] == OK and asked.sent == [att_out(write_request(0x0040, b"\x01\x00"))]
    assert asked.events == []
    assert answered.events == [done(STATUS_OK)]
    assert result["gatt.length"] == "0"
    assert command.sent == [att_out(write_command(0x0041, b"abc"))] and command.events == [done(STATUS_OK)]
    assert empty.sent == [att_out(bytes([WRITE_CMD, 0x42, 0x00]))] and empty.events == [done(STATUS_OK)]
    assert read["result"] == OK


@pytest.mark.covers("core_gatt_request", "core_gatt_error", "core_gatt_result", "CORE_EVENT_GATT_DONE")
@pytest.mark.parametrize("call, opcode, code",
                         [(ask(READ, 0x0030), READ_REQ, INSUFFICIENT_AUTHENTICATION),
                          (ask(READ, 0x0030), READ_REQ, ATTRIBUTE_NOT_FOUND),
                          (ask(READ, 0x0030), READ_REQ, ATTRIBUTE_NOT_LONG),
                          (write(0x0040, b"\x01"), WRITE_REQ, 0x80),
                          (ask(SERVICES), READ_BY_GROUP_TYPE_REQ, 0x10)],
                         ids=["read-authentication", "read-not-found", "read-not-long", "write-application",
                              "services-unsupported-group"])
def test_any_other_error_ends_the_request_with_its_code(core, call, opcode, code):
    steps = core(*gatt_linked(call, att_rx(error_response(opcode, 0x0030, code)), "gatt_result=0"))
    assert steps[-2].events == [done(STATUS_ERROR)]
    assert steps[-1]["gatt.error"] == str(code) and steps[-1]["gatt.length"] == "0"


@pytest.mark.covers("core_gatt_request", "core_gatt_result", "CORE_EVENT_GATT_DONE")
@pytest.mark.parametrize("call, response",
                         [(ask(SERVICES), bytes([0x11, 5]) + struct.pack("<HH", 1, 5) + b"\x00"),
                          (ask(SERVICES), read_by_group_type_response((1, 5, wire16(GAP))) + b"\x00\x00\x00"),
                          (ask(SERVICES), bytes([0x11, 6])),
                          (ask(SERVICES), read_by_group_type_response((0x0010, 0x000F, wire16(GAP)))),
                          (ask(SERVICES, 0x0001, 0x0FFF), read_by_group_type_response((0x1000, 0x1010, wire16(GAP)))),
                          (ask(SERVICES), read_by_group_type_response((0x0020, 0x0028, wire16(GAP)),
                                                                      (0x0010, 0x0018, wire16(BATTERY)))),
                          (ask(SERVICES, uuid=alias(GAP)), find_by_type_value_response((1, 5)) + b"\x06"),
                          (ask(SERVICES, uuid=alias(GAP)), bytes([0x07])),
                          (ask(CHARACTERISTICS, 0x0010, 0x0020), bytes([0x09, 8]) + bytes(8)),
                          (ask(CHARACTERISTICS, 0x0010, 0x0020), characteristics_response((0x000F, 2, 0x10, b"\0\0"))),
                          (ask(DESCRIPTORS, 0x0010, 0x0020), bytes([0x05, 3]) + struct.pack("<HH", 0x10, CCCD)),
                          (ask(DESCRIPTORS, 0x0010, 0x0020), bytes([0x05, FORMAT_16, 0x10, 0x00, 0x02])),
                          (ask(READ, 0x0030), bytes([0x01, READ_REQ, 0x30, 0x00]))],
                         ids=["group-length", "group-leftover", "group-empty", "group-end-before-start",
                              "group-past-range", "group-backwards", "found-leftover", "found-empty",
                              "characteristic-length", "characteristic-before-range", "information-format",
                              "information-cut", "error-cut"])
def test_a_response_that_does_not_hold_together_is_malformed(core, call, response):
    steps = core(*gatt_linked(call, att_rx(response), "gatt_result=0"))
    assert steps[-2].events == [done(STATUS_MALFORMED)] and steps[-2].sent == []
    assert steps[-1]["gatt.length"] == "0"


@pytest.mark.covers("core_gatt_request", "CORE_EVENT_GATT_DONE")
def test_entries_that_do_not_move_the_search_on_are_malformed(core):
    services = core(*gatt_linked(ask(SERVICES), att_rx(read_by_group_type_response((0x0010, 0x001F, wire16(GAP)))),
                                 att_rx(read_by_group_type_response((0x0015, 0x0030, wire16(BATTERY))))))
    assert services[-1].events == [done(STATUS_MALFORMED)] and services[-1].sent == []

    characteristics = core(*gatt_linked(ask(CHARACTERISTICS, 0x0010, 0x0020),
                                        att_rx(characteristics_response((0x0012, 2, 0x0013, wire16(LEVEL)))),
                                        att_rx(characteristics_response((0x0012, 2, 0x0013, wire16(LEVEL))))))
    assert characteristics[-1].events == [done(STATUS_MALFORMED)]

    descriptors = core(*gatt_linked(ask(DESCRIPTORS, 0x0010, 0x0020),
                                    att_rx(find_information_response(FORMAT_16, (0x0012, wire16(CCCD)),
                                                                     (0x0012, wire16(CCCD))))))
    assert descriptors[-1].events == [done(STATUS_MALFORMED)]


@pytest.mark.covers("core_gatt_request", "core_gatt_result", "CORE_EVENT_GATT_DONE")
def test_more_services_than_the_result_holds_end_too_large_with_what_fitted(core):
    first = read_by_group_type_response(*[(handle, handle, wire16(handle)) for handle in range(1, 41)])
    second = read_by_group_type_response(*[(handle, handle, wire16(handle)) for handle in range(41, 53)])
    steps = core(*gatt_linked(ask(SERVICES), att_rx(first), att_rx(second), "gatt_result=0"))
    assert steps[-3].sent == [att_out(read_by_group_type_request(41, 0xFFFF))]
    assert steps[-2].events == [done(STATUS_TOO_LARGE)] and steps[-2].sent == []
    kept = RESULT_MAX // SERVICE_SIZE
    assert steps[-1]["gatt.count"] == str(kept) and steps[-1]["gatt.length"] == str(kept * SERVICE_SIZE)
    assert steps[-1][f"gatt.{kept - 1}"] == service(kept, kept, alias(kept))


@pytest.mark.covers("core_gatt_request", "core_gatt_result")
def test_a_value_longer_than_the_result_holds_ends_too_large_with_what_fitted(core):
    value = value_of(5 * (MTU - 1))
    parts = [value[offset:offset + MTU - 1] for offset in range(0, len(value), MTU - 1)]
    steps = core(*gatt_linked(ask(READ, 0x0030), att_rx(read_response(parts[0])),
                              *[att_rx(read_blob_response(part)) for part in parts[1:]], "gatt_result=0"))
    assert [step.sent for step in steps[-5:-2]] == [[att_out(read_blob_request(0x0030, offset * (MTU - 1)))]
                                                    for offset in range(2, 5)]
    assert steps[-2].events == [done(STATUS_TOO_LARGE)] and steps[-2].sent == []
    assert steps[-1]["gatt.length"] == str(RESULT_MAX)
    assert steps[-1]["gatt.sum"] == str(zlib.adler32(value[:RESULT_MAX]))


@pytest.mark.covers("core_gatt_request", "CORE_EVENT_GATT_DONE")
def test_a_response_that_does_not_answer_the_request_under_way_is_ignored(core):
    steps = core(*gatt_linked(att_rx(read_response(b"\x01")), ask(SERVICES), att_rx(read_response(b"\x01")),
                              att_rx(write_response()), att_rx(error_response(READ_REQ, 0x0001, ATTRIBUTE_NOT_FOUND)),
                              att_rx(bytes([0x01])), att_rx(exchange_response(100)),
                              att_rx(read_by_group_type_response((0x0001, 0xFFFF, wire16(GAP)))),
                              att_rx(error_response(READ_BY_GROUP_TYPE_REQ, 0x0001, ATTRIBUTE_NOT_FOUND))))
    nothing_out, start, *strays, answer, late = steps[-9:]
    assert nothing_out.sent == [] and nothing_out.events == []
    assert start["result"] == OK
    assert all(step.sent == [] and step.events == [] for step in strays)
    assert answer.events == [done(STATUS_OK)]
    assert late.events == [] and late.sent == []


@pytest.mark.covers("core_gatt_request")
@pytest.mark.parametrize("call", [ask(6, 0x0001), ask(READ, 0x0000), ask(SERVICES, 0x0000),
                                     ask(SERVICES, 0x0020, 0x0010), ask(CHARACTERISTICS, 0x0020, 0x001F),
                                     ask(DESCRIPTORS, 0x0002, 0x0001), write(0x0000, b"\x01"),
                                     write(0x0040, value_of(21)), write(0x0040, value_of(21), answered=False)],
                         ids=["kind", "read-handle-0", "range-from-0", "services-backwards",
                              "characteristics-backwards", "descriptors-backwards", "write-handle-0",
                              "write-too-long", "command-too-long"])
def test_a_request_that_is_not_usable_is_refused(core, call):
    steps = core(*gatt_linked(call, write(0x0040, value_of(20)), mtu=23))
    assert steps[-2]["result"] == ARGUMENT and steps[-2].sent == [] and steps[-2].events == []
    assert steps[-1]["result"] == OK                    # ATT_MTU - 3 octets fit


@pytest.mark.covers("core_gatt_request")
def test_a_request_goes_only_to_an_le_link_that_is_up_and_one_at_a_time(core):
    steps = core(*gatt_linked(ask(SERVICES, link=1), ask(SERVICES, link=99), ask(SERVICES), ask(READ, 0x0030)))
    assert [step["result"] for step in steps[-4:]] == [UNKNOWN, UNKNOWN, OK, BUSY]

    classic = core(*linked(ask(SERVICES)))
    assert classic[-1]["result"] == UNKNOWN and classic[-1].sent == []


@pytest.mark.covers("core_gatt_request", "core_gatt_result", "CORE_EVENT_GATT_DONE")
def test_a_request_the_device_does_not_answer_times_out_and_ends_the_link(core):
    steps = core(*gatt_linked(ask(SERVICES), f"tick={RESPONSE_TIME - 1}", "tick=1", ask(READ, 0x0030),
                              att_rx(read_by_group_type_response((0x0001, 0xFFFF, wire16(GAP)))),
                              att_rx(read_request(0x0001)), disconnection_complete(LE_HANDLE), "gatt_result=0"))
    _, waiting, expired, refused, late, asked, down, result = steps[-8:]
    assert waiting.events == []
    assert expired.events == [done(STATUS_TIMEOUT)]
    assert opcodes([expired]) == [DISCONNECT]
    assert refused["result"] == UNKNOWN
    assert late.events == [] and late.sent == []
    assert asked.sent == []                             # nothing more goes on the bearer
    assert down.events == ["link_down=0,0x13"]
    assert result["gatt.length"] == "0"


@pytest.mark.covers("core_gatt_request", "CORE_EVENT_GATT_DONE")
def test_an_mtu_exchange_the_device_does_not_answer_ends_the_link_and_the_request_that_waited(core):
    queued = core(*le_linked(ask(SERVICES), f"tick={RESPONSE_TIME}", controller=roomy()))
    assert queued[-1].events == [done(STATUS_TIMEOUT)]
    assert opcodes([queued[-1]]) == [DISCONNECT]

    alone = core(*le_linked("hold=0,1", f"tick={RESPONSE_TIME}", controller=roomy()))
    assert alone[-1].events == [] and opcodes([alone[-1]]) == [DISCONNECT]


@pytest.mark.covers("core_gatt_request", "core_gatt_receive", "CORE_EVENT_GATT_DONE")
def test_a_link_lost_mid_request_ends_it_and_frees_its_values(core):
    steps = core(*gatt_linked(att_rx(notification(0x0012, b"\x01")), ask(SERVICES), disconnection_complete(LE_HANDLE),
                              "gatt_value=0", ask(SERVICES)))
    assert steps[-3].events == [done(STATUS_LINK_LOST), "link_down=0,0x13"]
    assert steps[-2]["value.handle"] == "0" and steps[-2]["value.length"] == "0"
    assert steps[-1]["result"] == UNKNOWN

    queued = core(*le_linked(ask(SERVICES), disconnection_complete(LE_HANDLE), controller=roomy()))
    assert queued[-1].events == [done(STATUS_LINK_LOST), "link_down=0,0x13"]


@pytest.mark.covers("core_gatt_result")
def test_the_result_stays_until_the_next_request_on_the_link(core):
    steps = core(*gatt_linked(ask(SERVICES), att_rx(read_by_group_type_response((0x0001, 0xFFFF, wire16(GAP)))),
                              disconnection_complete(LE_HANDLE), "gatt_result=0"))
    assert entries(steps[-1]) == [service(0x0001, 0xFFFF, alias(GAP))]


@pytest.mark.covers("core_gatt_receive", "CORE_EVENT_GATT_VALUE")
def test_notifications_and_indications_wait_for_the_platform_and_an_indication_is_confirmed_at_once(core):
    steps = core(*gatt_linked(ask(SERVICES), att_rx(notification(0x0012, b"\x55")),
                              att_rx(indication(0x0014, b"\x01\x02\x03")),
                              att_rx(read_by_group_type_response((0x0001, 0xFFFF, wire16(GAP)))),
                              "gatt_value=0", "gatt_value=0,2", "gatt_value=0"))
    _, notified, indicated, answered, first, cut, empty = steps[-7:]
    assert notified.events == [value_event()] and notified.sent == []
    assert indicated.events == [value_event()] and indicated.sent == [att_out(confirmation())]
    assert answered.events == [done(STATUS_OK)]          # the request under way did not mind them
    assert first.group("value") == {"handle": str(0x0012), "length": "1", "hex": "55"}
    assert cut.group("value") == {"handle": str(0x0014), "length": "2", "hex": "0102"}
    assert empty.group("value") == {"handle": "0", "length": "0", "hex": ""}


@pytest.mark.covers("core_gatt_receive", "CORE_EVENT_GATT_VALUE")
def test_values_without_a_handle_are_dropped_and_an_indication_is_still_confirmed(core):
    steps = core(*gatt_linked(att_rx(notification(0x0000, b"\x01")), att_rx(bytes([0x1B, 0x12])),
                              att_rx(indication(0x0000, b"\x01")), att_rx(bytes([0x1D])),
                              att_rx(bytes([MULTIPLE_NOTIFICATION]) + struct.pack("<HH", 0x12, 1) + b"\x01" +
                                     struct.pack("<HH", 0x14, 1) + b"\x02"),
                              "gatt_value=0"))
    zero, short, zero_indication, bare, multiple, taken = steps[-6:]
    assert zero.events == [] and short.events == [] and multiple.events == []
    assert zero_indication.events == [] and zero_indication.sent == [att_out(confirmation())]
    assert bare.events == [] and bare.sent == [att_out(confirmation())]
    assert multiple.sent == []
    assert taken["value.handle"] == "0"


@pytest.mark.covers("core_gatt_receive", "CORE_EVENT_GATT_VALUE")
def test_a_full_value_queue_drops_its_oldest(core):
    steps = core(*gatt_linked(*[att_rx(notification(handle, bytes([handle]))) for handle in range(1, VALUE_QUEUE + 2)],
                              *["gatt_value=0"] * (VALUE_QUEUE + 1)))
    received = steps[-(2 * VALUE_QUEUE + 2):-(VALUE_QUEUE + 1)]
    assert [step.events for step in received] == [[value_event()]] * (VALUE_QUEUE + 1)
    taken = steps[-(VALUE_QUEUE + 1):]
    assert [step["value.handle"] for step in taken] == [str(handle) for handle in range(2, VALUE_QUEUE + 2)] + ["0"]


@pytest.mark.covers("core_gatt_request", "CORE_EVENT_GATT_DONE")
def test_a_request_that_finds_no_free_buffer_is_sent_once_one_comes_free(core):
    flood = [att_rx(read_request(0x0001))] * 30         # each answered; the transport takes none of the answers
    steps = core(*gatt_linked("refuse=1000", *flood, ask(READ, 0x0030), "refuse=0", att_rx(read_response(b"\x07"))))
    asked, accepting, answered = steps[-3:]
    assert asked["result"] == OK and asked.sent == []
    assert all(step.sent == [] for step in steps[-(len(flood) + 3):-3])
    assert accepting.sent[-1] == att_out(read_request(0x0030))     # the answers queued before it go first
    assert accepting.sent.count(att_out(read_request(0x0030))) == 1
    assert set(map(str, accepting.sent[:-1])) == {str(att_out(error_response(READ_REQ, 0x0001, INVALID_HANDLE)))}
    assert answered.events == [done(STATUS_OK)]


@pytest.mark.covers("core_gatt_request")
@pytest.mark.parametrize("pdu, answer",
                         [(find_information_request(0x0001, 0xFFFF),
                           error_response(FIND_INFORMATION_REQ, 0x0001, ATTRIBUTE_NOT_FOUND)),
                          (find_by_type_value_request(0x0010, 0x0020, wire16(BATTERY)),
                           error_response(FIND_BY_TYPE_VALUE_REQ, 0x0010, ATTRIBUTE_NOT_FOUND)),
                          (read_by_type_request(0x0001, 0xFFFF),
                           error_response(READ_BY_TYPE_REQ, 0x0001, ATTRIBUTE_NOT_FOUND)),
                          (read_by_type_request(0x0005, 0x0009, wire128(CUSTOM)),
                           error_response(READ_BY_TYPE_REQ, 0x0005, ATTRIBUTE_NOT_FOUND)),
                          (read_by_group_type_request(0x0001, 0xFFFF),
                           error_response(READ_BY_GROUP_TYPE_REQ, 0x0001, ATTRIBUTE_NOT_FOUND)),
                          (find_information_request(0x0000, 0xFFFF),
                           error_response(FIND_INFORMATION_REQ, 0x0000, INVALID_HANDLE)),
                          (read_by_group_type_request(0x0020, 0x0010),
                           error_response(READ_BY_GROUP_TYPE_REQ, 0x0020, INVALID_HANDLE)),
                          (find_information_request(0x0001, 0xFFFF)[:3],
                           error_response(FIND_INFORMATION_REQ, 0x0000, INVALID_PDU)),
                          (read_by_type_request(0x0001, 0xFFFF, b"\x03\x28\x00"),
                           error_response(READ_BY_TYPE_REQ, 0x0000, INVALID_PDU)),
                          (read_request(0x0003), error_response(READ_REQ, 0x0003, INVALID_HANDLE)),
                          (bytes([READ_REQ, 0x03]), error_response(READ_REQ, 0x0000, INVALID_PDU)),
                          (read_blob_request(0x0003, 0), error_response(READ_BLOB_REQ, 0x0000, REQUEST_NOT_SUPPORTED)),
                          (write_request(0x0003, b"\x01"), error_response(WRITE_REQ, 0x0000, REQUEST_NOT_SUPPORTED)),
                          (struct.pack("<BHH", PREPARE_WRITE_REQ, 3, 0) + b"\x01",
                           error_response(PREPARE_WRITE_REQ, 0x0000, REQUEST_NOT_SUPPORTED)),
                          (bytes([EXECUTE_WRITE_REQ, 1]),
                           error_response(EXECUTE_WRITE_REQ, 0x0000, REQUEST_NOT_SUPPORTED)),
                          (struct.pack("<BHH", READ_MULTIPLE_REQ, 3, 4),
                           error_response(READ_MULTIPLE_REQ, 0x0000, REQUEST_NOT_SUPPORTED)),
                          (struct.pack("<BHH", READ_MULTIPLE_VARIABLE_REQ, 3, 4),
                           error_response(READ_MULTIPLE_VARIABLE_REQ, 0x0000, REQUEST_NOT_SUPPORTED)),
                          (bytes([0x3F, 1, 2]), error_response(0x3F, 0x0000, REQUEST_NOT_SUPPORTED))],
                         ids=["find-information", "find-by-type-value", "read-by-type", "read-by-type-128",
                              "read-by-group-type", "range-from-0", "range-backwards", "range-cut", "type-odd",
                              "read", "read-cut", "read-blob", "write", "prepare-write", "execute-write",
                              "read-multiple", "read-multiple-variable", "unknown"])
def test_our_server_holds_no_attributes_and_says_so(core, pdu, answer):
    steps = core(*gatt_linked(att_rx(pdu)))
    assert steps[-1].sent == [att_out(answer)] and steps[-1].events == []


@pytest.mark.covers("core_gatt_request")
@pytest.mark.parametrize("pdu", [write_command(0x0003, b"\x01"), bytes([SIGNED_WRITE_CMD, 3, 0]) + bytes(13),
                                 bytes([0x7F, 1]), confirmation(), bytes([READ_MULTIPLE_RSP, 1]), b""],
                         ids=["write-command", "signed-write", "unknown-command", "confirmation",
                              "unasked-response", "empty"])
def test_commands_and_what_we_did_not_ask_for_are_not_answered(core, pdu):
    steps = core(*gatt_linked(att_rx(pdu)))
    assert steps[-1].sent == [] and steps[-1].events == []


@pytest.mark.covers("core_gatt_request", "CORE_EVENT_GATT_DONE")
def test_the_devices_requests_are_answered_while_ours_is_under_way(core):
    steps = core(*gatt_linked(ask(SERVICES), att_rx(find_information_request(0x0001, 0xFFFF)),
                              att_rx(read_by_group_type_response((0x0001, 0xFFFF, wire16(GAP))))))
    assert steps[-2].sent == [att_out(error_response(FIND_INFORMATION_REQ, 0x0001, ATTRIBUTE_NOT_FOUND))]
    assert steps[-2].events == []
    assert steps[-1].events == [done(STATUS_OK)]
