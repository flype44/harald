# SPDX-License-Identifier: MPL-2.0
"""The player (audio/player.c) through LogicPlayer (tests/logic/player.c): sound goes in, the media packets the
platform's send function was handed come out. The packets are read with the references of avdtpsupport.py (the
media header, AVDTP 7.2.1 and A2DP 4.3.4) and sbcsupport.py (the SBC frames, their length by A2DP B.9, the
decoder), and the sound that comes out of them is judged against the sound that went in."""
import pytest

import sbcsupport as ref
from sbcsupport import Config

from playersupport import (CHANNEL, FRAMES_MAX, GAIN_FULL, HEADER, PACKET_MAX, PAYLOAD_TYPE, QUEUE, RTP_VERSION,
                           TONE_SNR, attempts, decoded, delivered, feed, frame_length, frames_per_packet,
                           packet_sound, rms, samples, start, tone_snr, tones)

pytestmark = pytest.mark.logic

JOINT = Config(44100, 16, 8, "joint", "loudness", 53)     # Table 4.7's high quality: 119 octets a frame
MONO = Config(48000, 16, 8, "mono", "loudness", 18)       # Table 4.7: 44 octets
MTU = 672                                                 # five of JOINT's frames a packet
ONE_FRAME_MTU = HEADER + frame_length(JOINT)              # the smallest MTU that takes JOINT's frame
STREAMS = [
    JOINT,
    Config(48000, 16, 8, "joint", "loudness", 51),
    MONO,
    Config(44100, 16, 8, "mono", "loudness", 31),
    Config(44100, 8, 4, "stereo", "snr", 30),
    Config(48000, 12, 8, "dual", "loudness", 40),
    Config(44100, 4, 4, "mono", "snr", 8),
]


def sound_of(config: Config, mtu: int, packets: int) -> list[list[int]]:
    """Tones for @packets whole packets of a stream."""
    return tones(packet_sound(config, mtu, packets), config.frequency)


# The stream's configuration -----------------------------------------------------------------------------------------


@pytest.mark.covers("player_init", "player_start")
@pytest.mark.parametrize("config", STREAMS, ids=lambda config: f"{config.mode}-{config.frequency}-{config.blocks}")
@pytest.mark.parametrize("mtu", [ONE_FRAME_MTU, 300, MTU, 895, PACKET_MAX, 1500, 6000])
def test_a_streams_configuration_gives_the_frame_size_the_samples_and_the_frames_a_packet_the_formulas_give(player,
                                                                                                           config, mtu):
    steps = player(start(config, mtu))
    if frames_per_packet(config, mtu) == 0:
        assert not steps[0].accepted
        return
    assert steps[0].accepted and steps[0].active
    assert steps[0].number("frame_size") == frame_length(config)
    assert steps[0].number("frame_samples") == config.samples
    assert steps[0].number("per_packet") == frames_per_packet(config, mtu)


@pytest.mark.covers("player_start")
def test_a_packet_is_never_made_longer_than_the_player_packet_maximum_whatever_the_mtu(player):
    steps = player(start(JOINT, 5000), *feed(sound_of(JOINT, 5000, 2)))
    assert steps[0].number("per_packet") == (PACKET_MAX - HEADER) // frame_length(JOINT)
    assert [packet.length for packet in delivered(steps)] == [HEADER + steps[0].number("per_packet") * 119] * 2
    assert all(packet.length <= PACKET_MAX for packet in delivered(steps))


@pytest.mark.covers("player_start")
def test_a_stream_of_tiny_frames_puts_no_more_than_fifteen_in_a_packet(player):
    config = Config(44100, 4, 4, "mono", "snr", 8)
    steps = player(start(config, 5000), *feed(sound_of(config, 5000, 2)))
    assert frame_length(config) == 10 and steps[0].number("per_packet") == FRAMES_MAX
    packets = delivered(steps)
    assert len(packets) == 2 and all(packet.header["frames"] == FRAMES_MAX for packet in packets)


@pytest.mark.covers("player_start")
def test_a_frame_that_does_not_fit_the_mtu_is_refused_and_one_octet_more_room_takes_it(player):
    steps = player(start(JOINT, ONE_FRAME_MTU - 1), start(JOINT, ONE_FRAME_MTU))
    assert not steps[0].accepted and not steps[0].active
    assert steps[1].accepted and steps[1].active and steps[1].number("per_packet") == 1


@pytest.mark.covers("player_start", "player_samples")
@pytest.mark.parametrize("mtu", [0, 1, HEADER, HEADER + 1])
def test_an_mtu_that_has_room_for_the_headers_only_is_refused_and_no_sound_is_taken(player, mtu):
    steps = player(start(JOINT, mtu), *feed(sound_of(JOINT, ONE_FRAME_MTU, 1)))
    assert not steps[0].accepted and not steps[0].active
    assert steps[1].number("carried") == 0 and steps[1].number("calls") == 0


@pytest.mark.covers("player_start")
@pytest.mark.parametrize("config", [JOINT.with_bitpool(251), JOINT.with_bitpool(1), Config(44100, 5, 8, "joint", "loudness", 53),
                                    Config(44100, 16, 6, "joint", "loudness", 53)],
                         ids=["bitpool-251", "bitpool-1", "blocks-5", "subbands-6"])
def test_a_configuration_the_encoder_does_not_take_is_refused(player, config):
    steps = player(start(config, MTU))
    assert not steps[0].accepted and not steps[0].active


@pytest.mark.covers("player_start", "player_samples")
def test_a_stream_at_48_khz_is_encoded_at_48_khz_and_any_other_rate_at_44_1(player):
    for rate, frequency in ((48000, 48000), (44100, 44100), (32000, 44100)):
        config = Config(frequency, 16, 8, "joint", "loudness", 53)
        steps = player(f"start={rate},{MTU},16,8,3,0,53", *feed(sound_of(config, MTU, 1)))
        parsed = ref.parse(delivered(steps)[0].frames(config)[0])
        assert parsed.config.frequency == frequency


# Sound shorter than a frame --------------------------------------------------------------------------------------


@pytest.mark.covers("player_start", "player_samples")
def test_sound_shorter_than_a_frame_sends_nothing_and_is_carried_into_the_next_call(player):
    samples_a_frame = JOINT.samples
    sound = tones(samples_a_frame)
    steps = player(start(JOINT, ONE_FRAME_MTU), samples([channel[:samples_a_frame - 1] for channel in sound]),
                   samples([channel[samples_a_frame - 1:] for channel in sound]))
    assert steps[1].number("carried") == samples_a_frame - 1 and steps[1].number("calls") == 0
    assert steps[1].number("sent") == 0 and steps[1].number("queued") == 0
    assert steps[2].number("carried") == 0 and len(steps[2].packets) == 1


@pytest.mark.covers("player_start", "player_samples")
def test_the_packets_are_the_same_however_the_sound_is_cut_into_calls(player):
    sound = tones(4 * JOINT.samples)
    whole = player(start(JOINT, ONE_FRAME_MTU), *feed(sound))
    cuts = [1, 7, 100, 129, 3]
    pieces, taken = [], 0
    while taken < len(sound[0]):
        size = min(cuts[len(pieces) % len(cuts)], len(sound[0]) - taken)
        pieces.append(samples([channel[taken:taken + size] for channel in sound]))
        taken += size
    cut = player(start(JOINT, ONE_FRAME_MTU), *pieces)
    assert len(delivered(whole)) == 4
    assert [packet.data for packet in delivered(cut)] == [packet.data for packet in delivered(whole)]
    running = 0
    for step, piece in zip(cut[1:], pieces):
        running += len(piece.split(":")[1]) // 8
        assert step.number("carried") == running % JOINT.samples


@pytest.mark.covers("player_start", "player_samples")
def test_frames_wait_in_the_packet_being_filled_until_it_has_all_it_holds(player):
    frames = 7                                  # a packet of five, then two
    steps = player(start(JOINT, MTU), *feed(tones(frames * JOINT.samples + 50)))
    assert steps[1].number("calls") == 1 and steps[1].number("sent") == 1
    assert steps[1].number("filled") == 2 and steps[1].number("carried") == 50 and steps[1].number("queued") == 0


# The packets ---------------------------------------------------------------------------------------------------------


@pytest.mark.covers("player_start", "player_samples")
@pytest.mark.parametrize("config,mtu", [(JOINT, MTU), (MONO, 335), (STREAMS[4], 895), (STREAMS[6], 100)],
                         ids=["joint", "mono", "stereo-snr", "tiny"])
def test_packets_carry_whole_frames_the_frame_count_in_the_payload_header_and_the_streams_channel(player, config, mtu):
    packets_made = 4
    steps = player(start(config, mtu), *feed(sound_of(config, mtu, packets_made)))
    frames = frames_per_packet(config, mtu)
    packets = delivered(steps)
    assert len(packets) == packets_made
    for packet in packets:
        header = packet.header
        assert packet.channel == CHANNEL and packet.result == "send"
        assert packet.length == HEADER + frames * frame_length(config) <= min(mtu, PACKET_MAX)
        assert (header["version"], header["padding"], header["extension"], header["csrc"]) == (RTP_VERSION, 0, 0, 0)
        assert header["type"] == PAYLOAD_TYPE
        assert header["frames"] == frames
        assert (header["fragmented"], header["starting"], header["last"]) == (0, 0, 0)
        assert len(packet.frames(config)) == frames


@pytest.mark.covers("player_start", "player_samples")
def test_sequence_numbers_count_up_by_one_and_timestamps_by_the_samples_of_the_frames_a_packet_holds(player):
    packets_made = 6
    steps = player(start(JOINT, MTU), *feed(sound_of(JOINT, MTU, packets_made), chunk=2 * JOINT.samples))
    headers = [packet.header for packet in delivered(steps)]
    assert len(headers) == packets_made
    first = headers[0]
    per_packet = frames_per_packet(JOINT, MTU)
    for index, header in enumerate(headers):
        assert header["sequence"] == (first["sequence"] + index) & 0xFFFF
        assert header["timestamp"] == first["timestamp"] + index * per_packet * JOINT.samples
        assert header["ssrc"] == headers[0]["ssrc"]
    assert steps[-1].number("timestamp") == first["timestamp"] + packets_made * per_packet * JOINT.samples
    assert steps[-1].number("sequence") == (first["sequence"] + packets_made) & 0xFFFF


@pytest.mark.covers("player_start", "player_samples")
def test_the_numbers_go_on_across_calls_that_do_not_end_at_a_packet(player):
    steps = player(start(JOINT, MTU), *feed(sound_of(JOINT, MTU, 4), chunk=3 * JOINT.samples + 17))
    headers = [packet.header for packet in delivered(steps)]
    assert [header["sequence"] - headers[0]["sequence"] for header in headers] == [0, 1, 2, 3]
    assert [header["timestamp"] - headers[0]["timestamp"] for header in headers] == [index * 640 for index in range(4)]


@pytest.mark.covers("player_start", "player_samples")
@pytest.mark.parametrize("config", STREAMS, ids=lambda config: f"{config.mode}-{config.frequency}-{config.blocks}")
def test_the_frames_in_the_packets_are_valid_sbc_frames_of_the_streams_configuration(player, config):
    steps = player(start(config, MTU), *feed(sound_of(config, MTU, 3), chunk=config.samples * 4))
    packets = delivered(steps)
    assert len(packets) == 3
    for packet in packets:
        for octets in packet.frames(config):
            frame = ref.parse(octets)
            assert frame.config == config
            assert frame.crc_check == frame.crc
            assert not any(frame.padding) and frame.tail == b""


@pytest.mark.covers("player_start", "player_samples")
def test_a_tone_comes_back_through_the_reference_decoder_with_a_sensible_snr(player):
    sound = sound_of(JOINT, MTU, 8)
    steps = player(start(JOINT, MTU), *feed(sound, chunk=4 * 5 * JOINT.samples))
    left, right = tone_snr(JOINT, delivered(steps), sound)
    assert left > TONE_SNR and right > TONE_SNR


@pytest.mark.covers("player_start", "player_samples")
def test_a_mono_stream_decodes_to_the_tone_it_was_given(player):
    sound = sound_of(MONO, MTU, 6)
    sound = [sound[0], sound[0]]
    steps = player(start(MONO, MTU), *feed(sound, chunk=5 * MONO.samples))
    assert tone_snr(MONO, delivered(steps), sound)[0] > TONE_SNR


# Mono, and the gain -----------------------------------------------------------------------------------------------


@pytest.mark.covers("player_start", "player_samples")
def test_a_mono_stream_gets_the_mean_of_left_and_right(player):
    mean = tones(packet_sound(MONO, MTU, 3), MONO.frequency)[0]
    uneven = [[value - 500 for value in mean], [value + 500 for value in mean]]
    same = player(start(MONO, MTU), *feed([mean, mean], chunk=4 * MONO.samples))
    mixed = player(start(MONO, MTU), *feed(uneven, chunk=4 * MONO.samples))
    assert len(delivered(mixed)) == 3
    assert [packet.data[HEADER:] for packet in delivered(mixed)] == [packet.data[HEADER:] for packet in delivered(same)]


@pytest.mark.covers("player_start", "player_samples")
def test_a_mono_stream_given_opposite_channels_makes_silence(player):
    tone = tones(packet_sound(MONO, MTU, 2), MONO.frequency)[0]
    opposed = player(start(MONO, MTU), *feed([tone, [-value for value in tone]]))
    silent = player(start(MONO, MTU), *feed([[0] * len(tone), [0] * len(tone)]))
    assert [packet.data[HEADER:] for packet in delivered(opposed)] == [packet.data[HEADER:] for packet in delivered(silent)]
    assert all(rms(channel) == 0.0 for channel in decoded(MONO, delivered(opposed)))


@pytest.mark.covers("player_start", "player_samples")
def test_full_gain_leaves_the_samples_as_they_are_and_a_larger_gain_does_the_same(player):
    sound = sound_of(JOINT, MTU, 8)
    chunk = 4 * 5 * JOINT.samples
    full = player(start(JOINT, MTU), *feed(sound, GAIN_FULL, chunk))
    more = player(start(JOINT, MTU), *feed(sound, 3 * GAIN_FULL, chunk))
    assert [packet.data for packet in delivered(more)] == [packet.data for packet in delivered(full)]
    left, right = tone_snr(JOINT, delivered(full), sound)
    assert left > TONE_SNR and right > TONE_SNR


@pytest.mark.covers("player_start", "player_samples")
@pytest.mark.parametrize("gain,shift", [(0x8000, 1), (0x4000, 2), (0x1000, 4)], ids=["half", "quarter", "sixteenth"])
def test_a_gain_below_full_scales_every_sample_by_the_fraction_it_names(player, gain, shift):
    sound = sound_of(JOINT, MTU, 4)
    scaled = [[value >> shift for value in channel] for channel in sound]
    chunk = 4 * JOINT.samples
    gained = player(start(JOINT, MTU), *feed(sound, gain, chunk))
    direct = player(start(JOINT, MTU), *feed(scaled, GAIN_FULL, chunk))
    assert len(delivered(gained)) == 4
    assert [packet.data for packet in delivered(gained)] == [packet.data for packet in delivered(direct)]


@pytest.mark.covers("player_start", "player_samples")
def test_half_gain_halves_the_decoded_amplitude(player):
    sound = sound_of(JOINT, MTU, 8)
    chunk = 4 * 5 * JOINT.samples
    full = decoded(JOINT, delivered(player(start(JOINT, MTU), *feed(sound, GAIN_FULL, chunk))))
    half = decoded(JOINT, delivered(player(start(JOINT, MTU), *feed(sound, 0x8000, chunk))))
    for channel in range(2):
        assert rms(half[channel]) / rms(full[channel]) == pytest.approx(0.5, abs=0.02)


@pytest.mark.covers("player_start", "player_samples")
def test_zero_gain_gives_silence(player):
    sound = sound_of(JOINT, MTU, 4)
    chunk = 4 * JOINT.samples
    muted = player(start(JOINT, MTU), *feed(sound, 0, chunk))
    zeros = player(start(JOINT, MTU), *feed([[0] * len(sound[0])] * 2, GAIN_FULL, chunk))
    assert [packet.data for packet in delivered(muted)] == [packet.data for packet in delivered(zeros)]
    assert all(rms(channel) == 0.0 for channel in decoded(JOINT, delivered(muted)))


# A channel that is full ------------------------------------------------------------------------------------------


@pytest.mark.covers("player_start", "player_samples", "player_writable")
def test_a_full_channel_makes_packets_wait_and_player_writable_sends_them_in_order(player):
    packets_made = 4
    steps = player(start(JOINT, ONE_FRAME_MTU), "channel=full", *feed(sound_of(JOINT, ONE_FRAME_MTU, packets_made)),
                   "channel=done", "writable", "writable")
    waiting, flushed, again = steps[2], steps[4], steps[5]
    assert waiting.number("sent") == 0 and waiting.number("queued") == packets_made
    assert [packet.result for packet in waiting.packets] == ["full"]        # one try: the first packet, refused
    assert flushed.number("sent") == packets_made and flushed.number("queued") == 0
    assert [packet.result for packet in flushed.packets] == ["send"] * packets_made
    sequences = [packet.header["sequence"] for packet in flushed.packets]
    assert sequences == [sequences[0] + index for index in range(packets_made)]
    assert flushed.packets[0].data == waiting.packets[0].data              # the refused packet is the one sent again
    assert again.number("calls") == 0 and again.number("sent") == packets_made


@pytest.mark.covers("player_start", "player_samples", "player_writable")
def test_a_channel_that_fills_up_part_way_keeps_the_rest_for_player_writable(player):
    steps = player(start(JOINT, ONE_FRAME_MTU), "answers=df", *feed(sound_of(JOINT, ONE_FRAME_MTU, 4)),
                   "channel=done", "writable")
    assert steps[2].number("sent") == 1 and steps[2].number("queued") == 3
    assert [packet.result for packet in steps[2].packets] == ["send", "full"]
    assert steps[4].number("sent") == 4 and steps[4].number("queued") == 0
    order = [packet.header["sequence"] for packet in delivered(steps)]
    assert order == [order[0] + index for index in range(4)]


@pytest.mark.covers("player_writable")
def test_player_writable_with_nothing_waiting_sends_nothing(player):
    steps = player(start(JOINT, MTU), "writable")
    assert steps[1].number("calls") == 0 and steps[1].number("sent") == 0


@pytest.mark.covers("player_writable", "player_samples")
def test_a_writable_call_that_meets_a_full_channel_again_keeps_every_packet(player):
    steps = player(start(JOINT, ONE_FRAME_MTU), "channel=full", *feed(sound_of(JOINT, ONE_FRAME_MTU, 3)),
                   "writable", "writable")
    assert steps[3].number("queued") == 3 and steps[4].number("queued") == 3 and steps[4].number("sent") == 0
    assert [packet.result for packet in steps[4].packets] == ["full"]


# The queue ----------------------------------------------------------------------------------------------------------


@pytest.mark.covers("player_start", "player_samples", "player_writable")
def test_when_more_than_the_queues_length_wait_the_oldest_is_dropped_and_counted(player):
    made = QUEUE + 8
    sound = sound_of(JOINT, ONE_FRAME_MTU, made)
    one = len(sound[0]) // made
    pieces = feed(sound, chunk=one)
    reference = player(start(JOINT, ONE_FRAME_MTU), *pieces)
    steps = player(start(JOINT, ONE_FRAME_MTU), "channel=full", *pieces, "channel=done", "writable")
    waiting = steps[2 + made - 1]
    assert [step.number("dropped") for step in steps[2:2 + made]] == [0] * QUEUE + list(range(1, 9))
    assert waiting.number("queued") == QUEUE and waiting.number("sent") == 0
    flushed = steps[-1]
    assert flushed.number("sent") == QUEUE and flushed.number("dropped") == 8 and flushed.number("queued") == 0
    everything = delivered(reference)
    assert len(everything) == made
    assert [packet.data for packet in flushed.packets] == [packet.data for packet in everything[8:]]
    assert [packet.header["sequence"] for packet in flushed.packets] == [
        everything[0].header["sequence"] + index for index in range(8, made)]


@pytest.mark.covers("player_start", "player_samples")
def test_the_queue_holds_exactly_its_length_before_it_drops_anything(player):
    steps = player(start(JOINT, ONE_FRAME_MTU), "channel=full", *feed(sound_of(JOINT, ONE_FRAME_MTU, QUEUE), chunk=128))
    assert steps[-1].number("queued") == QUEUE and steps[-1].number("dropped") == 0


@pytest.mark.covers("player_start", "player_samples")
def test_a_packet_being_filled_has_a_place_of_its_own_so_its_first_frame_drops_the_oldest_of_a_full_queue(player):
    frames = frames_per_packet(JOINT, MTU)
    steps = player(start(JOINT, MTU), "channel=full",
                   *feed(tones((QUEUE * frames) * JOINT.samples), chunk=frames * JOINT.samples),
                   *feed(tones(JOINT.samples)))
    assert steps[-2].number("queued") == QUEUE and steps[-2].number("dropped") == 0
    assert steps[-1].number("queued") == QUEUE - 1 and steps[-1].number("filled") == 1
    assert steps[-1].number("dropped") == 1


@pytest.mark.covers("player_start", "player_samples", "player_writable")
def test_a_failed_send_loses_that_packet_and_counts_it(player):
    steps = player(start(JOINT, ONE_FRAME_MTU), "answers=dxd", *feed(sound_of(JOINT, ONE_FRAME_MTU, 3)))
    step = steps[2]
    assert [packet.result for packet in step.packets] == ["send", "failed", "send"]
    assert step.number("sent") == 2 and step.number("dropped") == 1 and step.number("queued") == 0
    assert [packet.header["sequence"] - step.packets[0].header["sequence"] for packet in step.packets] == [0, 1, 2]


@pytest.mark.covers("player_start", "player_samples", "player_writable")
def test_a_failed_send_does_not_hold_back_the_packets_behind_it(player):
    steps = player(start(JOINT, ONE_FRAME_MTU), "channel=failed", *feed(sound_of(JOINT, ONE_FRAME_MTU, 3)),
                   "channel=done", "writable")
    assert steps[2].number("dropped") == 3 and steps[2].number("queued") == 0 and steps[2].number("sent") == 0
    assert steps[4].number("calls") == 0


# Stop, no stream and starting again ------------------------------------------------------------------------------


@pytest.mark.covers("player_start", "player_samples", "player_stop", "player_writable")
def test_player_stop_drops_what_waits_and_what_is_carried(player):
    sound = tones(7 * JOINT.samples + 50)
    steps = player(start(JOINT, MTU), "channel=full", *feed(sound), "stop", "channel=done", "writable")
    assert (steps[2].number("queued"), steps[2].number("filled"), steps[2].number("carried")) == (1, 2, 50)
    assert (steps[3].number("queued"), steps[3].number("filled"), steps[3].number("carried")) == (0, 0, 0)
    assert not steps[3].active
    assert steps[5].number("calls") == 0 and steps[5].number("sent") == 0


@pytest.mark.covers("player_start", "player_samples", "player_stop")
def test_sound_carried_before_a_stop_is_not_heard_after_the_next_start(player):
    short = JOINT.samples - 50
    steps = player(start(JOINT, MTU), *feed(tones(short)), "stop", start(JOINT, MTU), *feed(tones(short)))
    assert steps[1].number("carried") == short
    assert steps[4].number("carried") == short and steps[4].number("filled") == 0 and steps[4].number("calls") == 0


@pytest.mark.covers("player_samples", "player_writable")
def test_sound_without_a_stream_is_ignored(player):
    steps = player(*feed(tones(5 * JOINT.samples)), "writable")
    assert not steps[0].active
    assert all(step.number("calls") == 0 and step.number("carried") == 0 and step.number("queued") == 0
               for step in steps)


@pytest.mark.covers("player_samples", "player_stop")
def test_sound_after_a_stop_is_ignored(player):
    steps = player(start(JOINT, MTU), "stop", *feed(tones(8 * JOINT.samples)))
    assert not steps[1].active and steps[2].number("calls") == 0 and steps[2].number("carried") == 0
    assert steps[2].number("filled") == 0 and steps[2].number("queued") == 0


@pytest.mark.covers("player_samples")
def test_no_sound_at_all_takes_nothing_and_changes_nothing(player):
    steps = player(start(JOINT, MTU), "samples=0x10000:")
    assert steps[1].number("carried") == 0 and steps[1].number("calls") == 0 and steps[1].active


@pytest.mark.covers("player_start", "player_stop")
def test_a_second_start_resets_the_counters_and_the_state(player):
    made = QUEUE + 3
    sound = sound_of(JOINT, ONE_FRAME_MTU, made)
    steps = player(start(JOINT, ONE_FRAME_MTU), *feed(sound_of(JOINT, ONE_FRAME_MTU, 2)), "channel=full",
                   *feed(sound, chunk=128), feed(tones(60))[0], "channel=done",
                   start(JOINT, ONE_FRAME_MTU), *feed(sound_of(JOINT, ONE_FRAME_MTU, 1)))
    busy = steps[made + 3]
    assert busy.number("sent") == 2 and busy.number("dropped") == 3 and busy.number("queued") == QUEUE
    assert busy.number("carried") == 60
    fresh = steps[-2]
    assert fresh.accepted and fresh.active
    for name in ("sent", "dropped", "queued", "carried", "filled", "timestamp"):
        assert fresh.number(name) == 0, name
    again = steps[-1].packets
    assert len(again) == 1 and again[0].header["timestamp"] == 0
    assert steps[-1].number("sent") == 1 and steps[-1].number("dropped") == 0


@pytest.mark.covers("player_start")
def test_a_start_that_is_refused_drops_what_waited_for_the_stream_before(player):
    steps = player(start(JOINT, ONE_FRAME_MTU), "channel=full", *feed(sound_of(JOINT, ONE_FRAME_MTU, 3)),
                   start(JOINT, ONE_FRAME_MTU - 1), *feed(sound_of(JOINT, ONE_FRAME_MTU, 1)), "channel=done",
                   "writable")
    assert steps[2].number("queued") == 3
    assert not steps[3].accepted and not steps[3].active and steps[3].number("queued") == 0
    assert steps[4].number("calls") == 0 and steps[6].number("calls") == 0


@pytest.mark.covers("player_init", "player_start", "player_samples")
def test_player_init_makes_a_player_without_a_stream_and_without_what_waited(player):
    steps = player(start(JOINT, MTU), "channel=full", *feed(sound_of(JOINT, MTU, 3)), "init", "channel=done",
                   "writable", *feed(sound_of(JOINT, MTU, 1)), start(JOINT, MTU), *feed(sound_of(JOINT, MTU, 1)))
    assert steps[2].number("queued") == 3
    assert not steps[3].active and steps[3].number("queued") == 0
    assert steps[5].number("calls") == 0 and steps[6].number("calls") == 0
    assert len(steps[-1].packets) == 1 and steps[-1].packets[0].result == "send"


@pytest.mark.covers("player_start", "player_samples")
def test_every_send_goes_to_the_channel_the_stream_names(player):
    steps = player(start(JOINT, MTU), "answers=dxd", *feed(sound_of(JOINT, MTU, 3), chunk=5 * JOINT.samples))
    assert {packet.channel for packet in attempts(steps)} == {CHANNEL}
    assert [packet.result for packet in attempts(steps)] == ["send", "failed", "send"]
