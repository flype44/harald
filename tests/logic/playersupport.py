# SPDX-License-Identifier: MPL-2.0
"""What the player's tests (test_player.py) share: the steps of LogicPlayer (tests/logic/player.c) written and its
state read, the numbers a stream's configuration must give (A2DP 1.4.1 Appendix B.9 for the frame, 4.3.4 for the
packet), the packets taken apart with the references of avdtpsupport.py (media header) and sbcsupport.py (SBC
frames and decoder). Everything here is computed from the specifications, not from the code under test."""
from __future__ import annotations

import math
from dataclasses import dataclass

from emu68test.vamos import listed

import sbcsupport as ref
from avdtpsupport import media_header
from sbcsupport import Config

# audio/player.h and audio/source.h.
CHANNEL = 42                    # the media channel LogicPlayer's stream has
PACKET_MAX = 1024               # PLAYER_PACKET_MAX
QUEUE = 12                      # PLAYER_QUEUE
GAIN_FULL = 0x10000             # PLAYER_GAIN_FULL
HEADER = 13                     # AUDIO_SOURCE_MEDIA_HEADER: RTP's 12 octets and SBC's payload header
FRAMES_MAX = 15                 # AUDIO_SOURCE_FRAMES_MAX: the payload header counts 4 bits
PAYLOAD_TYPE = 96               # the first dynamic RTP payload type
RTP_VERSION = 2
TONE_SNR = 34.0                 # what a tone must reach through the player (test_sbc.py: 40 dB less its margin)
LEFT_TONE = (997, 20000, 0.0)   # frequency at 44.1 kHz, amplitude, phase
RIGHT_TONE = (3001, 12000, 1.0)


@dataclass
class Packet:
    """One send the platform was asked for."""

    result: str        # send, full or failed: what the platform said
    channel: int
    length: int
    data: bytes

    @property
    def header(self) -> dict:
        """The media header's fields (avdtpsupport.media_header())."""
        return media_header(self.data)

    def frames(self, config: Config) -> list[bytes]:
        """The SBC frames behind the headers, split at the frame length of @config."""
        return ref.split_frames(self.data[HEADER:], config)


class PlayerStep:
    """The state LogicPlayer printed after one step."""

    def __init__(self, step):
        self.facts = step.facts

    def __getitem__(self, key: str) -> str:
        return self.facts[key]

    def __contains__(self, key: str) -> bool:
        return key in self.facts

    def number(self, name: str) -> int:
        """A numeric fact."""
        return int(self.facts[name])

    @property
    def active(self) -> bool:
        return self.facts["active"] == "yes"

    @property
    def accepted(self) -> bool:
        """The result of a start step."""
        return self.facts["accepted"] == "yes"

    @property
    def packets(self) -> list[Packet]:
        """The sends the step made, in order, whole."""
        packets = []
        for index, text in enumerate(listed(self.facts, "call")):
            result, channel, length = text.split()
            data = bytes.fromhex("".join(listed(self.facts, f"call.{index}.octets")))
            assert len(data) == int(length), "the octets printed are not the length said"
            packets.append(Packet(result, int(channel), int(length), data))
        assert len(packets) == self.number("calls")
        return packets

    @property
    def delivered(self) -> list[Packet]:
        """The sends the platform took."""
        return [packet for packet in self.packets if packet.result == "send"]


def delivered(steps: list[PlayerStep]) -> list[Packet]:
    """The packets the platform took over @steps, in order."""
    return [packet for step in steps for packet in step.delivered]


def attempts(steps: list[PlayerStep]) -> list[Packet]:
    """Every send over @steps, in order, with what the platform said."""
    return [packet for step in steps for packet in step.packets]


def start(config: Config, mtu: int) -> str:
    """LogicPlayer's start step for a stream of @config with @mtu."""
    return (f"start={config.frequency},{mtu},{config.blocks},{config.subbands},{ref.MODES.index(config.mode)},"
            f"{ref.ALLOCATIONS.index(config.allocation)},{config.bitpool}")


def samples(pcm: list[list[int]], gain: int = GAIN_FULL) -> str:
    """LogicPlayer's samples step for stereo @pcm (left and right lists)."""
    assert len(pcm) == 2 and len(pcm[0]) == len(pcm[1])
    return f"samples={gain}:{ref.interleave(pcm)}"


def feed(pcm: list[list[int]], gain: int = GAIN_FULL, chunk: int | None = None) -> list[str]:
    """The samples steps that give stereo @pcm to the player, @chunk sample frames at a time (all at once without)."""
    chunk = chunk or len(pcm[0])
    return [samples([channel[first:first + chunk] for channel in pcm], gain) for first in range(0, len(pcm[0]), chunk)]


def tones(count: int, rate: int = 44100) -> list[list[int]]:
    """@count sample frames of a tone on the left and another on the right, at the frequencies of 44.1 kHz scaled to
    @rate, as test_sbc.py does."""
    scale = rate / 44100
    return [ref.sine(count, frequency * scale, rate, amplitude, phase)
            for frequency, amplitude, phase in (LEFT_TONE, RIGHT_TONE)]


def frame_length(config: Config) -> int:
    """The octets of one SBC frame (B.9)."""
    return ref.frame_length(config)


def frames_per_packet(config: Config, mtu: int) -> int:
    """SBC frames a packet holds: whole frames after the headers in the MTU, in no more than PLAYER_PACKET_MAX octets
    and the 4 bits of the payload header; 0 when not even one fits."""
    room = min(mtu, PACKET_MAX) - HEADER
    return min(FRAMES_MAX, max(0, room // frame_length(config)))


def packet_sound(config: Config, mtu: int, packets: int) -> int:
    """Sample frames that make @packets whole packets."""
    return packets * frames_per_packet(config, mtu) * config.samples


def decoded(config: Config, packets: list[Packet]) -> list[list[float]]:
    """What the reference decoder makes of the frames of @packets, each channel."""
    frames = [ref.parse(frame) for packet in packets for frame in packet.frames(config)]
    return ref.decode(frames, config.subbands, config.channels)


def tone_snr(config: Config, packets: list[Packet], pcm: list[list[int]]) -> list[float]:
    """The SNR of each decoded channel against the input channel it comes from (the left one of a mono stream)."""
    out = decoded(config, packets)
    delay = ref.delay(config.subbands)
    return [ref.snr(pcm[channel], out[channel], delay, 2 * delay + config.samples) for channel in range(config.channels)]


def rms(values: list[float]) -> float:
    """The root mean square."""
    return math.sqrt(sum(value * value for value in values) / len(values))
