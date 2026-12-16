# SPDX-License-Identifier: MPL-2.0
"""The SBC encoder (audio/sbc.c) through LogicSbc (tests/logic/sbc.c), judged by sbcsupport.py: a reference written
from A2DP 1.4.1 Appendix B alone. Frame sizes come from B.9's formula and Table 4.7, the fields from B.4 and B.5, the
CRC from B.6.1.1, the allocation from B.6.3; the frames are decoded by the reference decoder (B.6.4 to B.6.6) and
compared with the input and with a floating-point encoder from B.7.

The encoder's analysis is fixed point (sbc.h): it may differ from exact arithmetic by up to about one 16-bit sample
step (ANALYSIS_TOLERANCE), so where a decision of the specification compares a subband's samples with a power of two,
the comparison is judged only where the exact value is not that close to it."""
import math
import random
import re
from pathlib import Path

import pytest

import sbcsupport as ref
from sbcsupport import Config

pytestmark = pytest.mark.logic

ANALYSIS_TOLERANCE = 1.5     # sample steps the fixed-point subband samples may lie from exact ones (sbc.h: about 1)
FRAMES_A_STEP = 48           # LogicSbc's FRAMES_MAX
ROOT = Path(__file__).resolve().parents[2]

# Table 4.7: the recommended settings (16 blocks, loudness, 8 subbands) and the frame length and bit rate it gives.
TABLE_4_7 = [
    (Config(44100, 16, 8, "mono", "loudness", 19), 46, 127), (Config(48000, 16, 8, "mono", "loudness", 18), 44, 132),
    (Config(44100, 16, 8, "joint", "loudness", 35), 83, 229), (Config(48000, 16, 8, "joint", "loudness", 33), 79, 237),
    (Config(44100, 16, 8, "mono", "loudness", 31), 70, 193), (Config(48000, 16, 8, "mono", "loudness", 29), 66, 198),
    (Config(44100, 16, 8, "joint", "loudness", 53), 119, 328), (Config(48000, 16, 8, "joint", "loudness", 51), 115, 345),
]

# Round trips: between them every sampling frequency, block count, subband count, channel mode and allocation
# method, Table 4.7's high and middle quality, and the largest bitpools (16 a subband alone, 250 shared).
ROUND_TRIPS = [
    Config(44100, 16, 8, "joint", "loudness", 53),
    Config(48000, 16, 8, "joint", "loudness", 51),
    Config(44100, 16, 8, "joint", "loudness", 35),
    Config(44100, 16, 8, "mono", "loudness", 31),
    Config(48000, 16, 8, "mono", "loudness", 18),
    Config(32000, 8, 8, "stereo", "snr", 40),
    Config(16000, 4, 4, "dual", "snr", 20),
    Config(44100, 12, 4, "joint", "snr", 30),
    Config(48000, 12, 8, "dual", "loudness", 64),
    Config(32000, 16, 4, "mono", "snr", 64),
    Config(44100, 8, 8, "stereo", "loudness", 250),
    Config(16000, 16, 8, "mono", "loudness", 128),
]

# What the filter bank alone reaches (test_the_reference_filter_bank_reconstructs_its_input): no coder does better.
FILTER_BANK_SNR = 60.0
# A tone gets the bits of a lone loud subband, up to 16; with joint stereo at Table 4.7's middle bitpool the weaker
# channel's tone gets fewest of the tested settings (the floating-point encoder reaches 47 dB there).
TONE_SNR = 40.0
# A floating-point encoder's choice of scale factor and the fixed-point one may differ by a step near a power of two
# (ANALYSIS_TOLERANCE); a step is 6 dB in a subband, and a tone's decisive subbands are few.
TONE_MARGIN = 6.0
# Noise has every subband equally loud, so it shows the coder's own noise: decisions near a power of two are rare
# and average out over many subbands.
NOISE_MARGIN = 0.5


def noise_floor(config: Config) -> float:
    """The SNR white noise must reach: 6.02 dB a bit for the bits a subband sample gets on average (the bitpool spread
    over the subbands that share it), less 12 dB: up to 6 for a scale factor up to twice the largest sample, and the
    rest for the filtered noise's peaks above its rms; no more than the filter bank allows."""
    sharing = config.subbands * (2 if config.mode in ("stereo", "joint") else 1)
    return min(6.02 * config.bitpool / sharing - 12.0, FILTER_BANK_SNR)


def tones(config: Config, frames: int) -> list[list[int]]:
    """A 997 Hz tone at -4 dBFS on the left (or only) channel and 3001 Hz at -9 dBFS on the right, scaled with the
    sampling frequency so that every frequency puts them in the same subbands."""
    count = config.samples * frames
    scale = config.frequency / 44100
    pcm = [ref.sine(count, 997 * scale, config.frequency, 20000),
           ref.sine(count, 3001 * scale, config.frequency, 12000, 1.0)]
    return pcm[:config.channels]


def white(config: Config, frames: int) -> list[list[int]]:
    """Uniform white noise at -6 dBFS peak, independent in each channel."""
    return [ref.noise(config.samples * frames, 16000, seed) for seed in range(config.channels)]


def frames_for(config: Config) -> int:
    """Enough frames for about 2000 samples of each channel, at least 6."""
    return max(6, 2048 // config.samples)


def encode(sbc, config: Config, pcm: list[list[int]], bitpools: dict[int, int] | None = None) -> list[ref.Frame]:
    """The frames LogicSbc makes of @pcm, parsed by the reference, with the bitpool changed to @bitpools[n] before
    frame n: checked to be whole frames of B.9's size, of the configuration, with no octet written past them."""
    bitpools = bitpools or {}
    count = len(pcm[0]) // config.samples
    starts = sorted(set(range(0, count, FRAMES_A_STEP)) | set(bitpools))
    steps, expected = [config.step], [config]           # each step, and the configuration its frames have
    for start, end in zip(starts, starts[1:] + [count]):
        if start in bitpools:
            steps.append(f"bitpool={bitpools[start]}")
            expected.append(expected[-1].with_bitpool(bitpools[start]))
        steps.append(ref.encode_step(config, [channel[start * config.samples:end * config.samples] for channel in pcm]))
        expected.append(expected[-1])
    found = sbc(*steps)
    assert found[0]["valid"] == "yes" and found[0]["ready"] == "yes"
    frames = []
    for step, current in zip(found[1:], expected[1:]):
        if "accepted" in step:
            assert step["accepted"] == "yes" and int(step["size"]) == ref.frame_length(current)
            continue
        assert step["overrun"] == "no"
        octets = ref.octets_of(step)
        assert int(step["total"]) == len(octets)
        for frame in ref.split_frames(octets, current):
            parsed = ref.parse(frame)
            assert parsed.config == current
            frames.append(parsed)
    assert len(frames) == count
    return frames


def round_trip(sbc, config: Config, pcm: list[list[int]]) -> tuple[list[float], list[float]]:
    """The SNR of each channel through the encoder and the reference decoder, and through the floating-point
    encoder and the same decoder."""
    decoded = ref.decode(encode(sbc, config, pcm), config.subbands, config.channels)
    exact = ref.cached_reference(config, tuple(tuple(channel) for channel in pcm))
    delay = ref.delay(config.subbands)
    skip = 2 * delay + config.samples
    return ([ref.snr(pcm[ch], decoded[ch], delay, skip) for ch in range(config.channels)],
            [ref.snr(pcm[ch], list(exact[ch]), delay, skip) for ch in range(config.channels)])


def near_power_of_two(largest: float) -> bool:
    """Whether a subband's largest magnitude lies within ANALYSIS_TOLERANCE of a scalefactor, 2^(sf + 1)."""
    return any(abs(largest - 2.0 ** (factor + 1)) <= ANALYSIS_TOLERANCE for factor in range(16))


def exact_frames(config: Config, pcm: list[list[int]], frames: list[ref.Frame]) -> list[list[list[list[float]]]]:
    """The exact subband samples of each frame's blocks [frame][blk][ch][sb], with a joined subband's turned into the
    sum and difference that B.6.5 undoes."""
    subband_samples = ref.analyse(config, pcm)
    found = []
    for index, frame in enumerate(frames):
        blocks = subband_samples[index * config.blocks:(index + 1) * config.blocks]
        for block in blocks:
            for sb in range(config.subbands):
                if frame.join and frame.join[sb]:
                    block[0][sb], block[1][sb] = (block[0][sb] + block[1][sb]) / 2, (block[0][sb] - block[1][sb]) / 2
        found.append(blocks)
    return found


@pytest.mark.covers("sbc")
def test_the_frame_size_follows_the_formula_of_b9_for_every_mode_block_count_and_subband_count(sbc):
    configs = []
    for mode in ref.MODES:
        for blocks in ref.BLOCKS:
            for subbands in ref.SUBBANDS:
                limit = ref.bitpool_limit(Config(mode=mode, subbands=subbands))
                for index, bitpool in enumerate((2, 3, 17, limit // 2 + 1, limit)):
                    configs.append(Config(ref.FREQUENCIES[index % 4], blocks, subbands, mode,
                                          ref.ALLOCATIONS[index % 2], bitpool))
    for start in range(0, len(configs), 100):
        part = configs[start:start + 100]
        for config, step in zip(part, sbc(*[config.step for config in part])):
            assert step["valid"] == "yes", config
            assert int(step["size"]) == ref.frame_length(config), config
            assert int(step["samples"]) == config.blocks * config.subbands, config


@pytest.mark.covers("sbc")
@pytest.mark.parametrize("config, length, rate", TABLE_4_7, ids=[config.step for config, _, _ in TABLE_4_7])
def test_the_recommended_settings_of_a2dp_give_the_frame_lengths_and_bit_rates_of_table_4_7(sbc, config, length,
                                                                                              rate):
    assert ref.frame_length(config) == length
    assert round(ref.bit_rate(config)) == rate
    step = sbc(config.step)[0]
    assert step["valid"] == "yes" and step["ready"] == "yes"
    assert int(step["size"]) == length
    frames = encode(sbc, config, tones(config, 2))
    assert all(len(frame.audio_sample) == 16 for frame in frames)


@pytest.mark.covers("sbc")
def test_the_largest_frame_is_the_size_the_header_promises_room_for(sbc):
    header = (ROOT / "audio" / "sbc.h").read_text()
    promised = int(re.search(r"#define SBC_FRAME_SIZE_MAX (\d+)u", header).group(1))
    limits = [config.with_bitpool(ref.bitpool_limit(config)) for config in
              (Config(48000, blocks, subbands, mode) for mode in ref.MODES for blocks in ref.BLOCKS
               for subbands in ref.SUBBANDS)]
    largest = max(limits, key=ref.frame_length)
    assert ref.frame_length(largest) == promised == ref.FRAME_SIZE_MAX
    assert int(sbc(largest.step)[0]["size"]) == promised


INVALID = [
    Config(blocks=0), Config(blocks=5), Config(blocks=20), Config(subbands=6), Config(subbands=0),
    Config(bitpool=0), Config(bitpool=1), Config(frequency=22050), Config(frequency=8000),
    Config(mode="quad"), Config(allocation="best"),
    Config(mode="mono", subbands=8, bitpool=129), Config(mode="dual", subbands=4, bitpool=65),
    Config(mode="stereo", subbands=4, bitpool=129), Config(mode="joint", subbands=8, bitpool=251),
]


@pytest.mark.covers("sbc")
def test_configurations_the_specification_does_not_allow_are_refused(sbc):
    for config, step in zip(INVALID, sbc(*[config.step for config in INVALID])):
        assert not ref.valid(config)
        assert (step["valid"], step["size"], step["samples"], step["ready"]) == ("no", "0", "0", "no"), config


@pytest.mark.covers("sbc")
def test_the_limits_of_the_bitpool_themselves_are_allowed(sbc):
    limits = [Config(mode="mono", subbands=4, bitpool=64), Config(mode="dual", subbands=8, bitpool=128),
              Config(mode="stereo", subbands=4, bitpool=128), Config(mode="joint", subbands=8, bitpool=250),
              Config(mode="mono", bitpool=2), Config(mode="joint", bitpool=2)]
    for config, step in zip(limits, sbc(*[config.step for config in limits])):
        assert ref.valid(config)
        assert step["valid"] == "yes" and int(step["size"]) == ref.frame_length(config), config


@pytest.mark.covers("sbc")
def test_an_encoder_without_a_valid_configuration_makes_nothing_and_writes_nothing(sbc):
    steps = sbc(Config(blocks=5).step, "encode=1,", "bitpool=53")
    assert steps[1]["total"] == "0" and steps[1]["overrun"] == "no"
    assert steps[2]["accepted"] == "no"


@pytest.mark.covers("sbc")
@pytest.mark.parametrize("config", ROUND_TRIPS, ids=[config.step for config in ROUND_TRIPS])
def test_every_frame_carries_the_syncword_its_header_fields_a_true_crc_and_zero_padding(sbc, config):
    for frame in encode(sbc, config, white(config, 4)) + encode(sbc, config, tones(config, 4)):
        assert frame.config == config                      # syncword, B.5.1's fields, bitpool
        assert frame.crc == frame.crc_check                # B.6.1.1 over the header fields, join flags, scale factors
        assert frame.padding == [0] * len(frame.padding)   # B.5.4
        assert frame.tail == b""                           # the syntax ends where B.9's length does
        if config.mode == "joint":
            assert frame.join[-1] == 0                     # B.5.1: the last subband is never joined


@pytest.mark.covers("sbc")
@pytest.mark.parametrize("subbands", ref.SUBBANDS)
def test_a_changed_join_flag_or_scale_factor_no_longer_matches_the_crc(sbc, subbands):
    # B.6.1.1 protects every bit of the header after the syncword, the RFU bit included, and every scale factor.
    config = Config(44100, 16, subbands, "joint", "loudness", 30)
    frame = ref.split_frames(ref.octets_of(sbc(config.step, ref.encode_step(config, white(config, 1)))[1]), config)[0]
    assert ref.parse(frame).crc == frame[3]
    first = 4 * 8                                           # the first bit after the CRC
    for bit in range(first, first + subbands + 2 * 4 * subbands):
        changed = bytearray(frame)
        changed[bit // 8] ^= 0x80 >> (bit % 8)
        assert ref.parse(bytes(changed)).crc != frame[3], bit


def random_scale_factors(generator: random.Random, config: Config) -> list[list[int]]:
    """Scale factors of the kinds that steer the allocation's edges: any, mostly silent, all alike."""
    kind = generator.randrange(3)
    if kind == 0:
        return [[generator.randrange(16) for _ in range(config.subbands)] for _ in range(config.channels)]
    if kind == 1:
        return [[generator.choice((0, 0, 0, 1, 15)) for _ in range(config.subbands)] for _ in range(config.channels)]
    base = generator.randrange(16)
    return [[max(0, min(15, base + generator.randint(-2, 2))) for _ in range(config.subbands)]
            for _ in range(config.channels)]


@pytest.mark.covers("sbc")
@pytest.mark.parametrize("seed", range(3))
def test_the_bit_allocation_is_the_specifications_for_any_scale_factors(sbc, seed):
    generator = random.Random(seed)
    cases = []
    for _ in range(120):
        config = Config(generator.choice(ref.FREQUENCIES), generator.choice(ref.BLOCKS), generator.choice(ref.SUBBANDS),
                        generator.choice(ref.MODES), generator.choice(ref.ALLOCATIONS), 2)
        config = config.with_bitpool(generator.choice((2, 3, generator.randint(2, ref.bitpool_limit(config)),
                                                       ref.bitpool_limit(config))))
        cases.append((config, random_scale_factors(generator, config)))
    steps = []
    for config, factors in cases:
        steps += [config.step, "allocate=" + "".join(f"{value:x}" for row in factors for value in row)]
    found = sbc(*steps)
    for index, (config, factors) in enumerate(cases):
        bits = ref.allocate(config, factors)
        assert found[2 * index + 1]["valid"] == "yes"
        assert found[2 * index + 1]["bits"] == ",".join(str(value) for row in bits for value in row), (config, factors)


@pytest.mark.covers("sbc")
@pytest.mark.parametrize("seed", range(2))
def test_the_bits_a_block_spends_add_up_to_the_bitpool(sbc, seed):
    # B.6.3 spends the bitpool on each channel alone (mono, dual channel) or on both together (stereo).
    generator = random.Random(100 + seed)
    steps, cases = [], []
    for _ in range(120):
        config = Config(generator.choice(ref.FREQUENCIES), 16, generator.choice(ref.SUBBANDS),
                        generator.choice(ref.MODES), generator.choice(ref.ALLOCATIONS), 2)
        config = config.with_bitpool(generator.randint(2, ref.bitpool_limit(config)))
        factors = random_scale_factors(generator, config)
        cases.append(config)
        steps += [config.step, "allocate=" + "".join(f"{value:x}" for row in factors for value in row)]
    found = sbc(*steps)
    for index, config in enumerate(cases):
        bits = [int(value) for value in found[2 * index + 1]["bits"].split(",")]
        per_channel = [bits[ch * config.subbands:(ch + 1) * config.subbands] for ch in range(config.channels)]
        spent = [sum(row) for row in per_channel] if config.mode in ("mono", "dual") else [sum(bits)]
        assert spent == [config.bitpool] * len(spent), config
        assert all(0 <= value <= 16 for value in bits), config


@pytest.mark.covers("sbc")
def test_the_largest_bitpool_gives_every_subband_sixteen_bits(sbc):
    for config in (Config(mode="mono", subbands=8, bitpool=128), Config(mode="stereo", subbands=4, bitpool=128)):
        found = sbc(config.step, "allocate=" + "3" * (config.channels * config.subbands))
        assert found[1]["bits"] == ",".join(["16"] * (config.channels * config.subbands))


@pytest.mark.covers("sbc")
def test_an_allocation_for_a_configuration_that_is_not_valid_is_refused(sbc):
    found = sbc(Config(mode="mono", bitpool=200).step, "allocate=" + "7" * 8)
    assert found[1]["valid"] == "no" and found[1]["bits"] == ",".join(["0"] * 8)


@pytest.mark.covers("sbc")
@pytest.mark.parametrize("config", ROUND_TRIPS, ids=[config.step for config in ROUND_TRIPS])
def test_scale_factors_are_the_smallest_whose_scalefactor_holds_every_subband_sample(sbc, config):
    for signal in (tones, white):
        pcm = signal(config, 4)
        frames = encode(sbc, config, pcm)
        for index, (frame, blocks) in enumerate(zip(frames, exact_frames(config, pcm, frames))):
            for ch in range(config.channels):
                for sb in range(config.subbands):
                    largest = max(abs(block[ch][sb]) for block in blocks)
                    if not near_power_of_two(largest):
                        assert frame.scale_factor[ch][sb] == ref.scale_factor_of(largest), (index, ch, sb, largest)


@pytest.mark.covers("sbc")
@pytest.mark.parametrize("config", ROUND_TRIPS, ids=[config.step for config in ROUND_TRIPS])
def test_every_quantised_sample_decodes_to_within_half_a_step_of_the_subband_sample(sbc, config):
    # B.7.5's levels are 2 scalefactor / levels wide and B.6.4 decodes to their middle: a quantised sample is at most
    # scalefactor / levels from the subband sample, and a subband without bits decodes to 0, inside its scalefactor.
    # The frame is read with the allocation the reference derives from its scale factors, so this also shows that
    # each frame's allocation is the specification's: any other one would misread the samples.
    for signal in (tones, white):
        pcm = signal(config, 3)
        frames = encode(sbc, config, pcm)
        for index, (frame, exact) in enumerate(zip(frames, exact_frames(config, pcm, frames))):
            plain = ref.Frame(config, 0, 0, [0] * config.subbands, frame.scale_factor, frame.bits, frame.audio_sample, 0)
            decoded = ref.reconstruct(plain)                # B.6.4 without the joint processing of B.6.5
            for blk in range(config.blocks):
                for ch in range(config.channels):
                    for sb in range(config.subbands):
                        levels = 2 ** frame.bits[ch][sb] - 1
                        scalefactor = 2.0 ** (frame.scale_factor[ch][sb] + 1)
                        allowed = (scalefactor / levels if levels else scalefactor) + ANALYSIS_TOLERANCE
                        error = abs(decoded[blk][ch][sb] - exact[blk][ch][sb])
                        assert error <= allowed, (index, blk, ch, sb, error, allowed)


@pytest.mark.covers("sbc")
@pytest.mark.parametrize("config", ROUND_TRIPS, ids=[config.step for config in ROUND_TRIPS])
def test_tones_survive_the_round_trip_with_the_snr_their_bitpool_allows(sbc, config):
    found, exact = round_trip(sbc, config, tones(config, frames_for(config)))
    for ch in range(config.channels):
        assert found[ch] >= TONE_SNR, (ch, found, exact)
        assert found[ch] >= exact[ch] - TONE_MARGIN, (ch, found, exact)


@pytest.mark.covers("sbc")
@pytest.mark.parametrize("config", ROUND_TRIPS, ids=[config.step for config in ROUND_TRIPS])
def test_noise_survives_the_round_trip_with_the_snr_its_bitpool_allows(sbc, config):
    found, exact = round_trip(sbc, config, white(config, frames_for(config)))
    for ch in range(config.channels):
        assert found[ch] >= noise_floor(config), (ch, found, exact, noise_floor(config))
        assert found[ch] >= exact[ch] - NOISE_MARGIN, (ch, found, exact)


@pytest.mark.covers("sbc")
@pytest.mark.parametrize("config", [Config(), Config(32000, 4, 4, "mono", "snr", 9), Config(48000, 8, 8, "dual",
                                                                                            "loudness", 40)])
def test_silence_has_scale_factors_of_zero_and_decodes_to_silence(sbc, config):
    frames = encode(sbc, config, [[0] * (config.samples * 3) for _ in range(config.channels)])
    assert all(value == 0 for frame in frames for row in frame.scale_factor for value in row)
    assert all(value == 0.0 for channel in ref.decode(frames, config.subbands, config.channels) for value in channel)


@pytest.mark.covers("sbc")
@pytest.mark.parametrize("subbands", ref.SUBBANDS)
def test_joint_stereo_codes_alike_or_opposite_channels_as_sum_and_difference(sbc, subbands):
    config = Config(44100, 16, subbands, "joint", "loudness", 35)
    left = white(config, 3)[0]
    for right in (left, [-value for value in left]):
        for frame in encode(sbc, config, [left, right]):
            assert frame.join == [1] * (subbands - 1) + [0]
            quiet = 1 if right is left else 0              # the difference, or the sum, is silent
            assert frame.scale_factor[quiet] == [0] * (subbands - 1) + [frame.scale_factor[quiet][-1]]


@pytest.mark.covers("sbc")
def test_joint_stereo_keeps_left_and_right_where_one_channel_is_silent(sbc):
    config = Config(44100, 16, 8, "joint", "loudness", 53)
    left = white(config, 3)[0]
    for frame in encode(sbc, config, [left, [0] * len(left)]):
        # The sum and the difference are each half of the left, a scale factor one less each: together more than
        # the left's alone wherever the left's is above 2.
        assert frame.join == [0] * 8


@pytest.mark.covers("sbc")
@pytest.mark.parametrize("subbands", ref.SUBBANDS)
def test_joint_stereo_joins_exactly_the_subbands_where_sum_and_difference_take_smaller_scale_factors(sbc, subbands):
    config = Config(48000, 16, subbands, "joint", "snr", 40)
    count = config.samples * 4
    common = ref.noise(count, 12000, 21)
    pcm = [[value + extra for value, extra in zip(common, ref.sine(count, 700, 48000, 3000))],
           [value + extra for value, extra in zip(common, ref.sine(count, 9000, 48000, 9000))]]
    frames = encode(sbc, config, pcm)
    exact = ref.analyse(config, pcm)
    judged = 0
    for index, frame in enumerate(frames):
        blocks = exact[index * config.blocks:(index + 1) * config.blocks]
        for sb in range(subbands - 1):
            largest = [max(abs(block[0][sb]) for block in blocks), max(abs(block[1][sb]) for block in blocks),
                       max(abs(block[0][sb] + block[1][sb]) / 2 for block in blocks),
                       max(abs(block[0][sb] - block[1][sb]) / 2 for block in blocks)]
            if any(near_power_of_two(value) for value in largest):
                continue
            factors = [ref.scale_factor_of(value) for value in largest]
            assert frame.join[sb] == (factors[0] + factors[1] > factors[2] + factors[3]), (index, sb, factors)
            judged += 1
    assert judged >= len(frames) * (subbands - 1) // 2


@pytest.mark.covers("sbc")
def test_the_bitpool_changes_between_frames_without_a_break_in_the_sound(sbc):
    config = Config(44100, 16, 8, "joint", "loudness", 53)
    pcm = white(config, 12)
    frames = encode(sbc, config, pcm, bitpools={4: 35, 8: 53})
    assert [frame.config.bitpool for frame in frames] == [53] * 4 + [35] * 4 + [53] * 4
    decoded = ref.decode(frames, config.subbands, config.channels)
    delay = ref.delay(config.subbands)
    for ch in range(2):
        assert ref.snr(pcm[ch], decoded[ch], delay, 2 * delay) >= noise_floor(config.with_bitpool(35))


@pytest.mark.covers("sbc")
def test_a_bitpool_the_mode_does_not_allow_is_refused_and_the_frames_stay_as_they_were(sbc):
    config = Config(44100, 16, 8, "mono", "loudness", 31)
    steps = sbc(config.step, "bitpool=129", "bitpool=1", "bitpool=128")
    assert [(step["accepted"], int(step["size"])) for step in steps[1:]] == [
        ("no", ref.frame_length(config)), ("no", ref.frame_length(config)),
        ("yes", ref.frame_length(config.with_bitpool(128)))]


@pytest.mark.covers("sbc")
def test_the_reference_filter_bank_reconstructs_its_input():
    # The reference judges the encoder, so it is checked too: analysis (Figure 8.5) straight into synthesis
    # (Figure 8.3) gives the input back, delayed, to FILTER_BANK_SNR, the bound every round trip above is held to.
    for subbands in ref.SUBBANDS:
        config = Config(subbands=subbands, mode="mono")
        pcm = white(config, 8)[0]
        analysis, synthesis = ref.Analysis(subbands), ref.Synthesis(subbands)
        out = []
        for start in range(0, len(pcm), subbands):
            out += synthesis.block(analysis.block([float(value) for value in pcm[start:start + subbands]]))
        delay = ref.delay(subbands)
        assert ref.snr(pcm, out, delay, delay) > FILTER_BANK_SNR
        assert ref.snr(pcm, out, delay + 1, delay) < 10
        assert math.isclose(sum(o * p for o, p in zip(out[delay:], pcm)), sum(p * p for p in pcm[:-delay]), rel_tol=1e-3)
