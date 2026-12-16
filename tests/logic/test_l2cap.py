# SPDX-License-Identifier: MPL-2.0
"""L2CAP (core/l2cap.c): the signalling channel and channels in basic mode: opening and accepting, configuring in
both directions, closing, the answers to what a device sends that is unusual, and the platform's calls."""
import struct

import pytest

from support import (command, COMMAND_REJECT, CONFIGURATION_REQUEST, CONFIGURATION_RESPONSE, CONNECTION_RESPONSE,
                     DISCONNECTION_REQUEST, DISCONNECTION_RESPONSE, ECHO_REQUEST, ECHO_RESPONSE, FIRST_CID,
                     HANDLE, INFORMATION_REQUEST, INFORMATION_RESPONSE, OPTION_FCS, OPTION_FLUSH_TIMEOUT,
                     OPTION_HINT, OPTION_QOS, OTHER_HANDLE, PEER_CID, data_rx, disconnection_complete, events,
                     hardware_error, linked, open_channel, rx_acl, acl, l2cap, Controller, packet, sig_configuration_request,
                     sig_configuration_response, sig_connection_request, sig_connection_response, sig_disconnection,
                     sig_mode, sig_mtu, sig_option, sig_out, sig_reject, sig_rx, signal, two_links, remote_features,
                     connection_complete, DEVICE)

pytestmark = pytest.mark.logic

OK, BUSY, FULL, UNKNOWN, ARGUMENT = "0", "2", "3", "4", "5"     # enum CoreResult, as core.h numbers it
UNKNOWN_LINK = "-4"             # core_channel_open(): CORE_ERROR_UNKNOWN, negated
PSM = 0x1001
LOCAL = FIRST_CID
CONFIG_ID = 0x30                # the identifier the device uses for its Configuration Requests
OPEN_TIME = 40000               # CORE_CHANNEL_OPEN_TIME
CLOSE_TIME = 5000               # CORE_CHANNEL_CLOSE_TIME
CHANNELS = 16                   # CORE_CHANNELS_MAX
LISTENERS = 8                   # CORE_LISTENERS_MAX
IDENTIFIER_LAST = 128           # identifiers run 1..128, then 1 again

# Connection Response results and Configuration Response results (Volume 3 Part A, 4.3 and 4.5).
SUCCESS, PENDING, BAD_PSM, SECURITY_BLOCK, NO_RESOURCES, INVALID_SOURCE, SOURCE_IN_USE = 0, 1, 2, 3, 4, 6, 7
UNACCEPTABLE, REJECTED, UNKNOWN_OPTIONS, CONFIG_PENDING = 1, 2, 3, 4
# Command Reject reasons (4.1).
NOT_UNDERSTOOD, MTU_EXCEEDED, INVALID_CID = 0, 1, 2
# enum CoreChannelReason
LOCAL_CLOSE, REMOTE_CLOSE, REFUSED, SECURITY, CONFIGURATION, TIMEOUT, LINK_LOST = range(7)
SIGNALLING_MTU = 48


def closed(number: int, reason: int) -> str:
    """The event of channel @number closing for @reason."""
    return f"channel_closed={number},0x{reason:02x}"


def opened(number: int = 0) -> str:
    """The event of channel @number opening."""
    return f"channel_open={number},0x00"


def accepted(identifier: int, destination: int, source: int, result: int = SUCCESS, status: int = 0,
             handle: int = HANDLE):
    """Our Connection Response."""
    return sig_out(sig_connection_response(identifier, destination, source, result, status), handle=handle)


def config_request(identifier: int, destination: int = PEER_CID, options: bytes = b"", flags: int = 0,
                   handle: int = HANDLE):
    """Our Configuration Request."""
    return sig_out(sig_configuration_request(identifier, destination, options, flags), handle=handle)


def config_answer(result: int, options: bytes = b"", flags: int = 0, identifier: int = CONFIG_ID):
    """Our Configuration Response to the device's request: it names the device's end."""
    return sig_out(sig_configuration_response(identifier, PEER_CID, result, options, flags))


def disconnecting(identifier: int):
    """Our Disconnection Request: the device's end, ours."""
    return sig_out(sig_disconnection(DISCONNECTION_REQUEST, identifier, PEER_CID, LOCAL))


def not_understood(identifier: int):
    """Our Command Reject, reason 0."""
    return sig_out(sig_reject(identifier, NOT_UNDERSTOOD))


def signals(item: dict[str, str]) -> tuple[int, bytes]:
    """The channel ID and the payload of a packet LogicCore printed (up to its 64 octets shown)."""
    body = bytes.fromhex(item["hex"])[5:]
    length, cid = struct.unpack("<HH", body[:4])
    return cid, body[4:4 + length]


def response_fields(item: dict[str, str]) -> tuple[int, int, int, int, int, bytes]:
    """The parts of a Configuration Response we sent: code, identifier, Source CID, flags, result, options."""
    cid, payload = signals(item)
    code, identifier, length = struct.unpack("<BBH", payload[:4])
    source, flags, result = struct.unpack("<HHH", payload[4:10])
    assert cid == 1 and length == len(payload) - 4
    return code, identifier, source, flags, result, payload[10:]


def all_sent(steps) -> list[dict[str, str]]:
    """Every packet the core sent over @steps."""
    return [item for step in steps for item in step.sent]


def asking(*steps):
    """A link, and channel 0 asked for: its Connection Request (identifier 1, our end 0x0040) is out."""
    return linked(f"open=0,{PSM},0", *steps)


def connected(*steps):
    """Channel 0 accepted by the device: our Configuration Request (identifier 2) is out, nothing else is done."""
    return asking(sig_rx(sig_connection_response(1, PEER_CID, LOCAL)), *steps)


def roomy() -> Controller:
    """A controller with room for 1000 packets: tests that send many signalling packets never wait for credits."""
    controller = Controller()
    controller.acl_packets = 1000
    return controller


def listening(*steps, psm: int = PSM, controller=None):
    """A link, and a listener on @psm."""
    return linked(f"listen={psm},0", *steps, controller=controller)


def incoming(*steps, identifier: int = 0x10, remote: int = PEER_CID):
    """A listener, and the device's Connection Request (@identifier, its end @remote) accepted."""
    return listening(sig_rx(sig_connection_request(identifier, PSM, remote)), *steps)


# Outgoing channels ------------------------------------------------------------------------------------------------


@pytest.mark.covers("core_channel_open")
def test_opening_a_channel_sends_a_connection_request_with_the_psm_and_our_end(core):
    steps = core(*asking("channel=0"))
    assert steps[-2]["result"] == "0"
    assert steps[-2].sent == [sig_out(sig_connection_request(1, PSM, LOCAL))]
    assert steps[-1].group("channel") == {"found": "yes", "psm": str(PSM), "mtu": "672", "link": "0",
                                          "state": "opening", "incoming": "no"}


@pytest.mark.covers("core_channel_open")
def test_each_channel_asks_with_the_next_identifier_and_the_next_cid(core):
    steps = core(*linked("open=0,0x1001,0", "open=0,0x1003,0"))
    assert [step["result"] for step in steps[-2:]] == ["0", "1"]
    assert steps[-2].sent == [sig_out(sig_connection_request(1, 0x1001, 0x40))]
    assert steps[-1].sent == [sig_out(sig_connection_request(2, 0x1003, 0x41))]


@pytest.mark.covers("CORE_EVENT_CHANNEL_OPEN")
def test_a_success_response_gets_our_configuration_request_for_the_devices_end_with_no_options(core):
    steps = core(*asking(sig_rx(sig_connection_response(1, PEER_CID, LOCAL))))
    assert steps[-1].sent == [config_request(2)]
    assert steps[-1].events == []


@pytest.mark.parametrize("devices_request_first", [True, False], ids=["its-request-first", "its-response-first"])
@pytest.mark.covers("CORE_EVENT_CHANNEL_OPEN", "core_channel")
def test_a_channel_opens_only_when_both_directions_are_configured_in_either_order(core, devices_request_first):
    request = sig_rx(sig_configuration_request(CONFIG_ID, LOCAL))
    response = sig_rx(sig_configuration_response(2, LOCAL))
    first, second = (request, response) if devices_request_first else (response, request)
    steps = core(*connected(first, "channel=0", second, "channel=0"))
    assert steps[-4].events == [] and steps[-3]["channel.state"] == "opening"
    assert steps[-2].events == [opened()] and steps[-1]["channel.state"] == "open"


@pytest.mark.parametrize("sent, mtu, echoed", [
    (None, 672, b""), (672, 672, sig_mtu(672)), (1000, 672, sig_mtu(672)), (100, 100, sig_mtu(100)),
    (48, 48, sig_mtu(48))], ids=["none", "default", "above", "below", "minimum"])
@pytest.mark.covers("CORE_EVENT_CHANNEL_OPEN", "core_channel")
def test_the_devices_mtu_is_the_channels_mtu_capped_at_672_and_our_response_says_so(core, sent, mtu, echoed):
    steps = core(*linked(*open_channel(options=b"" if sent is None else sig_mtu(sent)), "channel=0"))
    assert steps[-3].sent == [config_answer(SUCCESS, echoed)]
    assert steps[-1]["channel.mtu"] == str(mtu)


@pytest.mark.covers("core_channel_open")
def test_a_pending_connection_response_keeps_the_channel_waiting(core):
    steps = core(*asking(sig_rx(sig_connection_response(1, 0, LOCAL, PENDING, 1)), "tick=39999", "channel=0",
                         sig_rx(sig_connection_response(1, PEER_CID, LOCAL))))
    assert steps[-4].sent == [] and steps[-3].events == [] and steps[-2]["channel.state"] == "opening"
    assert steps[-1].sent == [config_request(2)]


@pytest.mark.parametrize("result, reason", [(BAD_PSM, REFUSED), (SECURITY_BLOCK, SECURITY), (NO_RESOURCES, REFUSED),
                                            (INVALID_SOURCE, REFUSED), (SOURCE_IN_USE, REFUSED)])
@pytest.mark.covers("CORE_EVENT_CHANNEL_CLOSED", "core_channel")
def test_a_refusing_connection_response_closes_the_channel_with_the_reason(core, result, reason):
    steps = core(*asking(sig_rx(sig_connection_response(1, 0, LOCAL, result)), "channel=0"))
    assert steps[-2].events == [closed(0, reason)] and steps[-2].sent == []
    assert steps[-1]["channel.state"] == "free"


@pytest.mark.parametrize("destination", [0x0000, 0x0001, 0x003F], ids=lambda value: f"{value:#06x}")
@pytest.mark.covers("core_channel_open")
def test_a_success_naming_a_destination_cid_below_0x40_is_ignored(core, destination):
    steps = core(*asking(sig_rx(sig_connection_response(1, destination, LOCAL)), "channel=0",
                         sig_rx(sig_connection_response(1, PEER_CID, LOCAL))))
    assert steps[-3].sent == [] and steps[-3].events == [] and steps[-2]["channel.state"] == "opening"
    assert steps[-1].sent == [config_request(2)]


@pytest.mark.covers("core_channel_open")
def test_a_success_naming_a_destination_cid_already_in_use_is_ignored(core):
    steps = core(*linked(*open_channel(), "open=0,0x1003,0", sig_rx(sig_connection_response(3, PEER_CID, 0x41)),
                         "channel=1"))
    assert steps[-2].sent == [] and steps[-1]["channel.state"] == "opening"


@pytest.mark.parametrize("identifier, source", [(2, LOCAL), (1, 0x0041), (1, 0x0000)],
                         ids=["identifier", "source-cid", "no-source"])
@pytest.mark.covers("core_channel_open")
def test_a_connection_response_with_the_wrong_identifier_or_source_cid_is_ignored(core, identifier, source):
    steps = core(*asking(sig_rx(sig_connection_response(identifier, PEER_CID, source)), "channel=0"))
    assert steps[-2].sent == [] and steps[-1]["channel.state"] == "opening"


@pytest.mark.covers("CORE_EVENT_CHANNEL_CLOSED")
def test_a_command_reject_with_the_requests_identifier_closes_the_channel(core):
    steps = core(*asking(sig_rx(sig_reject(2, NOT_UNDERSTOOD)), "channel=0", sig_rx(sig_reject(1, INVALID_CID,
                         struct.pack("<HH", 0, LOCAL))), "channel=0"))
    assert steps[-4].events == [] and steps[-3]["channel.state"] == "opening"
    assert steps[-2].events == [closed(0, REFUSED)] and steps[-1]["channel.state"] == "free"


@pytest.mark.covers("CORE_EVENT_CHANNEL_CLOSED")
def test_no_answer_in_40_seconds_closes_the_channel_with_timeout_and_sends_nothing(core):
    steps = core(*asking(f"tick={OPEN_TIME - 1}", "tick=1", "channel=0"))
    assert steps[-3].events == [] and steps[-2].events == [closed(0, TIMEOUT)] and steps[-2].sent == []
    assert steps[-1]["channel.state"] == "free"


@pytest.mark.covers("CORE_EVENT_CHANNEL_CLOSED")
def test_a_timeout_after_the_device_named_its_end_disconnects_that_end(core):
    steps = core(*connected(f"tick={OPEN_TIME - 1}", "tick=1"))
    assert steps[-1].events == [closed(0, TIMEOUT)] and steps[-1].sent == [disconnecting(3)]


# Incoming channels ------------------------------------------------------------------------------------------------


@pytest.mark.covers("core_listen")
def test_core_listen_takes_a_psm_once_and_says_busy_the_second_time(core):
    steps = core(*linked(f"listen={PSM},0", f"listen={PSM},0", "listen=4099,0"))
    assert [step["result"] for step in steps[-3:]] == [OK, BUSY, OK]


@pytest.mark.covers("core_listen")
def test_listening_on_psm_0_is_an_argument_error(core):
    steps = core(*linked("listen=0,0"))
    assert steps[-1]["result"] == ARGUMENT


@pytest.mark.covers("core_listen")
def test_listening_is_full_after_8_psms(core):
    steps = core(*linked(*[f"listen={0x1001 + 2 * number},0" for number in range(LISTENERS + 1)]))
    assert [step["result"] for step in steps[-LISTENERS - 1:]] == ["0"] * LISTENERS + [FULL]


@pytest.mark.covers("core_listen", "core_channel", "CORE_EVENT_CHANNEL_OPEN")
def test_a_connection_request_for_a_listened_psm_gets_success_and_our_configuration_request(core):
    steps = core(*incoming("channel=0"))
    assert steps[-2].sent == [accepted(0x10, LOCAL, PEER_CID), config_request(1)]
    assert steps[-1].group("channel") == {"found": "yes", "psm": str(PSM), "mtu": "672", "link": "0",
                                          "state": "opening", "incoming": "yes"}


@pytest.mark.parametrize("first_ours", [True, False], ids=["its-request-last", "its-request-first"])
@pytest.mark.covers("CORE_EVENT_CHANNEL_OPEN")
def test_an_incoming_channel_opens_when_both_directions_are_configured(core, first_ours):
    request = sig_rx(sig_configuration_request(CONFIG_ID, LOCAL))
    response = sig_rx(sig_configuration_response(1, LOCAL))
    steps = core(*incoming(*((response, request) if first_ours else (request, response))))
    assert steps[-2].events == [] and steps[-1].events == [opened()]


@pytest.mark.parametrize("psm, source, result", [
    (0x2001, PEER_CID, BAD_PSM), (PSM, 0x0000, INVALID_SOURCE), (PSM, 0x0001, INVALID_SOURCE),
    (PSM, 0x003F, INVALID_SOURCE)], ids=["unknown-psm", "null-cid", "signalling-cid", "last-fixed-cid"])
@pytest.mark.covers("core_listen")
def test_a_connection_request_that_cannot_be_taken_is_refused_with_its_result(core, psm, source, result):
    steps = core(*listening(sig_rx(sig_connection_request(0x11, psm, source)), "channel=0"))
    assert steps[-2].sent == [accepted(0x11, 0, source, result)]
    assert steps[-1]["channel.state"] == "free"


@pytest.mark.covers("core_listen")
def test_a_source_cid_already_used_on_the_link_is_refused_with_7(core):
    steps = core(*incoming(sig_rx(sig_connection_request(0x11, PSM, PEER_CID))))
    assert steps[-1].sent == [accepted(0x11, 0, PEER_CID, SOURCE_IN_USE)]


@pytest.mark.covers("core_listen")
def test_the_same_source_cid_on_another_link_is_no_clash(core):
    steps = core(*two_links("listen=4097,0", sig_rx(sig_connection_request(0x11, PSM, PEER_CID)),
                            sig_rx(sig_connection_request(0x11, PSM, PEER_CID), handle=OTHER_HANDLE)))
    assert steps[-1].sent == [accepted(0x11, 0x41, PEER_CID, handle=OTHER_HANDLE),
                              config_request(1, handle=OTHER_HANDLE)]


@pytest.mark.covers("core_listen")
def test_with_all_16_slots_in_use_a_connection_request_is_refused_with_no_resources(core):
    requests = [sig_rx(sig_connection_request(0x10 + number, PSM, PEER_CID + number)) for number in range(CHANNELS + 1)]
    steps = core(*listening(*requests, controller=roomy()))
    assert [len(step.sent) for step in steps[-CHANNELS - 1:]] == [2] * CHANNELS + [1]
    assert steps[-1].sent == [accepted(0x10 + CHANNELS, 0, PEER_CID + CHANNELS, NO_RESOURCES)]


# The device's Configuration Request -------------------------------------------------------------------------------


def answered(*options: bytes, flags: int = 0, identifier: int = CONFIG_ID):
    """Steps for a connected channel (our request out), then the device's Configuration Request with @options."""
    return connected(sig_rx(sig_configuration_request(identifier, LOCAL, b"".join(options), flags)))


@pytest.mark.parametrize("mtu", [0, 1, 47])
@pytest.mark.covers("CORE_EVENT_CHANNEL_OPEN")
def test_an_mtu_below_48_is_unacceptable_and_the_response_names_48(core, mtu):
    steps = core(*answered(sig_mtu(mtu)))
    assert steps[-1].sent == [config_answer(UNACCEPTABLE, sig_mtu(48))]


@pytest.mark.parametrize("mode", [1, 2, 3, 4])
@pytest.mark.covers("CORE_EVENT_CHANNEL_OPEN")
def test_a_mode_other_than_basic_is_unacceptable_the_first_time_and_names_basic(core, mode):
    steps = core(*answered(sig_mode(mode)))
    assert steps[-1].sent == [config_answer(UNACCEPTABLE, sig_mode(0))]
    assert steps[-1].events == []


@pytest.mark.covers("CORE_EVENT_CHANNEL_CLOSED", "core_channel")
def test_the_same_mode_asked_again_is_rejected_and_the_channel_is_disconnected(core):
    steps = core(*answered(sig_mode(3)), sig_rx(sig_configuration_request(0x31, LOCAL, sig_mode(3))), "channel=0")
    code, identifier, source, flags, result, _ = response_fields(steps[-2].sent[0])
    assert (code, identifier, source, flags, result) == (CONFIGURATION_RESPONSE, 0x31, PEER_CID, 0, REJECTED)
    assert steps[-2].sent[1:] == [disconnecting(3)] and steps[-2].events == [closed(0, CONFIGURATION)]
    assert steps[-1]["channel.state"] == "closing"


@pytest.mark.covers("CORE_EVENT_CHANNEL_OPEN")
def test_basic_mode_in_the_retransmission_option_is_accepted(core):
    steps = core(*answered(sig_mode(0)))
    assert response_fields(steps[-1].sent[0])[4] == SUCCESS and len(steps[-1].sent) == 1


@pytest.mark.parametrize("option", [sig_option(OPTION_FLUSH_TIMEOUT, struct.pack("<H", 100)),
                                    sig_option(OPTION_QOS, bytes([0, 1]) + bytes(20)),
                                    sig_option(OPTION_FCS, b"\x00")], ids=["flush-timeout", "qos", "fcs"])
@pytest.mark.covers("CORE_EVENT_CHANNEL_OPEN")
def test_flush_timeout_qos_and_fcs_are_accepted_silently(core, option):
    steps = core(*answered(option))
    assert steps[-1].sent == [config_answer(SUCCESS)]


@pytest.mark.parametrize("kind", [0x10, 0x08, 0x7F, 0x00])
@pytest.mark.covers("CORE_EVENT_CHANNEL_OPEN")
def test_an_unknown_option_without_the_hint_bit_is_refused_and_carried_as_it_came(core, kind):
    unknown = sig_option(kind, b"abc")
    steps = core(*answered(unknown))
    assert steps[-1].sent == [config_answer(UNKNOWN_OPTIONS, unknown)]


@pytest.mark.parametrize("kind", [OPTION_HINT | 0x10, 0xFF])
@pytest.mark.covers("CORE_EVENT_CHANNEL_OPEN")
def test_an_unknown_option_with_the_hint_bit_is_ignored(core, kind):
    steps = core(*answered(sig_option(kind, b"abc")))
    assert steps[-1].sent == [config_answer(SUCCESS)]


@pytest.mark.parametrize("option", [sig_option(1, b"\x10"), sig_option(1, b"\x10\x00\x00"), sig_option(4, bytes([3]) + bytes(7))],
                         ids=["mtu-1", "mtu-3", "mode-8"])
@pytest.mark.covers("CORE_EVENT_CHANNEL_OPEN", "core_channel")
def test_a_known_option_of_the_wrong_length_is_passed_over_as_if_absent(core, option):
    steps = core(*answered(option), "channel=0")
    assert steps[-2].sent == [config_answer(SUCCESS)]
    assert steps[-1]["channel.mtu"] == "672"


@pytest.mark.parametrize("options", [b"\x01", bytes([0x01, 0x02, 0x00]), bytes([0x20, 0x09, 1, 2])],
                         ids=["header-cut", "value-cut", "unknown-cut"])
@pytest.mark.covers("CORE_EVENT_CHANNEL_CLOSED")
def test_an_option_cut_short_by_the_end_of_the_request_is_rejected_and_disconnects(core, options):
    steps = core(*answered(options))
    assert response_fields(steps[-1].sent[0])[4] == REJECTED
    assert steps[-1].sent[1:] == [disconnecting(3)] and steps[-1].events == [closed(0, CONFIGURATION)]


@pytest.mark.covers("CORE_EVENT_CHANNEL_OPEN")
def test_each_part_of_a_request_in_parts_is_answered_with_the_flag_and_the_direction_is_done_with_the_last(core):
    steps = core(*connected(sig_rx(sig_configuration_response(2, LOCAL)),
                            sig_rx(sig_configuration_request(0x31, LOCAL, sig_mtu(200), flags=1)),
                            sig_rx(sig_configuration_request(0x32, LOCAL, b"", flags=0))))
    assert steps[-2].sent == [config_answer(SUCCESS, sig_mtu(200), flags=1, identifier=0x31)]
    assert steps[-2].events == [] and steps[-1].sent == [config_answer(SUCCESS, b"", flags=0, identifier=0x32)]
    assert steps[-1].events == [opened()]


@pytest.mark.covers("CORE_EVENT_CHANNEL_CLOSED")
def test_a_configuration_request_for_an_unknown_cid_is_rejected_with_invalid_cid(core):
    steps = core(*linked(sig_rx(sig_configuration_request(0x31, 0x0077))))
    assert steps[-1].sent == [sig_out(sig_reject(0x31, INVALID_CID, struct.pack("<HH", 0x0077, 0)))]


@pytest.mark.covers("CORE_EVENT_CHANNEL_CLOSED")
def test_a_configuration_request_for_a_channel_not_yet_connected_is_rejected_with_invalid_cid(core):
    steps = core(*asking(sig_rx(sig_configuration_request(0x31, LOCAL))))
    assert steps[-1].sent == [sig_out(sig_reject(0x31, INVALID_CID, struct.pack("<HH", LOCAL, 0)))]


@pytest.mark.covers("CORE_EVENT_CHANNEL_OPEN", "core_channel")
def test_a_configuration_request_on_an_open_channel_configures_it_again(core):
    steps = core(*linked(*open_channel(), sig_rx(sig_configuration_request(0x31, LOCAL, sig_mtu(100))), "channel=0"))
    assert steps[-2].sent == [config_answer(SUCCESS, sig_mtu(100), identifier=0x31)] and steps[-2].events == []
    assert steps[-1]["channel.state"] == "open" and steps[-1]["channel.mtu"] == "100"


# Our Configuration Request ----------------------------------------------------------------------------------------


@pytest.mark.parametrize("result", [UNACCEPTABLE, UNKNOWN_OPTIONS])
@pytest.mark.covers("CORE_EVENT_CHANNEL_CLOSED")
def test_a_refused_request_is_sent_again_twice_and_then_the_channel_is_disconnected(core, result):
    steps = core(*connected(*[sig_rx(sig_configuration_response(identifier, LOCAL, result)) for identifier in (2, 3, 4)],
                            "channel=0"))
    assert [step.sent for step in steps[-4:-1]] == [[config_request(3)], [config_request(4)], [disconnecting(5)]]
    assert steps[-2].events == [closed(0, CONFIGURATION)] and steps[-1]["channel.state"] == "closing"


@pytest.mark.covers("CORE_EVENT_CHANNEL_CLOSED")
def test_a_rejected_request_disconnects_at_once(core):
    steps = core(*connected(sig_rx(sig_configuration_response(2, LOCAL, REJECTED))))
    assert steps[-1].sent == [disconnecting(3)] and steps[-1].events == [closed(0, CONFIGURATION)]


@pytest.mark.covers("CORE_EVENT_CHANNEL_OPEN")
def test_a_pending_configuration_response_waits_for_the_final_one(core):
    steps = core(*connected(sig_rx(sig_configuration_response(2, LOCAL, CONFIG_PENDING)),
                            sig_rx(sig_configuration_request(CONFIG_ID, LOCAL)),
                            sig_rx(sig_configuration_response(2, LOCAL))))
    assert steps[-3].events == [] and steps[-2].events == [] and steps[-1].events == [opened()]


@pytest.mark.covers("CORE_EVENT_CHANNEL_OPEN")
def test_a_success_response_in_parts_gets_another_empty_request(core):
    steps = core(*connected(sig_rx(sig_configuration_response(2, LOCAL, flags=1)),
                            sig_rx(sig_configuration_request(CONFIG_ID, LOCAL)),
                            sig_rx(sig_configuration_response(3, LOCAL))))
    assert steps[-3].sent == [config_request(3)]
    assert steps[-3].events == [] and steps[-1].events == [opened()]


@pytest.mark.parametrize("identifier, source", [(9, LOCAL), (2, 0x0041)], ids=["identifier", "source-cid"])
@pytest.mark.covers("CORE_EVENT_CHANNEL_OPEN")
def test_a_configuration_response_with_the_wrong_identifier_or_source_cid_is_ignored(core, identifier, source):
    steps = core(*connected(sig_rx(sig_configuration_request(CONFIG_ID, LOCAL)),
                            sig_rx(sig_configuration_response(identifier, source))))
    assert steps[-1].sent == [] and steps[-1].events == []


# Closing ----------------------------------------------------------------------------------------------------------


@pytest.mark.covers("core_channel_close", "CORE_EVENT_CHANNEL_CLOSED", "core_channel")
def test_closing_sends_a_disconnection_request_and_tells_the_owner_at_once(core):
    steps = core(*linked(*open_channel(), "close=0", "channel=0"))
    assert steps[-2]["result"] == OK and steps[-2].sent == [disconnecting(3)]
    assert steps[-2].events == [closed(0, LOCAL_CLOSE)] and steps[-1]["channel.state"] == "closing"


@pytest.mark.covers("core_channel_close", "core_channel_open", "core_channel")
def test_the_disconnection_response_frees_the_slot_and_it_is_used_again(core):
    steps = core(*linked(*open_channel(), "close=0",
                         sig_rx(sig_disconnection(DISCONNECTION_RESPONSE, 3, PEER_CID, LOCAL)), "channel=0",
                         f"open=0,{PSM},0"))
    assert steps[-3].events == [] and steps[-2]["channel.state"] == "free"
    assert steps[-1]["result"] == "0" and steps[-1].sent == [sig_out(sig_connection_request(4, PSM, LOCAL))]


@pytest.mark.parametrize("identifier, destination, source", [(4, PEER_CID, LOCAL), (3, PEER_CID, 0x0041)],
                         ids=["identifier", "source-cid"])
@pytest.mark.covers("core_channel_close", "core_channel")
def test_a_disconnection_response_that_does_not_match_is_ignored(core, identifier, destination, source):
    steps = core(*linked(*open_channel(), "close=0",
                         sig_rx(sig_disconnection(DISCONNECTION_RESPONSE, identifier, destination, source)),
                         "channel=0"))
    assert steps[-1]["channel.state"] == "closing"


@pytest.mark.covers("core_channel_close", "core_channel")
def test_no_disconnection_response_in_5_seconds_frees_the_slot_without_another_event(core):
    steps = core(*linked(*open_channel(), "close=0", f"tick={CLOSE_TIME - 1}", "channel=0", "tick=1", "channel=0"))
    assert steps[-3]["channel.state"] == "closing" and steps[-2].events == [] and steps[-2].sent == []
    assert steps[-1]["channel.state"] == "free"


@pytest.mark.covers("core_channel_close", "CORE_EVENT_CHANNEL_CLOSED")
def test_closing_a_channel_the_device_does_not_know_yet_sends_nothing(core):
    steps = core(*asking("close=0", "channel=0"))
    assert steps[-2]["result"] == OK and steps[-2].sent == [] and steps[-2].events == [closed(0, LOCAL_CLOSE)]
    assert steps[-1]["channel.state"] == "free"


@pytest.mark.covers("core_channel_close", "CORE_EVENT_CHANNEL_CLOSED")
def test_closing_a_channel_that_is_being_configured_disconnects_it(core):
    steps = core(*connected("close=0"))
    assert steps[-1].sent == [disconnecting(3)] and steps[-1].events == [closed(0, LOCAL_CLOSE)]


@pytest.mark.parametrize("state", ["configuring", "open"])
@pytest.mark.covers("CORE_EVENT_CHANNEL_CLOSED", "core_channel")
def test_the_devices_disconnection_request_is_answered_and_closes_the_channel_whatever_its_state(core, state):
    setup = connected() if state == "configuring" else linked(*open_channel())
    steps = core(*setup, sig_rx(sig_disconnection(DISCONNECTION_REQUEST, 0x44, LOCAL, PEER_CID)), "channel=0")
    assert steps[-2].sent == [sig_out(sig_disconnection(DISCONNECTION_RESPONSE, 0x44, LOCAL, PEER_CID))]
    assert steps[-2].events == [closed(0, REMOTE_CLOSE)] and steps[-1]["channel.state"] == "free"


@pytest.mark.covers("CORE_EVENT_CHANNEL_CLOSED", "core_channel")
def test_a_disconnection_request_for_a_channel_we_are_closing_is_answered_and_frees_it_quietly(core):
    steps = core(*linked(*open_channel(), "close=0",
                         sig_rx(sig_disconnection(DISCONNECTION_REQUEST, 0x44, LOCAL, PEER_CID)), "channel=0"))
    assert steps[-2].sent == [sig_out(sig_disconnection(DISCONNECTION_RESPONSE, 0x44, LOCAL, PEER_CID))]
    assert steps[-2].events == [] and steps[-1]["channel.state"] == "free"


@pytest.mark.covers("CORE_EVENT_CHANNEL_CLOSED")
def test_a_disconnection_request_for_an_unknown_cid_is_rejected_with_invalid_cid(core):
    steps = core(*linked(sig_rx(sig_disconnection(DISCONNECTION_REQUEST, 0x44, 0x0077, PEER_CID))))
    assert steps[-1].sent == [sig_out(sig_reject(0x44, INVALID_CID, struct.pack("<HH", 0x0077, PEER_CID)))]


@pytest.mark.covers("CORE_EVENT_CHANNEL_CLOSED", "core_channel")
def test_a_disconnection_request_with_the_wrong_source_cid_is_ignored(core):
    steps = core(*linked(*open_channel(), sig_rx(sig_disconnection(DISCONNECTION_REQUEST, 0x44, LOCAL, 0x0141)),
                         "channel=0"))
    assert steps[-2].sent == [] and steps[-2].events == [] and steps[-1]["channel.state"] == "open"


@pytest.mark.covers("core_channel")
def test_a_disconnection_response_for_a_channel_that_is_not_closing_is_ignored(core):
    steps = core(*linked(*open_channel(), sig_rx(sig_disconnection(DISCONNECTION_RESPONSE, 2, PEER_CID, LOCAL)),
                         "channel=0"))
    assert steps[-1]["channel.state"] == "open" and steps[-2].events == []


# The signalling channel's robustness ------------------------------------------------------------------------------


def information_response(identifier: int, kind: int, result: int, data: bytes = b""):
    """What we send for an Information Request: Info_Type, Result, data."""
    return sig_out(signal(INFORMATION_RESPONSE, identifier, struct.pack("<HH", kind, result) + data))


@pytest.mark.covers("core_channel")
def test_every_command_of_a_signalling_packet_is_handled_in_order(core):
    steps = core(*linked(sig_rx(signal(ECHO_REQUEST, 5, b"ab"), signal(INFORMATION_REQUEST, 6, b"\x02\x00"),
                                signal(ECHO_REQUEST, 7))))
    assert steps[-1].sent == [sig_out(signal(ECHO_RESPONSE, 5, b"ab")),
                              information_response(6, 2, 0, b"\x80\x00\x00\x00"),
                              sig_out(signal(ECHO_RESPONSE, 7))]


@pytest.mark.parametrize("data", [b"", b"x", b"hello, world"])
@pytest.mark.covers("core_channel")
def test_an_echo_request_gets_an_echo_response_with_its_identifier_and_data(core, data):
    steps = core(*linked(sig_rx(signal(ECHO_REQUEST, 0x21, data))))
    assert steps[-1].sent == [sig_out(signal(ECHO_RESPONSE, 0x21, data))]


@pytest.mark.parametrize("command", [signal(ECHO_RESPONSE, 3, b"x"), sig_connection_response(3, 0x41, LOCAL),
                                     sig_configuration_response(3, LOCAL), sig_disconnection(DISCONNECTION_RESPONSE, 3, 1, 2),
                                     sig_reject(3, NOT_UNDERSTOOD), signal(INFORMATION_RESPONSE, 3, bytes(4))],
                         ids=["echo", "connection", "configuration", "disconnection", "reject", "information"])
@pytest.mark.covers("core_channel")
def test_a_response_that_matches_no_request_of_ours_is_ignored(core, command):
    steps = core(*linked(sig_rx(command)))
    assert steps[-1].sent == [] and steps[-1].events == []


@pytest.mark.parametrize("kind, result, data", [
    (2, 0, b"\x80\x00\x00\x00"),                        # extended features: bit 7, fixed channels
    (3, 0, b"\x02" + bytes(7)),                         # fixed channels: bit 1, the signalling channel
    (1, 1, b""), (0x0000, 1, b""), (0x0009, 1, b"")], ids=["features", "fixed-channels", "connectionless-mtu", "zero", "unknown"])
@pytest.mark.covers("core_channel")
def test_an_information_request_is_answered_by_its_type(core, kind, result, data):
    steps = core(*linked(sig_rx(signal(INFORMATION_REQUEST, 0x31, struct.pack("<H", kind)))))
    assert steps[-1].sent == [information_response(0x31, kind, result, data)]


@pytest.mark.parametrize("code", [0x00, 0x0C, 0x11, 0x7F, 0xFF])
@pytest.mark.covers("core_channel")
def test_a_command_code_nobody_knows_is_rejected_as_not_understood(core, code):
    steps = core(*linked(sig_rx(signal(code, 0x21, b"abcd"))))
    assert steps[-1].sent == [not_understood(0x21)]


@pytest.mark.covers("core_channel")
def test_identifier_0_is_rejected_as_not_understood_and_what_follows_is_not_looked_at(core):
    steps = core(*linked(sig_rx(signal(ECHO_REQUEST, 0), signal(ECHO_REQUEST, 5))))
    assert steps[-1].sent == [not_understood(0)]


@pytest.mark.covers("core_channel")
def test_a_command_whose_length_runs_past_the_packet_is_rejected_as_not_understood(core):
    cut = bytes([ECHO_REQUEST, 9]) + struct.pack("<H", 10) + b"ab"
    steps = core(*linked(sig_rx(cut)))
    assert steps[-1].sent == [not_understood(9)]


@pytest.mark.parametrize("code, length", [(0x02, 3), (0x04, 3), (0x06, 3), (0x0A, 1)],
                         ids=["connection-request", "configuration-request", "disconnection-request",
                              "information-request"])
@pytest.mark.covers("core_channel")
def test_a_request_shorter_than_its_kind_needs_is_rejected_as_not_understood(core, code, length):
    steps = core(*linked("listen=4097,0", sig_rx(signal(code, 0x21, bytes(length)))))
    assert steps[-1].sent == [not_understood(0x21)]


@pytest.mark.covers("core_channel")
def test_a_signalling_packet_of_more_than_48_octets_gets_one_mtu_exceeded_for_the_first_command(core):
    steps = core(*linked(sig_rx(signal(ECHO_REQUEST, 7, bytes(30)), signal(ECHO_REQUEST, 8, bytes(30)))))
    assert steps[-1].sent == [sig_out(sig_reject(7, MTU_EXCEEDED, struct.pack("<H", SIGNALLING_MTU)))]


@pytest.mark.covers("core_channel")
def test_a_signalling_packet_of_exactly_48_octets_is_handled(core):
    steps = core(*linked(sig_rx(signal(ECHO_REQUEST, 7, bytes(SIGNALLING_MTU - 4)))))
    assert steps[-1].sent == [sig_out(signal(ECHO_RESPONSE, 7, bytes(SIGNALLING_MTU - 4)))]


@pytest.mark.covers("core_channel_open", "core_channel_close")
def test_our_identifiers_run_from_1_to_128_and_then_start_again_at_1(core):
    steps = core(*linked(*[step for _ in range(IDENTIFIER_LAST + 2) for step in (f"open=0,{PSM},0", "close=0")],
                         controller=roomy()))
    opens = steps[-2 * (IDENTIFIER_LAST + 2)::2]
    expected = [number % IDENTIFIER_LAST + 1 for number in range(IDENTIFIER_LAST + 2)]
    assert [step.sent for step in opens] == [[sig_out(sig_connection_request(identifier, PSM, LOCAL))]
                                             for identifier in expected]
    assert expected[IDENTIFIER_LAST - 1:] == [128, 1, 2]


@pytest.mark.covers("core_channel_open")
def test_answers_to_the_device_do_not_use_our_identifiers_and_each_link_counts_its_own(core):
    steps = core(*two_links(sig_rx(signal(ECHO_REQUEST, 5)), sig_rx(signal(INFORMATION_REQUEST, 6, b"\x02\x00")),
                            "open=0,4097,0", "open=1,4097,0"))
    assert steps[-2].sent == [sig_out(sig_connection_request(1, PSM, 0x40))]
    assert steps[-1].sent == [sig_out(sig_connection_request(1, PSM, 0x41), handle=OTHER_HANDLE)]


# Links going down -------------------------------------------------------------------------------------------------


@pytest.mark.covers("CORE_EVENT_CHANNEL_CLOSED", "core_channel")
def test_a_link_going_down_closes_all_its_channels_with_link_lost_and_frees_the_slots(core):
    steps = core(*linked(*open_channel(), f"open=0,{PSM},0", disconnection_complete(HANDLE), "channel=0", "channel=1"))
    assert closed(0, LINK_LOST) in steps[-3].events and closed(1, LINK_LOST) in steps[-3].events
    assert steps[-2]["channel.state"] == "free" and steps[-1]["channel.state"] == "free"


@pytest.mark.covers("CORE_EVENT_CHANNEL_CLOSED", "core_channel")
def test_a_channel_we_were_closing_is_freed_with_its_link_without_another_event(core):
    steps = core(*linked(*open_channel(), "close=0", disconnection_complete(HANDLE), "channel=0"))
    assert closed(0, LINK_LOST) not in steps[-2].events and steps[-1]["channel.state"] == "free"


def sig_out_data(payload: bytes):
    """The packet we send for a payload on a channel of link 1."""
    return packet(acl(OTHER_HANDLE, l2cap(PEER_CID, payload)))


@pytest.mark.covers("CORE_EVENT_CHANNEL_CLOSED", "core_channel", "core_channel_send")
def test_channels_on_another_link_are_untouched_when_a_link_goes_down(core):
    steps = core(*two_links(*open_channel(), *open_channel(number=1, link=1), disconnection_complete(HANDLE),
                            "channel=1", "send=1:aa"))
    assert closed(1, LINK_LOST) not in steps[-3].events
    assert steps[-2]["channel.state"] == "open" and steps[-2]["channel.link"] == "1"
    assert steps[-1]["result"] == OK and steps[-1].sent == [sig_out_data(b"\xaa")]


@pytest.mark.covers("CORE_EVENT_CHANNEL_CLOSED", "core_channel")
def test_a_controller_reset_closes_every_channel_with_link_lost(core):
    steps = core(*two_links(*open_channel(), *open_channel(number=1, link=1), hardware_error(), "channel=0",
                            "channel=1"))
    assert closed(0, LINK_LOST) in steps[-3].events and closed(1, LINK_LOST) in steps[-3].events
    assert steps[-2]["channel.state"] == "free" and steps[-1]["channel.state"] == "free"


# The platform's calls ---------------------------------------------------------------------------------------------


@pytest.mark.parametrize("link", ["1", "7", "8", "99"])
@pytest.mark.covers("core_channel_open")
def test_opening_a_channel_on_a_link_that_is_not_up_is_unknown_negated(core, link):
    steps = core(*linked(f"open={link},{PSM},0"))
    assert steps[-1]["result"] == UNKNOWN_LINK


@pytest.mark.covers("core_channel_open")
def test_opening_a_channel_on_a_link_still_connecting_is_unknown_negated(core):
    steps = core(*linked(f"connect={OTHER_DEVICE_ADDRESS}", f"open=1,{PSM},0"))
    assert steps[-1]["result"] == UNKNOWN_LINK


OTHER_DEVICE_ADDRESS = "aa:bb:cc:dd:ee:02"


@pytest.mark.parametrize("number", ["0", "5", "15", "16", "99"])
@pytest.mark.covers("core_channel_send", "core_channel_close", "core_channel_receive")
def test_send_and_close_on_a_free_or_out_of_range_channel_are_unknown_and_receive_returns_0(core, number):
    steps = core(*linked(f"send={number}:aa", f"close={number}", f"receive={number}"))
    assert steps[-3]["result"] == UNKNOWN and steps[-2]["result"] == UNKNOWN and steps[-1]["length"] == "0"


@pytest.mark.covers("core_channel_send")
def test_sending_on_a_channel_still_opening_is_busy(core):
    steps = core(*asking("send=0:aa"))
    assert steps[-1]["result"] == BUSY and steps[-1].sent == []


@pytest.mark.covers("core_channel_send", "core_channel_close")
def test_a_channel_being_closed_is_no_longer_the_platforms(core):
    steps = core(*linked(*open_channel(), "close=0", "send=0:aa", "close=0", "receive=0"))
    assert steps[-3]["result"] == UNKNOWN and steps[-2]["result"] == UNKNOWN and steps[-1]["length"] == "0"


@pytest.mark.covers("core_channel")
def test_core_channel_knows_16_slots_and_no_more(core):
    steps = core(*linked("channel=15", "channel=16"))
    assert steps[-2]["channel.found"] == "yes" and steps[-2]["channel.state"] == "free"
    assert steps[-1]["channel.found"] == "no"


@pytest.mark.covers("core_channel")
def test_a_closed_channels_slot_stays_readable_until_it_is_used_again(core):
    steps = core(*asking("close=0", "channel=0"))
    assert steps[-1].group("channel") == {"found": "yes", "psm": str(PSM), "mtu": "672", "link": "0",
                                          "state": "free", "incoming": "no"}


IDLE_TIME = 5000                # CORE_LINK_IDLE_TIME
IDLE_DISCONNECT = packet(command(0x0406, struct.pack("<HB", HANDLE, 0x13)))


@pytest.mark.covers("core_channel_open", "core_channel_close")
def test_a_link_with_a_channel_is_kept_and_its_idle_time_counts_from_the_channels_end(core):
    steps = core(*linked(*open_channel(), f"tick={3 * IDLE_TIME}", "close=0",
                         sig_rx(sig_disconnection(DISCONNECTION_RESPONSE, 3, PEER_CID, FIRST_CID)),
                         f"tick={IDLE_TIME - 1}", "tick=1"))
    kept, _, _, early, idle = steps[-5:]
    assert kept.sent == [] and early.sent == []
    assert idle.sent == [IDLE_DISCONNECT]


@pytest.mark.covers("core_pair")
def test_a_link_is_kept_while_a_pairing_runs_on_it(core):
    steps = core(*linked("status=0411:00", "pair=0", "auto", f"tick={IDLE_TIME}", f"tick={IDLE_TIME}"))
    assert IDLE_DISCONNECT not in steps[-1].sent and IDLE_DISCONNECT not in steps[-2].sent


@pytest.mark.covers("core_unlisten", "core_listen")
def test_a_psm_no_longer_listened_on_is_refused_and_can_be_listened_on_again(core):
    steps = core(*linked(f"listen={PSM},0", f"unlisten={PSM}", f"unlisten={PSM}",
                         sig_rx(sig_connection_request(0x10, PSM, PEER_CID)), f"listen={PSM},0"))
    assert [steps[-5]["result"], steps[-4]["result"], steps[-3]["result"], steps[-1]["result"]] == [OK, OK, UNKNOWN, OK]
    assert steps[-2].sent == [accepted(0x10, 0, PEER_CID, BAD_PSM)]
