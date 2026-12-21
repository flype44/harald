# SPDX-License-Identifier: MPL-2.0
"""The RFCOMM multiplexer (hfp/rfcomm.c and its files): sessions started by either side, ports negotiated with PN
and credit-based flow control, the modem status, data both ways, the other control messages, closing, timers.
LogicHfp (tests/logic/hfp.c) is the platform. What a frame must look like comes from RFCOMM 1.2 (4, 5, 6.5) and
TS 07.10 (5.2, 5.4.6); hfpsupport.py has it."""
import pytest

from hfpsupport import (CL_OFFER, CL_TAKEN, CREDITS, DM, FCON, FIRST, FOREVER, FRAME_SIZE, MSC, MTU, NSC, PN, PSC,
                        PSM, READY, RLS, RPN, T1_DLC_MS, T1_MS, T2_MS, TEST, UIH, HfpStep, calls, control, data, disc,
                        dm, msc, open_call, parse, pn, sabm, send, ua, uih)

pytestmark = pytest.mark.logic

DEVICE = 1
SERVER = 3                      # the Sly Essb's hands-free server channel
DLCI = 6                        # its DLCI when we start the session: the channel, direction bit 0
CHANNEL = FIRST
PORT = 1
BRSF = b"AT+BRSF=159\r"


def steps_of(hfp, *script: str) -> list[HfpStep]:
    return [HfpStep(step) for step in hfp(*script)]


def connect(k: int = CREDITS, cl: int = CL_TAKEN, n1: int = FRAME_SIZE) -> list[str]:
    """The steps to an open port of ours on the device's channel 3: the device answers as responder (its responses
    with C/R 1, its UIH frames with C/R 0)."""
    return [f"connect={DEVICE},{SERVER}", f"opened={CHANNEL},{MTU}", data(CHANNEL, ua(0, True)),
            data(CHANNEL, control(False, PN, False, pn(DLCI, cl, n1, k))), data(CHANNEL, ua(DLCI, True))]


def accept() -> list[str]:
    """The steps to an open port the device opened on our channel 1 (DLCI 2): it is the initiator."""
    return ["serve=1", f"incoming={DEVICE},{PSM},{CHANNEL},{MTU}", data(CHANNEL, sabm(0, True)),
            data(CHANNEL, control(True, PN, True, pn(2, CL_OFFER, 127, 4))), data(CHANNEL, sabm(2, True))]


# Frames ----------------------------------------------------------------------------------------------------------------


@pytest.mark.covers("rfcomm_size", "rfcomm_init")
def test_the_fcs_of_the_specifications_example_is_0x89_and_frames_built_here_agree(hfp):
    steps = steps_of(hfp, "fcs=073f", "fcs=033f01")
    assert steps[0].result == str(0x89)
    assert steps[1].result == str(sabm(0, True)[-1])


# Starting a session and a port ------------------------------------------------------------------------------------------


@pytest.mark.covers("rfcomm_connect", "RfcommOps.open", "rfcomm_channel_opened", "RfcommOps.send", "rfcomm_wait")
def test_connecting_opens_the_channel_and_starts_the_session_with_sabm_on_dlci_0(hfp):
    steps = steps_of(hfp, f"connect={DEVICE},{SERVER}", f"opened={CHANNEL},{MTU}", "session=1", "session=2")
    assert steps[0].calls == [open_call(DEVICE, CHANNEL)] and steps[0].result == str(PORT)
    assert steps[1].calls == [send(CHANNEL, sabm(0, True))] and steps[1].wait == T1_MS
    assert (steps[2].result, steps[3].result) == ("yes", "no")


@pytest.mark.covers("rfcomm_channel_data", "rfcomm_port")
def test_after_ua_the_port_is_negotiated_with_credits_offered_then_opened_on_dlci_6_for_channel_3(hfp):
    steps = steps_of(hfp, *connect()[:3], "port=0", *connect()[3:4], "port=0")
    assert steps[2].calls == [send(CHANNEL, control(True, PN, True, pn(DLCI, CL_OFFER, FRAME_SIZE, CREDITS)))]
    assert steps[2].wait == T2_MS
    assert steps[3].group("port") == {"found": "yes", "id": "1", "device": "1", "frame": "127",
                                           "state": "negotiating", "dlci": str(DLCI), "server": str(SERVER),
                                           "credits": "0", "granted": str(CREDITS), "initiator": "yes",
                                           "credit_based": "no"}
    assert steps[4].calls == [send(CHANNEL, sabm(DLCI, True))] and steps[4].wait == T1_DLC_MS
    assert steps[5].group("port")["state"] == "connecting"
    assert steps[5].group("port")["credit_based"] == "yes" and steps[5].group("port")["credits"] == str(CREDITS)


@pytest.mark.covers("RfcommOps.notify", "RFCOMM_NOTICE_OPEN")
def test_an_open_port_is_told_and_our_modem_status_sent_and_the_devices_answered_with_its_own_values(hfp):
    steps = steps_of(hfp, *connect(), data(CHANNEL, control(False, MSC, True, msc(DLCI, 0x8F))), "port=0")
    assert steps[4].calls == [f"notify {DEVICE} {PORT} {SERVER} open",
                              send(CHANNEL, control(True, MSC, True, msc(DLCI, READY)))]
    assert steps[4].wait == FOREVER
    assert steps[5].calls == [send(CHANNEL, control(True, MSC, False, msc(DLCI, 0x8F)))]
    assert steps[6].group("port")["state"] == "open"


def test_a_frame_size_the_device_lowers_is_taken(hfp):
    steps = steps_of(hfp, *connect(n1=100), "port=0")
    assert steps[-1].group("port")["frame"] == "100"


# Data ------------------------------------------------------------------------------------------------------------------


@pytest.mark.covers("RfcommOps.data")
def test_data_from_the_device_is_handed_on_with_or_without_a_credit_octet_and_with_a_two_octet_length(hfp):
    long = bytes(range(200))
    steps = steps_of(hfp, *connect(), data(CHANNEL, uih(DLCI, False, BRSF)),
                     data(CHANNEL, uih(DLCI, False, b"AT", credit=3)), data(CHANNEL, uih(DLCI, False, long)),
                     "port=0")
    assert steps[5].calls == [f"data {PORT} {BRSF.hex()}"]
    assert steps[6].calls == [f"data {PORT} {b'AT'.hex()}"]
    assert steps[7].calls[0] == f"data {PORT} {long.hex()}"
    assert steps[8].group("port")["credits"] == str(CREDITS + 3)


@pytest.mark.covers("rfcomm_write")
def test_data_is_sent_as_the_initiator_one_credit_a_frame_and_split_to_the_frame_size(hfp):
    long = bytes(150)
    steps = steps_of(hfp, *connect(n1=100), f"write={PORT}:{b'OK'.hex()}", f"write={PORT}:{long.hex()}", "port=0")
    assert steps[5].result == "accepted" and steps[5].calls == [send(CHANNEL, uih(DLCI, True, b"OK"))]
    assert [parse(frame).info for frame in steps[6].sent] == [long[:100], long[100:]]
    assert steps[7].group("port")["credits"] == str(CREDITS - 3)


def test_nothing_is_sent_without_credits_and_what_waited_goes_out_when_credits_arrive(hfp):
    steps = steps_of(hfp, *connect(k=1), f"write={PORT}:4142", f"write={PORT}:4344",
                     data(CHANNEL, uih(DLCI, False, credit=1)))
    assert steps[5].calls == [send(CHANNEL, uih(DLCI, True, b"AB"))]
    assert steps[6].calls == [] and steps[6].result == "accepted"
    assert steps[7].calls == [send(CHANNEL, uih(DLCI, True, b"CD"))]


def test_credits_are_given_back_before_the_device_runs_out(hfp):
    frames = [data(CHANNEL, uih(DLCI, False, b"x")) for _ in range(CREDITS - 2)]
    steps = steps_of(hfp, *connect(), *frames, "port=0", f"write={PORT}:4f4b", "port=0")
    given = steps[4 + len(frames)].calls
    assert given[-1] == send(CHANNEL, uih(DLCI, True, b"", credit=CREDITS - 2))
    assert steps[5 + len(frames)].group("port")["granted"] == str(CREDITS)


def test_a_device_without_credit_flow_control_gets_frames_without_credit_octets(hfp):
    steps = steps_of(hfp, *connect(cl=0), f"write={PORT}:4f4b", "port=0")
    assert steps[5].calls == [send(CHANNEL, uih(DLCI, True, b"OK"))]
    assert steps[6].group("port")["credit_based"] == "no"


@pytest.mark.covers("rfcomm_channel_writable")
def test_a_frame_the_channel_has_no_room_for_waits_for_writable(hfp):
    steps = steps_of(hfp, *connect(), "full=1", f"write={PORT}:4f4b", f"writable={CHANNEL}")
    assert steps[6].calls == [f"full {CHANNEL} {uih(DLCI, True, b'OK').hex()}"]
    assert steps[7].calls == [send(CHANNEL, uih(DLCI, True, b"OK"))]


def test_a_write_beyond_the_outbox_or_on_a_port_not_open_is_refused(hfp):
    steps = steps_of(hfp, f"write={PORT}:4f4b", *connect(k=0), f"write={PORT}:{bytes(512).hex()}",
                     f"write={PORT}:00")
    assert steps[0].result == "refused"
    assert steps[6].result == "accepted" and steps[7].result == "refused"


# The device opens ------------------------------------------------------------------------------------------------------


@pytest.mark.covers("rfcomm_serve", "rfcomm_channel_incoming")
def test_a_session_the_device_starts_is_accepted_and_its_port_to_our_channel_answered_as_responder(hfp):
    steps = steps_of(hfp, *accept(), data(CHANNEL, uih(2, True, b"AT\r")), f"write={PORT}:4f4b", "port=0")
    assert steps[0].result == "accepted" and steps[1].calls == []
    assert steps[2].calls == [send(CHANNEL, ua(0, True))]
    assert steps[3].calls == [send(CHANNEL, control(False, PN, False, pn(2, CL_TAKEN, 127, CREDITS)))]
    assert steps[4].calls == [send(CHANNEL, ua(2, True)), f"notify {DEVICE} {PORT} 1 open",
                              send(CHANNEL, control(False, MSC, True, msc(2, READY)))]
    assert steps[5].calls == [f"data {PORT} {b'AT'.hex()}0d"]
    assert steps[6].calls == [send(CHANNEL, uih(2, False, b"OK"))]
    assert steps[7].group("port")["initiator"] == "no" and steps[7].group("port")["credits"] == "3"


def test_a_port_to_a_channel_nobody_serves_is_answered_dm(hfp):
    steps = steps_of(hfp, "serve=1", f"incoming={DEVICE},{PSM},{CHANNEL},{MTU}", data(CHANNEL, sabm(0, True)),
                     data(CHANNEL, control(True, PN, True, pn(4, CL_OFFER, 127, 4))), data(CHANNEL, sabm(4, True)))
    assert steps[3].calls == [send(CHANNEL, dm(4, True))]
    assert steps[4].calls == [send(CHANNEL, dm(4, True))]


@pytest.mark.parametrize("server", [0, 31])
def test_a_server_channel_out_of_range_is_refused(hfp, server):
    steps = steps_of(hfp, f"serve={server}", f"connect={DEVICE},{server}")
    assert steps[0].result == "refused" and steps[1].result == "0" and steps[1].calls == []


def test_a_channel_of_another_psm_is_closed(hfp):
    steps = steps_of(hfp, f"incoming={DEVICE},23,{CHANNEL},{MTU}")
    assert steps[0].calls == [f"close {CHANNEL}"]


def test_a_channel_of_the_device_that_arrives_while_ours_opens_is_closed(hfp):
    steps = steps_of(hfp, f"connect={DEVICE},{SERVER}", f"incoming={DEVICE},{PSM},{CHANNEL + 1},{MTU}")
    assert steps[1].calls == [f"close {CHANNEL + 1}"]


# Control messages ------------------------------------------------------------------------------------------------------


@pytest.mark.parametrize("kind, values, answer", [
    (RPN, bytes([DLCI << 2 | 3]), bytes([DLCI << 2 | 3, 3, 3, 0, 0x11, 0x13, 0xFF, 0xFF])),
    (RPN, bytes([DLCI << 2 | 3, 7, 3, 0, 0x11, 0x13, 1, 0]), bytes([DLCI << 2 | 3, 7, 3, 0, 0x11, 0x13, 1, 0])),
    (RLS, bytes([DLCI << 2 | 3, 0]), bytes([DLCI << 2 | 3, 0])),
    (TEST, b"hello", b"hello"),
    (FCON, b"", b""),
])
def test_rpn_rls_test_and_fcon_are_answered(hfp, kind, values, answer):
    steps = steps_of(hfp, *connect(), data(CHANNEL, control(False, kind, True, values)))
    assert steps[5].calls == [send(CHANNEL, control(True, kind, False, answer))]


def test_a_command_not_supported_gets_nsc_and_a_response_nothing(hfp):
    steps = steps_of(hfp, *connect(), data(CHANNEL, control(False, PSC, True, b"")),
                     data(CHANNEL, control(False, MSC, False, msc(DLCI))))
    assert steps[5].calls == [send(CHANNEL, control(True, NSC, False, bytes([PSC | 3])))]
    assert steps[6].calls == []


@pytest.mark.parametrize("cut", [1, 2, 3, 5, 7])
def test_a_frame_cut_short_or_with_a_wrong_fcs_is_dropped(hfp, cut):
    frame = control(False, MSC, True, msc(DLCI))
    wrong = frame[:-1] + bytes([frame[-1] ^ 1])
    steps = steps_of(hfp, *connect(), data(CHANNEL, frame[:cut]), data(CHANNEL, wrong))
    assert steps[5].calls == [] and steps[6].calls == []


# Closing ---------------------------------------------------------------------------------------------------------------


@pytest.mark.covers("RFCOMM_NOTICE_CLOSED")
def test_disc_of_a_port_is_answered_ua_and_the_port_closed(hfp):
    steps = steps_of(hfp, *connect(), data(CHANNEL, disc(DLCI, False)), data(CHANNEL, disc(8, False)))
    assert steps[5].calls == [send(CHANNEL, ua(DLCI, False)), f"notify {DEVICE} {PORT} {SERVER} closed"]
    assert steps[5].ports == 0
    assert steps[6].calls == [send(CHANNEL, dm(8, False))]


def test_disc_on_dlci_0_ends_the_session(hfp):
    steps = steps_of(hfp, *connect(), data(CHANNEL, disc(0, False)), "session=1")
    assert steps[5].calls == [send(CHANNEL, ua(0, False)), f"close {CHANNEL}",
                              f"notify {DEVICE} {PORT} {SERVER} closed"]
    assert steps[6].result == "no"


@pytest.mark.covers("rfcomm_disconnect")
def test_closing_our_last_port_sends_disc_and_closes_the_channel(hfp):
    steps = steps_of(hfp, *connect(), f"disconnect={PORT}")
    assert steps[5].calls == [send(CHANNEL, disc(DLCI, True)), f"notify {DEVICE} {PORT} {SERVER} closed",
                              f"close {CHANNEL}"]


@pytest.mark.covers("RFCOMM_NOTICE_FAILED")
def test_a_port_the_device_refuses_fails_and_its_session_ends(hfp):
    steps = steps_of(hfp, *connect()[:4], data(CHANNEL, dm(DLCI, True)))
    assert steps[4].calls == [f"notify {DEVICE} {PORT} {SERVER} failed", f"close {CHANNEL}"]


@pytest.mark.covers("rfcomm_time")
@pytest.mark.parametrize("stage, timeout", [(2, T1_MS), (3, T2_MS), (4, T1_DLC_MS)])
def test_a_device_that_does_not_answer_ends_the_session_and_the_port_fails(hfp, stage, timeout):
    steps = steps_of(hfp, *connect()[:stage], f"tick={timeout - 1}", "tick=1")
    assert steps[-2].calls == []
    assert steps[-1].calls == [f"close {CHANNEL}", f"notify {DEVICE} {PORT} {SERVER} failed"]


@pytest.mark.covers("rfcomm_channel_closed", "rfcomm_gone", "rfcomm_session", "RfcommOps.close")
def test_a_channel_that_closes_or_a_device_that_is_gone_ends_its_ports(hfp):
    closed = steps_of(hfp, *connect(), f"closed={CHANNEL}", "session=1")
    assert closed[5].calls == [f"notify {DEVICE} {PORT} {SERVER} closed"] and closed[6].result == "no"
    gone = steps_of(hfp, *connect(), f"gone={DEVICE}")
    assert gone[5].calls == [f"close {CHANNEL}", f"notify {DEVICE} {PORT} {SERVER} closed"]


@pytest.mark.covers("rfcomm_stop")
def test_stop_ends_every_session(hfp):
    steps = steps_of(hfp, *connect(), "stop", "port=0")
    assert steps[5].calls == [f"close {CHANNEL}", f"notify {DEVICE} {PORT} {SERVER} closed"]
    assert steps[6].group("port") == {"found": "no"}


def test_a_channel_that_cannot_be_opened_gives_no_port(hfp):
    steps = steps_of(hfp, "no_open=1", f"connect={DEVICE},{SERVER}", "port=0")
    assert steps[1].result == "0" and steps[2].group("port") == {"found": "no"}


def test_the_whole_exchange_parses_as_the_specifications_lay_it_out(hfp):
    steps = steps_of(hfp, *connect(), f"write={PORT}:4f4b")
    frames = [parse(frame) for step in steps for frame in step.sent]
    assert [(f.dlci, f.cr, f.control) for f in frames] == [(0, True, 0x2F), (0, True, UIH), (DLCI, True, 0x2F),
                                                          (0, True, UIH), (DLCI, True, UIH)]
    assert all(call.split()[0] in {"send", "open", "notify"} for call in calls(steps))
    assert DM not in {f.control for f in frames}
