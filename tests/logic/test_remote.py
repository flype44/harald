# SPDX-License-Identifier: MPL-2.0
"""The remote control (audio/remote.c and its files): AVCTP 1.4 on the control channel and the part of AVRCP 1.6.3
an A2DP source needs: how the channel comes about and ends, the volume of the device (we are its controller), the
commands and buttons of the device (we are its target), fragmented messages, the service records, and the time.
LogicRemote (tests/logic/remote.c) is the platform. What a packet must look like comes from the specifications:
AVCTP 1.4 (6), AVRCP 1.6.3 (4, 6, 8, 24, 29), remotesupport.py has it."""
import pytest

from remotesupport import (ACCEPTED, BACKWARD, CAPABILITY_COMPANY, CAPABILITY_EVENTS, CHANGED, COMPANY, CONTROL,
                           DELAY_MS, END, EVENT_PLAYBACK_STATUS, EVENT_TRACK_CHANGED, EVENT_VOLUME, EJECT, FIRST,
                           FOREVER, FORWARD, FRAME_MAX, GET_CAPABILITIES, GET_ELEMENT_ATTRIBUTES, GET_PLAY_STATUS,
                           INFORM_DISPLAYABLE_CHARACTER_SET, INTERIM, INVALID_COMMAND, INVALID_PARAMETER, MTU,
                           NOT_IMPLEMENTED, NOTIFY, OPERATIONS, OUTBOX, PANEL, PARAMETER_CONTENT, PASS_THROUGH, PAUSE,
                           PLAY, PLAYING, PRESS_MS, PROFILE, PSM, PSM_BROWSING, RELEASE, REJECTED,
                           REGISTER_NOTIFICATION, RESPONSE_MS, RETRY_MAX_MS, RETRY_MIN_MS, SEND_MAX, SET_ABSOLUTE_VOLUME,
                           SINGLE, STABLE, START, STATUS, STOP, STOPPED, SUBUNIT_INFO, UNIT, UNIT_INFO, VENDOR_DEPENDENT,
                           VENDOR_UNIQUE, VOLUME_DOWN, VOLUME_UP, answer, attributes, avc, avctp, calls, command,
                           connect, data_step, fragments, frame, open_call, packet, pass_through, pdu, sent, set_answer,
                           vendor, volume_answer)

pytestmark = pytest.mark.logic

CHANNEL = FIRST                 # the control channel of device 1 when the remote opened it, and when it was the first
NEXT = FIRST + 1
LABEL = 1                       # the transaction label of the first command of ours on a channel
REGISTER = vendor(NOTIFY, REGISTER_NOTIFICATION, bytes([EVENT_VOLUME, 0, 0, 0, 0]))
READY = ["notify 1 ready"]


def to_device(label: int, data: bytes, channel: int = CHANNEL) -> str:
    """What the remote is expected to send on @channel: a response with @label, as a send call."""
    return f"send {channel} {avctp(label, True, data).hex()}"


def ours(label: int, data: bytes, channel: int = CHANNEL) -> str:
    """What the remote is expected to send on @channel: a command of its own, as a send call."""
    return f"send {channel} {avctp(label, False, data).hex()}"


def echo(code: int, data: bytes) -> bytes:
    """A refused command's frame as it is answered: its own octets under another code, as far as one packet
    carries them (AV/C returns a refused command's operands)."""
    return bytes([code]) + data[1:SEND_MAX - 3]


def refusal(pdu_id: int, code: int, address: int = PANEL) -> bytes:
    """A REJECTED response of a PDU with its error code (AVRCP 6.15.1, Table 6.48)."""
    return vendor(REJECTED, pdu_id, bytes([code]), address=address)


def up(volume: int = 64) -> list[str]:
    """The steps to an open channel and an absolute volume of @volume: the registration is answered INTERIM."""
    return [*connect(), volume_answer(LABEL, INTERIM, volume)]


# The channel comes about ---------------------------------------------------------------------------------------------


@pytest.mark.covers("remote_size", "remote_init", "remote_audio_up", "RemoteOps.open", "remote_channel_opened",
                    "REMOTE_NOTICE_READY", "RemoteOps.notify")
def test_when_we_made_the_audio_connection_the_control_channel_is_opened_at_once_and_is_ready_when_it_opens(remote):
    steps = remote(*connect(), "device=0")
    assert steps[0].calls == [open_call(1, CHANNEL)] and steps[0].result == "accepted"
    assert steps[0].wait == FOREVER and steps[0].devices == 1
    assert steps[1].calls == [*READY, ours(LABEL, REGISTER)]
    assert steps[2].group("device") == {"found": "yes", "id": "1", "channel": str(CHANNEL), "mtu": str(MTU),
                                        "state": "open", "volume": "trying", "level": "0", "held": "0"}


@pytest.mark.covers("remote_audio_up", "remote_time", "remote_wait", "RemoteOps.open")
def test_when_the_device_made_the_audio_connection_it_is_given_two_seconds_to_open_the_channel_first(remote):
    steps = remote("audio_up=1", f"tick={DELAY_MS - 1}", "tick=1", "device=0")
    assert steps[0].calls == [] and steps[0].wait == DELAY_MS
    assert steps[1].calls == [] and steps[1].wait == 1
    assert steps[2].calls == [open_call(1, CHANNEL)] and steps[2].wait == FOREVER
    assert steps[3].group("device")["state"] == "opening"


@pytest.mark.covers("remote_channel_incoming", "REMOTE_NOTICE_READY")
def test_a_channel_the_device_opens_while_it_is_waited_for_is_taken_and_nothing_is_opened(remote):
    steps = remote("audio_up=1", "incoming=1,23,7,672", f"tick={DELAY_MS}", "device=0")
    assert steps[1].calls == [*READY, ours(LABEL, REGISTER, 7)] and steps[1].wait == RESPONSE_MS
    assert steps[2].calls == []
    assert steps[3].group("device")["channel"] == "7"


@pytest.mark.covers("remote_channel_incoming", "remote_audio_up")
def test_a_device_that_opens_a_channel_before_the_audio_connection_is_known_is_served(remote):
    steps = remote("incoming=3,23,9,672", "audio_up=3,1", "device=0")
    assert steps[0].calls == ["notify 3 ready", ours(LABEL, REGISTER, 9)]
    assert steps[1].calls == [] and steps[1].devices == 1
    assert steps[2].group("device")["state"] == "open"


@pytest.mark.covers("remote_channel_incoming", "RemoteOps.close")
@pytest.mark.parametrize("psm", [PSM_BROWSING, 0x0019, 0x0011, 1], ids=["browsing", "avdtp", "hid", "sdp"])
def test_a_channel_of_another_psm_is_closed_and_no_device_is_made_of_it(remote, psm):
    steps = remote(f"incoming=1,{psm},7,672")
    assert steps[0].calls == ["close 7"] and steps[0].devices == 0


@pytest.mark.covers("remote_channel_incoming", "RemoteOps.close")
def test_a_second_channel_of_a_device_is_closed_alone_whoever_opened_the_first(remote):
    steps = remote(*connect(), "incoming=1,23,7,672", "device=0")
    assert steps[2].calls == ["close 7"]
    assert steps[3].group("device")["channel"] == str(CHANNEL) and steps[3].group("device")["state"] == "open"
    steps = remote("incoming=1,23,7,672", "incoming=1,23,8,672", "device=0")
    assert steps[1].calls == ["close 8"] and steps[2].group("device")["channel"] == "7"


@pytest.mark.covers("remote_channel_incoming", "RemoteOps.close", "remote_time", "remote_wait", "RemoteOps.open")
def test_when_both_sides_open_the_channel_both_are_closed_and_the_side_that_is_not_the_central_waits_a_random_time(remote):
    steps = remote("audio_up=1,1,0", "incoming=1,23,7,672", "device=0")
    assert steps[1].calls == [f"close {CHANNEL}", "close 7"]
    assert steps[2].group("device")["state"] == "waiting" and steps[1].devices == 1
    wait = steps[1].wait
    assert RETRY_MIN_MS <= wait <= RETRY_MAX_MS
    again = remote("audio_up=1,1,0", "incoming=1,23,7,672", f"tick={wait - 1}", "tick=1")
    assert again[1].wait == wait and again[2].calls == [] and again[3].calls == [open_call(1, NEXT)]


@pytest.mark.covers("remote_channel_incoming", "remote_init")
def test_the_time_a_collision_waits_depends_on_the_seed_and_stays_within_the_limits(remote):
    waits = {seed: remote(f"init={seed}", "audio_up=1,1", "incoming=1,23,7,672")[2].wait for seed in range(1, 9)}
    assert all(RETRY_MIN_MS <= wait <= RETRY_MAX_MS for wait in waits.values())
    assert len(set(waits.values())) > 1


@pytest.mark.covers("remote_channel_incoming", "RemoteOps.open")
def test_the_central_opens_again_at_once_when_both_sides_opened_the_channel(remote):
    steps = remote("audio_up=1,1,1", "incoming=1,23,7,672")
    assert steps[1].calls == [f"close {CHANNEL}", "close 7", open_call(1, NEXT)] and steps[1].wait == FOREVER


@pytest.mark.covers("remote_channel_incoming", "remote_channel_closed")
def test_a_channel_of_ours_that_was_closed_in_a_collision_is_forgotten_when_the_platform_reports_it(remote):
    steps = remote("audio_up=1,1,0", "incoming=1,23,7,672", f"opened={CHANNEL},672", f"closed={CHANNEL}", "device=0")
    assert steps[2].calls == [] and steps[3].calls == []
    assert steps[4].group("device")["state"] == "waiting"


@pytest.mark.covers("remote_audio_up", "RemoteOps.open", "REMOTE_NOTICE_FAILED", "RemoteOps.notify")
def test_a_channel_that_cannot_be_opened_is_told_to_the_platform_and_not_tried_again(remote):
    steps = remote("no_open=1", "audio_up=1,1", "tick=60000", "device=0")
    assert steps[1].calls == [f"open 1 {PSM} 2 0", "notify 1 failed"]
    assert steps[2].calls == [] and steps[3].group("device")["state"] == "waiting"


@pytest.mark.covers("remote_channel_closed", "REMOTE_NOTICE_FAILED")
def test_a_channel_we_opened_that_closes_before_it_is_open_is_failed_and_nothing_else_is_told(remote):
    steps = remote("audio_up=1,1", f"closed={CHANNEL}", "device=0", "audio_up=1,1")
    assert steps[1].calls == ["notify 1 failed"] and steps[2].group("device")["state"] == "waiting"
    assert steps[3].calls == [open_call(1, NEXT)]


@pytest.mark.covers("remote_audio_up", "remote_channel_incoming")
def test_four_devices_are_served_at_once_and_a_fifth_is_refused(remote):
    steps = remote(*[f"audio_up={device},1" for device in (1, 2, 3, 4)], "audio_up=5,1", "incoming=6,23,50,672",
                   "audio_up=2,1", "device=3", "device=4")
    assert [step.calls for step in steps[:4]] == [[open_call(device, FIRST + device - 1)] for device in (1, 2, 3, 4)]
    assert steps[4].calls == [] and steps[4].result == "refused" and steps[4].devices == 4
    assert steps[5].calls == ["close 50"] and steps[5].devices == 4
    assert steps[6].result == "accepted" and steps[6].calls == []
    assert steps[7].group("device")["found"] == "yes" and steps[8].group("device")["found"] == "no"


@pytest.mark.covers("remote_channel_data", "remote_channel_opened", "RemoteOps.send")
def test_four_devices_each_have_a_channel_of_their_own_and_each_is_answered_on_it(remote):
    script = []
    for device in (1, 2, 3, 4):
        script += [f"audio_up={device},1", f"opened={FIRST + device - 1},{MTU}"]
    unit_info = command(4, frame(STATUS, UNIT, UNIT_INFO, bytes([0xFF] * 5)))
    script += [unit_info.replace(str(CHANNEL), str(FIRST + device)) for device in (3, 1)]
    steps = remote(*script)
    answered = [(channel, avctp(4, True, bytes([STABLE, UNIT, UNIT_INFO, 7, 0x48, 255, 255, 255])))
                for channel in (FIRST + 3, FIRST + 1)]
    assert [step.sent for step in steps[-2:]] == [[answered[0]], [answered[1]]]


@pytest.mark.covers("remote_release", "RemoteOps.close", "REMOTE_NOTICE_ENDED")
def test_when_the_audio_connection_ends_the_channel_is_closed_and_the_device_is_forgotten(remote):
    steps = remote(*up(), "release=1", "device=0", "release=1")
    assert steps[3].calls == [f"close {CHANNEL}", "notify 1 ended"] and steps[3].devices == 0
    assert steps[4].group("device")["found"] == "no" and steps[5].calls == []


@pytest.mark.covers("remote_gone", "REMOTE_NOTICE_ENDED")
def test_a_device_that_is_gone_is_forgotten_without_closing_a_channel_that_went_with_the_connection(remote):
    steps = remote(*up(), "gone=1", f"closed={CHANNEL}", "gone=1")
    assert steps[3].calls == ["notify 1 ended"] and steps[3].devices == 0
    assert steps[4].calls == [] and steps[5].calls == []


@pytest.mark.covers("remote_stop", "RemoteOps.close")
def test_stopping_closes_every_channel_the_remote_has_and_forgets_every_device(remote):
    steps = remote(*connect(1), "audio_up=2,1", "incoming=3,23,9,672", "audio_up=4", "stop", "audio_up=1,1")
    assert sorted(steps[-2].calls) == sorted([f"close {CHANNEL}", f"close {NEXT}", "close 9", "notify 1 ended",
                                              "notify 3 ended"])
    assert steps[-2].devices == 0 and steps[-2].wait == FOREVER
    assert steps[-1].calls == [open_call(1, FIRST + 2)]


# The device's volume -----------------------------------------------------------------------------------------------


@pytest.mark.covers("remote_channel_opened", "RemoteOps.send")
def test_the_registration_for_the_volume_event_is_sent_as_soon_as_the_channel_is_open_and_is_waited_for_three_seconds(remote):
    steps = remote(*connect())
    assert steps[1].packets == [avctp(LABEL, False, REGISTER)] and steps[1].wait == RESPONSE_MS
    parsed = packet(steps[1].packets[0])
    assert (parsed.kind, parsed.response, parsed.ipid, parsed.pid) == (SINGLE, False, False, PROFILE)


@pytest.mark.covers("remote_channel_data", "RemoteOps.absolute", "RemoteOps.volume")
def test_an_interim_answer_to_the_registration_tells_the_platform_there_is_an_absolute_volume_and_what_it_is(remote):
    steps = remote(*up(64), "device=0")
    assert steps[2].calls == ["absolute 1 yes", "volume 1 64"] and steps[2].wait == FOREVER
    assert steps[3].group("device")["volume"] == "active" and steps[3].group("device")["level"] == "64"


@pytest.mark.covers("remote_channel_data", "RemoteOps.volume")
@pytest.mark.parametrize("octet,level", [(0x80 | 64, 64), (0x7F, 127), (0, 0), (0xFF, 127)],
                         ids=["bit 7 set", "full", "silent", "all set"])
def test_the_top_bit_of_a_volume_the_device_gives_is_reserved_and_ignored(remote, octet, level):
    steps = remote(*connect(), volume_answer(LABEL, INTERIM, octet))
    assert steps[2].calls == ["absolute 1 yes", f"volume 1 {level}"]


@pytest.mark.covers("remote_channel_data", "RemoteOps.volume", "RemoteOps.send")
def test_when_the_volume_changes_on_the_device_the_platform_is_told_and_the_remote_registers_again(remote):
    steps = remote(*up(64), volume_answer(LABEL, CHANGED, 30), volume_answer(2, INTERIM, 30),
                   volume_answer(2, CHANGED, 30), "device=0")
    assert steps[3].calls == ["volume 1 30", ours(2, REGISTER)] and steps[3].wait == RESPONSE_MS
    assert steps[4].calls == [] and steps[4].wait == FOREVER
    assert steps[5].calls == [ours(3, REGISTER)] and steps[6].group("device")["level"] == "30"


@pytest.mark.covers("remote_channel_data", "RemoteOps.volume")
def test_the_interim_answer_of_a_new_registration_tells_the_platform_only_a_volume_that_differs(remote):
    steps = remote(*up(64), volume_answer(LABEL, CHANGED, 30), volume_answer(2, INTERIM, 31))
    assert steps[4].calls == ["volume 1 31"]


@pytest.mark.covers("remote_set_volume", "RemoteOps.send")
def test_a_volume_that_is_set_goes_to_the_device_as_set_absolute_volume_in_a_control_command(remote):
    steps = remote(*up(64), "set_volume=1,50", set_answer(2, ACCEPTED, 50), "device=0")
    set_frame = vendor(CONTROL, SET_ABSOLUTE_VOLUME, bytes([50]))
    assert set_frame == bytes([0, PANEL, 0, 0x00, 0x19, 0x58, 0x50, 0, 0, 1, 50])
    assert steps[3].calls == [ours(2, set_frame)] and steps[3].result == "accepted" and steps[3].wait == RESPONSE_MS
    assert steps[4].calls == [] and steps[4].wait == FOREVER
    assert steps[5].group("device")["level"] == "50"


@pytest.mark.covers("remote_set_volume", "RemoteOps.volume")
def test_the_platform_is_told_when_the_device_set_another_volume_than_the_one_asked_for(remote):
    steps = remote(*up(64), "set_volume=1,50", set_answer(2, ACCEPTED, 48), "set_volume=1,48", "set_volume=1,50")
    assert steps[4].calls == ["volume 1 48"]
    assert steps[5].calls == [] and steps[5].result == "accepted"
    assert steps[6].calls == [ours(3, vendor(CONTROL, SET_ABSOLUTE_VOLUME, bytes([50])))]


@pytest.mark.covers("remote_set_volume")
def test_a_volume_above_the_largest_is_taken_as_the_largest_and_the_one_known_is_not_sent_again(remote):
    steps = remote(*up(64), "set_volume=1,64", "set_volume=1,200", set_answer(2, ACCEPTED, 127), "set_volume=1,127")
    assert steps[3].calls == [] and steps[3].result == "accepted"
    assert steps[4].calls == [ours(2, vendor(CONTROL, SET_ABSOLUTE_VOLUME, bytes([127])))]
    assert steps[6].calls == [] and steps[6].result == "accepted"


@pytest.mark.covers("remote_set_volume")
def test_a_volume_cannot_be_set_before_the_device_has_answered_the_registration_or_without_a_channel(remote):
    steps = remote("set_volume=1,50", "audio_up=1", "set_volume=1,50", *connect(2, 7), "set_volume=2,50",
                   "set_volume=9,50")
    assert [steps[index].result for index in (0, 2, 5, 6)] == ["refused"] * 4
    assert all(step.calls == [] for step in (steps[0], steps[2], steps[5], steps[6]))


@pytest.mark.covers("remote_set_volume", "remote_channel_data", "RemoteOps.send")
def test_a_volume_set_while_another_is_under_way_waits_and_the_latest_is_sent_when_it_is_answered(remote):
    steps = remote(*up(64), "set_volume=1,50", "set_volume=1,60", "set_volume=1,70", set_answer(2, ACCEPTED, 50))
    assert steps[4].calls == [] and steps[5].calls == [] and steps[4].result == "accepted"
    assert steps[6].calls == [ours(3, vendor(CONTROL, SET_ABSOLUTE_VOLUME, bytes([70])))]


@pytest.mark.covers("remote_set_volume", "remote_channel_data")
def test_a_volume_that_waited_and_is_the_one_the_device_now_has_is_not_sent(remote):
    steps = remote(*up(64), "set_volume=1,50", "set_volume=1,60", "set_volume=1,50", set_answer(2, ACCEPTED, 50))
    assert steps[6].calls == [] and steps[6].wait == FOREVER


@pytest.mark.covers("remote_channel_data", "RemoteOps.send")
def test_labels_of_our_commands_go_in_turn_and_never_take_the_one_the_registration_holds(remote):
    script, label, labels = [], 1, []
    for number in range(17):
        label = label + 1 if label < 15 else 0
        if label == LABEL:
            label += 1
        labels.append(label)
        script += [f"set_volume=1,{number % 2 * 2 + 10}", set_answer(label, ACCEPTED, number % 2 * 2 + 10)]
    steps = remote(*up(64), *script)
    sets = [packet(octets).label for step in steps[3:] for octets in step.packets]
    assert sets == [2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 0, 2, 3]
    assert LABEL not in sets


@pytest.mark.covers("remote_channel_data", "RemoteOps.absolute")
@pytest.mark.parametrize("code", [NOT_IMPLEMENTED, REJECTED], ids=["not implemented", "rejected"])
def test_a_device_that_refuses_the_registration_has_no_absolute_volume_and_nothing_more_is_sent(remote, code):
    answered = vendor(code, REGISTER_NOTIFICATION, bytes([0]) if code == REJECTED else bytes([EVENT_VOLUME, 0, 0, 0, 0]))
    steps = remote(*connect(), answer(LABEL, answered), "set_volume=1,50", "device=0")
    assert steps[2].calls == ["absolute 1 no"] and steps[2].wait == FOREVER
    assert steps[3].calls == [] and steps[3].result == "refused"
    assert steps[4].group("device")["volume"] == "unsupported"


@pytest.mark.covers("remote_time", "remote_wait", "RemoteOps.absolute")
def test_a_device_that_does_not_answer_the_registration_in_three_seconds_has_no_absolute_volume(remote):
    steps = remote(*connect(), f"tick={RESPONSE_MS - 1}", "tick=1", "tick=60000", volume_answer(LABEL, INTERIM, 64))
    assert steps[1].wait == RESPONSE_MS and steps[2].calls == [] and steps[2].wait == 1
    assert steps[3].calls == ["absolute 1 no"] and steps[3].wait == FOREVER
    assert steps[4].calls == [] and steps[5].calls == []


@pytest.mark.covers("remote_channel_data", "RemoteOps.absolute")
@pytest.mark.parametrize("what,reply", [
    ("another pdu", vendor(INTERIM, GET_PLAY_STATUS, bytes([EVENT_VOLUME, 64]))),
    ("another event", vendor(INTERIM, REGISTER_NOTIFICATION, bytes([EVENT_PLAYBACK_STATUS, 1]))),
    ("no volume", vendor(INTERIM, REGISTER_NOTIFICATION, bytes([EVENT_VOLUME]))),
    ("stable", vendor(STABLE, REGISTER_NOTIFICATION, bytes([EVENT_VOLUME, 64]))),
    ("accepted", vendor(ACCEPTED, REGISTER_NOTIFICATION, bytes([EVENT_VOLUME, 64]))),
    ("another company", vendor(INTERIM, REGISTER_NOTIFICATION, bytes([EVENT_VOLUME, 64]), company=0x001959)),
    ("not vendor dependent", frame(INTERIM, PANEL, PASS_THROUGH, bytes([PLAY, 0]))),
    ("length beyond the frame", vendor(INTERIM, REGISTER_NOTIFICATION, bytes([EVENT_VOLUME, 64]), length=9)),
    ("three octets", bytes([INTERIM, PANEL, VENDOR_DEPENDENT])),
    ("nothing", b""),
])
def test_an_answer_to_the_registration_that_is_not_one_ends_the_attempt(remote, what, reply):
    steps = remote(*connect(), answer(LABEL, reply), "set_volume=1,50")
    assert steps[2].calls == ["absolute 1 no"] and steps[3].result == "refused"


@pytest.mark.covers("remote_channel_data", "RemoteOps.absolute")
def test_an_answer_that_says_the_profile_id_is_not_registered_ends_the_attempt_for_the_registration_and_for_a_set(remote):
    steps = remote(*connect(), data_step(avctp(LABEL, True, b"", ipid=True)))
    assert steps[2].calls == ["absolute 1 no"]
    steps = remote(*up(), "set_volume=1,50", data_step(avctp(2, True, b"", ipid=True)), "set_volume=1,51")
    assert steps[4].calls == ["absolute 1 no"] and steps[5].result == "refused"


@pytest.mark.covers("remote_channel_data", "RemoteOps.absolute")
def test_answers_to_no_command_of_ours_and_answers_after_the_attempt_ended_are_ignored(remote):
    steps = remote(*connect(), volume_answer(9, INTERIM, 40), set_answer(2, ACCEPTED, 40),
                   answer(LABEL, vendor(REJECTED, REGISTER_NOTIFICATION, bytes([0]))),
                   volume_answer(LABEL, INTERIM, 64), volume_answer(2, CHANGED, 64), set_answer(2, ACCEPTED, 2))
    assert steps[2].calls == [] and steps[3].calls == [] and steps[4].calls == ["absolute 1 no"]
    assert all(step.calls == [] for step in steps[5:])


@pytest.mark.covers("remote_channel_data", "RemoteOps.absolute")
@pytest.mark.parametrize("code", [REJECTED, NOT_IMPLEMENTED, STABLE, CHANGED], ids=["rejected", "not implemented",
                                                                                  "stable", "changed"])
def test_a_device_that_does_not_accept_a_set_has_no_absolute_volume_after_all(remote, code):
    steps = remote(*up(), "set_volume=1,50", set_answer(2, code, 50), "set_volume=1,60", "device=0")
    assert steps[4].calls == ["absolute 1 no"] and steps[4].wait == FOREVER
    assert steps[5].calls == [] and steps[5].result == "refused"
    assert steps[6].group("device")["volume"] == "unsupported"


@pytest.mark.covers("remote_channel_data", "RemoteOps.absolute")
def test_a_set_that_is_accepted_without_a_volume_ends_the_attempt(remote):
    steps = remote(*up(), "set_volume=1,50", answer(2, vendor(ACCEPTED, SET_ABSOLUTE_VOLUME, b"")))
    assert steps[4].calls == ["absolute 1 no"]


@pytest.mark.covers("remote_time", "remote_wait", "RemoteOps.absolute")
def test_a_set_that_is_not_answered_in_three_seconds_ends_the_attempt_and_an_interim_answer_waits_three_more(remote):
    steps = remote(*up(), "set_volume=1,50", f"tick={RESPONSE_MS - 1}", "tick=1")
    assert steps[4].calls == [] and steps[5].calls == ["absolute 1 no"] and steps[5].wait == FOREVER
    steps = remote(*up(), "set_volume=1,50", "tick=2500", set_answer(2, INTERIM, 50), f"tick={RESPONSE_MS - 1}",
                   "tick=1", set_answer(2, ACCEPTED, 50))
    assert steps[5].wait == RESPONSE_MS and steps[5].calls == [] and steps[6].calls == []
    assert steps[7].calls == ["absolute 1 no"] and steps[8].calls == []


@pytest.mark.covers("remote_channel_data", "RemoteOps.absolute", "RemoteOps.volume")
def test_a_device_that_gives_its_volume_in_a_changed_answer_before_any_interim_is_taken_as_having_an_absolute_volume(remote):
    steps = remote(*connect(), volume_answer(LABEL, CHANGED, 20))
    assert steps[2].calls == ["absolute 1 yes", "volume 1 20", ours(2, REGISTER)]


# Buttons ---------------------------------------------------------------------------------------------------------


@pytest.mark.covers("remote_channel_data", "RemoteOps.button", "RemoteOps.send")
@pytest.mark.parametrize("name,operation", sorted(OPERATIONS.items()), ids=sorted(OPERATIONS))
def test_a_press_and_a_release_of_each_operation_are_accepted_octet_by_octet_and_reported(remote, name, operation):
    steps = remote(*up(), command(5, pass_through(operation)), command(6, pass_through(operation, release=True)))
    assert pass_through(operation) == bytes([0x00, 0x48, 0x7C, operation, 0x00])
    assert steps[3].calls == [to_device(5, bytes([ACCEPTED, 0x48, 0x7C, operation, 0x00])),
                              f"button 1 {operation} down"]
    assert steps[4].calls == [to_device(6, bytes([ACCEPTED, 0x48, 0x7C, operation | 0x80, 0x00])),
                              f"button 1 {operation} up"]


@pytest.mark.covers("remote_channel_data", "RemoteOps.button", "remote_time")
def test_a_repeated_press_tells_nothing_and_a_press_that_is_not_released_is_released_after_two_seconds(remote):
    steps = remote(*up(), command(5, pass_through(PLAY)), "tick=1500", command(6, pass_through(PLAY)),
                   f"tick={PRESS_MS - 1}", "tick=1", "device=0")
    assert steps[3].wait == PRESS_MS and steps[3].calls[1:] == [f"button 1 {PLAY} down"]
    assert steps[5].calls == [to_device(6, bytes([ACCEPTED, 0x48, 0x7C, PLAY, 0]))] and steps[5].wait == PRESS_MS
    assert steps[6].calls == [] and steps[7].calls == [f"button 1 {PLAY} up"] and steps[7].wait == FOREVER
    assert steps[8].group("device")["held"] == "0"


@pytest.mark.covers("remote_channel_data", "RemoteOps.button", "remote_device")
def test_a_press_of_another_operation_releases_the_one_held_and_a_release_of_one_not_held_tells_nothing(remote):
    steps = remote(*up(), command(5, pass_through(PLAY)), "device=0", command(6, pass_through(PAUSE)),
                   command(7, pass_through(PLAY, release=True)), command(8, pass_through(PAUSE, release=True)),
                   command(9, pass_through(PAUSE, release=True)))
    assert steps[4].group("device")["held"] == str(PLAY)
    assert steps[5].calls[1:] == [f"button 1 {PLAY} up", f"button 1 {PAUSE} down"]
    assert len(steps[6].calls) == 1 and steps[7].calls[1:] == [f"button 1 {PAUSE} up"] and len(steps[8].calls) == 1


@pytest.mark.covers("remote_channel_data", "RemoteOps.button")
@pytest.mark.parametrize("operation", [EJECT, VENDOR_UNIQUE, 0x00, 0x20, 0x47, 0x7F], ids=["eject", "vendor unique",
                                                                                        "select", "0x20", "record",
                                                                                        "0x7f"])
def test_an_operation_that_is_not_one_of_ours_is_not_implemented_and_not_reported(remote, operation):
    sent_frame = pass_through(operation)
    steps = remote(*up(), command(5, sent_frame), command(6, pass_through(operation, release=True)))
    assert steps[3].calls == [to_device(5, echo(NOT_IMPLEMENTED, sent_frame))]
    assert steps[4].calls == [to_device(6, echo(NOT_IMPLEMENTED, pass_through(operation, release=True)))]


@pytest.mark.covers("remote_channel_data", "RemoteOps.button")
@pytest.mark.parametrize("what,sent_frame,code", [
    ("status", pass_through(PLAY, code=STATUS), REJECTED),
    ("notify", pass_through(PLAY, code=NOTIFY), REJECTED),
    ("with data", pass_through(PLAY, data=b"\x01\x02"), REJECTED),
    ("data length too long", pass_through(PLAY, length=3), REJECTED),
    ("data length too short", pass_through(PLAY, data=b"\x01", length=0), REJECTED),
    ("unit address", pass_through(PLAY, address=UNIT), NOT_IMPLEMENTED),
    ("another subunit", pass_through(PLAY, address=0x20), NOT_IMPLEMENTED),
    ("no data length", frame(CONTROL, PANEL, PASS_THROUGH, bytes([PLAY])), REJECTED),
    ("no operation", frame(CONTROL, PANEL, PASS_THROUGH), REJECTED),
])
def test_a_pass_through_that_is_not_what_the_panel_takes_is_refused_with_its_own_operands_and_not_reported(
        remote, what, sent_frame, code):
    steps = remote(*up(), command(5, sent_frame))
    assert steps[3].calls == [to_device(5, echo(code, sent_frame))]


@pytest.mark.covers("remote_channel_closed", "RemoteOps.button", "REMOTE_NOTICE_ENDED")
def test_a_button_held_when_the_channel_closes_is_released_before_the_platform_is_told_it_ended(remote):
    steps = remote(*up(), command(5, pass_through(VOLUME_UP)), f"closed={CHANNEL}", "tick=5000")
    assert steps[4].calls == [f"button 1 {VOLUME_UP} up", "notify 1 ended"] and steps[4].wait == FOREVER
    assert steps[5].calls == []


# What the device asks of a target -----------------------------------------------------------------------------------


@pytest.mark.covers("remote_channel_data", "RemoteOps.send")
def test_unit_info_is_answered_stable_with_the_panel_unit_type_and_no_company_id(remote):
    asked = frame(STATUS, UNIT, UNIT_INFO, bytes([0xFF] * 5))
    assert asked == bytes.fromhex("01ff30ffffffffff")
    steps = remote(*up(), command(3, asked))
    assert steps[3].calls == [to_device(3, bytes.fromhex("0cff3007 48ffffff".replace(" ", "")))]


@pytest.mark.covers("remote_channel_data", "RemoteOps.send")
def test_subunit_info_of_page_zero_is_answered_stable_with_the_panel_subunit_and_maximum_id_zero(remote):
    asked = frame(STATUS, UNIT, SUBUNIT_INFO, bytes([0x07, 0xFF, 0xFF, 0xFF, 0xFF]))
    assert asked == bytes.fromhex("01ff3107ffffffff")
    steps = remote(*up(), command(11, asked))
    assert steps[3].calls == [to_device(11, bytes.fromhex("0cff310748ffffff"))]


@pytest.mark.covers("remote_channel_data", "RemoteOps.send")
@pytest.mark.parametrize("what,asked,code", [
    ("unit info control", frame(CONTROL, UNIT, UNIT_INFO, bytes([0xFF] * 5)), REJECTED),
    ("unit info notify", frame(NOTIFY, UNIT, UNIT_INFO, bytes([0xFF] * 5)), REJECTED),
    ("unit info at the panel", frame(STATUS, PANEL, UNIT_INFO, bytes([0xFF] * 5)), NOT_IMPLEMENTED),
    ("subunit info control", frame(CONTROL, UNIT, SUBUNIT_INFO, bytes([7, 255, 255, 255, 255])), REJECTED),
    ("subunit info page 1", frame(STATUS, UNIT, SUBUNIT_INFO, bytes([0x17, 255, 255, 255, 255])), REJECTED),
    ("subunit info page 7", frame(STATUS, UNIT, SUBUNIT_INFO, bytes([0x77, 255, 255, 255, 255])), REJECTED),
    ("subunit info without a page", frame(STATUS, UNIT, SUBUNIT_INFO), REJECTED),
    ("subunit info at the panel", frame(STATUS, PANEL, SUBUNIT_INFO, bytes([7, 255, 255, 255, 255])), NOT_IMPLEMENTED),
    ("an opcode nobody handles", frame(STATUS, PANEL, 0xC8, bytes([1, 2, 3])), NOT_IMPLEMENTED),
    ("another company", vendor(STATUS, GET_CAPABILITIES, bytes([2]), company=0x000019), NOT_IMPLEMENTED),
    ("vendor dependent at another subunit", vendor(STATUS, GET_CAPABILITIES, bytes([2]), address=0x20),
     NOT_IMPLEMENTED),
    ("vendor dependent without a company", frame(STATUS, PANEL, VENDOR_DEPENDENT, bytes([0, 0x19])), REJECTED),
    ("vendor dependent without a pdu", frame(STATUS, PANEL, VENDOR_DEPENDENT, bytes([0, 0x19, 0x58])), REJECTED),
    ("vendor dependent without a length", frame(STATUS, PANEL, VENDOR_DEPENDENT, bytes([0, 0x19, 0x58, 0x10, 0, 0])),
     REJECTED),
])
def test_a_command_that_is_not_understood_is_refused_with_its_own_operands(remote, what, asked, code):
    steps = remote(*up(), command(5, asked))
    assert steps[3].calls == [to_device(5, echo(code, asked))]


@pytest.mark.covers("remote_channel_data", "RemoteOps.send")
def test_a_refused_command_is_echoed_only_as_far_as_one_packet_carries(remote):
    long_command = frame(STATUS, PANEL, 0xC8, bytes(range(100)))
    steps = remote(*up(), command(5, long_command))
    assert steps[3].packets == [avctp(5, True, bytes([NOT_IMPLEMENTED]) + long_command[1:SEND_MAX - 3])]
    assert len(steps[3].packets[0]) == SEND_MAX


@pytest.mark.covers("remote_channel_data", "RemoteOps.send")
def test_get_capabilities_for_company_ids_lists_the_bluetooth_sig_alone(remote):
    asked = vendor(STATUS, GET_CAPABILITIES, bytes([CAPABILITY_COMPANY]))
    assert asked.hex() == "014800" + "001958" + "10000001" + "02"
    steps = remote(*up(), command(2, asked))
    assert steps[3].calls == [to_device(2, vendor(STABLE, GET_CAPABILITIES, bytes.fromhex("0201001958")))]
    assert steps[3].packets[0][3:].hex() == "0c4800" + "001958" + "10000005" + "0201001958"


@pytest.mark.covers("remote_channel_data", "RemoteOps.send")
def test_get_capabilities_for_events_lists_playback_status_and_track_changed(remote):
    steps = remote(*up(), command(2, vendor(STATUS, GET_CAPABILITIES, bytes([CAPABILITY_EVENTS]))))
    assert steps[3].calls == [to_device(2, vendor(STABLE, GET_CAPABILITIES, bytes([CAPABILITY_EVENTS, 2, 1, 2])))]
    body = steps[3].packets[0][3:]
    assert body.hex() == "0c4800001958" + "10000004" + "03020102"


@pytest.mark.covers("remote_channel_data", "RemoteOps.send")
@pytest.mark.parametrize("what,asked,error", [
    ("capability 0", vendor(STATUS, GET_CAPABILITIES, bytes([0])), INVALID_PARAMETER),
    ("capability 1", vendor(STATUS, GET_CAPABILITIES, bytes([1])), INVALID_PARAMETER),
    ("capability 4", vendor(STATUS, GET_CAPABILITIES, bytes([4])), INVALID_PARAMETER),
    ("no capability", vendor(STATUS, GET_CAPABILITIES, b""), PARAMETER_CONTENT),
    ("two octets", vendor(STATUS, GET_CAPABILITIES, bytes([2, 2])), PARAMETER_CONTENT),
    ("length beyond the frame", vendor(STATUS, GET_CAPABILITIES, bytes([2]), length=2), PARAMETER_CONTENT),
    ("length short of the frame", vendor(STATUS, GET_CAPABILITIES, bytes([2, 2]), length=1), PARAMETER_CONTENT),
    ("control", vendor(CONTROL, GET_CAPABILITIES, bytes([2])), INVALID_COMMAND),
    ("notify", vendor(NOTIFY, GET_CAPABILITIES, bytes([2])), INVALID_COMMAND),
    ("fragmented", vendor(STATUS, GET_CAPABILITIES, bytes([2]), packet_type=1), INVALID_COMMAND),
    ("at the unit", vendor(STATUS, GET_CAPABILITIES, bytes([5]), address=UNIT), INVALID_PARAMETER),
])
def test_a_get_capabilities_that_is_wrong_is_rejected_with_the_error_code_of_the_specification(remote, what, asked,
                                                                                               error):
    steps = remote(*up(), command(4, asked))
    address = avc(asked).address
    assert steps[3].calls == [to_device(4, refusal(GET_CAPABILITIES, error, address))]


@pytest.mark.covers("remote_channel_data", "remote_playback", "RemoteOps.send")
def test_get_play_status_has_no_length_and_no_position_and_the_status_the_player_gave(remote):
    asked = vendor(STATUS, GET_PLAY_STATUS, b"")
    unknown = bytes([0xFF] * 8)
    steps = remote(*up(), command(4, asked), "playback=1", command(5, asked), "playback=2", command(6, asked))
    assert steps[3].calls == [to_device(4, vendor(STABLE, GET_PLAY_STATUS, unknown + bytes([STOPPED])))]
    assert steps[5].calls == [to_device(5, vendor(STABLE, GET_PLAY_STATUS, unknown + bytes([PLAYING])))]
    assert steps[7].calls == [to_device(6, vendor(STABLE, GET_PLAY_STATUS, unknown + bytes([2])))]


@pytest.mark.covers("remote_channel_data")
def test_get_play_status_with_parameters_is_rejected(remote):
    steps = remote(*up(), command(4, vendor(STATUS, GET_PLAY_STATUS, b"\x00")))
    assert steps[3].calls == [to_device(4, refusal(GET_PLAY_STATUS, PARAMETER_CONTENT))]


@pytest.mark.covers("remote_channel_data", "RemoteOps.send")
@pytest.mark.parametrize("attributes_asked", [b"", bytes([2, 0, 0, 0, 1, 0, 0, 0, 7])], ids=["all", "two"])
def test_get_element_attributes_is_answered_with_a_title_of_no_length(remote, attributes_asked):
    asked = vendor(STATUS, GET_ELEMENT_ATTRIBUTES, bytes(8) + (attributes_asked or bytes([0])))
    steps = remote(*up(), command(4, asked))
    title = bytes([1]) + (1).to_bytes(4, "big") + (0x006A).to_bytes(2, "big") + (0).to_bytes(2, "big")
    assert steps[3].calls == [to_device(4, vendor(STABLE, GET_ELEMENT_ATTRIBUTES, title))]


@pytest.mark.covers("remote_channel_data")
@pytest.mark.parametrize("what,parameters", [
    ("no parameters", b""),
    ("eight octets", bytes(8)),
    ("identifier 1", bytes([0] * 7 + [1, 0])),
    ("an attribute missing", bytes(8) + bytes([1, 0, 0, 0])),
    ("an attribute too many", bytes(8) + bytes([0, 0, 0, 0, 1])),
])
def test_a_get_element_attributes_that_is_wrong_is_rejected(remote, what, parameters):
    steps = remote(*up(), command(4, vendor(STATUS, GET_ELEMENT_ATTRIBUTES, parameters)))
    assert steps[3].calls == [to_device(4, refusal(GET_ELEMENT_ATTRIBUTES, PARAMETER_CONTENT))]


@pytest.mark.covers("remote_channel_data", "remote_playback", "RemoteOps.send")
def test_a_registration_for_playback_status_is_answered_interim_and_completed_changed_once_when_it_changes(remote):
    asked = vendor(NOTIFY, REGISTER_NOTIFICATION, bytes([EVENT_PLAYBACK_STATUS, 0, 0, 0, 0]))
    steps = remote(*up(), command(9, asked), "playback=0", "playback=1", "playback=2", command(10, asked),
                   "playback=2", "playback=1")
    assert steps[3].calls == [to_device(9, vendor(INTERIM, REGISTER_NOTIFICATION, bytes([1, STOPPED])))]
    assert steps[4].calls == []                                  # the status is the one it was
    assert steps[5].calls == [to_device(9, vendor(CHANGED, REGISTER_NOTIFICATION, bytes([1, PLAYING])))]
    assert steps[6].calls == []                                  # the registration was complete
    assert steps[7].calls == [to_device(10, vendor(INTERIM, REGISTER_NOTIFICATION, bytes([1, 2])))]
    assert steps[8].calls == [] and steps[9].calls == [to_device(10, vendor(CHANGED, REGISTER_NOTIFICATION,
                                                                            bytes([1, PLAYING])))]


@pytest.mark.covers("remote_channel_data", "remote_playback")
def test_a_second_registration_for_playback_status_replaces_the_first_and_is_the_one_completed(remote):
    asked = vendor(NOTIFY, REGISTER_NOTIFICATION, bytes([EVENT_PLAYBACK_STATUS, 0, 0, 0, 0]))
    steps = remote(*up(), command(9, asked), command(12, asked), "playback=1")
    assert steps[5].calls == [to_device(12, vendor(CHANGED, REGISTER_NOTIFICATION, bytes([1, PLAYING])))]


@pytest.mark.covers("remote_channel_data", "remote_playback")
def test_a_registration_for_track_changed_is_answered_interim_with_no_track_and_never_completed(remote):
    asked = vendor(NOTIFY, REGISTER_NOTIFICATION, bytes([EVENT_TRACK_CHANGED, 0, 0, 0, 0]))
    steps = remote(*up(), command(9, asked), "playback=1", "playback=0")
    assert steps[3].calls == [to_device(9, vendor(INTERIM, REGISTER_NOTIFICATION,
                                                  bytes([2]) + bytes([0xFF] * 8)))]
    assert steps[4].calls == [] and steps[5].calls == []


@pytest.mark.covers("remote_channel_data", "RemoteOps.send")
@pytest.mark.parametrize("what,asked,error", [
    ("volume changed", vendor(NOTIFY, REGISTER_NOTIFICATION, bytes([EVENT_VOLUME, 0, 0, 0, 0])), INVALID_PARAMETER),
    ("battery", vendor(NOTIFY, REGISTER_NOTIFICATION, bytes([6, 0, 0, 0, 0])), INVALID_PARAMETER),
    ("event 0", vendor(NOTIFY, REGISTER_NOTIFICATION, bytes([0, 0, 0, 0, 0])), INVALID_PARAMETER),
    ("short", vendor(NOTIFY, REGISTER_NOTIFICATION, bytes([1, 0, 0, 0])), PARAMETER_CONTENT),
    ("long", vendor(NOTIFY, REGISTER_NOTIFICATION, bytes([1, 0, 0, 0, 0, 0])), PARAMETER_CONTENT),
    ("empty", vendor(NOTIFY, REGISTER_NOTIFICATION, b""), PARAMETER_CONTENT),
    ("status command", vendor(STATUS, REGISTER_NOTIFICATION, bytes([1, 0, 0, 0, 0])), INVALID_COMMAND),
    ("control command", vendor(CONTROL, REGISTER_NOTIFICATION, bytes([1, 0, 0, 0, 0])), INVALID_COMMAND),
])
def test_a_registration_for_another_event_or_a_wrong_one_is_rejected(remote, what, asked, error):
    steps = remote(*up(), command(4, asked), "playback=1")
    assert steps[3].calls == [to_device(4, refusal(REGISTER_NOTIFICATION, error))] and steps[4].calls == []


@pytest.mark.covers("remote_channel_data", "RemoteOps.send")
@pytest.mark.parametrize("pdu_id", [SET_ABSOLUTE_VOLUME, INFORM_DISPLAYABLE_CHARACTER_SET, 0x18, 0x11, 0x14, 0x40,
                                    0x60, 0x70, 0x00, 0xFF], ids=lambda value: f"pdu {value:#x}")
def test_a_pdu_that_is_not_handled_is_rejected_as_an_invalid_command(remote, pdu_id):
    for code in (CONTROL, STATUS, NOTIFY):
        steps = remote(*up(), command(4, vendor(code, pdu_id, bytes([1, 2, 3]))))
        assert steps[3].calls == [to_device(4, refusal(pdu_id, INVALID_COMMAND))]


@pytest.mark.covers("remote_channel_data", "RemoteOps.send")
def test_an_avrcp_pdu_at_the_unit_address_is_answered_at_the_unit_address(remote):
    steps = remote(*up(), command(4, vendor(STATUS, GET_PLAY_STATUS, b"", address=UNIT)))
    assert steps[3].packets[0][3] == STABLE and steps[3].packets[0][4] == UNIT


@pytest.mark.covers("remote_channel_data")
def test_the_transaction_label_of_a_command_is_the_label_of_its_answer_for_all_sixteen(remote):
    asked = frame(STATUS, UNIT, UNIT_INFO, bytes([0xFF] * 5))
    steps = remote(*up(), *[command(label, asked) for label in range(16)])
    assert [packet(step.packets[0]).label for step in steps[3:]] == list(range(16))
    assert all(packet(step.packets[0]).response and not packet(step.packets[0]).ipid for step in steps[3:])


# AVCTP --------------------------------------------------------------------------------------------------------------


@pytest.mark.covers("remote_channel_data", "RemoteOps.send")
@pytest.mark.parametrize("pid", [0x110C, 0x110F, 0x0000, 0xFFFF, 0x110D], ids=lambda value: f"profile {value:#06x}")
def test_a_command_of_a_profile_that_is_not_registered_is_answered_with_the_three_octet_header_and_the_ipid_bit(remote,
                                                                                                           pid):
    steps = remote(*up(), command(6, pass_through(PLAY), pid=pid))
    assert steps[3].packets == [bytes([6 << 4 | 0b0011]) + pid.to_bytes(2, "big")]
    assert steps[3].calls == [f"send {CHANNEL} {(bytes([0x63]) + pid.to_bytes(2, 'big')).hex()}"]


@pytest.mark.covers("remote_channel_data")
def test_a_response_of_another_profile_is_dropped_and_so_is_the_rest_of_a_fragmented_command_of_one(remote):
    answered = volume_answer(LABEL, INTERIM, 64).replace(f"{PROFILE:04x}", "110c", 1)
    assert answered != volume_answer(LABEL, INTERIM, 64)
    other = fragments(4, False, pass_through(PLAY), 6, pid=0x110C)
    steps = remote(*connect(), answered, *[data_step(piece) for piece in other])
    assert steps[2].calls == []
    assert steps[3].packets == [bytes([4 << 4 | 0b0011, 0x11, 0x0C])] and steps[4].calls == []


@pytest.mark.covers("remote_channel_data", "RemoteOps.button", "RemoteOps.send")
def test_a_message_that_arrives_in_two_fragments_is_assembled_and_answered_as_one(remote):
    pieces = fragments(7, False, pass_through(PLAY), 6)
    assert [len(piece) for piece in pieces] == [6, 4] and packet(pieces[0]).kind == START
    steps = remote(*up(), *[data_step(piece) for piece in pieces])
    assert steps[3].calls == [] and steps[4].calls == [to_device(7, bytes([ACCEPTED, 0x48, 0x7C, PLAY, 0])),
                                                       f"button 1 {PLAY} down"]


@pytest.mark.covers("remote_channel_data", "RemoteOps.send")
def test_a_message_that_arrives_in_three_fragments_is_assembled_and_answered_as_one(remote):
    asked = vendor(STATUS, GET_CAPABILITIES, bytes([CAPABILITY_EVENTS]))
    pieces = fragments(9, False, asked, 6)
    assert [packet(piece).kind for piece in pieces] == [START, 2, END] and packet(pieces[0]).count == 3
    assert [len(piece) for piece in pieces] == [6, 6, 5]
    steps = remote(*up(), *[data_step(piece) for piece in pieces])
    assert steps[3].calls == [] and steps[4].calls == []
    assert steps[5].calls == [to_device(9, vendor(STABLE, GET_CAPABILITIES, bytes([3, 2, 1, 2])))]


@pytest.mark.covers("remote_channel_data", "RemoteOps.send")
def test_a_message_of_exactly_the_largest_frame_is_assembled_and_one_octet_more_is_dropped(remote):
    exactly = vendor(STATUS, INFORM_DISPLAYABLE_CHARACTER_SET, bytes(FRAME_MAX - 10))
    assert len(exactly) == FRAME_MAX
    beyond = vendor(STATUS, INFORM_DISPLAYABLE_CHARACTER_SET, bytes(FRAME_MAX - 9))
    steps = remote(*up(), *[data_step(piece) for piece in fragments(5, False, exactly, 200)],
                   *[data_step(piece) for piece in fragments(6, False, beyond, 200)])
    assert steps[3].calls == [] and steps[4].calls == []
    assert steps[5].calls == [to_device(5, refusal(INFORM_DISPLAYABLE_CHARACTER_SET, INVALID_COMMAND))]
    assert all(step.calls == [] for step in steps[6:])


def start_packet(label: int, count: int, payload: bytes, pid: int = PROFILE, response: bool = False) -> bytes:
    return bytes([label << 4 | 1 << 2 | response << 1, count]) + pid.to_bytes(2, "big") + payload


def later_packet(label: int, kind: int, payload: bytes, response: bool = False) -> bytes:
    return bytes([label << 4 | kind << 2 | response << 1]) + payload


PLAY_PRESS = pass_through(PLAY)         # five octets: split as 2 + 2 + 1 below


@pytest.mark.covers("remote_channel_data")
@pytest.mark.parametrize("what,pieces", [
    ("fewer packets than the start packet said",
     [start_packet(3, 3, PLAY_PRESS[:2]), later_packet(3, END, PLAY_PRESS[2:])]),
    ("more packets than the start packet said", [start_packet(3, 2, PLAY_PRESS[:2]),
                                                later_packet(3, 2, PLAY_PRESS[2:4]), later_packet(3, END, PLAY_PRESS[4:])]),
    ("a start packet that says one packet", [start_packet(3, 1, PLAY_PRESS[:2]), later_packet(3, END, PLAY_PRESS[2:])]),
    ("a start packet that says no packet", [start_packet(3, 0, PLAY_PRESS[:2]), later_packet(3, END, PLAY_PRESS[2:])]),
    ("an end packet of another label", [start_packet(3, 2, PLAY_PRESS[:2]), later_packet(4, END, PLAY_PRESS[2:])]),
    ("a continue packet of another label", [start_packet(3, 3, PLAY_PRESS[:2]), later_packet(4, 2, PLAY_PRESS[2:4]),
                                            later_packet(3, END, PLAY_PRESS[4:])]),
    ("an end packet of a response", [start_packet(3, 2, PLAY_PRESS[:2]), later_packet(3, END, PLAY_PRESS[2:], True)]),
    ("a continue packet shorter than the start packet",
     [start_packet(3, 3, PLAY_PRESS[:2]), later_packet(3, 2, PLAY_PRESS[2:3]), later_packet(3, END, PLAY_PRESS[3:])]),
    ("an end packet longer than the start packet", [start_packet(3, 2, PLAY_PRESS[:1]), later_packet(3, END, PLAY_PRESS[1:] + b"\x00")]),
    ("an end packet with no start packet", [later_packet(3, END, PLAY_PRESS[2:])]),
    ("a continue packet with no start packet", [later_packet(3, 2, PLAY_PRESS[2:4])]),
    ("a start packet of fewer than the profile ID", [bytes([3 << 4 | 1 << 2, 2, 0x11])]),
    ("a start packet of nothing", [bytes([3 << 4 | 1 << 2])]),
])
def test_a_fragmented_message_that_is_not_what_its_start_packet_promised_is_dropped_whole(remote, what, pieces):
    steps = remote(*up(), *[data_step(piece) for piece in pieces])
    assert [call for step in steps[3:] for call in step.calls] == []


@pytest.mark.covers("remote_channel_data")
def test_a_start_packet_while_a_message_is_assembled_drops_that_one_and_a_single_packet_drops_it_too(remote):
    steps = remote(*up(), data_step(start_packet(3, 2, PLAY_PRESS[:2])),
                   *[data_step(piece) for piece in fragments(4, False, pass_through(STOP), 6)],
                   data_step(start_packet(5, 2, PLAY_PRESS[:2])), command(6, pass_through(PAUSE)),
                   data_step(later_packet(5, END, PLAY_PRESS[2:])))
    assert steps[5].calls == [to_device(4, bytes([ACCEPTED, 0x48, 0x7C, STOP, 0])), f"button 1 {STOP} down"]
    assert steps[7].calls[1:] == [f"button 1 {STOP} up", f"button 1 {PAUSE} down"] and steps[8].calls == []
    assert steps[3].calls == [] and steps[4].calls == [] and steps[6].calls == []


@pytest.mark.covers("remote_channel_data", "RemoteOps.absolute", "RemoteOps.volume")
def test_a_response_of_the_device_may_arrive_in_fragments_too(remote):
    pieces = fragments(LABEL, True, vendor(INTERIM, REGISTER_NOTIFICATION, bytes([EVENT_VOLUME, 33])), 6)
    steps = remote(*connect(), *[data_step(piece) for piece in pieces])
    assert len(pieces) == 3 and steps[-1].calls == ["absolute 1 yes", "volume 1 33"]


@pytest.mark.covers("remote_channel_data")
def test_packets_cut_short_at_the_avctp_layer_are_dropped_without_an_answer_to_the_ones_that_are_no_command(remote):
    whole = avctp(3, False, frame(STATUS, UNIT, UNIT_INFO, bytes([0xFF] * 5)))
    steps = remote(*up(), *[data_step(whole[:cut]) for cut in range(len(whole))], data_step(whole))
    answers = [step.packets for step in steps[3:]]
    # an AVCTP header of three octets and then an AV/C frame of fewer than three can not be answered
    assert all(len(found) == 0 for found in answers[:6])
    assert [len(found) for found in answers[6:-1]] == [1] * (len(whole) - 6)
    assert answers[-1] == [avctp(3, True, bytes([STABLE, UNIT, UNIT_INFO, 7, 0x48, 255, 255, 255]))]


FRAMES = {
    "unit info": frame(STATUS, UNIT, UNIT_INFO, bytes([0xFF] * 5)),
    "subunit info": frame(STATUS, UNIT, SUBUNIT_INFO, bytes([7, 255, 255, 255, 255])),
    "pass through": pass_through(PLAY),
    "release": pass_through(PLAY, release=True),
    "capabilities": vendor(STATUS, GET_CAPABILITIES, bytes([CAPABILITY_EVENTS])),
    "play status": vendor(STATUS, GET_PLAY_STATUS, b""),
    "element attributes": vendor(STATUS, GET_ELEMENT_ATTRIBUTES, bytes(8) + bytes([1, 0, 0, 0, 1])),
    "registration": vendor(NOTIFY, REGISTER_NOTIFICATION, bytes([EVENT_PLAYBACK_STATUS, 0, 0, 0, 0])),
    "registration of the track": vendor(NOTIFY, REGISTER_NOTIFICATION, bytes([EVENT_TRACK_CHANGED, 0, 0, 0, 0])),
}


@pytest.mark.covers("remote_channel_data", "RemoteOps.send")
@pytest.mark.parametrize("name", sorted(FRAMES))
def test_every_cut_of_a_command_is_taken_without_reading_past_it_and_is_answered_at_most_once(remote, name):
    whole = FRAMES[name]
    steps = remote(*up(), *[command(2, whole[:cut]) for cut in range(len(whole) + 1)])
    for step in steps[3:]:
        assert len(step.packets) <= 1
        for octets in step.packets:
            found = packet(octets)
            assert found.response and found.pid == PROFILE and found.label == 2
    assert steps[-1].packets and avc(packet(steps[-1].packets[0]).payload).code in (STABLE, ACCEPTED, INTERIM)


@pytest.mark.covers("remote_channel_data", "RemoteOps.absolute", "RemoteOps.volume")
def test_every_cut_of_an_answer_of_the_device_is_taken_without_reading_past_it(remote):
    whole = vendor(INTERIM, REGISTER_NOTIFICATION, bytes([EVENT_VOLUME, 64]))
    for cut in range(len(whole)):
        steps = remote(*connect(), answer(LABEL, whole[:cut]))
        assert steps[2].calls == ["absolute 1 no"]
    assert remote(*connect(), answer(LABEL, whole))[2].calls == ["absolute 1 yes", "volume 1 64"]


@pytest.mark.covers("remote_channel_data", "remote_channel_writable")
def test_data_and_writable_on_a_channel_the_remote_does_not_have_are_ignored(remote):
    steps = remote(*up(), data_step(avctp(3, False, FRAMES["unit info"]), 55), "writable=55", "data=55:",
                   f"data={NEXT}:")
    assert all(step.calls == [] for step in steps[3:])


@pytest.mark.covers("remote_channel_data")
def test_data_of_a_channel_that_is_still_being_opened_is_ignored(remote):
    steps = remote("audio_up=1,1", data_step(avctp(3, False, FRAMES["unit info"])))
    assert steps[1].calls == []


# The platform cannot send ---------------------------------------------------------------------------------------


UNIT_ASKED = FRAMES["unit info"]
UNIT_ANSWER = bytes([STABLE, UNIT, UNIT_INFO, 7, 0x48, 255, 255, 255])


@pytest.mark.covers("remote_channel_writable", "RemoteOps.send")
def test_what_the_platform_has_no_room_for_is_kept_in_order_and_sent_when_the_channel_is_writable(remote):
    steps = remote(*up(), "full=1", command(1, UNIT_ASKED), command(2, UNIT_ASKED), command(3, UNIT_ASKED),
                   f"writable={CHANNEL}", f"writable={CHANNEL}")
    assert steps[4].calls == [f"full {CHANNEL} {avctp(1, True, UNIT_ANSWER).hex()}"]
    assert steps[5].calls == [] and steps[6].calls == []
    assert steps[7].calls == [to_device(label, UNIT_ANSWER) for label in (1, 2, 3)] and steps[8].calls == []


@pytest.mark.covers("remote_channel_writable", "RemoteOps.send")
def test_the_remote_keeps_four_messages_for_a_channel_that_cannot_be_sent_to_and_drops_the_rest(remote):
    steps = remote(*up(), "full=1", *[command(label, UNIT_ASKED) for label in range(OUTBOX + 2)],
                   f"writable={CHANNEL}")
    assert steps[-1].calls == [to_device(label, UNIT_ANSWER) for label in range(OUTBOX)]


@pytest.mark.covers("remote_channel_writable", "RemoteOps.send")
def test_a_channel_that_is_still_full_keeps_what_is_left_for_the_next_writable(remote):
    steps = remote(*up(), "full=1", command(1, UNIT_ASKED), command(2, UNIT_ASKED), "full=1",
                   f"writable={CHANNEL}", f"writable={CHANNEL}")
    assert steps[7].calls == [f"full {CHANNEL} {avctp(1, True, UNIT_ANSWER).hex()}"]
    assert steps[8].calls == [to_device(1, UNIT_ANSWER), to_device(2, UNIT_ANSWER)]


@pytest.mark.covers("remote_channel_data", "RemoteOps.send")
def test_a_packet_the_platform_refuses_for_good_is_not_kept(remote):
    steps = remote(*up(), "broken=1", command(1, UNIT_ASKED), command(2, UNIT_ASKED), f"writable={CHANNEL}")
    assert steps[4].calls == [f"broken {CHANNEL} {avctp(1, True, UNIT_ANSWER).hex()}"]
    assert steps[5].calls == [to_device(2, UNIT_ANSWER)] and steps[6].calls == []


@pytest.mark.covers("remote_channel_data", "RemoteOps.send")
def test_a_packet_the_channel_mtu_does_not_carry_is_not_sent_and_one_it_carries_is(remote):
    steps = remote("audio_up=1,1", "opened=100,19", command(1, vendor(STATUS, GET_PLAY_STATUS, b"")),
                   command(2, UNIT_ASKED))
    assert len(avctp(1, True, vendor(STABLE, GET_PLAY_STATUS, bytes(9)))) == 22
    assert steps[1].packets == [avctp(LABEL, False, REGISTER)] and len(steps[1].packets[0]) == 18
    assert steps[2].calls == [] and steps[3].calls == [to_device(2, UNIT_ANSWER)]


# The channel is lost at every step ------------------------------------------------------------------------------


HELD = [command(5, pass_through(PLAY))]
PLAY_REGISTRATION = [command(5, vendor(NOTIFY, REGISTER_NOTIFICATION, bytes([EVENT_PLAYBACK_STATUS, 0, 0, 0, 0])))]
SCENES = {
    "registration unanswered": (connect(), ["notify 1 ended"]),
    "volume active": (up(), ["notify 1 ended"]),
    "set under way": ([*up(), "set_volume=1,50"], ["notify 1 ended"]),
    "set waiting": ([*up(), "set_volume=1,50", "set_volume=1,60"], ["notify 1 ended"]),
    "re-registration under way": ([*up(), volume_answer(LABEL, CHANGED, 20)], ["notify 1 ended"]),
    "button held": ([*up(), *HELD], [f"button 1 {PLAY} up", "notify 1 ended"]),
    "playback registered": ([*up(), *PLAY_REGISTRATION], ["notify 1 ended"]),
    "absolute volume refused": ([*connect(), answer(LABEL, vendor(REJECTED, REGISTER_NOTIFICATION, bytes([0])))],
                                ["notify 1 ended"]),
    "a message half assembled": ([*up(), data_step(start_packet(3, 2, PLAY_PRESS[:2]))], ["notify 1 ended"]),
    "messages kept": ([*up(), "full=1", command(1, UNIT_ASKED), command(2, UNIT_ASKED)], ["notify 1 ended"]),
}


@pytest.mark.covers("remote_channel_closed", "REMOTE_NOTICE_ENDED", "RemoteOps.notify")
@pytest.mark.parametrize("scene", sorted(SCENES))
def test_a_channel_lost_at_any_step_gives_up_everything_that_hung_on_it_and_a_new_one_starts_afresh(remote, scene):
    script, told = SCENES[scene]
    steps = remote(*script, f"closed={CHANNEL}", "device=0", "tick=60000", "set_volume=1,10", "playback=1",
                   f"writable={CHANNEL}", f"incoming=1,23,{NEXT},672", data_step(later_packet(3, END, PLAY_PRESS[2:]), NEXT),
                   f"writable={NEXT}",
                   data_step(avctp(LABEL, True, vendor(INTERIM, REGISTER_NOTIFICATION, bytes([EVENT_VOLUME, 70]))), NEXT),
                   "device=0")
    start = len(script)
    assert steps[start].calls == told and steps[start].wait == FOREVER
    assert steps[start + 1].group("device") | {"id": "1"} == {"found": "yes", "id": "1", "channel": "0", "mtu": "0",
                                                              "state": "waiting", "volume": "idle", "level": "0",
                                                              "held": "0"}
    assert steps[start + 2].calls == [] and steps[start + 3].calls == [] and steps[start + 3].result == "refused"
    assert steps[start + 4].calls == [] and steps[start + 5].calls == []
    # the device opens a new channel: the registration goes out again; no stale message is sent or assembled
    assert steps[start + 6].calls[0] == "notify 1 ready" and len(steps[start + 6].calls) == 2
    registered = packet(steps[start + 6].packets[0])
    assert avc(registered.payload).code == NOTIFY and registered.label != 0
    assert steps[start + 7].calls == [] and steps[start + 8].calls == []
    assert steps[start + 9].calls[:1] == ["absolute 1 yes"] and steps[-1].group("device")["volume"] == "active"


@pytest.mark.covers("remote_channel_closed", "REMOTE_NOTICE_ENDED")
def test_a_channel_the_device_closed_is_closed_for_good_and_the_device_stays_known_for_a_new_one(remote):
    steps = remote(*up(), f"closed={CHANNEL}", f"closed={CHANNEL}", "audio_up=1,1", "device=0")
    assert steps[3].calls == ["notify 1 ended"] and steps[4].calls == []
    assert steps[5].calls == [open_call(1, NEXT)] and steps[6].group("device")["state"] == "opening"


@pytest.mark.covers("remote_channel_closed", "remote_audio_up")
def test_a_device_that_is_waited_for_and_whose_channel_closes_before_the_wait_is_over_is_still_opened_at_the_end(remote):
    steps = remote("audio_up=1", f"tick={DELAY_MS - 1}", "tick=1")
    assert steps[2].calls == [open_call(1, FIRST)]


@pytest.mark.covers("remote_channel_opened")
def test_a_channel_opened_that_was_not_asked_for_is_ignored(remote):
    steps = remote("opened=5,672", "audio_up=1", "opened=5,672", f"opened={CHANNEL},672")
    assert [step.calls for step in steps] == [[], [], [], []]


# The time -------------------------------------------------------------------------------------------------------


@pytest.mark.covers("remote_time", "remote_wait")
def test_remote_wait_is_the_shortest_of_the_timers_of_all_devices(remote):
    steps = remote("audio_up=1", "tick=500", *connect(2, FIRST), "tick=1500")
    assert steps[0].wait == DELAY_MS and steps[1].wait == DELAY_MS - 500
    assert steps[2].wait == DELAY_MS - 500 and steps[3].wait == DELAY_MS - 500
    assert steps[4].calls == [open_call(1, NEXT)] and steps[4].wait == RESPONSE_MS - 1500


@pytest.mark.covers("remote_time", "remote_wait")
def test_a_clock_that_wraps_round_is_no_trouble(remote):
    steps = remote("tick=4294966000", "audio_up=1", "tick=1999", "tick=1")
    assert steps[1].wait == DELAY_MS and steps[2].calls == [] and steps[3].calls == [open_call(1, FIRST)]


# The service records ----------------------------------------------------------------------------------------------


L2CAP, AVCTP, TARGET, REMOTE_CONTROL, CONTROLLER = 0x0100, 0x0017, 0x110C, 0x110E, 0x110F
CLASSES, PROTOCOLS, PROFILES, FEATURES = 0x0001, 0x0004, 0x0009, 0x0311


@pytest.mark.covers("remote_record_target")
def test_the_target_record_is_a_player_of_category_one_with_avctp_1_4_and_avrcp_1_4_and_no_handle(remote):
    steps = remote("record=0")
    found = attributes(steps[0].record)
    assert found == {
        CLASSES: [("uuid", TARGET)],
        PROTOCOLS: [[("uuid", L2CAP), PSM], [("uuid", AVCTP), 0x0104]],
        PROFILES: [[("uuid", REMOTE_CONTROL), 0x0104]],
        FEATURES: 0x0001,
    }
    assert 0x0000 not in found and 0x000D not in found and len(steps[0].record) <= 64


@pytest.mark.covers("remote_record_controller")
def test_the_controller_record_has_both_service_classes_in_order_and_category_two(remote):
    steps = remote("record=1")
    found = attributes(steps[0].record)
    assert found == {
        CLASSES: [("uuid", REMOTE_CONTROL), ("uuid", CONTROLLER)],
        PROTOCOLS: [[("uuid", L2CAP), PSM], [("uuid", AVCTP), 0x0104]],
        PROFILES: [[("uuid", REMOTE_CONTROL), 0x0104]],
        FEATURES: 0x0002,
    }
    assert 0x0000 not in found and len(steps[0].record) <= 64


@pytest.mark.covers("remote_record_target", "remote_record_controller")
def test_the_records_are_octet_for_octet_what_the_data_element_encoding_gives(remote):
    steps = remote("record=0", "record=1")
    target = "35 30 0900 01 35 03 19 110c 09 0004 35 10 35 06 19 0100 09 0017 35 06 19 0017 09 0104 0900 09 35 08 35 06 19 110e 09 0104 09 0311 09 0001"
    controller = "35 33 0900 01 35 06 19 110e 19 110f 09 0004 35 10 35 06 19 0100 09 0017 35 06 19 0017 09 0104 0900 09 35 08 35 06 19 110e 09 0104 09 0311 09 0002"
    assert steps[0].record.hex() == target.replace(" ", "") and steps[1].record.hex() == controller.replace(" ", "")


@pytest.mark.covers("remote_record_target", "remote_record_controller")
def test_a_record_that_does_not_fit_the_buffer_is_not_written_and_one_that_just_fits_is(remote):
    steps = remote("record=0", "record=1")
    sizes = [len(steps[0].record), len(steps[1].record)]
    script = [f"record={kind},{size}" for kind, whole in enumerate(sizes) for size in range(whole + 1)]
    results = remote(*script)
    at = 0
    for kind, whole in enumerate(sizes):
        for size in range(whole + 1):
            step = results[at]
            at += 1
            assert step["record.length"] == (str(whole) if size == whole else "0"), (kind, size)
            if size == whole:
                assert step.record == steps[kind].record
