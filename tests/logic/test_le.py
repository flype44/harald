# SPDX-License-Identifier: MPL-2.0
"""LE in the controller (core/le.c, core/l2cap_le.c): bring-up, the scanner, discovery of LE devices, connections
that wait for the device to advertise, bonded devices that are connected when they show up, private addresses,
the LE signalling channel and the LE data credits."""
import struct

import pytest

from support import (ADV_DIRECT_IND, ATTRIBUTE_CID, ADV_NONCONN_IND, BRINGUP, DATA_APPEARANCE, DATA_COMPLETE_NAME, DATA_FLAGS,
                     DATA_SHORTENED_NAME, DISCONNECT, GENERAL_DISCOVERABLE, INQUIRY, LE_CONNECTION_UPDATE,
                     LE_CREATE_CONNECTION, LE_CREATE_CONNECTION_CANCEL, LE_HANDLE, LE_LONG_TERM_KEY_NEGATIVE_REPLY,
                     LE_LONG_TERM_KEY_REQUEST, LE_PUBLIC, LE_RANDOM, LE_READ_BUFFER_SIZE, LE_SET_EVENT_MASK,
                     LE_SET_SCAN_ENABLE, LE_SET_SCAN_PARAMETERS, LE_SIGNALLING_CID, READ_BUFFER_SIZE, SCAN_RSP,
                     SET_EVENT_MASK, WRITE_LE_HOST_SUPPORT, Controller, LeController, address, advertising, bits,
                     command, disconnection_complete, eir_field, event, events, hardware_error, inquiry_complete,
                     le_connection_complete, le_create_connection, le_linked, le_meta, le_out, le_rx, opcodes,
                     packet, scan_enable, scan_parameters, signal)

pytestmark = pytest.mark.logic

A, B = "c0:11:22:33:44:01", "c0:11:22:33:44:02"
OK, BUSY, UNKNOWN, ARGUMENT = "0", "2", "4", "5"        # enum CoreResult
NO_LE = "-5"                                            # core_connect(): a negated CORE_ERROR_ARGUMENT
LE_ONLY, BOTH = 2, 3                                    # enum CoreDiscover flags
DISCOVERY_TIME = 10240                                  # CORE_LE_DISCOVERY_TIME
CONNECT_TIMEOUT = 30000                                 # CORE_CONNECT_TIMEOUT
INITIATE_TIMEOUT = 10000 + 2000                         # CORE_LE_INITIATE_TIME + CORE_COMMAND_TIMEOUT
IDLE_TIME = 5000                                        # CORE_LINK_IDLE_TIME
MASK_KEY_REFRESH, MASK_LE_META = 47, 61                 # Event_Mask bits
KEYBOARD = 0x03C1                                       # Appearance: keyboard
FLAGS = eir_field(DATA_FLAGS, GENERAL_DISCOVERABLE)
PARAMETER_UPDATE_REQUEST, PARAMETER_UPDATE_RESPONSE = 0x12, 0x13
MTU_REQUEST = le_out(ATTRIBUTE_CID, b"\x02\xf7\x00")   # what the attribute client sends when a link comes up
LE_CONNECTION_REQUEST, LE_CONNECTION_RESPONSE, COMMAND_REJECT = 0x14, 0x15, 0x01
RECONNECT, IDENTITY = 4, 1                              # enum CoreBondFlag

# The sample data of the specification's random address hash function (Volume 3 Part H, Appendix D.7): the
# identity resolving key, and the resolvable private address made of prand 0x708194 and its hash 0x0dfbaa.
IRK = bytes.fromhex("ec0234a357c8ad05341010a60a397d9b")[::-1].hex()
PRIVATE = "70:81:94:0d:fb:aa"
LTK = "000102030405060708090a0b0c0d0e0f"
RANDOM = "1122334455667788"


def running(*steps, controller=None):
    """A running LE controller, then @steps."""
    return [*(controller or LeController()).running(), *steps]


def bonded(*steps, device=A, kind=LE_PUBLIC, flags=0, identity=""):
    """A running LE controller that holds the bond of @device, then @steps."""
    extra = f",{identity}" if identity else ""
    return running(f"lebond={device},{kind}:{LTK},4660,{RANDOM},16,{flags}{extra}", *steps)


@pytest.mark.covers("HCI_WRITE_LE_HOST_SUPPORT", "HCI_LE_READ_BUFFER_SIZE", "HCI_LE_SET_EVENT_MASK", "core_info")
def test_a_controller_with_le_is_set_up_for_it_and_one_without_is_not_asked(core):
    steps = core(*LeController().running(), "info")
    position = BRINGUP.index(READ_BUFFER_SIZE) + 1
    le = [WRITE_LE_HOST_SUPPORT, LE_READ_BUFFER_SIZE, LE_SET_EVENT_MASK]
    assert opcodes(steps) == BRINGUP[:position] + le + BRINGUP[position:]
    sent = [entry for step in steps for entry in step.sent]
    assert packet(command(WRITE_LE_HOST_SUPPORT, b"\x01\x00")) in sent
    assert packet(command(LE_SET_EVENT_MASK, bits(0, 1, 4))) in sent
    mask = next(entry for entry in sent if entry["hex"].startswith(command(SET_EVENT_MASK)[:3].hex()))
    assert int.from_bytes(bytes.fromhex(mask["hex"])[4:], "little") & (1 << MASK_LE_META | 1 << MASK_KEY_REFRESH) == \
        1 << MASK_LE_META | 1 << MASK_KEY_REFRESH
    assert steps[-1]["info.le"] == "yes"

    plain = core(*Controller().running(), "info", f"discover={LE_ONLY}", f"connect={A},{LE_PUBLIC}")
    assert opcodes(plain) == BRINGUP
    assert "info.le" not in plain[-3]
    assert plain[-2]["result"] == ARGUMENT
    assert plain[-1]["result"] == NO_LE


@pytest.mark.covers("HCI_LE_READ_BUFFER_SIZE")
def test_a_controller_that_fails_the_le_buffer_size_runs_without_le(core):
    controller = LeController()
    controller.failing = {LE_READ_BUFFER_SIZE: 0x01}
    steps = core(*controller.running(), "info", f"discover={LE_ONLY}")
    assert steps[-2].state == "running" and "info.le" not in steps[-2]
    assert steps[-1]["result"] == ARGUMENT


@pytest.mark.covers("core_discover", "core_device", "HCI_EVENT_LE_META", "CORE_EVENT_DEVICE_FOUND",
                    "CORE_EVENT_DEVICE_CHANGED", "CORE_EVENT_DISCOVERY_DONE")
def test_an_le_discovery_scans_actively_and_lists_the_devices_that_want_to_be_found(core):
    name = eir_field(DATA_SHORTENED_NAME, b"Keyb")
    steps = core(*running(f"discover={LE_ONLY}", "auto",
                          advertising(A, FLAGS + name + eir_field(DATA_APPEARANCE, struct.pack("<H", KEYBOARD)),
                                      kind=LE_RANDOM, rssi=-48),
                          advertising(A, eir_field(DATA_COMPLETE_NAME, b"Keyboard"), kind=LE_RANDOM,
                                      event_type=SCAN_RSP, rssi=-50),
                          advertising(A, FLAGS + name, kind=LE_RANDOM),
                          advertising(B, eir_field(DATA_COMPLETE_NAME, b"Beacon")),
                          advertising(B, eir_field(DATA_COMPLETE_NAME, b"Beacon"), event_type=SCAN_RSP),
                          "device=0", "device=1", f"tick={DISCOVERY_TIME}", "auto"))
    start, started, found, response, again, beacon, beacon_response, device, none, end, ended = steps[-11:]
    assert start["result"] == OK
    assert start.sent + started.sent == [scan_parameters(True), scan_enable(True)]
    assert found.events == ["found=0,0x00"]
    assert response.events == ["changed=0,0x00"]
    assert again.events == []                           # a shortened name does not replace the whole one
    assert beacon.events == [] and beacon_response.events == []
    assert device.group("device") | {"clock_offset": "0", "page_scan_repetition": "0", "class": "000000"} == {
        "found": "yes", "address": A, "class": "000000", "flags": "23", "rssi": "-60", "page_scan_repetition": "0",
        "clock_offset": "0", "name": "Keyboard", "kind": str(LE_RANDOM), "appearance": str(KEYBOARD)}
    assert none["device.found"] == "no"
    assert end.events == ["discovery_done=0,0x00"]
    assert end.sent + ended.sent == [scan_enable(False)]


@pytest.mark.covers("core_discover", "CORE_EVENT_DISCOVERY_DONE")
def test_a_discovery_of_both_kinds_ends_when_the_inquiry_and_the_scan_have_ended(core):
    steps = core(*running(f"discover={BOTH}", "auto", f"discover={BOTH}", inquiry_complete(),
                          f"tick={DISCOVERY_TIME}"))
    start, started, second, inquired, end = steps[-5:]
    assert opcodes([start, started]) == [INQUIRY, LE_SET_SCAN_PARAMETERS, LE_SET_SCAN_ENABLE]
    assert second["result"] == BUSY
    assert inquired.events == []
    assert end.events == ["discovery_done=0,0x00"]

    scan_first = core(*running(f"discover={BOTH}", "auto", f"tick={DISCOVERY_TIME}", "auto", inquiry_complete()))
    assert scan_first[-3].events == [] and scan_first[-1].events == ["discovery_done=0,0x00"]


@pytest.mark.covers("core_discover_stop")
def test_stopping_a_discovery_stops_the_scan(core):
    steps = core(*running(f"discover={LE_ONLY}", "auto", "discover_stop", "auto", "discover_stop",
                          f"discover={LE_ONLY}", "auto"))
    stop, stopped, again, restart, restarted = steps[-5:]
    assert stop["result"] == OK and stop.events == ["discovery_done=0,0x00"]
    assert stop.sent == [scan_enable(False)]
    assert again["result"] == BUSY
    assert restart["result"] == OK
    assert restart.sent + restarted.sent == [scan_parameters(True), scan_enable(True)]


@pytest.mark.covers("core_discover", "CORE_EVENT_DISCOVERY_DONE")
def test_a_controller_that_refuses_to_scan_ends_the_le_discovery_with_its_status(core):
    controller = LeController()
    controller.scan_status = 0x0C
    steps = core(*running(f"discover={LE_ONLY}", "auto", f"connect={A},{LE_PUBLIC}", "auto", controller=controller))
    assert steps[-3].events == ["discovery_done=0,0x0c"]
    assert opcodes(steps[-2:]) == [LE_SET_SCAN_PARAMETERS, LE_SET_SCAN_ENABLE]     # a new wish tries again


@pytest.mark.covers("HCI_EVENT_HARDWARE_ERROR", "CORE_EVENT_DISCOVERY_DONE")
def test_a_controller_that_fails_during_an_le_discovery_ends_it(core):
    steps = core(*running(f"discover={LE_ONLY}", "auto", hardware_error()))
    assert "discovery_done=0,0x1f" in steps[-1].events


@pytest.mark.covers("core_connect", "core_link", "HCI_EVENT_LE_META", "CORE_EVENT_LINK_UP")
def test_a_connection_to_an_le_device_waits_for_it_to_advertise(core):
    steps = core(*running(f"connect={A},{LE_RANDOM}", "auto", "link=0", f"connect={A},{LE_RANDOM}",
                          advertising(B, kind=LE_RANDOM), advertising(A, kind=LE_PUBLIC),
                          advertising(A, kind=LE_RANDOM, event_type=ADV_NONCONN_IND),
                          advertising(A, kind=LE_RANDOM), "auto", advertising(A, kind=LE_RANDOM),
                          le_connection_complete(A, kind=LE_RANDOM), "link=0", "auto"))
    (connect, scanning, waiting, twice, other, public, silent, seen, initiated, repeated, complete, link,
     after) = steps[-13:]
    assert connect["result"] == "0"
    assert connect.sent + scanning.sent == [scan_parameters(False), scan_enable(True)]
    assert waiting.group("link") | {"state": "connecting", "kind": str(LE_RANDOM)} == waiting.group("link")
    assert twice["result"] == "-2"
    assert other.sent == [] and public.sent == [] and silent.sent == []
    assert seen.sent + initiated.sent == [scan_enable(False), le_create_connection(A, LE_RANDOM)]
    assert repeated.sent == []
    assert complete.events == ["link_up=0,0x00"]
    assert link.group("link") | {"state": "up", "handle": str(LE_HANDLE), "address": A} == link.group("link")
    assert complete.sent + after.sent == [MTU_REQUEST]  # nothing else is wanted: the scan stays off


@pytest.mark.covers("core_connect", "CORE_EVENT_LINK_DOWN")
def test_a_device_that_never_advertises_is_given_up_and_the_scan_ends(core):
    steps = core(*running(f"connect={A},{LE_PUBLIC}", "auto", f"tick={CONNECT_TIMEOUT}", "auto"))
    assert steps[-2].events == ["link_down=0,0x04"]
    assert steps[-2].sent == [scan_enable(False)]


@pytest.mark.covers("core_connect", "CORE_EVENT_LINK_DOWN", "HCI_EVENT_LE_META")
def test_a_connection_the_controller_does_not_finish_is_cancelled(core):
    steps = core(*running(f"connect={A},{LE_PUBLIC}", "auto", advertising(A), "auto", f"tick={INITIATE_TIMEOUT}",
                          "auto", le_connection_complete(A, code=0x02), "auto"))
    timeout, _, complete, after = steps[-4:]
    assert timeout.events == ["link_down=0,0x04"]
    assert opcodes([timeout]) == [LE_CREATE_CONNECTION_CANCEL]
    assert complete.events == [] and opcodes([complete, after]) == []


@pytest.mark.covers("HCI_EVENT_LE_META", "CORE_EVENT_LINK_DOWN")
def test_a_connection_that_fails_or_comes_up_unasked_is_not_kept(core):
    failed = core(*running(f"connect={A},{LE_PUBLIC}", "auto", advertising(A), "auto",
                           le_connection_complete(A, code=0x3E)))
    assert failed[-1].events == ["link_down=0,0x3e"]

    controller = LeController()
    controller.initiate_status = 0x0C
    refused = core(*running(f"connect={A},{LE_PUBLIC}", "auto", advertising(A), "auto", controller=controller))
    assert refused[-1].events == ["link_down=0,0x0c"]

    stray = core(*running(le_connection_complete(A)))
    assert stray[-1].events == []
    assert stray[-1].sent == [packet(command(DISCONNECT, struct.pack("<HB", LE_HANDLE, 0x13)))]

    peripheral = core(*running(f"connect={A},{LE_PUBLIC}", "auto", advertising(A), "auto",
                               le_connection_complete(A, role=1)))
    assert peripheral[-1].events == ["link_down=0,0x1f"]
    assert opcodes([peripheral[-1]]) == [DISCONNECT]


@pytest.mark.covers("core_bond_reconnect", "core_bond_add", "core_bond", "core_link_hold", "CORE_EVENT_LINK_UP")
def test_a_bonded_device_is_connected_when_it_advertises_once_that_is_asked_for(core):
    steps = core(*bonded("auto", advertising(A), f"reconnect={A},{LE_PUBLIC},1", "auto", "bonds", advertising(A),
                         "auto", le_connection_complete(A), "hold=0,1", f"tick={IDLE_TIME}", "hold=0,0",
                         f"tick={IDLE_TIME}", "auto", disconnection_complete(LE_HANDLE), "auto",
                         f"reconnect={A},{LE_PUBLIC},0", "auto", f"reconnect={B},{LE_PUBLIC},1", "hold=3,1"))
    (quiet, ignored, ask, asked, bonds, seen, initiated, complete, hold, held, release, idle, _, down, rescan, stop,
     stopped, unknown, no_link) = steps[-19:]
    assert quiet.sent == [] and ignored.sent == []
    assert ask["result"] == OK
    assert ask.sent + asked.sent == [scan_parameters(False), scan_enable(True)]
    assert bonds.group("bond.0") | {"kind": str(LE_PUBLIC), "flags": str(RECONNECT), "key": LTK, "key_size": "16",
                                    "diversifier": "4660", "random": RANDOM} == bonds.group("bond.0")
    assert seen.sent + initiated.sent == [scan_enable(False), le_create_connection(A)]
    assert complete.events == ["link_up=0,0x00"]
    assert hold["result"] == OK and held.sent == []
    assert release["result"] == OK
    assert opcodes([idle]) == [DISCONNECT]
    assert down.events == ["link_down=0,0x13"]
    assert down.sent + rescan.sent == [scan_parameters(False), scan_enable(True)]     # it is waited for again
    assert stop.sent + stopped.sent == [scan_enable(False)]
    assert unknown["result"] == UNKNOWN and no_link["result"] == UNKNOWN


@pytest.mark.covers("core_bond_reconnect", "core_link")
def test_a_bonded_device_is_recognised_behind_its_private_address(core):
    steps = core(*bonded(f"reconnect={A},{LE_PUBLIC},1", "auto", advertising("70:81:94:0d:fb:ab", kind=LE_RANDOM),
                         advertising(PRIVATE, kind=LE_PUBLIC), advertising(PRIVATE, kind=LE_RANDOM), "auto",
                         le_connection_complete(PRIVATE, kind=LE_RANDOM), "link=0", flags=IDENTITY, identity=IRK))
    wrong, public, seen, initiated, complete, link = steps[-6:]
    assert wrong.sent == [] and public.sent == []
    assert seen.sent + initiated.sent == [scan_enable(False), le_create_connection(PRIVATE, LE_RANDOM)]
    assert complete.events == ["link_up=0,0x00"]
    assert link["link.address"] == A and link["link.kind"] == str(LE_PUBLIC)


@pytest.mark.covers("core_discover", "core_device")
def test_a_discovery_lists_a_bonded_device_under_its_identity_address(core):
    steps = core(*bonded(f"discover={LE_ONLY}", "auto", advertising(PRIVATE, FLAGS, kind=LE_RANDOM), "device=0",
                         flags=IDENTITY, identity=IRK))
    assert steps[-1]["device.address"] == A and steps[-1]["device.kind"] == str(LE_PUBLIC)


@pytest.mark.covers("core_bond_remove", "core_bond")
def test_forgetting_an_le_device_needs_its_kind_and_ends_the_wait_for_it(core):
    steps = core(*bonded(f"reconnect={A},{LE_PUBLIC},1", "auto", f"unbond={A}", f"unbond={A},{LE_PUBLIC}", "auto",
                         "bonds"))
    classic, forget, _, bonds = steps[-4:]
    assert classic["result"] == UNKNOWN
    assert forget["result"] == OK and forget.events == ["bond_changed=0,0x00"]
    assert forget.sent == [scan_enable(False)]
    assert bonds["bonds"] == "0"


def update(minimum=0x0006, maximum=0x0009, latency=30, supervision=300):
    """The data of a Connection Parameter Update Request."""
    return struct.pack("<HHHH", minimum, maximum, latency, supervision)


@pytest.mark.covers("core_connect")
def test_the_connection_parameters_a_device_asks_for_are_used_when_they_are_in_order(core):
    steps = core(*le_linked(le_rx(LE_SIGNALLING_CID, signal(PARAMETER_UPDATE_REQUEST, 7, update()))))
    assert steps[-1].sent == [
        packet(command(LE_CONNECTION_UPDATE, struct.pack("<HHHHHHH", LE_HANDLE, 6, 9, 30, 300, 0, 0))),
        le_out(LE_SIGNALLING_CID, signal(PARAMETER_UPDATE_RESPONSE, 7, struct.pack("<H", 0)))]


@pytest.mark.covers("core_connect")
@pytest.mark.parametrize("data", [update(minimum=5), update(maximum=0x0C81), update(minimum=10, maximum=9),
                                  update(latency=500), update(supervision=9), update(supervision=0x0C81),
                                  update(maximum=100, latency=4, supervision=100), update()[:7]],
                         ids=["interval-short", "interval-long", "interval-order", "latency", "supervision-short",
                              "supervision-long", "supervision-under-latency", "truncated"])
def test_connection_parameters_out_of_order_are_rejected(core, data):
    steps = core(*le_linked(le_rx(LE_SIGNALLING_CID, signal(PARAMETER_UPDATE_REQUEST, 7, data))))
    assert steps[-1].sent == [le_out(LE_SIGNALLING_CID, signal(PARAMETER_UPDATE_RESPONSE, 7, struct.pack("<H", 1)))]


@pytest.mark.covers("core_connect")
def test_other_le_signalling_is_refused_or_ignored(core):
    steps = core(*le_linked(
        le_rx(LE_SIGNALLING_CID, signal(LE_CONNECTION_REQUEST, 3, struct.pack("<HHHHH", 0x80, 0x40, 100, 100, 1))),
        le_rx(LE_SIGNALLING_CID, signal(0x0A, 4, b"\x02\x00")),
        le_rx(LE_SIGNALLING_CID, signal(PARAMETER_UPDATE_RESPONSE, 5, b"\x00\x00")),
        le_rx(LE_SIGNALLING_CID, signal(PARAMETER_UPDATE_REQUEST, 0, update())),
        le_rx(LE_SIGNALLING_CID, signal(PARAMETER_UPDATE_REQUEST, 6, update())[:-1]),
        le_rx(0x0001, signal(0x08, 9)),
        "open=0,1,0"))
    channel, unknown, response, zero, short, classic, opened = steps[-7:]
    assert channel.sent == [le_out(LE_SIGNALLING_CID, signal(LE_CONNECTION_RESPONSE, 3,
                                                           struct.pack("<HHHHH", 0, 0, 0, 0, 2)))]
    assert unknown.sent == [le_out(LE_SIGNALLING_CID, signal(COMMAND_REJECT, 4, struct.pack("<H", 0)))]
    assert response.sent == [] and zero.sent == [] and short.sent == [] and classic.sent == []
    assert opened["result"] == "-5"                     # an LE link has no channels to open


@pytest.mark.covers("HCI_EVENT_LE_META")
def test_a_request_for_a_long_term_key_is_declined_and_short_or_unknown_subevents_are_dropped(core):
    request = struct.pack("<H8sH", LE_HANDLE, bytes(8), 0)
    steps = core(*le_linked(f"reply={LE_LONG_TERM_KEY_NEGATIVE_REPLY:04x}:00", le_meta(LE_LONG_TERM_KEY_REQUEST, request),
                            le_meta(LE_LONG_TERM_KEY_REQUEST, request[:-1]), le_meta(0x7F, bytes(20)),
                            advertising(A, FLAGS)[:-4]))
    asked, short, unknown, cut = steps[-4:]
    assert asked.sent == [packet(command(LE_LONG_TERM_KEY_NEGATIVE_REPLY, struct.pack("<H", LE_HANDLE)))]
    assert short.sent == [] and unknown.sent == [] and cut.sent == [] and cut.events == []


def completed(handle, count):
    """An rx= step for Number Of Completed Packets naming one handle."""
    return event(0x13, struct.pack("<BHH", 1, handle, count))


@pytest.mark.covers("HCI_EVENT_NUMBER_OF_COMPLETED_PACKETS", "HCI_LE_READ_BUFFER_SIZE")
def test_le_data_is_counted_against_the_le_buffers_when_the_controller_has_them(core):
    controller = LeController()
    controller.le_packets = 1
    ask = [le_rx(LE_SIGNALLING_CID, signal(0x0A, number, b"\x02\x00")) for number in (1, 2)]
    reject = [le_out(LE_SIGNALLING_CID, signal(COMMAND_REJECT, number, struct.pack("<H", 0))) for number in (1, 2)]
    steps = core(*le_linked(completed(LE_HANDLE, 1), *ask, completed(LE_HANDLE, 1), controller=controller))
    assert [step.sent for step in steps[-3:]] == [[reject[0]], [], [reject[1]]]

    shared = LeController()
    shared.le_length, shared.le_packets, shared.acl_packets = 0, 0, 1
    steps = core(*le_linked(completed(LE_HANDLE, 1), *ask, completed(LE_HANDLE, 1), controller=shared))
    assert [step.sent for step in steps[-3:]] == [[reject[0]], [], [reject[1]]]
