# SPDX-License-Identifier: MPL-2.0
"""The data path (core/acl.c): fragmenting, the controller's credits, putting received fragments together; and the
reading of the device's features after a connection comes up (core/link.c), which channels wait for."""
import struct

import pytest

from support import (FEATURE_EXTENDED_FEATURES, FIRST_CID, HANDLE, OTHER_HANDLE, PEER_CID, READ_REMOTE_EXTENDED,
                     READ_REMOTE_FEATURES, Controller, acl, bits, command, connection_complete, data_rx,
                     disconnection_complete, event, events, l2cap, linked, open_channel, opcodes, packet,
                     remote_extended_features, remote_features, rx_acl, running, sig_connection_request, sig_out,
                     two_links, DEVICE)

pytestmark = pytest.mark.logic

OK, BUSY, FULL, ARGUMENT = "0", "2", "3", "5"       # CORE_OK, CORE_ERROR_BUSY, CORE_ERROR_FULL, CORE_ERROR_ARGUMENT
SETUP_TIMEOUT = 4000            # CORE_SETUP_TIMEOUT
BUFFERS = 24                    # CORE_BUFFERS
QUEUE = 8                       # CORE_CHANNEL_QUEUE
MTU = 672                       # CORE_L2CAP_MTU
PSM = 0x1001
FEATURE_NO_FLUSH = 54           # Non-flushable Packet Boundary Flag (Volume 2 Part C, 3.3)
EXTENDED_FEATURES = bits(FEATURE_EXTENDED_FEATURES)
START, START_NO_FLUSH, CONTINUE = 2, 0, 1       # Packet_Boundary_Flag, host to controller (Volume 4 Part E, 5.4.2)
BROADCAST_SHIFT = 14            # the Broadcast_Flag's bit in the handle field
UNKNOWN_HANDLE = 0x0099


def completed(*pairs: tuple[int, int]) -> str:
    """An rx= step for Number Of Completed Packets: Num_Handles, then each Connection_Handle with its
    Num_Completed_Packets."""
    return event(0x13, bytes([len(pairs)]) + b"".join(struct.pack("<HH", handle, count) for handle, count in pairs))


def controller_with(**fields) -> Controller:
    """A Controller with some fields changed (acl_length, acl_packets, features...)."""
    controller = Controller()
    for name, value in fields.items():
        setattr(controller, name, value)
    return controller


def pdu(payload: bytes, cid: int = PEER_CID) -> bytes:
    """The PDU the core sends for a payload on the channel the builders open: header, payload."""
    return l2cap(cid, payload)


def sent_acl(data: bytes, boundary: int = START, handle: int = HANDLE) -> dict[str, str]:
    """What LogicCore prints for one ACL packet the core sent."""
    return packet(acl(handle, data, boundary))


def counted(length: int) -> bytes:
    """The payload a fill= step sends: octets counting up from 0, wrapping at 256."""
    return bytes(index % 256 for index in range(length))


def all_sent(steps) -> list[dict[str, str]]:
    """Every packet the core sent over @steps."""
    return [item for step in steps for item in step.sent]


def waiting(*steps, controller=None, **statuses):
    """A running controller with link 0 up and its features not yet in, a channel to PSM already asked for, then
    @steps."""
    return running("connect=" + "aa:bb:cc:dd:ee:01", "auto", connection_complete("aa:bb:cc:dd:ee:01", HANDLE), "auto",
                   f"open=0,{PSM},0", *steps, controller=controller, **statuses)


def connection_request_out() -> dict[str, str]:
    """The Connection Request a channel to PSM sends: identifier 1, our end 0x0040."""
    return sig_out(sig_connection_request(1, PSM, FIRST_CID))


def read_features(handle: int = HANDLE) -> dict[str, str]:
    """The Read Remote Supported Features command."""
    return packet(command(READ_REMOTE_FEATURES, struct.pack("<H", handle)))


def read_extended(handle: int = HANDLE) -> dict[str, str]:
    """The Read Remote Extended Features command: Connection_Handle, Page_Number 1."""
    return packet(command(READ_REMOTE_EXTENDED, struct.pack("<HB", handle, 1)))


# The device's features ------------------------------------------------------------------------------------------


@pytest.mark.covers("HCI_EVENT_REMOTE_FEATURES_COMPLETE")
def test_a_connection_that_comes_up_has_its_supported_features_read_with_its_handle(core):
    steps = core(*running("connect=aa:bb:cc:dd:ee:01", "auto", connection_complete("aa:bb:cc:dd:ee:01", 0x0123)))
    assert steps[-1].sent == [read_features(0x0123)]


@pytest.mark.parametrize("device_has, controller_has, extended", [
    (True, True, True), (True, False, False), (False, True, False), (False, False, False)],
    ids=["both", "device-only", "controller-only", "neither"])
@pytest.mark.covers("HCI_EVENT_REMOTE_FEATURES_COMPLETE", "HCI_EVENT_REMOTE_EXTENDED_FEATURES_COMPLETE")
def test_page_1_is_read_only_when_device_and_controller_both_have_extended_features(core, device_has,
                                                                                   controller_has, extended):
    controller = controller_with(features=EXTENDED_FEATURES if controller_has else bytes(8))
    steps = core(*waiting(remote_features(HANDLE, EXTENDED_FEATURES if device_has else bytes(8)),
                          controller=controller))
    assert steps[-1].sent == ([read_extended()] if extended else [connection_request_out()])


@pytest.mark.covers("HCI_EVENT_REMOTE_EXTENDED_FEATURES_COMPLETE")
def test_the_extended_features_answer_lets_the_waiting_channel_start(core):
    steps = core(*waiting(remote_features(HANDLE, EXTENDED_FEATURES), "auto",
                          remote_extended_features(HANDLE, page=1, features=bits(0))))
    assert steps[-1].sent == [connection_request_out()]
    assert steps[-1]["wait"] == "5000"      # the link's idle time; the channel's 40 s run behind it


@pytest.mark.covers("HCI_EVENT_REMOTE_FEATURES_COMPLETE")
def test_a_channel_opened_before_the_features_are_in_waits_for_them(core):
    steps = core(*waiting("auto", remote_features(HANDLE)))
    assert steps[-2].sent == [] and steps[-1].sent == [connection_request_out()]


@pytest.mark.parametrize("status", [0x01, 0x10, 0x1F])
@pytest.mark.covers("HCI_EVENT_REMOTE_FEATURES_COMPLETE")
def test_a_failing_supported_features_status_still_lets_channels_start(core, status):
    steps = core(*waiting("auto", remote_features(HANDLE, EXTENDED_FEATURES, code=status)))
    assert steps[-1].sent == [connection_request_out()]


@pytest.mark.parametrize("status", [0x01, 0x10])
@pytest.mark.covers("HCI_EVENT_REMOTE_EXTENDED_FEATURES_COMPLETE")
def test_a_failing_extended_features_status_still_lets_channels_start(core, status):
    steps = core(*waiting(remote_features(HANDLE, EXTENDED_FEATURES), "auto",
                          remote_extended_features(HANDLE, page=1, code=status)))
    assert steps[-1].sent == [connection_request_out()]


@pytest.mark.covers("HCI_EVENT_REMOTE_FEATURES_COMPLETE")
def test_a_refused_supported_features_command_lets_channels_start(core):
    steps = core(*running("connect=aa:bb:cc:dd:ee:01", "auto", connection_complete("aa:bb:cc:dd:ee:01", HANDLE),
                          "open=0,%d,0" % PSM, "auto", features_status=0x0C))
    assert steps[-1].sent == [connection_request_out()]


@pytest.mark.covers("HCI_EVENT_REMOTE_EXTENDED_FEATURES_COMPLETE")
def test_a_refused_extended_features_command_lets_channels_start(core):
    steps = core(*waiting(remote_features(HANDLE, EXTENDED_FEATURES), "auto", extended_status=0x0C))
    assert steps[-1].sent == [connection_request_out()]


@pytest.mark.covers("HCI_EVENT_REMOTE_FEATURES_COMPLETE")
def test_no_answer_to_the_supported_features_read_lets_channels_start_after_4_seconds(core):
    steps = core(*waiting("auto", f"tick={SETUP_TIMEOUT - 1}", "tick=1"))
    assert steps[-2].sent == [] and steps[-1].sent == [connection_request_out()]


@pytest.mark.covers("HCI_EVENT_REMOTE_EXTENDED_FEATURES_COMPLETE")
def test_no_answer_to_the_extended_features_read_lets_channels_start_after_4_seconds(core):
    steps = core(*waiting(remote_features(HANDLE, EXTENDED_FEATURES), "auto", f"tick={SETUP_TIMEOUT - 1}", "tick=1"))
    assert steps[-2].sent == [] and steps[-1].sent == [connection_request_out()]


@pytest.mark.covers("HCI_EVENT_REMOTE_FEATURES_COMPLETE")
def test_a_features_answer_for_a_handle_no_link_has_changes_nothing(core):
    steps = core(*waiting("auto", remote_features(UNKNOWN_HANDLE)))
    assert steps[-1].sent == []


# Sending ---------------------------------------------------------------------------------------------------------


@pytest.mark.covers("core_channel_send")
def test_a_payload_is_one_packet_with_the_length_and_the_devices_channel_id(core):
    steps = core(*linked(*open_channel(), "send=0:010203"))
    assert steps[-1]["result"] == OK
    assert steps[-1].sent == [sent_acl(pdu(b"\x01\x02\x03"))]


@pytest.mark.covers("core_channel_send")
def test_the_first_fragment_is_non_flushable_when_the_controller_has_the_feature(core):
    controller = controller_with(features=bits(FEATURE_NO_FLUSH))
    steps = core(*linked(*open_channel(), "send=0:01", controller=controller))
    assert steps[-1].sent == [sent_acl(pdu(b"\x01"), START_NO_FLUSH)]


@pytest.mark.parametrize("room, length", [(27, 100), (48, 100), (27, 50), (27, 23), (48, 44), (27, 1)])
@pytest.mark.covers("core_channel_send")
def test_a_pdu_longer_than_the_controllers_packet_length_is_cut_into_fragments_of_that_length(core, room, length):
    controller = controller_with(acl_length=room)
    steps = core(*linked(*open_channel(), f"fill=0,{length}", controller=controller))
    whole = pdu(counted(length))
    pieces = [whole[start:start + room] for start in range(0, len(whole), room)]
    assert steps[-1]["result"] == OK
    assert steps[-1].sent == [sent_acl(piece, START if index == 0 else CONTINUE) for index, piece in enumerate(pieces)]


@pytest.mark.covers("core_channel_send")
def test_a_pdu_that_fits_exactly_is_one_packet_with_no_empty_fragment_after_it(core):
    controller = controller_with(acl_length=54)
    steps = core(*linked(*open_channel(), "fill=0,50", controller=controller))
    assert steps[-1].sent == [sent_acl(pdu(counted(50)))]


@pytest.mark.covers("core_channel_send")
def test_the_largest_pdu_goes_out_in_fragments_that_add_up_to_it(core):
    controller = controller_with(acl_length=27, acl_packets=32)
    steps = core(*linked(*open_channel(), f"fill=0,{MTU}", controller=controller))
    sent = steps[-1].sent
    assert len(sent) == -(-(MTU + 4) // 27) and [item["length"] for item in sent[:-1]] == ["32"] * (len(sent) - 1)
    assert sent[0] == sent_acl(pdu(counted(MTU))[:27])
    assert sent[-1] == sent_acl(pdu(counted(MTU))[27 * (len(sent) - 1):], CONTINUE)


@pytest.mark.covers("core_channel_send")
def test_a_controller_length_above_1024_is_used_up_to_1024(core):
    controller = controller_with(acl_length=4000)
    steps = core(*linked(*open_channel(), f"fill=0,{MTU}", controller=controller))
    assert steps[-1].sent == [sent_acl(pdu(counted(MTU)))]      # the largest PDU is shorter than the cap anyway


# Credits ---------------------------------------------------------------------------------------------------------

POOL = 4                        # the controller's buffers in the credit tests: the channel's own setup uses 3


def small() -> Controller:
    """A controller with POOL buffers."""
    return controller_with(acl_packets=POOL)


def settled(number: int = 0, link: int = 0) -> list[str]:
    """open_channel(), and the controller's completion of the 3 signalling packets it took to open it."""
    return [*open_channel(number=number, link=link), completed((HANDLE + link, 3))]


def sends(count: int, first: int = 1, channel: int = 0) -> list[str]:
    """Steps that send @count payloads of one octet each, counting from @first."""
    return [f"send={channel}:{number:02x}" for number in range(first, first + count)]


def one(number: int, handle: int = HANDLE) -> dict[str, str]:
    """The packet that carries the one-octet payload @number."""
    return sent_acl(pdu(bytes([number])), handle=handle)


@pytest.mark.covers("core_channel_send", "HCI_EVENT_NUMBER_OF_COMPLETED_PACKETS")
def test_no_more_fragments_are_outstanding_than_the_controller_has_buffers(core):
    steps = core(*linked(*settled(), *sends(POOL + 1), controller=small()))
    assert all_sent(steps[-POOL - 1:]) == [one(number) for number in range(1, POOL + 1)]
    assert steps[-1]["result"] == OK


@pytest.mark.covers("HCI_EVENT_NUMBER_OF_COMPLETED_PACKETS")
def test_number_of_completed_packets_releases_the_waiting_fragments(core):
    steps = core(*linked(*settled(), *sends(POOL + 2), completed((HANDLE, 1)), completed((HANDLE, 1)),
                         controller=small()))
    assert steps[-2].sent == [one(POOL + 1)] and steps[-1].sent == [one(POOL + 2)]


@pytest.mark.covers("HCI_EVENT_NUMBER_OF_COMPLETED_PACKETS")
def test_a_completion_count_beyond_the_pool_does_not_grow_it(core):
    steps = core(*linked(*settled(), completed((HANDLE, 5)), *sends(POOL + 1), controller=small()))
    assert all_sent(steps[-POOL - 1:]) == [one(number) for number in range(1, POOL + 1)]


@pytest.mark.covers("HCI_EVENT_NUMBER_OF_COMPLETED_PACKETS")
def test_a_completion_count_larger_than_what_the_link_has_outstanding_is_cut_to_it(core):
    # link 0 has 1 fragment out, link 1 has 2: one credit is free. A count of 5 for link 0 may free only its own.
    steps = core(*two_links(*settled(), *settled(1, 1), *sends(1), *sends(2, channel=1), completed((HANDLE, 5)),
                            *sends(4, first=2), controller=small()))
    assert len(all_sent(steps[-4:])) == 2


@pytest.mark.covers("HCI_EVENT_NUMBER_OF_COMPLETED_PACKETS")
def test_a_completion_for_an_unknown_handle_is_ignored(core):
    steps = core(*linked(*settled(), *sends(POOL + 1), completed((UNKNOWN_HANDLE, 1)), completed((HANDLE, 1)),
                         controller=small()))
    assert steps[-2].sent == [] and steps[-1].sent == [one(POOL + 1)]


@pytest.mark.covers("HCI_EVENT_NUMBER_OF_COMPLETED_PACKETS")
def test_a_truncated_number_of_completed_packets_is_ignored(core):
    short = event(0x13, bytes([2]) + struct.pack("<HH", HANDLE, 1))         # says 2 pairs, carries 1
    steps = core(*linked(*settled(), *sends(POOL + 1), short, completed((HANDLE, 1)), controller=small()))
    assert steps[-2].sent == [] and steps[-1].sent == [one(POOL + 1)]


@pytest.mark.covers("HCI_EVENT_NUMBER_OF_COMPLETED_PACKETS")
def test_one_completion_event_can_name_several_links(core):
    steps = core(*two_links(*settled(), *settled(1, 1), *sends(2), *sends(2, channel=1), *sends(1, 3),
                            *sends(1, 9, channel=1), completed((HANDLE, 1), (OTHER_HANDLE, 1)), controller=small()))
    assert steps[-1].sent == [one(3), one(9, OTHER_HANDLE)]


@pytest.mark.covers("HCI_EVENT_NUMBER_OF_COMPLETED_PACKETS", "core_channel_send")
def test_the_link_with_fewer_fragments_outstanding_sends_next(core):
    steps = core(*two_links(*settled(), *settled(1, 1), *sends(POOL + 1), *sends(1, 9, channel=1),
                            completed((HANDLE, 1)), controller=small()))
    assert steps[-1].sent == [one(9, OTHER_HANDLE)]


@pytest.mark.covers("HCI_EVENT_DISCONNECTION_COMPLETE", "core_channel_send")
def test_a_link_going_down_returns_its_credits_and_the_other_link_sends(core):
    steps = core(*two_links(*settled(), *settled(1, 1), *sends(POOL), *sends(1, 9, channel=1),
                            disconnection_complete(HANDLE), controller=small()))
    assert steps[-1].sent == [one(9, OTHER_HANDLE)]


@pytest.mark.covers("HCI_EVENT_DISCONNECTION_COMPLETE", "core_channel_send")
def test_a_link_going_down_frees_the_pdus_it_had_queued(core):
    # the first POOL PDUs leave and give their buffers back; the next BUFFERS take every buffer
    steps = core(*two_links(*settled(), *settled(1, 1), *sends(POOL + BUFFERS + 1), disconnection_complete(HANDLE),
                            *sends(1, 9, channel=1), controller=small()))
    assert steps[-3]["result"] == FULL                         # the last send before the link went down
    assert steps[-1]["result"] == OK and steps[-1].sent == [one(9, OTHER_HANDLE)]


@pytest.mark.covers("HCI_EVENT_DISCONNECTION_COMPLETE", "core_channel_send")
def test_the_last_link_going_down_makes_the_pool_whole_again(core):
    steps = core(*linked(*settled(), *sends(POOL), disconnection_complete(HANDLE),
                         f"connect={DEVICE}", "auto", connection_complete(DEVICE, HANDLE), "auto",
                         remote_features(HANDLE), *settled(), *sends(POOL + 1), controller=small()))
    assert all_sent(steps[-POOL - 1:]) == [one(number) for number in range(1, POOL + 1)]


@pytest.mark.covers("core_channel_send")
def test_a_packet_the_transport_refuses_stays_queued_until_writable(core):
    # core_run() runs after every step and tries again, so the transport refuses twice: the send and that
    steps = core(*linked(*settled(), "refuse=2", "send=0:01", "writable"))
    assert steps[-2]["result"] == OK and steps[-2].sent == [] and steps[-1].sent == [one(1)]


@pytest.mark.covers("core_channel_send", "HCI_EVENT_NUMBER_OF_COMPLETED_PACKETS")
def test_a_refusal_in_the_middle_of_a_pdu_resumes_at_the_next_fragment(core):
    controller = controller_with(acl_length=27, acl_packets=POOL)
    whole = pdu(counted(60))
    steps = core(*linked(*settled(), *sends(POOL - 1), "fill=0,60", "refuse=2", completed((HANDLE, 1)), "writable",
                         completed((HANDLE, 1)), controller=controller))
    assert steps[-5].sent == [sent_acl(whole[:27])] and steps[-4].sent == [] and steps[-3].sent == []
    assert steps[-2].sent == [sent_acl(whole[27:54], CONTINUE)] and steps[-1].sent == [sent_acl(whole[54:], CONTINUE)]


@pytest.mark.covers("core_channel_send")
def test_a_refused_fragment_costs_no_credit(core):
    steps = core(*linked(*settled(), "refuse=3", "send=0:01", "writable", *sends(POOL, 2), controller=small()))
    assert all_sent(steps[-POOL - 2:]) == [one(number) for number in range(1, POOL + 1)]


# The buffer pool -------------------------------------------------------------------------------------------------


@pytest.mark.covers("core_channel_send", "CORE_EVENT_CHANNEL_WRITABLE", "HCI_EVENT_NUMBER_OF_COMPLETED_PACKETS")
def test_with_all_buffers_used_a_send_is_full_and_a_writable_event_follows_when_one_frees(core):
    # the first POOL PDUs leave at once and give their buffers back; the next BUFFERS take every buffer
    steps = core(*linked(*settled(), *sends(POOL + BUFFERS), "send=0:aa", completed((HANDLE, 1)), "send=0:bb",
                         controller=small()))
    results = [step["result"] for step in steps[-POOL - BUFFERS - 3:-3]]
    assert results == [OK] * (POOL + BUFFERS) and steps[-3]["result"] == FULL
    assert steps[-2].events == ["channel_writable=0,0x00"] and steps[-1]["result"] == OK


@pytest.mark.covers("core_channel_send", "CORE_EVENT_CHANNEL_WRITABLE")
def test_a_writable_event_comes_only_after_a_refused_send(core):
    steps = core(*linked(*settled(), *sends(POOL + 1), completed((HANDLE, 1)), controller=small()))
    assert steps[-1].events == []


@pytest.mark.parametrize("length, result", [(MTU, OK), (MTU + 1, ARGUMENT)])
@pytest.mark.covers("core_channel_send")
def test_a_payload_above_the_channels_mtu_is_an_argument_error(core, length, result):
    steps = core(*linked(*open_channel(), f"fill=0,{length}"))
    assert steps[-1]["result"] == result
    assert (steps[-1].sent == []) == (result == ARGUMENT)


# Receiving -------------------------------------------------------------------------------------------------------


def fragments(whole: bytes, *cuts: int, handle: int = HANDLE) -> list[str]:
    """rx= steps that carry @whole as a first fragment and continuations, cut at the offsets @cuts."""
    bounds = [0, *cuts, len(whole)]
    return [rx_acl(acl(handle, whole[start:end], START if index == 0 else CONTINUE))
            for index, (start, end) in enumerate(zip(bounds, bounds[1:]))]


def received(step) -> tuple[str, str]:
    """What a receive= step returned: the length and the payload."""
    return step["length"], step["payload"]


@pytest.mark.covers("CORE_EVENT_CHANNEL_DATA", "core_channel_receive")
def test_a_pdu_in_one_packet_is_a_payload_for_its_channel(core):
    steps = core(*linked(*open_channel(), data_rx(FIRST_CID, b"hello"), "receive=0"))
    assert steps[-2].events == ["channel_data=0,0x00"]
    assert received(steps[-1]) == ("5", b"hello".hex())


@pytest.mark.parametrize("cuts", [(1,), (2,), (3,), (4,), (5,), (12,), (1, 2, 3), (2, 6, 9), (23,)])
@pytest.mark.covers("CORE_EVENT_CHANNEL_DATA", "core_channel_receive")
def test_a_pdu_split_across_fragments_is_put_together_wherever_it_is_cut(core, cuts):
    payload = counted(20)
    steps = core(*linked(*open_channel(), *fragments(l2cap(FIRST_CID, payload), *cuts), "receive=0"))
    assert events(steps[-len(cuts) - 2:-1]) == ["channel_data=0,0x00"]
    assert received(steps[-1]) == ("20", payload.hex())


@pytest.mark.covers("CORE_EVENT_CHANNEL_DATA")
def test_a_continuation_with_nothing_to_continue_is_dropped(core):
    steps = core(*linked(*open_channel(), rx_acl(acl(HANDLE, l2cap(FIRST_CID, b"abc")[2:], CONTINUE)),
                         data_rx(FIRST_CID, b"ok"), "receive=0", "receive=0"))
    assert [item for item in events(steps) if item.startswith("channel")] == ["channel_open=0,0x00",
                                                                              "channel_data=0,0x00"]
    assert received(steps[-2]) == ("2", b"ok".hex()) and received(steps[-1])[0] == "0"


@pytest.mark.covers("CORE_EVENT_CHANNEL_DATA", "core_channel_receive")
def test_a_new_first_fragment_drops_the_pdu_that_was_incomplete(core):
    old = fragments(l2cap(FIRST_CID, counted(20)), 8)
    steps = core(*linked(*open_channel(), old[0], data_rx(FIRST_CID, b"new"), old[1], "receive=0", "receive=0"))
    assert received(steps[-2]) == ("3", b"new".hex()) and received(steps[-1])[0] == "0"


@pytest.mark.covers("CORE_EVENT_CHANNEL_DATA", "core_channel_receive")
def test_a_continuation_that_runs_past_the_stated_length_drops_the_pdu(core):
    start = rx_acl(acl(HANDLE, l2cap(FIRST_CID, counted(10))[:9]))              # 4 + 5 of 4 + 10
    steps = core(*linked(*open_channel(), start, rx_acl(acl(HANDLE, counted(8), CONTINUE)), "receive=0",
                         rx_acl(acl(HANDLE, counted(1), CONTINUE)), data_rx(FIRST_CID, b"ok"), "receive=0"))
    assert received(steps[-4])[0] == "0" and received(steps[-1]) == ("2", b"ok".hex())
    assert events(steps).count("channel_data=0,0x00") == 1


@pytest.mark.covers("CORE_EVENT_CHANNEL_DATA", "core_channel_receive")
def test_a_first_fragment_longer_than_its_stated_length_is_cut_to_it(core):
    steps = core(*linked(*open_channel(), rx_acl(acl(HANDLE, struct.pack("<HH", 3, FIRST_CID) + counted(9))),
                         "receive=0", "receive=0"))
    assert received(steps[-2]) == ("3", counted(3).hex()) and received(steps[-1])[0] == "0"


@pytest.mark.parametrize("length, kept", [(MTU, True), (MTU + 1, False), (MTU + 300, False)])
@pytest.mark.covers("CORE_EVENT_CHANNEL_DATA", "core_channel_receive")
def test_a_pdu_longer_than_a_buffer_is_dropped_and_the_next_one_still_arrives(core, length, kept):
    big = l2cap(FIRST_CID, counted(length) if length < 256 else bytes(length))
    steps = core(*linked(*open_channel(), *fragments(big, 500), data_rx(FIRST_CID, b"next"), "receive=0",
                         "receive=0"))
    if kept:
        assert received(steps[-2])[0] == str(length) and received(steps[-1]) == ("4", b"next".hex())
    else:
        assert received(steps[-2]) == ("4", b"next".hex()) and received(steps[-1])[0] == "0"


@pytest.mark.parametrize("flag", [0b01, 0b10, 0b11], ids=["active", "parked", "reserved"])
@pytest.mark.covers("CORE_EVENT_CHANNEL_DATA")
def test_a_packet_with_a_broadcast_flag_is_dropped(core, flag):
    steps = core(*linked(*open_channel(), rx_acl(acl(HANDLE | (flag << BROADCAST_SHIFT), l2cap(FIRST_CID, b"x"))),
                         "receive=0"))
    assert steps[-2].events == [] and received(steps[-1])[0] == "0"


@pytest.mark.covers("CORE_EVENT_CHANNEL_DATA")
def test_a_packet_for_an_unknown_handle_is_dropped(core):
    steps = core(*linked(*open_channel(), data_rx(FIRST_CID, b"x", handle=UNKNOWN_HANDLE), "receive=0"))
    assert steps[-2].events == [] and received(steps[-1])[0] == "0"


@pytest.mark.parametrize("data", [b"\x02", b"\x02\x42", b"\x02\x42\x20", b"\x02\x42\x20\x05"],
                         ids=["type-only", "half-handle", "no-length", "half-length"])
@pytest.mark.covers("CORE_EVENT_CHANNEL_DATA")
def test_a_packet_shorter_than_its_header_is_dropped(core, data):
    steps = core(*linked(*open_channel(), "rx=" + data.hex(), data_rx(FIRST_CID, b"ok"), "receive=0"))
    assert steps[-3].events == [] and received(steps[-1]) == ("2", b"ok".hex())


@pytest.mark.covers("CORE_EVENT_CHANNEL_DATA")
def test_a_packet_claiming_more_data_than_it_carries_is_dropped(core):
    claim = bytes([2]) + struct.pack("<HH", HANDLE | (START << 12), 10) + l2cap(FIRST_CID, b"x")[:6]
    steps = core(*linked(*open_channel(), "rx=" + claim.hex(), "receive=0"))
    assert steps[-2].events == [] and received(steps[-1])[0] == "0"


@pytest.mark.covers("CORE_EVENT_CHANNEL_DATA", "core_channel_receive")
def test_fragments_of_two_links_are_put_together_apart(core):
    first, second = l2cap(FIRST_CID, counted(10)), l2cap(FIRST_CID + 1, counted(10, ) [::-1])
    a, b = fragments(first, 6), fragments(second, 6, handle=OTHER_HANDLE)
    steps = core(*two_links(*open_channel(), *open_channel(number=1, link=1), a[0], b[0], b[1], a[1], "receive=0",
                            "receive=1"))
    assert received(steps[-2]) == ("10", counted(10).hex()) and received(steps[-1]) == ("10", counted(10)[::-1].hex())


@pytest.mark.parametrize("cid", [0x0002, 0x0003, 0x0055, 0x0041, 0xFFFF], ids=lambda cid: f"{cid:#06x}")
@pytest.mark.covers("CORE_EVENT_CHANNEL_DATA")
def test_a_payload_for_a_cid_that_is_no_channel_is_ignored(core, cid):
    steps = core(*linked(*open_channel(), data_rx(cid, b"x"), "receive=0"))
    assert steps[-2].events == [] and received(steps[-1])[0] == "0"


@pytest.mark.covers("CORE_EVENT_CHANNEL_DATA")
def test_a_payload_for_a_channel_that_is_not_open_yet_is_ignored(core):
    steps = core(*linked(f"open=0,{PSM},0", data_rx(FIRST_CID, b"x"), "channel=0", "receive=0"))
    assert steps[-3].events == [] and steps[-2]["channel.state"] == "opening" and received(steps[-1])[0] == "0"


@pytest.mark.covers("CORE_EVENT_CHANNEL_DATA", "core_channel_receive")
def test_a_ninth_payload_waiting_on_a_channel_is_dropped_and_receive_takes_them_oldest_first(core):
    payloads = [bytes([number]) * 3 for number in range(QUEUE + 1)]
    steps = core(*linked(*open_channel(), *[data_rx(FIRST_CID, item) for item in payloads],
                         *["receive=0"] * (QUEUE + 1)))
    assert events(steps).count("channel_data=0,0x00") == QUEUE
    assert [received(step) for step in steps[-QUEUE - 1:-1]] == [("3", item.hex()) for item in payloads[:QUEUE]]
    assert received(steps[-1])[0] == "0"


@pytest.mark.covers("core_channel_receive", "CORE_EVENT_CHANNEL_DATA")
def test_a_queue_that_was_emptied_takes_payloads_again(core):
    steps = core(*linked(*open_channel(), *[data_rx(FIRST_CID, b"a")] * (QUEUE + 1), *["receive=0"] * QUEUE,
                         data_rx(FIRST_CID, b"z"), "receive=0"))
    assert steps[-2].events == ["channel_data=0,0x00"] and received(steps[-1]) == ("1", b"z".hex())


@pytest.mark.covers("core_channel_receive")
def test_receive_on_a_channel_with_nothing_waiting_returns_length_0(core):
    steps = core(*linked(*open_channel(), "receive=0"))
    assert received(steps[-1]) == ("0", "")
