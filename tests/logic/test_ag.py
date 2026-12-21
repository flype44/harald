# SPDX-License-Identifier: MPL-2.0
"""The Audio Gateway (hfp/ag.c and its files): command lines, the Service Level Connection with and without HF
indicators, the battery level, the commands a gateway without telephony acknowledges or refuses, and the service
records. LogicHfp (tests/logic/hfp.c) is the platform. What the lines and answers must look like comes from HFP 1.10
(4.2.1, 4.34, 4.35, 5.1 to 5.3, 6.3), 3GPP TS 27.007 (8.9) and the Assigned Numbers (6.10.1); hfpsupport.py and
remotesupport.py (the SDP reader) have it."""
import pytest

from hfpsupport import HfpStep, ag_data, at, results
from remotesupport import attributes

pytestmark = pytest.mark.logic

PORT = 5
DEVICE = 1
HF_PLAIN = 0x9F                 # the Sly Essb's SDP features as a BRSF bit map: no HF indicators
HF_INDICATORS = 0x19F           # the same with bit 8, HF Indicators (HFP 5.3)
AG_FEATURES = 1 << 10           # ours: HF Indicators only
INDICATORS = ('+CIND: ("service",(0,1)),("call",(0,1)),("callsetup",(0-3)),("callheld",(0-2)),("signal",(0-5)),'
              '("roam",(0,1)),("battchg",(0-5))')
VALUES = "+CIND: 1,0,0,0,5,0,5"


def steps_of(hfp, *script: str) -> list[HfpStep]:
    return [HfpStep(step) for step in hfp(*script)]


def line(text: str, known: bool = True) -> str:
    return f"ag_line {PORT} {'known' if known else 'unknown'} {text.encode().hex()}"


def write(*texts: str) -> str:
    return f"ag_write {PORT} {results(*texts).hex()}"


def command(text: str) -> str:
    return ag_data(PORT, at(text))


def slc(features: int) -> list[str]:
    """The HF's side of the Service Level Connection up to AT+CMER (HFP 4.2.1)."""
    return [f"ag_open={PORT},{DEVICE}", command(f"AT+BRSF={features}"), command("AT+CIND=?"), command("AT+CIND?"),
            command("AT+CMER=3,0,0,1")]


@pytest.mark.covers("ag_size", "ag_init", "ag_open", "ag_data", "AgOps.features", "AgOps.write", "AgOps.line")
@pytest.mark.parametrize("features", [HF_PLAIN, HF_INDICATORS])
def test_brsf_is_answered_with_the_hf_indicators_bit_and_the_hfs_bit_map_is_told(hfp, features):
    steps = steps_of(hfp, f"ag_open={PORT},{DEVICE}", command(f"AT+BRSF={features}"), "ag_port=0")
    assert steps[0].result == "accepted"
    assert steps[1].calls == [f"ag_features {PORT} {features}", line(f"AT+BRSF={features}"),
                              write(f"+BRSF: {AG_FEATURES}", "OK")]
    assert steps[2].group("ag") == {"found": "yes", "port": str(PORT), "device": str(DEVICE),
                                    "features": str(features), "state": "indicators", "battery": "0",
                                    "features_known": "yes", "battery_known": "no"}


def test_the_indicator_list_and_values_are_in_the_same_order_and_fewer_than_twenty(hfp):
    steps = steps_of(hfp, *slc(HF_PLAIN)[:4])
    assert steps[2].calls[-1] == write(INDICATORS, "OK")
    assert steps[3].calls[-1] == write(VALUES, "OK")
    names = INDICATORS.count('("')
    assert names == len(VALUES.split(":")[1].split(",")) and names <= 20


@pytest.mark.covers("AgOps.notify", "AG_NOTICE_ESTABLISHED")
def test_without_hf_indicators_the_connection_is_established_at_cmer(hfp):
    steps = steps_of(hfp, *slc(HF_PLAIN), "ag_port=0")
    assert steps[4].calls == [f"ag_notify {PORT} established", line("AT+CMER=3,0,0,1"), write("OK")]
    assert steps[5].group("ag")["state"] == "established"


def test_with_hf_indicators_the_connection_is_established_after_the_bind_read(hfp):
    steps = steps_of(hfp, *slc(HF_INDICATORS), "ag_port=0", command("AT+BIND=1,2"), command("AT+BIND=?"),
                     command("AT+BIND?"), "ag_port=0")
    assert steps[4].calls == [line("AT+CMER=3,0,0,1"), write("OK")]
    assert steps[5].group("ag")["state"] == "hf_indicators"
    assert steps[6].calls == [line("AT+BIND=1,2"), write("OK")]
    assert steps[7].calls == [line("AT+BIND=?"), write("+BIND: (2)", "OK")]
    assert steps[8].calls == [f"ag_notify {PORT} established", line("AT+BIND?"), write("+BIND: 2,1", "OK")]
    assert steps[9].group("ag")["state"] == "established"


@pytest.mark.covers("AgOps.indicator", "AgOps.battery")
def test_a_battery_level_is_acknowledged_and_told_and_one_out_of_range_or_of_another_indicator_is_an_error(hfp):
    steps = steps_of(hfp, *slc(HF_INDICATORS), command("AT+BIEV=2,73"), command("AT+BIEV=2,101"),
                     command("AT+BIEV=1,1"), command("AT+BIEV=7,0"), command("AT+BIEV=2,"), "ag_port=0")
    assert steps[5].calls == [f"ag_indicator {PORT} 2 73", f"ag_battery {PORT} 73", line("AT+BIEV=2,73"), write("OK")]
    for step, text in zip(steps[6:10], ["AT+BIEV=2,101", "AT+BIEV=1,1", "AT+BIEV=7,0", "AT+BIEV=2,"]):
        assert step.calls == [line(text, known=False), write("ERROR")]
    assert steps[10].group("ag")["battery"] == "73" and steps[10].group("ag")["battery_known"] == "yes"


@pytest.mark.parametrize("text", ["AT+BIA=1,1,1,1,1,1,1", "AT+NREC=0", "AT+VGS=8", "AT+VGM=8", "AT+CMEE=1",
                                  "AT+CLIP=1", "AT+CCWA=1", "AT+BAC=1,2", "AT+COPS=3,0", "AT+CLCC", "AT+CNUM",
                                  "at+bia=0"])
def test_commands_that_need_no_telephony_are_acknowledged(hfp, text):
    steps = steps_of(hfp, f"ag_open={PORT},{DEVICE}", command(text))
    assert steps[1].calls == [line(text), write("OK")]


@pytest.mark.parametrize("text", ["ATD123;", "ATA", "AT+CHUP", "AT+BLDN", "AT+BVRA=1", "AT+CHLD=?", "AT+COPS?",
                                  "AT+XAPL=ABCD-1234-0100", "AT+IPHONEACCEV=1,1,10", "AT+IPHONEACCEV=2,1,5",
                                  "AT+IPHONEACCEV=0", "AT+BRSF=x", "HELLO"])
def test_call_commands_and_unknown_ones_are_errors_and_told_as_lines(hfp, text):
    steps = steps_of(hfp, f"ag_open={PORT},{DEVICE}", command(text))
    assert steps[1].calls == [line(text, known=False), write("ERROR")]


@pytest.mark.parametrize("features, taken", [(7, 6), (10, 2), (0, 0)])
def test_apples_xapl_is_answered_with_the_features_taken_battery_and_dock(hfp, features, taken):
    steps = steps_of(hfp, *slc(HF_PLAIN), command(f"AT+XAPL=0000-0000-0100,{features}"))
    assert steps[5].calls == [line(f"AT+XAPL=0000-0000-0100,{features}"), write(f"+XAPL=iPhone,{taken}", "OK")]


@pytest.mark.parametrize("report, percent", [("2,1,9,2,0", 100), ("1,1,0", 0), ("1,1,3", 33), ("1,1,5", 56),
                                             ("1,2,1", None)])
def test_apples_battery_report_is_told_as_a_percentage_of_its_nine_steps(hfp, report, percent):
    steps = steps_of(hfp, *slc(HF_PLAIN), command(f"AT+IPHONEACCEV={report}"), "ag_port=0")
    told = [] if percent is None else [f"ag_battery {PORT} {percent}"]
    assert steps[5].calls == [*told, line(f"AT+IPHONEACCEV={report}"), write("OK")]
    assert steps[6].group("ag")["battery_known"] == ("no" if percent is None else "yes")


def test_a_command_split_over_packets_and_two_in_one_packet_are_each_answered_once(hfp):
    steps = steps_of(hfp, f"ag_open={PORT},{DEVICE}", ag_data(PORT, b"AT+VG"), ag_data(PORT, b"S=3\r\n"),
                     ag_data(PORT, b"  AT+NREC=0\rAT+CLIP=1\r"), ag_data(PORT, b"\r\r"))
    assert steps[1].calls == []
    assert steps[2].calls == [line("AT+VGS=3"), write("OK")]
    assert steps[3].calls == [line("AT+NREC=0"), write("OK"), line("AT+CLIP=1"), write("OK")]
    assert steps[4].calls == []


def test_a_line_too_long_is_dropped_and_answered_error(hfp):
    steps = steps_of(hfp, f"ag_open={PORT},{DEVICE}", ag_data(PORT, b"AT+" + b"A" * 200 + b"\r"), command("AT+CLIP=1"))
    assert steps[1].calls[-1] == write("ERROR") and "unknown" in steps[1].calls[0]
    assert steps[2].calls == [line("AT+CLIP=1"), write("OK")]


@pytest.mark.covers("ag_closed", "ag_port", "AG_NOTICE_ENDED")
def test_a_port_that_closes_is_forgotten_and_said_to_have_ended_when_it_was_established(hfp):
    steps = steps_of(hfp, *slc(HF_PLAIN), f"ag_closed={PORT}", "ag_port=0", command("AT+CLIP=1"),
                     f"ag_open={PORT},{DEVICE}", f"ag_closed={PORT}")
    assert steps[5].calls == [f"ag_notify {PORT} ended"]
    assert steps[6].group("ag") == {"found": "no"}
    assert steps[7].calls == []
    assert steps[9].calls == []


def test_more_ports_than_the_gateway_serves_are_refused(hfp):
    steps = steps_of(hfp, "ag_open=1,1", "ag_open=2,2", "ag_open=3,3")
    assert [step.result for step in steps] == ["accepted", "accepted", "refused"]


# Records ---------------------------------------------------------------------------------------------------------------


@pytest.mark.covers("ag_record")
def test_the_record_is_the_gateways_with_its_server_channel(hfp):
    steps = steps_of(hfp, "record=1", "record=1,20")
    record = attributes(steps[0].record)
    assert record == {0x0001: [("uuid", 0x111F), ("uuid", 0x1203)],
                      0x0004: [[("uuid", 0x0100)], [("uuid", 0x0003), 1]],
                      0x0009: [[("uuid", 0x111E), 0x0109]],
                      0x0301: 0,
                      0x0311: 0}
    assert steps[1].facts["record.length"] == "0"


def element(kind: int, body: bytes) -> bytes:
    """A data element with a one-octet length when it is a sequence (SDP 3.2)."""
    if kind == 6:
        return bytes([kind << 3 | 5, len(body)]) + body
    size = {1: 0, 2: 1, 4: 2}[len(body)]
    return bytes([kind << 3 | size]) + body


def uint(value: int, size: int) -> bytes:
    return element(1, value.to_bytes(size, "big"))


def uuid(value: int) -> bytes:
    return element(3, value.to_bytes(2, "big"))


def sequence(*items: bytes) -> bytes:
    return element(6, b"".join(items))


def hands_free_record(channel: int | None) -> bytes:
    """An attribute list as the Sly Essb's Hands-Free record: classes, protocols, profile, features."""
    protocols = [sequence(uuid(0x0100))]
    if channel is not None:
        protocols.append(sequence(uuid(0x0003), uint(channel, 1)))
    return sequence(uint(0x0001, 2), sequence(uuid(0x111E), uuid(0x1203)),
                    uint(0x0004, 2), sequence(*protocols),
                    uint(0x0009, 2), sequence(sequence(uuid(0x111E), uint(0x0107, 2))),
                    uint(0x0311, 2), uint(0x009F, 2))


@pytest.mark.covers("ag_record_channel")
def test_the_server_channel_is_read_from_a_hands_free_record(hfp):
    steps = steps_of(hfp, f"record_channel={sequence(hands_free_record(3)).hex()}",
                     f"record_channel={sequence(hands_free_record(None), hands_free_record(5)).hex()}",
                     f"record_channel={sequence(hands_free_record(None)).hex()}",
                     f"record_channel={sequence(hands_free_record(3))[:-6].hex()}")
    assert [step.result for step in steps] == ["3", "5", "0", "0"]
