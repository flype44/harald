# SPDX-License-Identifier: MPL-2.0
"""A second opinion on the SBC encoder (audio/sbc.c): its frames decoded by a decoder that is not ours.

The other tests judge the encoder with a decoder written here from the specification; a misreading shared by both
would pass them. This one hands the frames to the `ffmpeg` program on the development host, as a black box (the
user's decision, 2026-11-20: the program is run, its source is not read), and compares what comes back with what
went in. It is skipped where there is no ffmpeg with an SBC decoder."""
import shutil
import struct
import subprocess

import pytest

import sbcsupport as ref
from sbcsupport import Config
from test_sbc import frames_for, tones

pytestmark = pytest.mark.logic

FFMPEG = shutil.which("ffmpeg")
FRAMES_A_STEP = 4                   # frames an encode step makes, to keep a step's line short
SEARCH = 400                        # sample frames within which the other decoder's delay is looked for
TONE_SNR = 40.0                     # dB a tone must keep, as with our own decoder
CONFIGS = [Config(44100, 16, 8, "joint", "loudness", 53), Config(48000, 16, 8, "joint", "loudness", 51),
           Config(44100, 16, 8, "stereo", "snr", 35), Config(48000, 16, 8, "mono", "loudness", 29),
           Config(44100, 8, 4, "dual", "loudness", 20), Config(32000, 12, 8, "joint", "snr", 40),
           Config(16000, 16, 8, "mono", "loudness", 31)]


def has_decoder() -> bool:
    """Whether the host has an ffmpeg that decodes SBC."""
    if FFMPEG is None:
        return False
    listed = subprocess.run([FFMPEG, "-hide_banner", "-decoders"], capture_output=True, text=True, check=False)
    return " sbc " in listed.stdout


def stream(sbc, config: Config, pcm: list[list[int]]) -> bytes:
    """The frames LogicSbc makes of @pcm, as one run of octets."""
    count = len(pcm[0]) // config.samples
    steps = [config.step]
    for start in range(0, count, FRAMES_A_STEP):
        end = min(count, start + FRAMES_A_STEP)
        steps.append(ref.encode_step(config, [channel[start * config.samples:end * config.samples] for channel in pcm]))
    return b"".join(ref.octets_of(step) for step in sbc(*steps)[1:])


def other_decode(octets: bytes, channels: int, path) -> list[list[int]]:
    """What the other decoder makes of a stream of frames: each channel's samples."""
    source = path / "stream.sbc"
    source.write_bytes(octets)
    made = subprocess.run([FFMPEG, "-hide_banner", "-loglevel", "error", "-f", "sbc", "-i", str(source), "-f", "s16le",
                           "-acodec", "pcm_s16le", "-"], capture_output=True, check=True)
    samples = struct.unpack(f"<{len(made.stdout) // 2}h", made.stdout)
    return [list(samples[ch::channels]) for ch in range(channels)]


def best_snr(original: list[int], decoded: list[int], skip: int) -> float:
    """The SNR at the delay that fits best: the other decoder's delay is its own business."""
    return max(ref.snr(original, decoded, delay, skip) for delay in range(min(SEARCH, len(decoded) - skip - 1)))


@pytest.mark.skipif(not has_decoder(), reason="no ffmpeg with an SBC decoder on this host")
@pytest.mark.covers("sbc")
@pytest.mark.parametrize("config", CONFIGS, ids=[config.step for config in CONFIGS])
def test_a_decoder_that_is_not_ours_gives_back_the_tones_the_encoder_was_given(sbc, config, tmp_path):
    pcm = tones(config, frames_for(config) * 3)
    decoded = other_decode(stream(sbc, config, pcm), config.channels, tmp_path)
    assert len(decoded) == config.channels
    assert len(decoded[0]) >= len(pcm[0]) - SEARCH       # every frame was taken
    for ch in range(config.channels):
        assert best_snr(pcm[ch], decoded[ch], 4 * config.samples) >= TONE_SNR, (ch, config.step)
