# SPDX-License-Identifier: MPL-2.0
"""The service discovery client (core/sdp.c) and the walker of data elements (core/sdp_data.c): the request it
sends, the channel it opens and closes, the responses it takes together, what it does with a device that answers
badly or not at all, and the records, attributes and elements of a result as the walker finds them."""
import struct
import zlib

import pytest

from support import (DEVICE, DISCONNECTION_REQUEST, DISCONNECTION_RESPONSE, FIRST_CID, HANDLE, OTHER_DEVICE,
                     OTHER_HANDLE, PEER_CID, SDP_PSM, SDP_ALTERNATIVE, SDP_BOOLEAN, SDP_NIL, SDP_SEQUENCE,
                     SDP_SIGNED, SDP_TEXT, SDP_UNSIGNED, SDP_URL, SDP_UUID, Controller, acl, alt, attributes,
                     boolean, connection_complete, data_rx, disconnection_complete, element, events, l2cap, linked,
                     nil, packet, remote_features, s16, s32, s8, sdp_error, sdp_pdu, sdp_request, sdp_response, seq,
                     sig_connection_request, sig_connection_response, sig_configuration_request,
                     sig_configuration_response, sig_disconnection, sig_out, sig_rx, text, two_links, u16, u32, u64,
                     u8, url, uuid128, uuid16, uuid32)

pytestmark = pytest.mark.logic

OK, BUSY, FULL, UNKNOWN = "0", "2", "3", "4"    # enum CoreResult, as core_sdp_search() returns it
# enum CoreSdpStatus
STATUS_OK, STATUS_CHANNEL, STATUS_ERROR, STATUS_MALFORMED, STATUS_TIMEOUT, STATUS_TOO_LARGE = range(6)
LOCAL = FIRST_CID               # our end of the search's channel
RESPONSE_TIME = 20000           # CORE_SDP_RESPONSE_TIME
OPEN_TIME = 40000               # CORE_CHANNEL_OPEN_TIME
RESULT_MAX = 4096               # CORE_SDP_RESULT_MAX
CHUNK = 512                     # a chunk of a response that fits the channel's MTU
HID = 0x1124
REFUSED = 2                     # a Connection Response result: PSM not supported
SHOWN = 64                      # octets of a value LogicCore prints

NO_RECORDS = {"result.length": "0", "records": "0"}


def done(status: int, link: int = 0) -> str:
    """The event of the search on @link ending with @status."""
    return f"sdp_done={link},0x{status:02x}"


def asked(transaction: int, uuid: int = HID, continuation: bytes = b"", handle: int = HANDLE) -> dict[str, str]:
    """The packet LogicCore prints for our request: on the device's end of the channel."""
    return packet(acl(handle, l2cap(PEER_CID, sdp_request(transaction, uuid, continuation))))


def closing(identifier: int = 3, handle: int = HANDLE) -> dict[str, str]:
    """Our Disconnection Request for the search's channel, once it is done."""
    return sig_out(sig_disconnection(DISCONNECTION_REQUEST, identifier, PEER_CID, LOCAL), handle=handle)


def handshake(handle: int = HANDLE, local: int = LOCAL) -> list[str]:
    """The device accepts the channel (our Configuration Request is identifier 2), sends its own configuration
    request and accepts ours: the channel is open."""
    return [sig_rx(sig_connection_response(1, PEER_CID, local), handle=handle),
            sig_rx(sig_configuration_request(0x30, local), handle=handle),
            sig_rx(sig_configuration_response(2, local), handle=handle)]


def roomy() -> Controller:
    """A controller with room for 1000 packets: tests that send many requests never wait for credits."""
    controller = Controller()
    controller.acl_packets = 1000
    return controller


def opening(*steps: str, uuid: int = HID) -> list[str]:
    """A link, and a search for @uuid started: the Connection Request is out; then @steps."""
    return linked(f"search=0,{uuid:#x}", *steps, controller=roomy())


def searching(*steps: str, uuid: int = HID) -> list[str]:
    """A search for @uuid whose channel is open: the first request is out; then @steps."""
    return opening(*handshake(), *steps, uuid=uuid)


def reply(payload: bytes, handle: int = HANDLE) -> str:
    """An rx= step for the device's answer on the search's channel."""
    return data_rx(LOCAL, payload, handle)


RECORD = attributes((0x0000, u32(0x00010001)), (0x0001, seq(uuid16(HID))),
                    (0x0004, seq(seq(uuid16(0x0100), u16(0x0011)), seq(uuid16(0x0011)))))
LISTS = seq(RECORD)


def whole(lists: bytes = LISTS) -> list[str]:
    """A search answered in one PDU with @lists, then the `result` step."""
    return searching(reply(sdp_response(1, lists)), "result")


def filler(total: int) -> bytes:
    """A result of exactly @total octets: one sequence of nil elements, with a four-octet header."""
    return element(SDP_SEQUENCE, nil() * (total - 5), 7)


def chunks(data: bytes, size: int = CHUNK) -> list[str]:
    """The device's answers to a search, @data in pieces of @size octets, each but the last with a continuation
    state of one octet."""
    pieces = [data[start:start + size] for start in range(0, len(data), size)]
    return [reply(sdp_response(number + 1, piece, b"" if number == len(pieces) - 1 else b"\x01"))
            for number, piece in enumerate(pieces)]


# The search -------------------------------------------------------------------------------------------------------


@pytest.mark.parametrize("link", [1, 7, 8, 100], ids=["unused-slot", "last-slot", "past-the-slots", "far-off"])
@pytest.mark.covers("core_sdp_search")
def test_a_search_on_a_link_that_is_not_up_is_unknown(core, link):
    steps = core(*linked(f"search={link},0x1124"))
    assert steps[-1]["result"] == UNKNOWN
    assert steps[-1].sent == [] and steps[-1].events == []


@pytest.mark.covers("core_sdp_search")
def test_a_search_before_any_link_exists_is_unknown(core):
    steps = core(*Controller().running(), "search=0,0x1124")
    assert steps[-1]["result"] == UNKNOWN and steps[-1].sent == []


@pytest.mark.covers("core_sdp_search")
def test_a_search_on_a_link_still_being_made_is_unknown(core):
    steps = core(*linked(f"connect={OTHER_DEVICE}", "auto", "search=1,0x1124"))
    assert steps[-1]["result"] == UNKNOWN
    assert steps[-1].sent == []


@pytest.mark.covers("core_sdp_search")
def test_a_search_while_one_runs_is_busy_and_changes_nothing(core):
    steps = core(*searching("search=0,0x1101", "search=0,0x1124"))
    assert [step["result"] for step in steps[-2:]] == [BUSY, BUSY]
    assert steps[-2].sent == [] and steps[-1].sent == []
    steps = core(*searching("search=0,0x1101", reply(sdp_response(1, LISTS))))
    assert steps[-1].events == [done(STATUS_OK)]


@pytest.mark.covers("core_sdp_search", "core_sdp_result")
def test_a_search_is_busy_until_it_ends_and_then_starts_again(core):
    steps = core(*searching(reply(sdp_response(1, LISTS)), "search=0,0x1101"))
    assert steps[-1]["result"] == OK
    assert steps[-1].sent[-1]["length"] == "17"


@pytest.mark.covers("core_sdp_search")
def test_a_search_opens_a_channel_to_the_service_database_with_no_security(core):
    steps = core(*opening())
    assert steps[-1]["result"] == OK
    assert steps[-1].sent == [sig_out(sig_connection_request(1, SDP_PSM, LOCAL))]
    assert steps[-1].events == []
    assert steps[-1].opcodes == []


@pytest.mark.covers("core_sdp_search")
def test_a_search_on_the_second_link_asks_on_that_link(core):
    steps = core(*two_links("search=1,0x1124", *handshake(OTHER_HANDLE), controller=roomy()))
    assert steps[-1].sent == [asked(1, handle=OTHER_HANDLE)]


@pytest.mark.parametrize("devices_request_first", [True, False], ids=["its-request-first", "its-response-first"])
@pytest.mark.covers("core_sdp_search")
def test_the_first_request_waits_until_the_channel_is_open_in_both_directions(core, devices_request_first):
    request = sig_rx(sig_configuration_request(0x30, LOCAL))
    response = sig_rx(sig_configuration_response(2, LOCAL))
    first, second = (request, response) if devices_request_first else (response, request)
    steps = core(*opening(sig_rx(sig_connection_response(1, PEER_CID, LOCAL)), first, second))
    answer = sig_out(sig_configuration_response(0x30, PEER_CID, 0))
    assert steps[-3].sent == [sig_out(sig_configuration_request(2, PEER_CID))]
    if devices_request_first:
        assert steps[-2].sent == [answer] and steps[-1].sent == [asked(1)]
    else:
        assert steps[-2].sent == [] and steps[-1].sent == [answer, asked(1)]


@pytest.mark.parametrize("uuid", [0x1124, 0x0100, 0x1101, 0x0001, 0xFFFF])
@pytest.mark.covers("core_sdp_search")
def test_the_first_request_is_a_service_search_attribute_request_for_the_uuid_and_every_attribute(core, uuid):
    steps = core(*searching(uuid=uuid))
    assert steps[-1].sent == [asked(1, uuid)]


@pytest.mark.covers("core_sdp_search")
def test_the_request_is_the_specifications_octets_for_the_hid_service_class(core):
    steps = core(*searching())
    expected = bytes.fromhex("06" "0001" "000f"                 # PDU ID, transaction 1, 15 octets follow
                             "3503191124"                       # ServiceSearchPattern: a sequence of UUID 0x1124
                             "ffff"                             # MaximumAttributeByteCount
                             "35050a0000ffff"                   # AttributeIDList: a sequence of uint32 0x0000FFFF
                             "00")                              # ContinuationState: none
    assert sdp_request(1, 0x1124) == expected
    assert steps[-1].sent == [packet(acl(HANDLE, l2cap(PEER_CID, expected)))]


# One response -----------------------------------------------------------------------------------------------------


@pytest.mark.covers("CORE_EVENT_SDP_DONE", "core_sdp_result")
def test_a_response_in_one_pdu_ends_the_search_with_status_0_and_the_link(core):
    steps = core(*whole())
    assert steps[-2].events == [done(STATUS_OK)]
    assert steps[-3].events == []


@pytest.mark.covers("CORE_EVENT_SDP_DONE")
def test_the_done_event_names_the_link_the_search_ran_on(core):
    steps = core(*two_links("search=1,0x1124", *handshake(OTHER_HANDLE), reply(sdp_response(1, LISTS), OTHER_HANDLE),
                            controller=roomy()))
    assert steps[-1].events == [done(STATUS_OK, 1)]


@pytest.mark.covers("core_sdp_result")
def test_the_result_is_the_attribute_lists_of_the_response_octet_for_octet(core):
    steps = core(*whole())
    result = steps[-1]
    assert result["result.length"] == str(len(LISTS))
    assert result["result.sum"] == str(zlib.adler32(LISTS))
    assert result["result.hex"] == LISTS[:SHOWN].hex()
    assert result["records"] == "1" and result["record.0.attributes"] == "0000,0001,0004"


@pytest.mark.covers("CORE_EVENT_SDP_DONE")
def test_the_channel_is_closed_when_the_search_ends(core):
    steps = core(*whole())
    assert steps[-2].sent == [closing()]


@pytest.mark.covers("core_sdp_result")
def test_before_any_search_the_result_is_empty(core):
    steps = core(*linked("result"))
    assert steps[-1]["result.length"] == "0" and steps[-1]["records"] == "0"


def second_search(identifier: int, *steps: str) -> list[str]:
    """A second search, for 0x1101, after the first one's channel (0x40) is closed: its channel is 0x41, its
    Connection Request has @identifier; the device accepts, configures, and the steps follow."""
    return ["search=0,0x1101", "result",
            sig_rx(sig_connection_response(identifier, PEER_CID + 1, LOCAL + 1)),
            sig_rx(sig_configuration_request(0x31, LOCAL + 1)),
            sig_rx(sig_configuration_response(identifier + 1, LOCAL + 1)), *steps]


@pytest.mark.covers("core_sdp_result")
def test_the_result_is_gone_as_soon_as_a_new_search_starts_and_replaced_when_it_ends(core):
    second = seq(RECORD, RECORD)
    steps = core(*whole(), *second_search(4, data_rx(LOCAL + 1, sdp_response(2, second)), "result"))
    assert steps[-7]["result"] == OK
    assert steps[-6]["result.length"] == "0" and steps[-6]["records"] == "0"
    assert steps[-1]["result.length"] == str(len(second)) and steps[-1]["records"] == "2"
    assert steps[-1]["result.sum"] == str(zlib.adler32(second))


@pytest.mark.covers("CORE_EVENT_SDP_DONE", "core_sdp_result")
def test_a_result_with_no_matching_record_is_an_empty_sequence_and_no_records(core):
    steps = core(*whole(b"\x35\x00"))
    assert steps[-2].events == [done(STATUS_OK)]
    assert steps[-1]["result.length"] == "2" and steps[-1]["records"] == "0"


@pytest.mark.covers("CORE_EVENT_SDP_DONE", "core_sdp_result")
def test_a_response_with_no_octets_at_all_is_a_search_that_found_nothing(core):
    steps = core(*searching(reply(sdp_response(1, b"")), "result"))
    assert steps[-2].events == [done(STATUS_OK)]
    assert steps[-1]["result.length"] == "0" and steps[-1]["records"] == "0"


# Continuation -----------------------------------------------------------------------------------------------------


@pytest.mark.parametrize("length", [1, 8, 16])
@pytest.mark.covers("CORE_EVENT_SDP_DONE", "core_sdp_result")
def test_a_response_with_a_continuation_state_is_followed_by_a_request_that_echoes_it_with_a_new_transaction(
        core, length):
    state = bytes(range(0xA0, 0xA0 + length))
    steps = core(*searching(reply(sdp_response(1, LISTS[:12], state)), reply(sdp_response(2, LISTS[12:])), "result"))
    assert steps[-3].sent == [asked(2, continuation=state)] and steps[-3].events == []
    assert steps[-2].events == [done(STATUS_OK)] and steps[-2].sent == [closing()]
    assert steps[-1]["result.hex"] == LISTS[:SHOWN].hex() and steps[-1]["result.length"] == str(len(LISTS))
    assert steps[-1]["records"] == "1"


@pytest.mark.covers("CORE_EVENT_SDP_DONE", "core_sdp_result")
def test_a_response_in_three_pdus_asks_twice_with_the_states_the_device_gave(core):
    first, second = b"\x11" * 16, b"\x22"
    steps = core(*searching(reply(sdp_response(1, LISTS[:5], first)), reply(sdp_response(2, LISTS[5:20], second)),
                            reply(sdp_response(3, LISTS[20:])), "result"))
    assert steps[-4].sent == [asked(2, continuation=first)]
    assert steps[-3].sent == [asked(3, continuation=second)]
    assert steps[-2].events == [done(STATUS_OK)]
    assert steps[-1]["result.sum"] == str(zlib.adler32(LISTS)) and steps[-1]["result.length"] == str(len(LISTS))


@pytest.mark.covers("core_sdp_result")
def test_the_next_request_repeats_the_pattern_and_uses_the_next_transaction_each_time(core):
    steps = core(*searching(*[reply(sdp_response(number, b"\x35", bytes([number]))) for number in range(1, 6)]))
    assert [step.sent for step in steps[-5:]] == [[asked(number + 1, continuation=bytes([number]))]
                                                  for number in range(1, 6)]


@pytest.mark.covers("core_sdp_result")
def test_each_response_waits_its_own_time_for_the_next(core):
    steps = core(*searching("tick=15000", reply(sdp_response(1, LISTS[:5], b"\x01")), "tick=19999", "tick=1"))
    assert steps[-2].events == [] and steps[-1].events == [done(STATUS_TIMEOUT)]
    assert steps[-3].events == []


@pytest.mark.parametrize("length", [17, 32, 255])
@pytest.mark.covers("CORE_EVENT_SDP_DONE")
def test_a_continuation_state_longer_than_16_octets_is_malformed(core, length):
    steps = core(*searching(reply(sdp_response(1, LISTS[:5], bytes(length))), "result"))
    assert steps[-2].events == [done(STATUS_MALFORMED)] and steps[-2].sent == [closing()]
    assert steps[-1]["result.length"] == "0"


@pytest.mark.covers("CORE_EVENT_SDP_DONE")
def test_a_continuation_state_that_stops_short_is_malformed(core):
    steps = core(*searching(reply(sdp_response(1, LISTS, bytes(3), state_length=4))))
    assert steps[-1].events == [done(STATUS_MALFORMED)]


@pytest.mark.covers("CORE_EVENT_SDP_DONE")
def test_a_response_with_no_continuation_state_at_all_is_malformed(core):
    parameters = struct.pack(">H", len(LISTS)) + LISTS
    steps = core(*searching(reply(sdp_pdu(0x07, 1, parameters))))
    assert steps[-1].events == [done(STATUS_MALFORMED)]


# Responses that do not hold together -----------------------------------------------------------------------------------


@pytest.mark.parametrize("delta", [-1, 1, 2, -5], ids=["one-short", "one-over", "two-over", "five-short"])
@pytest.mark.covers("CORE_EVENT_SDP_DONE")
def test_a_parameter_length_that_disagrees_with_the_pdu_is_malformed(core, delta):
    length = len(sdp_response(1, LISTS)) - 5 + delta
    steps = core(*searching(reply(sdp_response(1, LISTS, length=length)), "result"))
    assert steps[-2].events == [done(STATUS_MALFORMED)]
    assert steps[-1]["result.length"] == "0"


@pytest.mark.parametrize("delta", [1, 2, 100, 0xFFFF - len(LISTS)], ids=["one", "two", "hundred", "all"])
@pytest.mark.covers("CORE_EVENT_SDP_DONE")
def test_a_byte_count_that_runs_past_the_pdu_is_malformed(core, delta):
    steps = core(*searching(reply(sdp_response(1, LISTS, count=len(LISTS) + delta)), "result"))
    assert steps[-2].events == [done(STATUS_MALFORMED)]
    assert steps[-1]["result.length"] == "0"


@pytest.mark.covers("CORE_EVENT_SDP_DONE")
def test_a_byte_count_that_stops_short_leaves_octets_over_and_is_malformed(core):
    steps = core(*searching(reply(sdp_response(1, LISTS, count=len(LISTS) - 3))))
    assert steps[-1].events == [done(STATUS_MALFORMED)]


@pytest.mark.parametrize("trailing", [b"\x00", b"\xff\xff", bytes(20)], ids=["one", "two", "twenty"])
@pytest.mark.covers("CORE_EVENT_SDP_DONE")
def test_octets_after_the_continuation_state_are_malformed(core, trailing):
    steps = core(*searching(reply(sdp_response(1, LISTS, trailing=trailing))))
    assert steps[-1].events == [done(STATUS_MALFORMED)]


@pytest.mark.covers("CORE_EVENT_SDP_DONE")
def test_a_response_with_only_its_header_is_malformed(core):
    steps = core(*searching(reply(sdp_pdu(0x07, 1, b""))))
    assert steps[-1].events == [done(STATUS_MALFORMED)]


@pytest.mark.parametrize("code", [0x0001, 0x0003, 0x0006, 0xFFFF])
@pytest.mark.covers("CORE_EVENT_SDP_DONE")
def test_an_error_response_ends_the_search_with_the_error_status(core, code):
    steps = core(*searching(reply(sdp_error(1, code)), "result"))
    assert steps[-2].events == [done(STATUS_ERROR)] and steps[-2].sent == [closing()]
    assert steps[-1]["result.length"] == "0"


@pytest.mark.covers("CORE_EVENT_SDP_DONE")
def test_an_error_response_with_no_error_code_is_still_an_error(core):
    steps = core(*searching(reply(sdp_pdu(0x01, 1, b""))))
    assert steps[-1].events == [done(STATUS_ERROR)]


@pytest.mark.parametrize("pdu", [0x00, 0x02, 0x03, 0x04, 0x05, 0x06, 0x08, 0x7F, 0xFF])
@pytest.mark.covers("CORE_EVENT_SDP_DONE")
def test_any_other_pdu_id_is_malformed(core, pdu):
    steps = core(*searching(reply(sdp_pdu(pdu, 1, struct.pack(">H", 0)))))
    assert steps[-1].events == [done(STATUS_MALFORMED)]


@pytest.mark.covers("CORE_EVENT_SDP_DONE")
def test_a_response_to_a_later_request_with_a_bad_state_ends_the_search_and_drops_what_came_before(core):
    steps = core(*searching(reply(sdp_response(1, LISTS[:5], b"\x01")), reply(sdp_response(2, LISTS[5:], bytes(17))),
                            "result"))
    assert steps[-2].events == [done(STATUS_MALFORMED)]
    assert steps[-1]["result.length"] == "0"


# What is ignored ----------------------------------------------------------------------------------------------------


@pytest.mark.parametrize("transaction", [0, 2, 0x0100, 0xFFFF])
@pytest.mark.covers("CORE_EVENT_SDP_DONE")
def test_a_response_with_the_wrong_transaction_id_is_ignored_and_the_search_goes_on(core, transaction):
    steps = core(*searching(reply(sdp_response(transaction, LISTS)), reply(sdp_error(transaction)),
                            reply(sdp_response(1, LISTS)), "result"))
    assert steps[-4].events == [] and steps[-4].sent == []
    assert steps[-3].events == [] and steps[-3].sent == []
    assert steps[-2].events == [done(STATUS_OK)]
    assert steps[-1]["result.length"] == str(len(LISTS))


@pytest.mark.covers("CORE_EVENT_SDP_DONE")
def test_the_answer_to_an_earlier_request_is_ignored_once_a_later_one_is_out(core):
    steps = core(*searching(reply(sdp_response(1, LISTS[:5], b"\x01")), reply(sdp_response(1, LISTS[5:])),
                            reply(sdp_response(2, LISTS[5:]))))
    assert steps[-2].events == [] and steps[-2].sent == []
    assert steps[-1].events == [done(STATUS_OK)]


@pytest.mark.parametrize("length", [0, 1, 2, 3, 4])
@pytest.mark.covers("CORE_EVENT_SDP_DONE")
def test_a_response_shorter_than_the_header_is_ignored(core, length):
    steps = core(*searching(reply(sdp_response(1, LISTS)[:length]), reply(sdp_response(1, LISTS))))
    assert steps[-2].events == [] and steps[-2].sent == []
    assert steps[-1].events == [done(STATUS_OK)]


@pytest.mark.covers("CORE_EVENT_SDP_DONE")
def test_a_response_after_the_search_has_ended_is_ignored(core):
    steps = core(*searching(reply(sdp_response(1, LISTS)), reply(sdp_response(1, LISTS[:5], b"\x01")),
                            reply(sdp_error(1)), "result"))
    assert steps[-3].events == [] and steps[-2].events == []
    assert steps[-2].sent == [] and steps[-1]["result.length"] == str(len(LISTS))


# Time ---------------------------------------------------------------------------------------------------------------


@pytest.mark.covers("CORE_EVENT_SDP_DONE")
def test_no_response_within_20_seconds_is_a_timeout_and_the_channel_is_closed(core):
    steps = core(*searching(f"tick={RESPONSE_TIME - 1}", "tick=1", "result"))
    assert steps[-3].events == [] and steps[-3].sent == []
    assert steps[-2].events == [done(STATUS_TIMEOUT)] and steps[-2].sent == [closing()]
    assert steps[-1]["result.length"] == "0"


@pytest.mark.covers("CORE_EVENT_SDP_DONE")
def test_a_response_just_in_time_cancels_the_timeout(core):
    steps = core(*searching(f"tick={RESPONSE_TIME - 1}", reply(sdp_response(1, LISTS)), f"tick={RESPONSE_TIME * 2}"))
    assert steps[-2].events == [done(STATUS_OK)] and steps[-1].events == []


@pytest.mark.covers("CORE_EVENT_SDP_DONE")
def test_a_response_that_comes_after_the_timeout_is_ignored(core):
    steps = core(*searching(f"tick={RESPONSE_TIME}", reply(sdp_response(1, LISTS)), "result"))
    assert steps[-3].events == [done(STATUS_TIMEOUT)]
    assert steps[-2].events == [] and steps[-1]["result.length"] == "0"


@pytest.mark.covers("CORE_EVENT_SDP_DONE")
def test_a_device_that_never_answers_the_continuation_request_is_a_timeout_with_nothing_kept(core):
    steps = core(*searching(reply(sdp_response(1, LISTS[:5], b"\x01")), f"tick={RESPONSE_TIME}", "result"))
    assert steps[-2].events == [done(STATUS_TIMEOUT)]
    assert steps[-1]["result.length"] == "0"


# The channel --------------------------------------------------------------------------------------------------------


@pytest.mark.covers("CORE_EVENT_SDP_DONE")
def test_a_device_that_refuses_the_channel_ends_the_search_with_the_channel_status(core):
    steps = core(*opening(sig_rx(sig_connection_response(1, 0, LOCAL, REFUSED)), "result"))
    assert steps[-2].events == [done(STATUS_CHANNEL)] and steps[-2].sent == []
    assert steps[-1]["result.length"] == "0"


@pytest.mark.covers("CORE_EVENT_SDP_DONE")
def test_a_channel_that_does_not_open_in_time_ends_the_search_with_the_channel_status(core):
    steps = core(*opening(f"tick={OPEN_TIME}"))
    assert steps[-1].events == [done(STATUS_CHANNEL)]


@pytest.mark.parametrize("when", ["waiting", "continuing"])
@pytest.mark.covers("CORE_EVENT_SDP_DONE")
def test_a_device_that_closes_the_channel_during_the_search_ends_it_with_the_channel_status(core, when):
    first = [reply(sdp_response(1, LISTS[:5], b"\x01"))] if when == "continuing" else []
    steps = core(*searching(*first, sig_rx(sig_disconnection(DISCONNECTION_REQUEST, 0x44, LOCAL, PEER_CID)), "result"))
    assert steps[-2].events == [done(STATUS_CHANNEL)]
    assert steps[-2].sent == [sig_out(sig_disconnection(DISCONNECTION_RESPONSE, 0x44, LOCAL, PEER_CID))]
    assert steps[-1]["result.length"] == "0"


@pytest.mark.parametrize("when", ["opening", "waiting", "continuing"])
@pytest.mark.covers("CORE_EVENT_SDP_DONE")
def test_losing_the_link_during_the_search_ends_it_with_the_channel_status(core, when):
    setup = {"opening": opening(), "waiting": searching(),
             "continuing": searching(reply(sdp_response(1, LISTS[:5], b"\x01")))}[when]
    steps = core(*setup, disconnection_complete(HANDLE), "result")
    assert done(STATUS_CHANNEL) in steps[-2].events and len(steps[-2].events) == 2
    assert steps[-1]["result.length"] == "0"


@pytest.mark.covers("CORE_EVENT_SDP_DONE")
def test_a_finished_search_does_not_end_again_when_its_channel_finishes_closing(core):
    steps = core(*searching(reply(sdp_response(1, LISTS)), sig_rx(sig_disconnection(DISCONNECTION_RESPONSE, 3, LOCAL, PEER_CID)),
                            f"tick={OPEN_TIME}", "result"))
    assert events(steps[-3:]) == []
    assert steps[-1]["result.length"] == str(len(LISTS))


@pytest.mark.covers("CORE_EVENT_SDP_DONE")
def test_a_finished_search_does_not_end_again_when_the_link_is_lost_later(core):
    steps = core(*searching(reply(sdp_response(1, LISTS)), disconnection_complete(HANDLE), "result"))
    assert steps[-2].events == ["link_down=0,0x13"]
    assert steps[-1]["result.length"] == str(len(LISTS))


# Size -------------------------------------------------------------------------------------------------------------


@pytest.mark.covers("CORE_EVENT_SDP_DONE", "core_sdp_result")
def test_a_result_of_exactly_4096_octets_is_kept_whole(core):
    data = filler(RESULT_MAX)
    steps = core(*searching(*chunks(data), "result"))
    assert steps[-2].events == [done(STATUS_OK)]
    assert steps[-1]["result.length"] == str(RESULT_MAX) and steps[-1]["result.sum"] == str(zlib.adler32(data))


@pytest.mark.covers("CORE_EVENT_SDP_DONE", "core_sdp_result")
def test_a_result_of_4097_octets_is_too_large_and_nothing_of_it_is_kept(core):
    steps = core(*searching(*chunks(filler(RESULT_MAX + 1)), "result"))
    assert steps[-2].events == [done(STATUS_TOO_LARGE)] and steps[-2].sent == [closing()]
    assert steps[-1]["result.length"] == "0" and steps[-1]["records"] == "0"


# After a failure ------------------------------------------------------------------------------------------------------


FIRST = reply(sdp_response(1, LISTS[:5], b"\x01"))      # a first part, so that something is held when it fails
FAILURES = {
    "malformed": ([FIRST, reply(sdp_response(2, LISTS[5:], bytes(17)))], STATUS_MALFORMED),
    "error": ([FIRST, reply(sdp_error(2))], STATUS_ERROR),
    "timeout": ([FIRST, f"tick={RESPONSE_TIME}"], STATUS_TIMEOUT),
    "device-closes": ([FIRST, sig_rx(sig_disconnection(DISCONNECTION_REQUEST, 0x44, LOCAL, PEER_CID))], STATUS_CHANNEL),
    "link-lost": ([FIRST, disconnection_complete(HANDLE)], STATUS_CHANNEL),
    "too-large": ([*chunks(filler(RESULT_MAX + 1))], STATUS_TOO_LARGE),
}


@pytest.mark.parametrize("failure", FAILURES)
@pytest.mark.covers("CORE_EVENT_SDP_DONE", "core_sdp_result")
def test_after_any_failure_the_result_is_empty_even_though_part_of_it_arrived(core, failure):
    script, status = FAILURES[failure]
    steps = core(*searching(*script, "result"))
    assert done(status) in steps[-2].events
    assert steps[-1]["result.length"] == "0" and steps[-1]["result.sum"] == "1" and steps[-1]["records"] == "0"


@pytest.mark.parametrize("failure", [name for name in FAILURES if name != "link-lost"])
@pytest.mark.covers("core_sdp_search", "core_sdp_result")
def test_after_a_failure_a_new_search_can_be_started(core, failure):
    script, _ = FAILURES[failure]
    steps = core(*searching(*script, "search=0,0x1101"))
    assert steps[-1]["result"] == OK
    request = bytes.fromhex(steps[-1].sent[-1]["hex"])[9:]      # the signalling command after the headers
    assert request[0] == 0x02 and struct.unpack("<HH", request[4:8])[0] == SDP_PSM


@pytest.mark.covers("core_sdp_search")
def test_after_a_failure_the_new_search_goes_through_to_a_result(core):
    second = seq(RECORD, RECORD, RECORD)
    steps = core(*searching(FIRST, f"tick={RESPONSE_TIME}", "search=0,0x1101",
                            sig_rx(sig_connection_response(4, PEER_CID + 1, LOCAL + 1)),
                            sig_rx(sig_configuration_request(0x31, LOCAL + 1)),
                            sig_rx(sig_configuration_response(5, LOCAL + 1)),
                            data_rx(LOCAL + 1, sdp_response(3, second)), "result"))
    assert steps[-2].events == [done(STATUS_OK)]
    assert steps[-1]["records"] == "3" and steps[-1]["result.sum"] == str(zlib.adler32(second))


# The walker: records and attributes -------------------------------------------------------------------------------


def attribute(record: int, identifier: int) -> str:
    return f"attribute={record},{identifier}"


def found(step, kind: int, value: bytes, number: int | None = None) -> None:
    """The attribute step found a value of type @kind and content @value."""
    assert step["attribute.found"] == "yes"
    assert step["attribute.type"] == str(kind)
    assert step["attribute.length"] == str(len(value))
    assert step["attribute.hex"] == value[:SHOWN].hex()
    if number is not None:
        assert step["attribute.number"] == str(number)


@pytest.mark.covers("core_sdp_result")
def test_each_record_of_a_result_is_walked_with_its_own_attribute_ids(core):
    records = [attributes((0x0000, u32(1)), (0x0001, seq(uuid16(0x1101)))),
               attributes((0x0000, u32(2)), (0x0004, seq()), (0x0100, text("a"))),
               attributes(), attributes((0x0201, u16(0x0111)))]
    steps = core(*whole(seq(*records)))
    assert [steps[-1][f"record.{number}.attributes"] for number in range(4)] == [
        "0000,0001", "0000,0004,0100", "", "0201"]
    assert steps[-1]["records"] == "4" and "record.4.attributes" not in steps[-1]


@pytest.mark.covers("core_sdp_result")
def test_many_records_are_all_found(core):
    steps = core(*whole(seq(*[attributes((0x0000, u32(number))) for number in range(50)])))
    assert steps[-1]["records"] == "50" and steps[-1]["record.49.attributes"] == "0000"


@pytest.mark.covers("core_sdp_result")
def test_an_attribute_of_each_record_is_found_in_that_record_only(core):
    lists = seq(attributes((0x0000, u32(1)), (0x0100, text("one"))), attributes((0x0000, u32(2)), (0x0101, text("two"))),
                attributes((0x0000, u32(3))))
    steps = core(*whole(lists), attribute(0, 0), attribute(1, 0), attribute(2, 0), attribute(0, 0x0100),
                 attribute(1, 0x0100), attribute(1, 0x0101), attribute(2, 0x0101))
    assert [step["attribute.number"] for step in steps[-7:-4]] == ["1", "2", "3"]
    found(steps[-4], SDP_TEXT, b"one")
    assert steps[-3]["attribute.found"] == "no"
    found(steps[-2], SDP_TEXT, b"two")
    assert steps[-1]["attribute.found"] == "no"


@pytest.mark.covers("core_sdp_result")
def test_an_attribute_the_record_does_not_have_is_not_found(core):
    steps = core(*whole(), attribute(0, 0x0002), attribute(0, 0xFFFF), attribute(0, 0x0100))
    assert [step["attribute.found"] for step in steps[-3:]] == ["no", "no", "no"]
    assert not any("attribute.type" in step for step in steps[-3:])


@pytest.mark.parametrize("record", [1, 2, 100, 0xFFFFFFFF])
@pytest.mark.covers("core_sdp_result")
def test_a_record_past_the_end_has_no_attributes(core, record):
    steps = core(*whole(), attribute(record, 0))
    assert steps[-1]["attribute.found"] == "no"


@pytest.mark.covers("core_sdp_result")
def test_a_result_that_is_empty_has_no_record_and_no_attribute(core):
    steps = core(*searching(reply(sdp_response(1, b"")), attribute(0, 0)))
    assert steps[-1]["attribute.found"] == "no"


@pytest.mark.covers("core_sdp_result")
def test_the_first_of_two_attributes_with_the_same_id_is_the_one_found(core):
    steps = core(*whole(seq(attributes((0x0100, text("first")), (0x0100, text("second"))))), attribute(0, 0x0100))
    found(steps[-1], SDP_TEXT, b"first")


@pytest.mark.covers("core_sdp_result")
def test_an_attribute_id_is_only_taken_for_an_unsigned_integer_of_that_value(core):
    record = seq(uuid16(0x0100) + text("uuid"), text("\x01\x00") + text("text"), s16(0x0100) + text("signed"),
                 u32(0x0100) + text("wide"))
    steps = core(*whole(seq(record)), attribute(0, 0x0100))
    found(steps[-1], SDP_TEXT, b"wide")


@pytest.mark.covers("core_sdp_result")
def test_attributes_are_found_when_their_values_are_nested_sequences(core):
    value = bytes.fromhex("350d" "3506" "190100" "090011" "3503" "190011")
    steps = core(*whole(seq(attributes((0x0004, value)))), attribute(0, 4))
    assert value == seq(seq(uuid16(0x0100), u16(0x0011)), seq(uuid16(0x0011)))
    found(steps[-1], SDP_SEQUENCE, value[2:])
    assert steps[-1]["attribute.hex"] == "35061901000900113503190011"


# The walker: every form of element -----------------------------------------------------------------------------------


FORMS = {
    "uint8": (SDP_UNSIGNED, bytes([0x08, 0x2A]), b"\x2a", 0x2A),
    "uint16": (SDP_UNSIGNED, bytes([0x09, 0x12, 0x34]), b"\x12\x34", 0x1234),
    "uint32": (SDP_UNSIGNED, bytes([0x0A, 1, 2, 3, 4]), bytes([1, 2, 3, 4]), 0x01020304),
    "uint64": (SDP_UNSIGNED, bytes([0x0B, 1, 2, 3, 4, 5, 6, 7, 8]), bytes(range(1, 9)), 0x01020304),
    "uint128": (SDP_UNSIGNED, bytes([0x0C, *range(0x10, 0x20)]), bytes(range(0x10, 0x20)), 0x10111213),
    "sint8": (SDP_SIGNED, bytes([0x10, 0xFE]), b"\xfe", 0xFE),
    "sint16": (SDP_SIGNED, bytes([0x11, 0xFF, 0x00]), b"\xff\x00", 0xFF00),
    "sint32": (SDP_SIGNED, bytes([0x12, 0xFF, 0xFF, 0xFF, 0xFF]), b"\xff" * 4, 0xFFFFFFFF),
    "uuid16": (SDP_UUID, bytes([0x19, 0x11, 0x24]), b"\x11\x24", 0x1124),
    "uuid32": (SDP_UUID, bytes([0x1A, 0x00, 0x00, 0x11, 0x24]), b"\x00\x00\x11\x24", 0x1124),
    "uuid128": (SDP_UUID, bytes([0x1C, 0, 0, 0x11, 0x24]) + bytes.fromhex("00001000800000805f9b34fb"),
                bytes([0, 0, 0x11, 0x24]) + bytes.fromhex("00001000800000805f9b34fb"), 0x1124),
    "text8": (SDP_TEXT, b"\x25\x05hello", b"hello", 0x68656C6C),
    "text16": (SDP_TEXT, b"\x26\x00\x05hello", b"hello", 0x68656C6C),
    "text32": (SDP_TEXT, b"\x27\x00\x00\x00\x05hello", b"hello", 0x68656C6C),
    "text-empty": (SDP_TEXT, b"\x25\x00", b"", 0),
    "text-utf8": (SDP_TEXT, b"\x25\x06" + "Tür".encode() + b"\x00\x20", "Tür".encode() + b"\x00\x20", 0x54C3BC72),
    "true": (SDP_BOOLEAN, bytes([0x28, 0x01]), b"\x01", 1),
    "false": (SDP_BOOLEAN, bytes([0x28, 0x00]), b"\x00", 0),
    "sequence8": (SDP_SEQUENCE, bytes([0x35, 0x03, 0x19, 0x11, 0x24]),
                  bytes([0x19, 0x11, 0x24]), 0x191124),
    "sequence16": (SDP_SEQUENCE, bytes([0x36, 0x00, 0x03, 0x19, 0x11, 0x24]), bytes([0x19, 0x11, 0x24]), 0x191124),
    "sequence32": (SDP_SEQUENCE, bytes([0x37, 0, 0, 0, 3, 0x19, 0x11, 0x24]), bytes([0x19, 0x11, 0x24]), 0x191124),
    "sequence-empty": (SDP_SEQUENCE, bytes([0x35, 0x00]), b"", 0),
    "alternative8": (SDP_ALTERNATIVE, bytes([0x3D, 0x03, 0x19, 0x11, 0x24]), bytes([0x19, 0x11, 0x24]), 0x191124),
    "alternative16": (SDP_ALTERNATIVE, bytes([0x3E, 0x00, 0x03, 0x19, 0x11, 0x24]), bytes([0x19, 0x11, 0x24]), 0x191124),
    "alternative32": (SDP_ALTERNATIVE, bytes([0x3F, 0, 0, 0, 3, 0x19, 0x11, 0x24]), bytes([0x19, 0x11, 0x24]),
                      0x191124),
    "url8": (SDP_URL, b"\x45\x0bhttp://a.b/", b"http://a.b/", 0x68747470),
    "url16": (SDP_URL, b"\x46\x00\x0bhttp://a.b/", b"http://a.b/", 0x68747470),
    "url32": (SDP_URL, b"\x47\x00\x00\x00\x0bhttp://a.b/", b"http://a.b/", 0x68747470),
    "nil": (SDP_NIL, b"\x00", b"", 0),
}


@pytest.mark.parametrize("form", FORMS)
@pytest.mark.covers("core_sdp_result")
def test_an_attribute_value_in_each_form_of_element_has_its_type_length_and_number(core, form):
    kind, encoded, value, number = FORMS[form]
    steps = core(*whole(seq(seq(u16(0x0100) + encoded, u16(0x0101) + u8(7)))), attribute(0, 0x0100), attribute(0, 0x0101))
    found(steps[-2], kind, value, number)
    found(steps[-1], SDP_UNSIGNED, b"\x07", 7)


@pytest.mark.parametrize("form", FORMS)
@pytest.mark.covers("core_sdp_result")
def test_an_element_in_each_form_is_stepped_over_to_the_attribute_behind_it(core, form):
    _, encoded, _, _ = FORMS[form]
    steps = core(*whole(seq(seq(u16(0x0100) + encoded, u16(0x0101) + text("after")))), "result", attribute(0, 0x0101))
    assert steps[-2]["record.0.attributes"] == "0100,0101"
    found(steps[-1], SDP_TEXT, b"after")


@pytest.mark.parametrize("form", ["text8", "sequence8", "text16", "url32"])
@pytest.mark.covers("core_sdp_result")
def test_a_long_element_reports_its_whole_length_and_prints_its_first_64_octets(core, form):
    body = bytes(range(200))
    encoded = {"text8": element(SDP_TEXT, body, 5), "text16": element(SDP_TEXT, body, 6),
               "sequence8": element(SDP_SEQUENCE, body[:150], 5), "url32": element(SDP_URL, body, 7)}[form]
    kind = {"text8": SDP_TEXT, "text16": SDP_TEXT, "sequence8": SDP_SEQUENCE, "url32": SDP_URL}[form]
    value = body[:150] if form == "sequence8" else body
    steps = core(*whole(seq(seq(u16(0x0206) + encoded), size_index=6)), attribute(0, 0x0206))
    found(steps[-1], kind, value)


@pytest.mark.parametrize("form", ["text8", "text16", "sequence16"])
@pytest.mark.covers("core_sdp_result")
def test_an_element_that_is_larger_than_255_octets_is_walked_past(core, form):
    body = bytes(300)
    encoded = {"text8": element(SDP_TEXT, bytes(255), 5), "text16": element(SDP_TEXT, body, 6),
               "sequence16": element(SDP_SEQUENCE, body, 6)}[form]
    steps = core(*whole(seq(seq(u16(0x0100) + encoded, u16(0x0101) + u8(9), size_index=6), size_index=6)),
                 attribute(0, 0x0101))
    found(steps[-1], SDP_UNSIGNED, b"\x09", 9)


@pytest.mark.parametrize("size_index", [5, 6, 7], ids=["8", "16", "32"])
@pytest.mark.covers("core_sdp_result")
def test_the_list_of_records_and_each_record_may_have_any_size_form_of_header(core, size_index):
    record = seq(u16(0x0001) + u8(0), size_index=size_index)
    steps = core(*whole(seq(record, record, size_index=size_index)), attribute(0, 1), attribute(1, 1))
    assert steps[-3]["records"] == "2"
    found(steps[-2], SDP_UNSIGNED, b"\x00", 0)
    found(steps[-1], SDP_UNSIGNED, b"\x00", 0)


@pytest.mark.covers("core_sdp_result")
def test_a_hid_device_record_is_walked_with_its_attributes(core):
    descriptor = bytes(range(80))
    record = attributes((0x0000, u32(0x00010003)), (0x0001, seq(uuid16(HID))),
                        (0x0004, seq(seq(uuid16(0x0100), u16(0x0011)), seq(uuid16(0x0011)))),
                        (0x0005, seq(uuid16(0x1002))), (0x0006, seq(u16(0x656E), u16(0x006A), u16(0x0100))),
                        (0x0009, seq(seq(uuid16(HID), u16(0x0101)))),
                        (0x000D, seq(seq(seq(uuid16(0x0100), u16(0x0013)), seq(uuid16(0x0011))))),
                        (0x0100, text("Keyboard")), (0x0101, text("USB > BT Keyboard")), (0x0102, text("Maker")),
                        (0x0200, u16(0x0100)), (0x0201, u16(0x0111)), (0x0202, u8(0x40)), (0x0203, u8(0x21)),
                        (0x0204, boolean(True)), (0x0205, boolean(True)),
                        (0x0206, seq(seq(u8(0x22), element(SDP_TEXT, descriptor, 5)))),
                        (0x0207, seq(seq(u16(0x0409), u16(0x0100)))), (0x0209, boolean(False)),
                        (0x020A, boolean(True)), (0x020C, u16(0x0C80)), (0x020D, boolean(True)),
                        (0x020E, boolean(True)))
    steps = core(*whole(seq(record)), attribute(0, 0x0201), attribute(0, 0x0202), attribute(0, 0x0204),
                 attribute(0, 0x0206), attribute(0, 0x0207), attribute(0, 0x020E), attribute(0, 0x0100),
                 attribute(0, 0x0210))
    listing = steps[-9]["record.0.attributes"].split(",")
    assert listing[0] == "0000" and listing[-1] == "020e" and len(listing) == 23
    found(steps[-8], SDP_UNSIGNED, b"\x01\x11", 0x0111)
    found(steps[-7], SDP_UNSIGNED, b"\x40", 0x40)
    found(steps[-6], SDP_BOOLEAN, b"\x01", 1)
    found(steps[-5], SDP_SEQUENCE, seq(u8(0x22), element(SDP_TEXT, descriptor, 5)))
    assert steps[-5]["attribute.length"] == "86"      # longer than the 64 octets printed
    found(steps[-4], SDP_SEQUENCE, seq(u16(0x0409), u16(0x0100)))
    found(steps[-3], SDP_BOOLEAN, b"\x01", 1)
    found(steps[-2], SDP_TEXT, b"Keyboard")
    assert steps[-1]["attribute.found"] == "no"


# The walker: results that do not hold together ----------------------------------------------------------------------


TRUNCATED = {
    "sequence-runs-past-the-data": seq(RECORD)[:-3],
    "sequence-stated-longer": bytes([0x35, len(RECORD) + 1]) + RECORD,
    "sequence-stated-far-longer": bytes([0x37, 0xFF, 0xFF, 0xFF, 0xFF]) + RECORD,
    "sequence-size-wraps": bytes([0x37, 0xFF, 0xFF, 0xFF, 0xFC]) + RECORD,
    "sequence-size-just-past": bytes([0x37, 0x00, 0x00, 0x10, 0x00]) + RECORD,
    "header-alone": b"\x35",
    "header-cut-in-the-size-16": b"\x36\x00",
    "header-cut-in-the-size-32": b"\x37\x00\x00\x00",
    "header-with-no-size-16": b"\x36",
    "header-with-no-size-32": b"\x37",
    "not-a-sequence": u8(7),
    "text-not-a-sequence": text("not records"),
    "uuid-not-a-sequence": uuid128(HID),
    "nil": nil(),
}


@pytest.mark.parametrize("case", TRUNCATED)
@pytest.mark.covers("core_sdp_result")
def test_a_result_that_does_not_hold_together_has_no_records_and_no_attributes(core, case):
    steps = core(*whole(TRUNCATED[case]), attribute(0, 0), attribute(0, 1), attribute(1, 0))
    assert steps[-4]["records"] == "0" and "record.0.attributes" not in steps[-4]
    assert [step["attribute.found"] for step in steps[-3:]] == ["no", "no", "no"]


SMALL = attributes((0x0000, u32(7)), (0x0001, seq(uuid16(0x1101))))


@pytest.mark.covers("core_sdp_result")
def test_a_result_cut_off_at_any_octet_with_its_list_header_made_to_fit_has_the_records_that_are_whole(core):
    body = SMALL * 3
    for cut in range(len(body) + 1):
        steps = core(*whole(element(SDP_SEQUENCE, body[:cut], 5)), attribute(2, 0), attribute(0, 1))
        assert steps[-3]["records"] == str(cut // len(SMALL)), cut
        assert steps[-2]["attribute.found"] == ("yes" if cut == len(body) else "no"), cut
        assert steps[-1]["attribute.found"] == ("yes" if cut >= len(SMALL) else "no"), cut


@pytest.mark.covers("core_sdp_result")
def test_a_result_cut_off_at_any_octet_with_the_lists_header_left_as_it_was_has_no_records(core):
    full = seq(SMALL, SMALL, SMALL)
    for cut in range(len(full)):
        steps = core(*whole(full[:cut]), attribute(0, 0))
        assert steps[-2]["records"] == "0" and steps[-1]["attribute.found"] == "no", cut


@pytest.mark.covers("core_sdp_result")
def test_a_record_that_claims_more_than_the_list_holds_ends_the_walk_at_the_records_before_it(core):
    lists = seq(RECORD, bytes([0x35, len(RECORD) + 9]) + RECORD[2:])
    steps = core(*whole(lists), "result", attribute(0, 1), attribute(1, 1))
    assert steps[-3]["records"] == "1"
    assert steps[-2]["attribute.found"] == "yes"
    assert steps[-1]["attribute.found"] == "no"


@pytest.mark.covers("core_sdp_result")
def test_an_attribute_id_with_no_value_is_not_found_and_the_record_shows_the_ids_before_it(core):
    record = seq(u16(0x0000) + u32(5) + u16(0x0001))
    steps = core(*whole(seq(record)), "result", attribute(0, 0), attribute(0, 1))
    assert steps[-3]["records"] == "1" and steps[-3]["record.0.attributes"] == "0000"
    assert steps[-2]["attribute.found"] == "yes"
    assert steps[-1]["attribute.found"] == "no"


@pytest.mark.covers("core_sdp_result")
def test_a_record_that_is_only_an_attribute_id_has_no_attributes(core):
    steps = core(*whole(seq(seq(u16(0x0000)))), "result", attribute(0, 0))
    assert steps[-2]["records"] == "1" and steps[-2]["record.0.attributes"] == ""
    assert steps[-1]["attribute.found"] == "no"


@pytest.mark.parametrize("value", [b"\x35", b"\x35\x05\x19", b"\x25\x05ab", b"\x0a\x00\x00", b"\x37\x00\x00",
                                   b"\x36\x01", b"\x26\xff\xff", b"\x27\xff\xff\xff\xff"],
                         ids=["header", "sequence-short", "text-short", "uint32-short", "size-short", "size-16-short",
                              "text-huge", "text-hugest"])
@pytest.mark.covers("core_sdp_result")
def test_an_attribute_value_cut_short_is_not_found_and_does_not_read_past_the_record(core, value):
    record = seq(u16(0x0000) + u32(5) + u16(0x0100) + value)
    steps = core(*whole(seq(record)), "result", attribute(0, 0), attribute(0, 0x0100))
    assert steps[-3]["records"] == "1"
    assert steps[-2]["attribute.found"] == "yes"
    assert steps[-1]["attribute.found"] == "no"


@pytest.mark.parametrize("value", [b"\x25\x7f", b"\x26\x00\x80", b"\x27\x00\x00\x00\x90", b"\x35\x40"],
                         ids=["text8", "text16", "text32", "sequence"])
@pytest.mark.covers("core_sdp_result")
def test_an_inner_element_that_runs_past_its_record_into_the_next_is_not_found(core, value):
    lists = seq(seq(u16(0x0100) + value), seq(u16(0x0101) + text("x" * 0x90)))
    steps = core(*whole(lists), attribute(0, 0x0100), attribute(1, 0x0101))
    assert steps[-2]["attribute.found"] == "no"
    found(steps[-1], SDP_TEXT, b"x" * 0x90)


@pytest.mark.parametrize("length", [0xFFFFFFFF, 0xFFFFFFF0, 0x80000000, 0x7FFFFFFF, 0x10000])
@pytest.mark.covers("core_sdp_result")
def test_element_sizes_near_the_top_of_the_range_do_not_wrap_around(core, length):
    for kind in (SDP_TEXT, SDP_SEQUENCE, SDP_URL, SDP_ALTERNATIVE):
        header = bytes([kind << 3 | 7]) + struct.pack(">I", length)
        for lists in (header + b"abc", seq(header + b"abc"), seq(seq(u16(1) + header + b"abc")),
                      seq(seq(u16(1) + u8(0) + u16(2) + header))):
            steps = core(*whole(lists), attribute(0, 1), attribute(0, 2), attribute(1, 1))
            assert steps[-1]["attribute.found"] == "no"
            assert steps[-4]["result.length"] == str(len(lists))


@pytest.mark.covers("core_sdp_result")
def test_deeply_nested_sequences_are_one_element_and_not_followed(core):
    value = u8(1)
    for _ in range(60):
        value = seq(value)
    steps = core(*whole(seq(attributes((0x0100, value)))), attribute(0, 0x0100))
    found(steps[-1], SDP_SEQUENCE, value[2:])


@pytest.mark.covers("core_sdp_result")
def test_an_element_in_the_list_that_is_not_a_sequence_is_a_record_without_attributes(core):
    steps = core(*whole(seq(u8(1), text("record"), attributes((0x0000, u32(1))))), attribute(0, 0), attribute(1, 0),
                 attribute(2, 0))
    assert [step["attribute.found"] for step in steps[-3:]] == ["no", "no", "yes"]


@pytest.mark.covers("core_sdp_search", "CORE_EVENT_SDP_DONE")
def test_a_response_that_brings_nothing_and_asks_to_be_continued_is_malformed(core):
    # a device could keep the search going for ever with it
    steps = core(*searching(reply(sdp_response(1, LISTS[:5], b"\x01")), reply(sdp_response(2, b"", b"\x01")), "result"))
    assert steps[-2].events == [done(STATUS_MALFORMED)] and steps[-2].sent == [closing()]
    assert steps[-1]["result.length"] == "0"
