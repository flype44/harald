# SPDX-License-Identifier: MPL-2.0
"""The HID host's protocol (hid/session.c, hid/host.c): how a connection is made by either side, what ends it,
the messages of the two channels, the lights, and the time. LogicHid (tests/logic/hid.c) is the platform; what
a message must look like comes from the Human Interface Device Profile 1.1.1, section 3."""
import pytest

from hidsupport import (BOOT_KEYBOARD, BOOT_MOUSE, COMBO, DATA_INPUT, DATA_OUTPUT, FIRST, FLAG_BOOT, FLAG_RECONNECT,
                        FLAG_VIRTUAL_CABLE, HANDSHAKE_OK, KEY_A, LEFT_SHIFT, PSM_CONTROL, PSM_INTERRUPT,
                        SET_PROTOCOL_REPORT, UNPLUG, block, by_device, by_host, calls, data, incoming, inputs,
                        open_call, opened, present, record, report, services)

pytestmark = pytest.mark.logic

FOREVER = 0xFFFFFFFF            # HID_HOST_WAIT_FOREVER
GRACE_MS = 1000                 # how long a reconnecting device has to open its control channel
HANDSHAKE_MS = 1000             # how long Set_Protocol's answer is waited for
CONTROL, INTERRUPT = FIRST, FIRST + 1
LEDS_OFF = f"send {INTERRUPT} {DATA_OUTPUT}00"
SHIFT_A = bytes([0x02, 0, KEY_A, 0, 0, 0, 0, 0])       # a boot keyboard report: left Shift and A
RELEASES = [f"key 1 {KEY_A} up", f"key 1 {LEFT_SHIFT} up"]
BOOT = FLAG_VIRTUAL_CABLE | FLAG_RECONNECT | FLAG_BOOT


def state(hid, *script: str) -> dict[str, str]:
    """hid_host_device() of the first device after @script."""
    return hid(*script, "device=0")[-1].group("device")


# The host connects ------------------------------------------------------------------------------------------------


@pytest.mark.covers("hid_host_present", "HidHostOps.query")
def test_a_device_without_a_block_is_asked_for_its_service_record_and_nothing_is_opened(hid):
    steps = hid(present(1), "device=0")
    assert steps[0].calls == ["query 1"] and steps[0].wait == FOREVER and steps[0].devices == 1
    assert steps[1].group("device")["state"] == "query"


@pytest.mark.covers("hid_host_services", "HidHostOps.open")
def test_the_answer_makes_the_host_open_the_control_channel_first_and_alone(hid):
    steps = hid(present(1), services(1, record(BOOT_MOUSE)), "device=0")
    assert steps[1].calls[-1] == open_call(1, PSM_CONTROL, CONTROL)
    assert [call for call in steps[1].calls if call.startswith("open")] == [open_call(1, PSM_CONTROL, CONTROL)]
    assert steps[2].group("device")["state"] == "connecting"


@pytest.mark.covers("hid_host_channel_opened", "HID_HOST_NOTICE_READY", "HidHostOps.notify")
def test_the_interrupt_channel_is_opened_when_the_control_channel_is_open_and_then_the_device_is_ready(hid):
    steps = hid(*by_host(BOOT_MOUSE), "device=0")
    assert steps[2].calls == [open_call(1, PSM_INTERRUPT, INTERRUPT)]
    assert steps[3].calls == ["notify 1 ready"]
    assert steps[4].group("device") | {"flags": ""} == {
        "found": "yes", "id": "1", "state": "running", "control": str(CONTROL), "interrupt": str(INTERRUPT),
        "flags": "", "subclass": "64", "country": "0", "parser_version": str(0x0111)}


@pytest.mark.covers("hid_host_channel_opened", "HidHostOps.send")
def test_a_boot_device_is_put_into_report_protocol_before_the_interrupt_channel_is_opened(hid):
    steps = hid(present(1), services(1, record(BOOT_KEYBOARD, boot=True)), opened(CONTROL),
                data(CONTROL, HANDSHAKE_OK))
    assert steps[2].calls == [f"send {CONTROL} {SET_PROTOCOL_REPORT}"] and steps[2].wait == HANDSHAKE_MS
    assert steps[3].calls == [open_call(1, PSM_INTERRUPT, INTERRUPT)] and steps[3].wait == FOREVER


@pytest.mark.parametrize("handshake", ["00", "01", "02", "03", "04", "0e", "0f", "07"],
                         ids=["successful", "not-ready", "invalid-report-id", "unsupported", "invalid-parameter",
                              "unknown", "fatal", "reserved"])
@pytest.mark.covers("hid_host_channel_data")
def test_whatever_a_device_answers_to_set_protocol_the_connection_goes_on_and_nothing_is_sent_back(hid, handshake):
    steps = hid(present(1), services(1, record(BOOT_KEYBOARD, boot=True)), opened(CONTROL), data(CONTROL, handshake))
    assert steps[3].calls == [open_call(1, PSM_INTERRUPT, INTERRUPT)]


@pytest.mark.covers("hid_host_time", "hid_host_wait")
def test_a_device_that_never_answers_set_protocol_is_waited_for_one_second_and_no_longer(hid):
    steps = hid(present(1), services(1, record(BOOT_KEYBOARD, boot=True)), opened(CONTROL), "tick=999", "tick=1",
                data(CONTROL, HANDSHAKE_OK))
    assert steps[3].calls == [] and steps[3].wait == 1
    assert steps[4].calls == [open_call(1, PSM_INTERRUPT, INTERRUPT)] and steps[4].wait == FOREVER
    assert steps[5].calls == []


@pytest.mark.covers("hid_host_channel_writable")
def test_a_set_protocol_that_found_no_room_goes_out_when_the_channel_is_writable(hid):
    steps = hid(present(1), services(1, record(BOOT_KEYBOARD, boot=True)), "full=1", opened(CONTROL),
                f"writable={CONTROL}", f"writable={CONTROL}", data(CONTROL, HANDSHAKE_OK))
    assert steps[3].calls == [f"full {CONTROL} {SET_PROTOCOL_REPORT}"]
    assert steps[4].calls == [f"send {CONTROL} {SET_PROTOCOL_REPORT}"]
    assert steps[5].calls == []
    assert steps[6].calls == [open_call(1, PSM_INTERRUPT, INTERRUPT)]


@pytest.mark.covers("hid_host_channel_opened")
def test_a_set_protocol_that_cannot_be_sent_at_all_does_not_hold_the_interrupt_channel_back(hid):
    steps = hid(present(1), services(1, record(BOOT_KEYBOARD, boot=True)), "broken=1", opened(CONTROL))
    assert steps[3].calls == [f"broken {CONTROL} {SET_PROTOCOL_REPORT}", open_call(1, PSM_INTERRUPT, INTERRUPT)]
    assert steps[3].wait == FOREVER


@pytest.mark.covers("hid_host_channel_opened")
def test_a_device_that_is_no_boot_device_is_sent_no_set_protocol(hid):
    steps = hid(*by_host(BOOT_KEYBOARD, boot=False))
    assert not any(SET_PROTOCOL_REPORT in call for call in calls(steps))


# What can go wrong while the host connects ------------------------------------------------------------------------


@pytest.mark.covers("hid_host_channel_closed")
def test_a_control_channel_that_never_opens_leaves_the_device_known_and_nothing_under_way(hid):
    steps = hid(present(1), services(1, record(BOOT_MOUSE)), f"closed={CONTROL}", "device=0", "tick=60000")
    assert steps[2].calls == [] and steps[2].devices == 1
    assert steps[3].group("device")["state"] == "waiting" and steps[3].group("device")["control"] == "0"
    assert steps[4].calls == []


@pytest.mark.covers("hid_host_channel_closed", "HidHostOps.close")
def test_an_interrupt_channel_that_never_opens_closes_the_control_channel(hid):
    steps = hid(present(1), services(1, record(BOOT_MOUSE)), opened(CONTROL), f"closed={INTERRUPT}", "device=0")
    assert steps[3].calls == [f"close {CONTROL}"]
    assert steps[4].group("device")["state"] == "waiting"


@pytest.mark.covers("HidHostOps.open")
def test_a_control_channel_the_platform_cannot_open_leaves_the_device_known(hid):
    steps = hid(present(1), "no_open=1", services(1, record(BOOT_MOUSE)), "device=0")
    assert steps[2].calls[-1] == open_call(1, PSM_CONTROL, 0)
    assert steps[3].group("device")["state"] == "waiting"


@pytest.mark.covers("HidHostOps.open")
def test_an_interrupt_channel_the_platform_cannot_open_closes_the_control_channel(hid):
    steps = hid(present(1), services(1, record(BOOT_MOUSE)), "no_open=1", opened(CONTROL), "device=0")
    assert steps[3].calls == [open_call(1, PSM_INTERRUPT, 0), f"close {CONTROL}"]
    assert steps[4].group("device")["state"] == "waiting"


@pytest.mark.covers("HidHostOps.query", "HID_HOST_NOTICE_REFUSED")
def test_a_record_the_platform_cannot_ask_for_refuses_the_device(hid):
    steps = hid("no_query=1", present(1), "device=0")
    assert steps[1].calls == ["query 1", "notify 1 refused"]
    assert steps[2].group("device")["state"] == "refused"


@pytest.mark.covers("hid_host_services", "HID_HOST_NOTICE_REFUSED", "HidHostOps.notify")
def test_a_query_that_failed_refuses_the_device_until_it_is_gone(hid):
    steps = hid(present(1), "no_services=1", "device=0", incoming(1, PSM_CONTROL, 7), present(1), "gone=1",
                present(1))
    assert steps[1].calls == ["notify 1 refused"]
    assert steps[2].group("device")["state"] == "refused"
    assert steps[3].calls == ["close 7"]
    assert steps[4].calls == []                 # told again of a refused device: it is not asked again
    assert steps[5].calls == [] and steps[5].devices == 0
    assert steps[6].calls == ["query 1"]


@pytest.mark.covers("hid_host_services")
def test_an_answer_nobody_asked_for_is_ignored(hid):
    steps = hid(services(1, record(BOOT_MOUSE)), *by_host(BOOT_MOUSE), services(1, record(BOOT_KEYBOARD)),
                "no_services=1", "device=0")
    assert steps[0].calls == [] and steps[0].devices == 0
    assert steps[5].calls == [] and steps[6].calls == []
    assert steps[7].group("device")["state"] == "running"


@pytest.mark.covers("hid_host_present")
def test_a_device_the_host_knows_already_is_not_asked_twice(hid):
    steps = hid(present(1), present(1), services(1, record(BOOT_MOUSE)), present(1))
    assert steps[1].calls == [] and steps[3].calls == [] and steps[3].devices == 1


@pytest.mark.covers("hid_host_present", "HID_HOST_NOTICE_REFUSED")
def test_a_ninth_device_is_refused_and_served_once_another_is_gone(hid):
    steps = hid(*(present(device) for device in range(1, 9)), present(9), incoming(9, PSM_CONTROL, 7), "gone=3",
                present(9))
    assert steps[7].devices == 8
    assert steps[8].calls == ["notify 9 refused"] and steps[8].devices == 8
    assert steps[9].calls == ["close 7"]
    assert steps[11].calls == ["query 9"] and steps[11].devices == 8


# The device connects ----------------------------------------------------------------------------------------------


@pytest.mark.covers("hid_host_present", "hid_host_wait")
def test_a_device_known_from_its_block_is_not_asked_and_is_given_a_second_to_open_its_channels(hid):
    steps = hid(present(1, block(BOOT_KEYBOARD)), "device=0")
    assert steps[0].calls == [] and steps[0].wait == GRACE_MS
    assert steps[1].group("device")["state"] == "waiting"


@pytest.mark.covers("hid_host_channel_incoming", "HID_HOST_NOTICE_READY")
def test_a_reconnecting_device_opens_both_channels_and_the_host_opens_none(hid):
    steps = hid(*by_device(BOOT_KEYBOARD), "tick=60000", "device=0")
    assert steps[1].calls == [] and steps[1].wait == FOREVER
    assert steps[2].calls == ["notify 1 ready", f"send 8 {DATA_OUTPUT}00"]
    assert steps[3].calls == []
    assert steps[4].group("device") | {"flags": ""} == {
        "found": "yes", "id": "1", "state": "running", "control": "7", "interrupt": "8", "flags": "",
        "subclass": "64", "country": "0", "parser_version": str(0x0111)}


@pytest.mark.covers("hid_host_channel_incoming", "hid_host_channel_data")
def test_a_reconnecting_boot_device_is_sent_set_protocol_at_once_and_is_not_made_to_wait_for_it(hid):
    steps = hid(present(1, block(BOOT_KEYBOARD, flag_bits=BOOT)), incoming(1, PSM_CONTROL, 7),
                incoming(1, PSM_INTERRUPT, 8), data(7, HANDSHAKE_OK), report(8, SHIFT_A))
    assert steps[1].calls == [f"send 7 {SET_PROTOCOL_REPORT}"] and steps[1].wait == FOREVER
    assert steps[2].calls == ["notify 1 ready", f"send 8 {DATA_OUTPUT}00"]
    assert steps[3].calls == []
    assert steps[4].calls == [f"key 1 {LEFT_SHIFT} down", f"key 1 {KEY_A} down"]


@pytest.mark.covers("hid_host_time", "HidHostOps.open")
def test_a_device_that_does_not_open_its_channels_within_the_second_has_them_opened(hid):
    steps = hid(present(1, block(BOOT_MOUSE)), "tick=999", "tick=1", opened(CONTROL), opened(INTERRUPT))
    assert steps[1].calls == [] and steps[1].wait == 1
    assert steps[2].calls == [open_call(1, PSM_CONTROL, CONTROL)] and steps[2].wait == FOREVER
    assert steps[3].calls == [open_call(1, PSM_INTERRUPT, INTERRUPT)]
    assert steps[4].calls == ["notify 1 ready"]


@pytest.mark.covers("hid_host_present")
def test_a_device_that_does_not_reconnect_by_itself_has_its_channels_opened_at_once(hid):
    steps = hid(present(1, block(BOOT_MOUSE, flag_bits=FLAG_VIRTUAL_CABLE)))
    assert steps[0].calls == [open_call(1, PSM_CONTROL, CONTROL)] and steps[0].wait == FOREVER


@pytest.mark.covers("hid_host_channel_incoming")
def test_a_device_that_opens_its_interrupt_channel_first_is_served_all_the_same(hid):
    steps = hid(present(1, block(BOOT_KEYBOARD)), incoming(1, PSM_INTERRUPT, 8), incoming(1, PSM_CONTROL, 7),
                report(8, SHIFT_A))
    assert steps[1].calls == [] and steps[1].wait == GRACE_MS      # the control channel is still waited for
    assert steps[2].calls == ["notify 1 ready", f"send 8 {DATA_OUTPUT}00"]
    assert len(steps[3].calls) == 2


@pytest.mark.parametrize("psm, first, second", [(PSM_CONTROL, 7, 9), (PSM_INTERRUPT, 8, 9)],
                         ids=["control", "interrupt"])
@pytest.mark.covers("hid_host_channel_incoming", "HidHostOps.close")
def test_a_second_channel_of_a_kind_is_closed_and_the_first_kept(hid, psm, first, second):
    steps = hid(*by_device(BOOT_KEYBOARD), incoming(1, psm, second), "device=0", report(8, SHIFT_A))
    assert steps[3].calls == [f"close {second}"]
    assert steps[4].group("device")["state"] == "running"
    assert steps[4].group("device")["control" if psm == PSM_CONTROL else "interrupt"] == str(first)
    assert len(steps[5].calls) == 2


@pytest.mark.parametrize("psm", [0x01, 0x03, 0x0F, 0x12, 0x1011], ids=lambda psm: f"psm-{psm:#x}")
@pytest.mark.covers("hid_host_channel_incoming")
def test_a_channel_on_a_psm_that_is_not_hids_is_closed(hid, psm):
    steps = hid(present(1, block(BOOT_KEYBOARD)), incoming(1, psm, 7), "device=0")
    assert steps[1].calls == ["close 7"]
    assert steps[2].group("device")["control"] == "0" and steps[2].group("device")["interrupt"] == "0"


@pytest.mark.covers("hid_host_channel_incoming")
def test_a_channel_of_a_device_the_host_was_not_told_of_is_closed(hid):
    steps = hid(incoming(1, PSM_CONTROL, 7), incoming(1, PSM_INTERRUPT, 8))
    assert steps[0].calls == ["close 7"] and steps[1].calls == ["close 8"] and steps[1].devices == 0


@pytest.mark.covers("hid_host_channel_incoming")
def test_a_device_that_opens_its_control_channel_while_the_hosts_is_opening_has_it_closed(hid):
    steps = hid(present(1, block(BOOT_MOUSE)), f"tick={GRACE_MS}", incoming(1, PSM_CONTROL, 7), opened(CONTROL),
                opened(INTERRUPT))
    assert steps[2].calls == ["close 7"]
    assert steps[3].calls == [open_call(1, PSM_INTERRUPT, INTERRUPT)] and steps[4].calls == ["notify 1 ready"]


@pytest.mark.covers("hid_host_channel_incoming")
def test_the_host_does_not_open_the_interrupt_channel_for_a_device_that_opened_the_control_channel(hid):
    steps = hid(present(1, block(BOOT_MOUSE)), incoming(1, PSM_CONTROL, 7), "tick=600000", "device=0")
    assert steps[2].calls == [] and steps[2].wait == FOREVER
    assert steps[3].group("device")["state"] == "connecting"


@pytest.mark.covers("hid_host_channel_incoming")
def test_a_device_that_opens_the_interrupt_channel_while_the_host_waits_for_its_handshake_is_ready_at_once(hid):
    steps = hid(present(1), services(1, record(BOOT_KEYBOARD, boot=True)), opened(CONTROL),
                incoming(1, PSM_INTERRUPT, 8), data(CONTROL, HANDSHAKE_OK), f"tick={HANDSHAKE_MS}")
    assert steps[3].calls == ["notify 1 ready", f"send 8 {DATA_OUTPUT}00"]
    assert steps[4].calls == [] and steps[5].calls == []        # and the host opens no second interrupt channel


@pytest.mark.covers("hid_host_channel_incoming")
def test_an_interrupt_channel_from_the_device_is_closed_while_the_hosts_own_is_opening(hid):
    steps = hid(present(1), services(1, record(BOOT_MOUSE)), opened(CONTROL), incoming(1, PSM_INTERRUPT, 8),
                opened(INTERRUPT))
    assert steps[3].calls == ["close 8"] and steps[4].calls == ["notify 1 ready"]


@pytest.mark.covers("hid_host_services", "hid_host_channel_incoming")
def test_a_device_without_a_block_that_opens_both_channels_is_ready_when_its_record_has_come(hid):
    steps = hid(present(1), incoming(1, PSM_CONTROL, 7), incoming(1, PSM_INTERRUPT, 8), report(8, SHIFT_A),
                services(1, record(BOOT_KEYBOARD, boot=True)), report(8, SHIFT_A))
    assert steps[1].calls == [] and steps[2].calls == []
    assert steps[3].calls == []                 # a report before the descriptor is known is dropped, not kept
    assert steps[4].calls[1:] == [f"send 7 {SET_PROTOCOL_REPORT}", "notify 1 ready", f"send 8 {DATA_OUTPUT}00"]
    assert steps[4].calls[0].startswith("store 1 ")
    assert len(steps[5].calls) == 2


@pytest.mark.covers("hid_host_services")
def test_a_device_whose_record_is_useless_has_the_channels_it_opened_closed_interrupt_first(hid):
    steps = hid(present(1), incoming(1, PSM_CONTROL, 7), incoming(1, PSM_INTERRUPT, 8),
                services(1, record(None)), incoming(1, PSM_CONTROL, 9))
    assert steps[3].calls == ["close 8", "close 7", "notify 1 refused"]
    assert steps[4].calls == ["close 9"]


# The end of a connection ------------------------------------------------------------------------------------------


@pytest.mark.covers("hid_host_channel_closed", "HID_HOST_NOTICE_ENDED")
def test_a_closed_interrupt_channel_releases_what_is_held_and_closes_the_control_channel(hid):
    steps = hid(*by_host(BOOT_KEYBOARD), report(INTERRUPT, SHIFT_A), f"closed={INTERRUPT}", "device=0")
    assert steps[5].calls == RELEASES + ["notify 1 ended", f"close {CONTROL}"]
    assert steps[6].group("device") | {"flags": ""} == {
        "found": "yes", "id": "1", "state": "waiting", "control": "0", "interrupt": "0", "flags": "",
        "subclass": "64", "country": "0", "parser_version": str(0x0111)}


@pytest.mark.covers("hid_host_channel_closed", "HID_HOST_NOTICE_ENDED")
def test_a_closed_control_channel_releases_what_is_held_and_closes_the_interrupt_channel(hid):
    steps = hid(*by_host(BOOT_KEYBOARD), report(INTERRUPT, SHIFT_A), f"closed={CONTROL}", f"closed={INTERRUPT}")
    assert steps[5].calls == RELEASES + ["notify 1 ended", f"close {INTERRUPT}"]
    assert steps[6].calls == []                 # the channel the host closed is forgotten: its closing says nothing


@pytest.mark.covers("hid_host_channel_closed", "hid_host_channel_incoming")
def test_a_device_whose_connection_ended_connects_again_without_being_asked_again(hid):
    steps = hid(*by_host(BOOT_KEYBOARD), f"closed={INTERRUPT}", "tick=60000", incoming(1, PSM_CONTROL, 7),
                incoming(1, PSM_INTERRUPT, 8), report(8, SHIFT_A))
    assert steps[5].calls == []                 # the host does not open the channels again by itself
    assert steps[6].calls == [] and steps[7].calls == ["notify 1 ready", f"send 8 {DATA_OUTPUT}00"]
    assert len(steps[8].calls) == 2


@pytest.mark.covers("hid_host_gone", "HID_HOST_NOTICE_ENDED")
def test_a_device_that_is_gone_has_everything_released_and_no_channel_closed(hid):
    steps = hid(*by_host(BOOT_KEYBOARD), report(INTERRUPT, SHIFT_A), "gone=1", f"closed={INTERRUPT}",
                f"closed={CONTROL}", data(INTERRUPT, DATA_INPUT + SHIFT_A.hex()))
    assert steps[5].calls == RELEASES + ["notify 1 ended"] and steps[5].devices == 0
    assert calls(steps[6:]) == []


@pytest.mark.covers("hid_host_gone")
def test_a_device_gone_before_its_record_came_is_forgotten_and_the_late_answer_ignored(hid):
    steps = hid(present(1), "gone=1", services(1, record(BOOT_MOUSE)), "gone=1", "gone=2")
    assert steps[1].calls == [] and steps[1].devices == 0
    assert calls(steps[2:]) == []


@pytest.mark.covers("hid_host_gone", "hid_host_wait")
def test_a_device_gone_while_it_is_waited_for_times_nothing_any_more(hid):
    steps = hid(present(1, block(BOOT_MOUSE)), "gone=1", f"tick={GRACE_MS}")
    assert steps[1].wait == FOREVER and steps[2].calls == []


@pytest.mark.covers("hid_host_stop", "HidHostOps.close")
def test_stopping_releases_everything_and_closes_every_channel_interrupt_first(hid):
    steps = hid(*by_host(BOOT_KEYBOARD), report(INTERRUPT, SHIFT_A), *by_device(BOOT_MOUSE, device=2),
                present(3), "stop", "stop", present(1))
    assert steps[-3].calls == RELEASES + ["notify 1 ended", f"close {INTERRUPT}", f"close {CONTROL}",
                                          "notify 2 ended", "close 8", "close 7"]
    assert steps[-3].devices == 0 and steps[-3].wait == FOREVER
    assert steps[-2].calls == []
    assert steps[-1].calls == ["query 1"]       # the host serves again


@pytest.mark.covers("hid_host_channel_closed", "hid_host_channel_opened", "hid_host_channel_writable",
                    "hid_host_channel_data")
def test_what_is_told_of_a_channel_the_host_does_not_have_is_ignored(hid):
    steps = hid(*by_host(BOOT_KEYBOARD), "closed=55", opened(55), "writable=55", data(55, DATA_INPUT + "0000"),
                opened(CONTROL), opened(INTERRUPT), "device=0")
    assert calls(steps[4:]) == []
    assert steps[-1].group("device")["state"] == "running"


# Virtual cable unplug ---------------------------------------------------------------------------------------------


@pytest.mark.covers("hid_host_channel_data", "HID_HOST_NOTICE_UNPLUGGED")
def test_a_virtual_cable_unplug_from_the_device_ends_the_connection_and_tells_the_platform_to_forget_it(hid):
    steps = hid(*by_host(BOOT_KEYBOARD), report(INTERRUPT, SHIFT_A), data(CONTROL, UNPLUG), f"closed={CONTROL}")
    assert steps[5].calls == RELEASES + ["notify 1 ended", f"close {INTERRUPT}", f"close {CONTROL}",
                                         "notify 1 unplugged"]
    assert steps[5].devices == 0 and steps[6].calls == []


@pytest.mark.covers("hid_host_channel_data", "HID_HOST_NOTICE_UNPLUGGED")
def test_a_virtual_cable_unplug_before_the_connection_is_made_is_obeyed_too(hid):
    steps = hid(present(1, block(BOOT_KEYBOARD)), incoming(1, PSM_CONTROL, 7), data(7, UNPLUG))
    assert steps[2].calls == ["close 7", "notify 1 unplugged"] and steps[2].devices == 0


@pytest.mark.parametrize("operation", ["10", "11", "12", "13", "14", "16", "1f"],
                         ids=["nop", "hard-reset", "soft-reset", "suspend", "exit-suspend", "reserved-6",
                              "reserved-15"])
@pytest.mark.covers("hid_host_channel_data")
def test_any_other_control_operation_from_a_device_is_ignored(hid, operation):
    steps = hid(*by_host(BOOT_KEYBOARD), data(CONTROL, operation), "device=0")
    assert steps[4].calls == [] and steps[5].group("device")["state"] == "running"


@pytest.mark.covers("hid_host_channel_data")
def test_a_virtual_cable_unplug_on_the_interrupt_channel_is_no_message_of_that_channel(hid):
    steps = hid(*by_host(BOOT_KEYBOARD), data(INTERRUPT, UNPLUG))
    assert steps[4].calls == [] and steps[4].devices == 1


@pytest.mark.covers("hid_host_unplug", "HidHostOps.send")
def test_removing_a_device_sends_it_a_virtual_cable_unplug_and_closes_its_channels(hid):
    steps = hid(*by_host(BOOT_KEYBOARD), report(INTERRUPT, SHIFT_A), "unplug=1", "unplug=1")
    assert steps[5].calls == [f"send {CONTROL} {UNPLUG}"] + RELEASES + [
        "notify 1 ended", f"close {INTERRUPT}", f"close {CONTROL}"]
    assert steps[5].devices == 0 and steps[6].calls == []


@pytest.mark.covers("hid_host_unplug")
def test_removing_a_device_without_an_open_control_channel_only_forgets_it(hid):
    steps = hid(present(1), services(1, record(BOOT_MOUSE)), "unplug=1", present(2, block(BOOT_MOUSE)), "unplug=2")
    assert steps[2].calls == [f"close {CONTROL}"]
    assert steps[4].calls == [] and steps[4].devices == 0


# The control channel's messages ----------------------------------------------------------------------------------


@pytest.mark.parametrize("message", ["00", "0f", "20", "30", "41", "53", "60", "71", "80", "90", "b1", "c0", "ff"],
                         ids=["handshake", "handshake-fatal", "reserved-2", "reserved-3", "get-report", "set-report",
                              "get-protocol", "set-protocol", "get-idle", "set-idle", "datc", "reserved-c",
                              "reserved-f"])
@pytest.mark.covers("hid_host_channel_data")
def test_a_control_message_the_host_has_no_use_for_is_dropped_and_never_answered(hid, message):
    steps = hid(*by_host(BOOT_KEYBOARD), data(CONTROL, message), data(CONTROL, message + "0102030405060708"),
                "device=0")
    assert steps[4].calls == [] and steps[5].calls == []
    assert steps[6].group("device")["state"] == "running"


@pytest.mark.covers("hid_host_channel_data")
def test_an_input_report_on_the_control_channel_is_taken_as_one(hid):
    steps = hid(*by_host(BOOT_KEYBOARD), report(CONTROL, SHIFT_A))
    assert steps[4].calls == [f"key 1 {LEFT_SHIFT} down", f"key 1 {KEY_A} down"]


@pytest.mark.parametrize("header", ["a0", "a2", "a3"], ids=["other", "output", "feature"])
@pytest.mark.covers("hid_host_channel_data")
def test_a_report_of_another_type_on_the_control_channel_is_dropped(hid, header):
    steps = hid(*by_host(BOOT_KEYBOARD), data(CONTROL, header + SHIFT_A.hex()))
    assert steps[4].calls == []


# The interrupt channel's messages --------------------------------------------------------------------------------


@pytest.mark.parametrize("header", ["00", "15", "71", "a0", "a2", "a3", "a5", "b1", "ff"])
@pytest.mark.covers("hid_host_channel_data")
def test_only_input_reports_are_taken_from_the_interrupt_channel(hid, header):
    steps = hid(*by_host(BOOT_KEYBOARD), data(INTERRUPT, header + SHIFT_A.hex()), "device=0")
    assert steps[4].calls == [] and steps[5].group("device")["state"] == "running"


@pytest.mark.parametrize("channel", [CONTROL, INTERRUPT], ids=["control", "interrupt"])
@pytest.mark.covers("hid_host_channel_data")
def test_an_empty_message_and_a_header_without_a_report_say_nothing(hid, channel):
    steps = hid(*by_host(BOOT_KEYBOARD), report(INTERRUPT, SHIFT_A), data(channel, ""), data(channel, DATA_INPUT))
    assert steps[5].calls == [] and steps[6].calls == []


@pytest.mark.covers("hid_host_channel_data")
def test_a_report_is_dropped_until_both_channels_are_open(hid):
    steps = hid(present(1, block(BOOT_KEYBOARD)), incoming(1, PSM_INTERRUPT, 8), report(8, SHIFT_A),
                incoming(1, PSM_CONTROL, 7), report(8, SHIFT_A))
    assert steps[2].calls == [] and len(steps[4].calls) == 2


# The lights -------------------------------------------------------------------------------------------------------


@pytest.mark.covers("hid_host_leds", "HidHostOps.send")
def test_the_lights_wanted_are_sent_once_when_the_connection_is_made(hid):
    steps = hid("leds=3", *by_host(BOOT_KEYBOARD))
    assert steps[0].calls == []
    assert steps[4].calls == ["notify 1 ready", f"send {INTERRUPT} {DATA_OUTPUT}03"]


@pytest.mark.covers("hid_host_leds")
def test_changed_lights_go_to_every_connected_keyboard_and_unchanged_ones_to_none(hid):
    steps = hid(*by_host(BOOT_KEYBOARD), *by_device(COMBO, device=2), "leds=2", "leds=2", "leds=0")
    assert steps[-3].calls == [f"send {INTERRUPT} {DATA_OUTPUT}02", f"send 8 {DATA_OUTPUT}0102"]
    assert steps[-2].calls == []
    assert steps[-1].calls == [f"send {INTERRUPT} {DATA_OUTPUT}00", f"send 8 {DATA_OUTPUT}0100"]


@pytest.mark.parametrize("leds, octet", [(1, "01"), (2, "02"), (4, "04"), (8, "08"), (16, "10"), (0x1F, "1f"),
                                         (0xFF, "1f"), (0xE0, "00")])
@pytest.mark.covers("hid_host_leds")
def test_each_light_has_its_bit_of_the_boot_keyboards_led_report_and_the_padding_stays_zero(hid, leds, octet):
    steps = hid(f"leds={leds}", *by_host(BOOT_KEYBOARD))
    assert steps[-1].calls[-1] == f"send {INTERRUPT} {DATA_OUTPUT}{octet}"


@pytest.mark.covers("hid_host_leds")
def test_a_device_without_lights_is_sent_none(hid):
    steps = hid(*by_host(BOOT_MOUSE), "leds=7")
    assert steps[3].calls == ["notify 1 ready"] and steps[4].calls == []


@pytest.mark.covers("hid_host_leds")
def test_lights_set_while_no_device_is_connected_are_sent_to_none(hid):
    steps = hid(present(1), "leds=1", present(2, block(BOOT_KEYBOARD)), incoming(2, PSM_CONTROL, 7), "leds=2")
    assert steps[1].calls == [] and steps[4].calls == []


@pytest.mark.covers("hid_host_channel_writable", "hid_host_leds")
def test_a_led_report_that_found_no_room_goes_out_when_the_channel_is_writable_with_the_lights_wanted_then(hid):
    steps = hid(*by_host(BOOT_KEYBOARD), "full=2", "leds=1", "leds=3", f"writable={INTERRUPT}",
                f"writable={INTERRUPT}", f"writable={CONTROL}")
    assert steps[5].calls == [f"full {INTERRUPT} {DATA_OUTPUT}01"]
    assert steps[6].calls == [f"full {INTERRUPT} {DATA_OUTPUT}03"]
    assert steps[7].calls == [f"send {INTERRUPT} {DATA_OUTPUT}03"]
    assert steps[8].calls == [] and steps[9].calls == []


@pytest.mark.parametrize("mtu, sent", [(0, False), (1, False), (2, True)])
@pytest.mark.covers("hid_host_leds", "hid_host_channel_opened")
def test_a_led_report_is_not_sent_on_a_channel_whose_mtu_it_exceeds(hid, mtu, sent):
    steps = hid(present(1), services(1, record(BOOT_KEYBOARD)), opened(CONTROL), opened(INTERRUPT, mtu), "leds=1")
    assert steps[3].calls == ["notify 1 ready"] + ([LEDS_OFF] if sent else [])
    assert steps[4].calls == ([f"send {INTERRUPT} {DATA_OUTPUT}01"] if sent else [])


# The time ---------------------------------------------------------------------------------------------------------


@pytest.mark.covers("hid_host_time", "hid_host_wait")
def test_the_wait_is_what_is_left_of_the_nearest_timer_also_when_the_time_wraps(hid):
    steps = hid("tick=0xFFFFFE00", present(1, block(BOOT_MOUSE)), "tick=300", present(2, block(BOOT_KEYBOARD)),
                "tick=600", "tick=100", "tick=900")
    assert steps[1].wait == GRACE_MS
    assert steps[2].wait == 700 and steps[3].wait == 700
    assert steps[4].calls == [] and steps[4].wait == 100         # the time has passed zero
    assert steps[5].calls == [open_call(1, PSM_CONTROL, CONTROL)] and steps[5].wait == 300
    assert steps[6].calls == [open_call(2, PSM_CONTROL, INTERRUPT)] and steps[6].wait == FOREVER


@pytest.mark.covers("hid_host_time")
def test_a_wait_that_overran_acts_once(hid):
    steps = hid(present(1, block(BOOT_MOUSE)), "tick=123456", "tick=123456")
    assert steps[1].calls == [open_call(1, PSM_CONTROL, CONTROL)] and steps[2].calls == []


@pytest.mark.covers("hid_host_device")
def test_the_devices_are_told_in_order_and_no_more_than_there_are(hid):
    steps = hid(present(5), present(6, block(BOOT_MOUSE)), "device=0", "device=1", "device=2", "gone=5", "device=0",
                "device=1")
    assert [steps[index].group("device").get("id") for index in (2, 3, 4)] == ["5", "6", None]
    assert steps[4].group("device") == {"found": "no"}
    assert steps[6].group("device")["id"] == "6" and steps[7].group("device") == {"found": "no"}


@pytest.mark.covers("hid_host_device", "hid_host_init", "hid_host_size")
def test_a_new_host_serves_nobody_times_nothing_and_calls_nothing(hid):
    steps = hid("device=0", "tick=100000", "leds=0", "stop")
    assert steps[0].group("device") == {"found": "no"}
    assert all(step.calls == [] and step.wait == FOREVER and step.devices == 0 for step in steps)


@pytest.mark.covers("hid_host_channel_data", "HidHostOps.key")
def test_two_devices_keep_what_they_hold_apart(hid):
    steps = hid(*by_host(BOOT_KEYBOARD), *by_device(BOOT_KEYBOARD, device=2), report(INTERRUPT, SHIFT_A),
                report(8, SHIFT_A), "gone=1", report(8, bytes(8)))
    assert steps[-4].calls == [f"key 1 {LEFT_SHIFT} down", f"key 1 {KEY_A} down"]
    assert steps[-3].calls == [f"key 2 {LEFT_SHIFT} down", f"key 2 {KEY_A} down"]
    assert steps[-2].calls == RELEASES + ["notify 1 ended"]
    assert inputs(steps[-1:]) == [f"key 2 {KEY_A} up", f"key 2 {LEFT_SHIFT} up"]


# The HID report descriptor of a pair of headphones seen on the CM4 (2026-11-21): a custom sensor on the Sensors
# page (head tracking), with no key, button or pointer.
HEADPHONE_SENSOR = bytes.fromhex(
    "052009e1a10185020a0803150025ff75089517b1030a0203150025ff75089510b10385010a16031500250175019501a1020a40080a41"
    "08b100c00a19031500250175019501a1020a55080a5108b100c00a0e031500253f350a456475069501660110550db1020a440516018026"
    "ff7f37604f46ed47a1b0b91255087510950381020a450516018026ff7f35e0452055007510950381020a4605150025ff35004500550075"
    "0895018102c0")


@pytest.mark.covers("hid_host_services", "HID_HOST_NOTICE_REFUSED")
def test_a_device_whose_descriptor_has_no_keys_buttons_or_pointer_is_refused_and_its_channels_closed(hid):
    steps = hid(present(1), services(1, record(HEADPHONE_SENSOR)), "device=0")
    assert "notify 1 refused" in steps[1].calls
    assert steps[2].group("device")["state"] == "refused"
