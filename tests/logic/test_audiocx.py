# SPDX-License-Identifier: MPL-2.0
"""What the audio service tells programs and when it reads the battery, and HaraldAudioCX's players, through
LogicAudioCx (tests/logic/audiocx.c): the subscribers of audio/notify.c, the schedule of audio/battery.c and the
players' file of audiocx/players.c."""
import pytest

pytestmark = pytest.mark.logic

SINK, STREAM, VOLUME, BUTTON, BATTERY, SIGNAL, CLOSING = 1, 2, 4, 8, 16, 32, 64
HELD = 4            # NOTIFY_HELD
BUTTONS = 8         # NOTIFY_BUTTONS
SUBSCRIBERS = 4     # NOTIFY_SUBSCRIBERS
NONE = 255          # NOTIFY_NONE, PLAYERS_NONE

IDLE, WAITING, QUERYING, CONNECTING, READING, CLOSING_STATE = range(6)
FIRST_MS = 8000
INTERVAL_MS = 600000
RETRY_MS = 120000
SETUP_MS = 30000
READ_MS = 10000
LINGER_MS = 1500
FOREVER = 4294967295

PLAY, PAUSE, STOP, NEXT, PREVIOUS, TOGGLE, MUTE, NO_COMMAND = range(8)
OP_PLAY, OP_STOP, OP_PAUSE, OP_FORWARD, OP_BACKWARD, OP_VOLUME_UP = 0x44, 0x45, 0x46, 0x4B, 0x4C, 0x41


def calls(step) -> list[str]:
    """What the parts called during a step."""
    return [step[f"call.{index}"] for index in range(int(step["calls"]))]


def hexed(text: str) -> str:
    """A text as a step takes it."""
    return text.encode("latin-1").hex()


def written(step) -> str:
    """The text a write step printed, from its pieces."""
    pieces = [step[f"hex.{index}"] for index in range(int(step["hex.pieces"]))]
    return bytes.fromhex("".join(pieces)).decode("latin-1")


# Subscribers -------------------------------------------------------------------------------------------------------


@pytest.mark.covers("notify_init", "notify_subscribe", "notify_changed", "NotifyOps.send", "notify_out")
def test_a_subscriber_is_told_of_what_it_asked_for_and_of_nothing_else(audiocx):
    steps = audiocx(f"subscribe=100,{VOLUME | BATTERY}", f"changed={VOLUME}", f"changed={STREAM}",
                    f"changed={BATTERY | SIGNAL}")
    assert steps[0]["index"] == "0"
    assert calls(steps[1]) == [f"send 0 0 {VOLUME} 0 0"]
    assert calls(steps[2]) == []
    assert calls(steps[3]) == [f"send 0 1 {BATTERY} 0 0"]
    assert steps[3]["out"] == "2"


@pytest.mark.covers("notify_subscribe", "notify_wanted")
def test_subscribing_again_changes_what_is_asked_for_and_takes_no_second_place(audiocx):
    steps = audiocx(f"subscribe=100,{VOLUME}", f"subscribe=100,{SIGNAL}", f"changed={VOLUME}", f"changed={SIGNAL}")
    assert [steps[0]["index"], steps[1]["index"]] == ["0", "0"]
    assert steps[1]["wanted"] == str(SIGNAL)
    assert calls(steps[2]) == []
    assert calls(steps[3]) == [f"send 0 0 {SIGNAL} 0 0"]


@pytest.mark.covers("notify_subscribe")
def test_there_is_room_for_four_subscribers_and_none_for_a_key_of_zero(audiocx):
    steps = audiocx(*[f"subscribe={key},{VOLUME}" for key in (1, 2, 3, 4, 5, 0)])
    assert [step["index"] for step in steps] == ["0", "1", "2", "3", str(NONE), str(NONE)]


@pytest.mark.covers("notify_changed", "notify_returned")
def test_changes_while_every_message_is_out_are_kept_and_told_as_one_event(audiocx):
    fill = [f"changed={VOLUME}"] * HELD
    steps = audiocx(f"subscribe=7,{VOLUME | BATTERY | SIGNAL}", *fill, f"changed={BATTERY}", f"changed={SIGNAL}",
                    "returned=0,2")
    assert [calls(step) for step in steps[1:1 + HELD]] == [[f"send 0 {slot} {VOLUME} 0 0"] for slot in range(HELD)]
    assert calls(steps[HELD + 1]) == [] and calls(steps[HELD + 2]) == []
    assert calls(steps[HELD + 3]) == [f"send 0 2 {BATTERY | SIGNAL} 0 0"]
    assert steps[HELD + 3]["out"] == str(HELD)


@pytest.mark.covers("notify_button")
def test_each_button_is_its_own_event_in_order_before_the_changes_kept(audiocx):
    fill = [f"changed={VOLUME}"] * HELD
    steps = audiocx(f"subscribe=7,{VOLUME | BUTTON}", *fill, f"button={OP_PAUSE},1", f"changed={VOLUME}",
                    f"button={OP_PAUSE},0", "returned=0,0", "returned=0,1", "returned=0,3")
    after = steps[HELD + 4:]
    assert calls(after[0]) == [f"send 0 0 {BUTTON} {OP_PAUSE} 1"]
    assert calls(after[1]) == [f"send 0 1 {BUTTON} {OP_PAUSE} 0"]
    assert calls(after[2]) == [f"send 0 3 {VOLUME} 0 0"]


@pytest.mark.covers("notify_button")
def test_a_button_goes_only_to_those_that_asked_for_buttons(audiocx):
    steps = audiocx(f"subscribe=1,{VOLUME}", f"subscribe=2,{BUTTON}", f"button={OP_PLAY},1")
    assert calls(steps[2]) == [f"send 1 0 {BUTTON} {OP_PLAY} 1"]


@pytest.mark.covers("notify_button")
def test_with_eight_buttons_kept_one_more_drops_the_oldest(audiocx):
    fill = [f"changed={VOLUME}"] * HELD
    presses = [f"button={0x40 + index},1" for index in range(BUTTONS + 1)]
    steps = audiocx(f"subscribe=7,{VOLUME | BUTTON}", *fill, *presses, "returned=0,0")
    assert calls(steps[-1]) == [f"send 0 0 {BUTTON} {0x41} 1"]


@pytest.mark.covers("notify_unsubscribe", "notify_returned")
def test_a_subscriber_that_left_is_sent_nothing_more_and_its_place_is_free_once_its_messages_are_back(audiocx):
    steps = audiocx(f"subscribe=7,{VOLUME}", f"changed={VOLUME}", "unsubscribe=7", f"changed={VOLUME}",
                    *[f"subscribe={key},{VOLUME}" for key in (1, 2, 3, 4)], "returned=0,0", f"subscribe=4,{VOLUME}")
    assert steps[2]["known"] == "yes"
    assert calls(steps[3]) == []
    assert [step["index"] for step in steps[4:8]] == ["1", "2", "3", str(NONE)]
    assert steps[8]["out"] == "0"
    assert steps[9]["index"] == "0"


@pytest.mark.covers("notify_unsubscribe")
def test_unsubscribing_what_never_subscribed_is_refused(audiocx):
    steps = audiocx("unsubscribe=9", f"subscribe=7,{VOLUME}", "unsubscribe=9", "unsubscribe=0")
    assert [steps[0]["known"], steps[2]["known"], steps[3]["known"]] == ["no", "no", "no"]


@pytest.mark.covers("notify_changed", "notify_out")
def test_the_closing_event_goes_to_everyone_whatever_was_asked_and_ends_the_subscriptions(audiocx):
    steps = audiocx(f"subscribe=1,{VOLUME}", f"subscribe=2,{BUTTON}", f"changed={CLOSING}", f"changed={VOLUME}",
                    "returned=0,0", "returned=1,0")
    assert calls(steps[2]) == [f"send 0 0 {CLOSING} 0 0", f"send 1 0 {CLOSING} 0 0"]
    assert calls(steps[3]) == []
    assert [steps[2]["out"], steps[5]["out"], steps[5]["wanted"]] == ["2", "0", "0"]


@pytest.mark.covers("notify_changed", "notify_returned")
def test_a_subscriber_holding_every_message_still_gets_the_closing_event_when_one_is_back(audiocx):
    fill = [f"changed={VOLUME}"] * HELD
    steps = audiocx(f"subscribe=1,{VOLUME | BUTTON}", *fill, f"button={OP_PLAY},1", f"changed={CLOSING}",
                    "returned=0,1")
    assert calls(steps[-2]) == []
    assert calls(steps[-1]) == [f"send 0 1 {CLOSING} 0 0"]


@pytest.mark.covers("notify_returned")
def test_a_message_that_is_nobodys_is_passed_over(audiocx):
    steps = audiocx(f"returned={SUBSCRIBERS},0", f"returned=0,{HELD}")
    assert [calls(step) for step in steps] == [[], []]


# The battery reading's schedule ------------------------------------------------------------------------------------


def reading(device: int = 5, server: int = 3) -> list[str]:
    """The steps up to an established connection with a device."""
    return [f"device={device}", f"time={FIRST_MS}", f"channel={server}", f"established={device}"]


@pytest.mark.covers("battery_init", "battery_wait", "battery_reading")
def test_without_a_device_nothing_is_timed(audiocx):
    steps = audiocx("time=1000")
    assert [steps[0]["state"], steps[0]["wait"], steps[0]["reading"]] == [str(IDLE), str(FOREVER), "no"]


@pytest.mark.covers("battery_device", "battery_time", "battery_wait", "BatteryOps.query")
def test_the_first_reading_begins_eight_seconds_after_the_sink_connected_with_the_query(audiocx):
    steps = audiocx("device=5", f"time={FIRST_MS - 1}", f"time={FIRST_MS}")
    assert [steps[0]["state"], steps[0]["wait"]] == [str(WAITING), str(FIRST_MS)]
    assert calls(steps[1]) == [] and steps[1]["wait"] == "1"
    assert calls(steps[2]) == ["query 5"]
    assert [steps[2]["state"], steps[2]["reading"], steps[2]["wait"]] == [str(QUERYING), "yes", str(SETUP_MS)]


@pytest.mark.covers("battery_channel", "BatteryOps.connect", "battery_established")
def test_the_record_gives_the_channel_that_is_connected_to(audiocx):
    steps = audiocx(*reading())
    assert calls(steps[2]) == ["connect 5 3"]
    assert [steps[2]["state"], steps[2]["server"]] == [str(CONNECTING), "3"]
    assert [steps[3]["state"], steps[3]["wait"]] == [str(READING), str(READ_MS)]


@pytest.mark.covers("battery_level", "battery_time", "BatteryOps.disconnect", "battery_closed")
def test_a_level_is_kept_and_the_connection_is_closed_when_the_linger_ends(audiocx):
    now = FIRST_MS + 500
    steps = audiocx(*reading(), f"time={now}", "level=5,89,2", f"time={now + LINGER_MS - 1}", f"time={now + LINGER_MS}",
                    "closed=5")
    assert [steps[5]["told"], steps[5]["percent"], steps[5]["source"]] == ["yes", "89", "2"]
    assert [steps[5]["state"], steps[5]["wait"]] == [str(CLOSING_STATE), str(LINGER_MS)]
    assert calls(steps[6]) == []
    assert calls(steps[7]) == ["disconnect 5"]
    assert [steps[7]["state"], steps[7]["wait"], steps[7]["reading"]] == [str(WAITING), str(INTERVAL_MS), "no"]
    assert [steps[8]["state"], steps[8]["told"], steps[8]["percent"]] == [str(WAITING), "yes", "89"]


@pytest.mark.covers("battery_level")
def test_a_device_that_tells_its_level_twice_is_heard_out_and_the_last_one_counts(audiocx):
    steps = audiocx(*reading(), "level=5,100,1", f"time={FIRST_MS + 1000}", "level=5,90,2",
                    f"time={FIRST_MS + 1000 + LINGER_MS}")
    assert calls(steps[5]) == []
    assert [steps[6]["percent"], steps[6]["source"], steps[6]["wait"]] == ["90", "2", str(LINGER_MS)]
    assert calls(steps[7]) == ["disconnect 5"]


@pytest.mark.covers("battery_time", "battery_channel")
def test_the_next_reading_connects_at_once_the_channel_being_known(audiocx):
    closed = FIRST_MS + LINGER_MS
    steps = audiocx(*reading(), "level=5,89,2", f"time={closed}", "closed=5", f"time={closed + INTERVAL_MS}")
    assert calls(steps[-1]) == ["connect 5 3"]
    assert steps[-1]["state"] == str(CONNECTING)


@pytest.mark.covers("battery_interval")
def test_the_interval_can_be_set(audiocx):
    steps = audiocx("interval=60000", *reading(), "level=5,89,2", f"time={FIRST_MS + LINGER_MS}")
    assert steps[-1]["wait"] == "60000"


@pytest.mark.covers("battery_time")
def test_a_connection_that_tells_no_level_is_closed_after_ten_seconds_and_tried_again_later(audiocx):
    steps = audiocx(*reading(), f"time={FIRST_MS + READ_MS}")
    assert calls(steps[-1]) == ["disconnect 5"]
    assert [steps[-1]["state"], steps[-1]["wait"], steps[-1]["told"]] == [str(WAITING), str(RETRY_MS), "no"]


@pytest.mark.covers("battery_time", "battery_channel")
def test_a_query_never_answered_or_without_a_channel_is_tried_again_later(audiocx):
    silent = audiocx("device=5", f"time={FIRST_MS}", f"time={FIRST_MS + SETUP_MS}")
    assert calls(silent[2]) == [] and [silent[2]["state"], silent[2]["wait"]] == [str(WAITING), str(RETRY_MS)]
    none = audiocx("device=5", f"time={FIRST_MS}", "channel=0")
    assert calls(none[2]) == [] and [none[2]["state"], none[2]["wait"]] == [str(WAITING), str(RETRY_MS)]


@pytest.mark.covers("battery_time", "BatteryOps.query", "BatteryOps.connect")
def test_a_query_that_cannot_be_made_is_asked_again_a_second_later_and_a_refused_connection_later(audiocx):
    steps = audiocx("refuse=1,1", "device=5", f"time={FIRST_MS}", "refuse=0,1", f"time={FIRST_MS + 1000}", "channel=3")
    assert calls(steps[2]) == ["query 5"] and [steps[2]["state"], steps[2]["wait"]] == [str(WAITING), "1000"]
    assert calls(steps[4]) == ["query 5"] and steps[4]["state"] == str(QUERYING)
    assert calls(steps[5]) == ["connect 5 3"]
    assert [steps[5]["state"], steps[5]["wait"], steps[5]["reading"]] == [str(WAITING), str(RETRY_MS), "no"]


@pytest.mark.covers("battery_closed")
def test_a_connection_that_fails_or_closes_before_its_level_is_tried_again_later(audiocx):
    failed = audiocx("device=5", f"time={FIRST_MS}", "channel=3", "closed=5")
    assert [failed[3]["state"], failed[3]["wait"]] == [str(WAITING), str(RETRY_MS)]
    closed = audiocx(*reading(), "closed=5")
    assert [closed[4]["state"], closed[4]["wait"]] == [str(WAITING), str(RETRY_MS)]


@pytest.mark.covers("battery_established", "battery_level")
def test_a_connection_the_device_opened_is_a_reading_like_ours(audiocx):
    steps = audiocx("device=5", "established=5", "level=5,70,1", f"time={LINGER_MS}")
    assert steps[1]["state"] == str(READING)
    assert calls(steps[3]) == ["disconnect 5"]
    assert [steps[3]["percent"], steps[3]["wait"]] == ["70", str(INTERVAL_MS)]


@pytest.mark.covers("battery_established", "battery_level", "battery_closed")
def test_what_another_device_does_changes_nothing(audiocx):
    steps = audiocx("device=5", "established=6", "level=6,40,1", "closed=6", "established=0", "level=0,40,1")
    assert all(step["state"] == str(WAITING) and step["told"] == "no" for step in steps)


@pytest.mark.covers("battery_refresh")
def test_a_program_that_wants_the_level_now_makes_the_waiting_reading_due(audiocx):
    steps = audiocx("device=5", "refresh=0", "time=0", "refresh=0")
    assert steps[1]["wait"] == "0"
    assert calls(steps[2]) == ["query 5"]
    assert steps[3]["wait"] == str(SETUP_MS)


@pytest.mark.covers("battery_device", "BatteryOps.disconnect")
def test_the_sink_going_closes_what_is_open_and_keeps_the_level_for_when_it_is_back(audiocx):
    steps = audiocx(*reading(), "level=5,89,2", "device=0", "device=5", f"time={FIRST_MS * 2}")
    assert calls(steps[5]) == ["disconnect 5"]
    assert [steps[5]["state"], steps[5]["wait"]] == [str(IDLE), str(FOREVER)]
    assert [steps[6]["state"], steps[6]["told"], steps[6]["percent"], steps[6]["wait"]] == [
        str(WAITING), "yes", "89", str(FIRST_MS)]
    assert calls(steps[7]) == ["connect 5 3"]


@pytest.mark.covers("battery_device")
def test_another_sink_starts_unknown_and_is_asked_for_its_own_channel(audiocx):
    steps = audiocx(*reading(), "level=5,89,2", "device=6", "device=6", f"time={FIRST_MS * 2}")
    assert calls(steps[5]) == ["disconnect 5"]
    assert [steps[5]["told"], steps[5]["server"]] == ["no", "0"]
    assert calls(steps[6]) == []
    assert calls(steps[7]) == ["query 6"]


# Players -----------------------------------------------------------------------------------------------------------


@pytest.mark.covers("players_defaults")
def test_two_players_are_known_without_a_file(audiocx):
    steps = audiocx("defaults=0")
    assert steps[0]["players"] == "2"
    assert steps[0]["player.0"] == "LumiAMP LUMIAMP RESUME|PAUSE|STOP|NEXT|PREV|PAUSETOGGLE|MUTE TOGGLE"
    assert steps[0]["player.1"] == "AmigaAMP AMIGAAMP PLAY|PAUSE|STOP|NEXT|PREVIOUS|PAUSE|"


@pytest.mark.covers("players_parse")
def test_a_line_is_a_name_a_port_and_commands_by_key_in_any_case_and_order(audiocx):
    file = "; mine\n\nPlayer  PORT.1\tpause=HALT Play=GO\r\nOther OTHER\n"
    steps = audiocx(f"parse={hexed(file)}")
    assert steps[0]["count"] == "2"
    assert steps[0]["player.0"] == "Player PORT.1 GO|HALT|||||"
    assert steps[0]["player.1"] == "Other OTHER ||||||"


@pytest.mark.covers("players_parse")
def test_a_command_with_blanks_goes_in_double_quotes(audiocx):
    steps = audiocx(f"parse={hexed('P Q NEXT=\"SKIP 1\" STOP=\"\"')}")
    assert steps[0]["player.0"] == "P Q |||SKIP 1|||"


@pytest.mark.covers("players_parse")
@pytest.mark.parametrize("line", ["OnlyAName", "P Q JUMP=UP", "P Q PLAY", "N" * 24 + " Q", "P " + "Q" * 32,
                                  "P Q PLAY=" + "C" * 48])
def test_a_line_that_does_not_read_is_left_out_and_the_next_is_still_read(audiocx, line):
    steps = audiocx(f"parse={hexed(line + chr(10) + 'Good PORT STOP=S')}")
    assert steps[0]["count"] == "1"
    assert steps[0]["player.0"] == "Good PORT ||S||||"


@pytest.mark.covers("players_parse")
def test_the_longest_name_port_and_command_that_fit_are_taken(audiocx):
    line = "N" * 23 + " " + "Q" * 31 + " PLAY=" + "C" * 47
    steps = audiocx(f"parse={hexed(line)}")
    assert steps[0]["player.0"] == "N" * 23 + " " + "Q" * 31 + " " + "C" * 47 + "||||||"


@pytest.mark.covers("players_parse")
def test_at_most_eight_players_are_kept_and_an_empty_file_has_none(audiocx):
    many = "".join(f"P{index} PORT{index}\n" for index in range(10))
    steps = audiocx(f"parse={hexed(many)}", "parse=")
    assert [steps[0]["count"], steps[0]["player.7"], steps[1]["count"]] == ["8", "P7 PORT7 ||||||", "0"]


@pytest.mark.covers("players_write", "players_parse")
def test_the_players_written_as_a_file_read_back_the_same(audiocx):
    first = audiocx("defaults=0", "write=1200")
    text = written(first[1])
    assert text.startswith("; ") and first[1]["length"] == str(len(text))
    lumiamp = ('LumiAMP LUMIAMP PLAY=RESUME PAUSE=PAUSE STOP=STOP NEXT=NEXT PREVIOUS=PREV TOGGLE=PAUSETOGGLE '
               'MUTE="MUTE TOGGLE"\n')
    assert lumiamp in text
    again = audiocx(f"parse={hexed(text)}")
    assert [again[0]["player.0"], again[0]["player.1"]] == [first[0]["player.0"], first[0]["player.1"]]


@pytest.mark.covers("players_write")
def test_a_command_with_blanks_is_written_in_quotes_and_a_file_that_does_not_fit_is_not_written(audiocx):
    steps = audiocx(f"parse={hexed('P Q NEXT=\"SKIP 1\"')}", "write=1200", "write=20")
    text = written(steps[1])
    assert text.endswith('P Q NEXT="SKIP 1"\n')
    whole = len(text)
    assert steps[2]["length"] == "0"
    edge = audiocx(f"parse={hexed('P Q NEXT=\"SKIP 1\"')}", f"write={whole + 1}", f"write={whole}")
    assert [edge[1]["length"], edge[2]["length"]] == [str(whole), "0"]


@pytest.mark.covers("players_find")
def test_a_player_is_found_by_its_whole_name_in_any_case(audiocx):
    steps = audiocx("defaults=0", f"find={hexed('amigaamp')}", f"find={hexed('LumiAMP')}", f"find={hexed('Lumi')}",
                    f"find={hexed('LumiAMP2')}", "find=")
    assert [step["index"] for step in steps[1:]] == ["1", "0", str(NONE), str(NONE), str(NONE)]


@pytest.mark.covers("players_command")
def test_five_buttons_have_a_command_and_the_others_none(audiocx):
    operations = [OP_PLAY, OP_PAUSE, OP_STOP, OP_FORWARD, OP_BACKWARD, OP_VOLUME_UP, 0]
    steps = audiocx(*[f"command={operation}" for operation in operations])
    assert [int(step["command"]) for step in steps] == [PLAY, PAUSE, STOP, NEXT, PREVIOUS, NO_COMMAND, NO_COMMAND]


@pytest.mark.covers("players_text")
def test_a_button_gives_the_players_command_or_none_when_it_has_none(audiocx):
    steps = audiocx(f"parse={hexed('P Q PLAY=GO')}", f"text=0,{OP_PLAY}", f"text=0,{OP_PAUSE}",
                    f"text=0,{OP_VOLUME_UP}")
    assert [steps[1]["known"], steps[1]["text"]] == ["yes", "GO"]
    assert [steps[2]["known"], steps[3]["known"]] == ["no", "no"]


@pytest.mark.covers("players_text")
def test_play_and_pause_of_the_speaker_are_the_toggle_of_a_player_that_has_one(audiocx):
    steps = audiocx(f"parse={hexed('P Q PLAY=GO PAUSE=HALT TOGGLE=FLIP STOP=END')}", f"text=0,{OP_PLAY}",
                    f"text=0,{OP_PAUSE}", f"text=0,{OP_STOP}")
    assert [step["text"] for step in steps[1:]] == ["FLIP", "FLIP", "END"]
    apart = audiocx(f"parse={hexed('P Q PLAY=GO PAUSE=HALT')}", f"text=0,{OP_PLAY}", f"text=0,{OP_PAUSE}")
    assert [step["text"] for step in apart[1:]] == ["GO", "HALT"]


@pytest.mark.covers("players_action")
def test_a_player_has_a_command_for_what_is_asked_of_it_or_none(audiocx):
    steps = audiocx("defaults=0", f"action=0,{TOGGLE}", f"action=0,{MUTE}", f"action=0,{PREVIOUS}",
                    f"action=1,{TOGGLE}", f"action=1,{MUTE}", f"action=0,{NO_COMMAND}")
    assert [step["text"] for step in steps[1:5]] == ["PAUSETOGGLE", "MUTE TOGGLE", "PREV", "PAUSE"]
    assert [steps[5]["known"], steps[6]["known"]] == ["no", "no"]


@pytest.mark.covers("view_signal_percent")
def test_the_signal_bar_is_a_third_a_level(audiocx):
    steps = audiocx("signal=0", "signal=1", "signal=2", "signal=3", "signal=9")
    assert [step["bar"] for step in steps] == ["0", "33", "66", "100", "100"]


@pytest.mark.covers("view_volume_percent", "view_volume_from_percent")
def test_a_volume_and_its_percentage_round_to_the_nearest_and_go_back_and_forth(audiocx):
    volumes = audiocx(*(f"volume={volume}" for volume in range(128)), "volume=200")
    assert [int(step["bar"]) for step in volumes[:128]] == [int(v * 100 / 127 + 0.5) for v in range(128)]
    assert volumes[128]["bar"] == "100"
    back = audiocx(*(f"percent={percent}" for percent in range(101)), "percent=150")
    assert [int(step["volume"]) for step in back[:101]] == [int(p * 127 / 100 + 0.5) for p in range(101)]
    assert back[101]["volume"] == "127"
    there = audiocx(*(f"volume={step['volume']}" for step in back[:101]))
    assert [int(step["bar"]) for step in there] == list(range(101))
