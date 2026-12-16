# SPDX-License-Identifier: MPL-2.0
"""An SBC reference written from A2DP 1.4.1 Appendix B, to judge the encoder (audio/sbc.c, through LogicSbc) without
trusting it: the frame's syntax and fields (B.4, B.5), the CRC (B.6.1.1, Figure 8.2), the bit allocation (B.6.3), the
decoder (B.6.4 to B.6.6, Figure 8.3), and a floating-point encoder (B.7, Figure 8.5) whose subband samples and round
trip the fixed-point one is compared with. Plain Python floating point: nothing here is shared with the C."""
from __future__ import annotations

import math
import random
from dataclasses import dataclass, field
from functools import lru_cache

SYNCWORD = 0x9C                                 # B.5.1
FREQUENCIES = (16000, 32000, 44100, 48000)      # Table 8.16: the code is the index
BLOCKS = (4, 8, 12, 16)                         # Table 8.17
MODES = ("mono", "dual", "stereo", "joint")     # Table 8.18
ALLOCATIONS = ("loudness", "snr")               # Table 8.19
SUBBANDS = (4, 8)                               # Table 8.20
CRC_INITIAL = 0x0F                              # B.6.1.1
BITPOOL_RANGE = (2, 250)                        # A2DP 4.3.2.6
FRAME_SIZE_MAX = 524                            # sbc.h's SBC_FRAME_SIZE_MAX, checked against frame_length()
OCTETS_PER_LINE = 128                           # LogicSbc's .octets.N carry this many each
FULL_SCALE = 32768.0                            # 16-bit samples

# Tables 8.21 and 8.22, by sampling frequency code, then subband.
OFFSET4 = ((-1, 0, 0, 0), (-2, 0, 0, 1), (-2, 0, 0, 1), (-2, 0, 0, 1))
OFFSET8 = ((-2, 0, 0, 0, 0, 0, 0, 1), (-3, 0, 0, 0, 0, 0, 1, 2), (-4, 0, 0, 0, 0, 0, 1, 2), (-4, 0, 0, 0, 0, 0, 1, 2))

# Table 8.23, Proto_4_40, read row-wise.
PROTO_4_40 = (
    0.00000000E+00, 5.36548976E-04, 1.49188357E-03, 2.73370904E-03,
    3.83720193E-03, 3.89205149E-03, 1.86581691E-03, -3.06012286E-03,
    1.09137620E-02, 2.04385087E-02, 2.88757392E-02, 3.21939290E-02,
    2.58767811E-02, 6.13245186E-03, -2.88217274E-02, -7.76463494E-02,
    1.35593274E-01, 1.94987841E-01, 2.46636662E-01, 2.81828203E-01,
    2.94315332E-01, 2.81828203E-01, 2.46636662E-01, 1.94987841E-01,
    -1.35593274E-01, -7.76463494E-02, -2.88217274E-02, 6.13245186E-03,
    2.58767811E-02, 3.21939290E-02, 2.88757392E-02, 2.04385087E-02,
    -1.09137620E-02, -3.06012286E-03, 1.86581691E-03, 3.89205149E-03,
    3.83720193E-03, 2.73370904E-03, 1.49188357E-03, 5.36548976E-04,
)

# Table 8.24, Proto_8_80, read row-wise.
PROTO_8_80 = (
    0.00000000E+00, 1.56575398E-04, 3.43256425E-04, 5.54620202E-04,
    8.23919506E-04, 1.13992507E-03, 1.47640169E-03, 1.78371725E-03,
    2.01182542E-03, 2.10371989E-03, 1.99454554E-03, 1.61656283E-03,
    9.02154502E-04, -1.78805361E-04, -1.64973098E-03, -3.49717454E-03,
    5.65949473E-03, 8.02941163E-03, 1.04584443E-02, 1.27472335E-02,
    1.46525263E-02, 1.59045603E-02, 1.62208471E-02, 1.53184106E-02,
    1.29371806E-02, 8.85757540E-03, 2.92408442E-03, -4.91578024E-03,
    -1.46404076E-02, -2.61098752E-02, -3.90751381E-02, -5.31873032E-02,
    6.79989431E-02, 8.29847578E-02, 9.75753918E-02, 1.11196689E-01,
    1.23264548E-01, 1.33264415E-01, 1.40753505E-01, 1.45389847E-01,
    1.46955068E-01, 1.45389847E-01, 1.40753505E-01, 1.33264415E-01,
    1.23264548E-01, 1.11196689E-01, 9.75753918E-02, 8.29847578E-02,
    -6.79989431E-02, -5.31873032E-02, -3.90751381E-02, -2.61098752E-02,
    -1.46404076E-02, -4.91578024E-03, 2.92408442E-03, 8.85757540E-03,
    1.29371806E-02, 1.53184106E-02, 1.62208471E-02, 1.59045603E-02,
    1.46525263E-02, 1.27472335E-02, 1.04584443E-02, 8.02941163E-03,
    -5.65949473E-03, -3.49717454E-03, -1.64973098E-03, -1.78805361E-04,
    9.02154502E-04, 1.61656283E-03, 1.99454554E-03, 2.10371989E-03,
    2.01182542E-03, 1.78371725E-03, 1.47640169E-03, 1.13992507E-03,
    8.23919506E-04, 5.54620202E-04, 3.43256425E-04, 1.56575398E-04,
)


@dataclass(frozen=True)
class Config:
    """An SBC configuration as A2DP negotiates it (4.3.2): frequency in Hz, mode and allocation as words."""

    frequency: int = 44100
    blocks: int = 16
    subbands: int = 8
    mode: str = "joint"
    allocation: str = "loudness"
    bitpool: int = 53

    @property
    def channels(self) -> int:
        """nrof_channels (Table 8.18)."""
        return 1 if self.mode == "mono" else 2

    @property
    def samples(self) -> int:
        """Samples of each channel one frame takes."""
        return self.blocks * self.subbands

    @property
    def step(self) -> str:
        """LogicSbc's config step for it."""
        return f"config={self.frequency},{self.blocks},{self.subbands},{self.mode},{self.allocation},{self.bitpool}"

    def with_bitpool(self, bitpool: int) -> Config:
        return Config(self.frequency, self.blocks, self.subbands, self.mode, self.allocation, bitpool)


def bitpool_limit(config: Config) -> int:
    """The largest bitpool B.5.1 allows the mode, no more than A2DP's 250 (4.3.2.6)."""
    per_subband = 16 if config.mode in ("mono", "dual") else 32
    return min(per_subband * config.subbands, BITPOOL_RANGE[1])


def valid(config: Config) -> bool:
    """Whether the configuration is one a frame can carry and A2DP allows."""
    return (config.frequency in FREQUENCIES and config.blocks in BLOCKS and config.subbands in SUBBANDS and
            config.mode in MODES and config.allocation in ALLOCATIONS and
            BITPOOL_RANGE[0] <= config.bitpool <= bitpool_limit(config))


def frame_length(config: Config) -> int:
    """frame_length of B.9, in octets: the second term is rounded up."""
    fixed = 4 + (4 * config.subbands * config.channels) // 8
    if config.mode in ("mono", "dual"):
        return fixed + math.ceil(config.blocks * config.channels * config.bitpool / 8)
    join = 1 if config.mode == "joint" else 0
    return fixed + math.ceil((join * config.subbands + config.blocks * config.bitpool) / 8)


def bit_rate(config: Config) -> float:
    """bit_rate of B.9, in kb/s."""
    return 8 * frame_length(config) * (config.frequency / 1000) / config.subbands / config.blocks


def crc8(bits: list[int]) -> int:
    """The CRC of Figure 8.2: registers T0..T7 starting at $0F, every input bit XORed with T7 and fed back into T0
    and, through the adders, into T2, T3 and T4; the result is b7..b0."""
    registers = [(CRC_INITIAL >> index) & 1 for index in range(8)]   # registers[n] is Tn, bn its output
    for bit in bits:
        feedback = bit ^ registers[7]
        registers = [feedback, registers[0], registers[1] ^ feedback, registers[2] ^ feedback,
                     registers[3] ^ feedback, registers[4], registers[5], registers[6]]
    return sum(registers[index] << index for index in range(8))


def bits_of(value: int, count: int) -> list[int]:
    """A field's bits, the most significant first (UiMsbf)."""
    return [(value >> (count - 1 - index)) & 1 for index in range(count)]


def bitneeds(config: Config, scale_factor: list[list[int]]) -> list[list[int]]:
    """bitneed[ch][sb] of B.6.3.1 and B.6.3.2 (the same for both)."""
    frequency = FREQUENCIES.index(config.frequency)
    need = [[0] * config.subbands for _ in range(config.channels)]
    for ch in range(config.channels):
        for sb in range(config.subbands):
            if config.allocation == "snr":
                need[ch][sb] = scale_factor[ch][sb]
            elif scale_factor[ch][sb] == 0:
                need[ch][sb] = -5
            else:
                offset = (OFFSET4 if config.subbands == 4 else OFFSET8)[frequency][sb]
                loudness = scale_factor[ch][sb] - offset
                need[ch][sb] = loudness // 2 if loudness > 0 else loudness
    return need


def allocate_channel(need: list[int], bitpool: int, nrof_subbands: int) -> list[int]:
    """B.6.3.1 for one channel."""
    max_bitneed = max([0] + need)
    bitcount = 0
    slicecount = 0
    bitslice = max_bitneed + 1
    while True:
        bitslice -= 1
        bitcount += slicecount
        slicecount = 0
        for sb in range(nrof_subbands):
            if bitslice + 1 < need[sb] < bitslice + 16:
                slicecount += 1
            elif need[sb] == bitslice + 1:
                slicecount += 2
        if not bitcount + slicecount < bitpool:
            break
    if bitcount + slicecount == bitpool:
        bitcount += slicecount
        bitslice -= 1
    bits = [0 if need[sb] < bitslice + 2 else min(need[sb] - bitslice, 16) for sb in range(nrof_subbands)]
    sb = 0
    while bitcount < bitpool and sb < nrof_subbands:
        if 2 <= bits[sb] < 16:
            bits[sb] += 1
            bitcount += 1
        elif need[sb] == bitslice + 1 and bitpool > bitcount + 1:
            bits[sb] = 2
            bitcount += 2
        sb += 1
    sb = 0
    while bitcount < bitpool and sb < nrof_subbands:
        if bits[sb] < 16:
            bits[sb] += 1
            bitcount += 1
        sb += 1
    return bits


def allocate_stereo(need: list[list[int]], bitpool: int, nrof_subbands: int) -> list[list[int]]:
    """B.6.3.2: both channels together."""
    max_bitneed = max([0] + need[0] + need[1])
    bitcount = 0
    slicecount = 0
    bitslice = max_bitneed + 1
    while True:
        bitslice -= 1
        bitcount += slicecount
        slicecount = 0
        for ch in range(2):
            for sb in range(nrof_subbands):
                if bitslice + 1 < need[ch][sb] < bitslice + 16:
                    slicecount += 1
                elif need[ch][sb] == bitslice + 1:
                    slicecount += 2
        if not bitcount + slicecount < bitpool:
            break
    if bitcount + slicecount == bitpool:
        bitcount += slicecount
        bitslice -= 1
    bits = [[0 if need[ch][sb] < bitslice + 2 else min(need[ch][sb] - bitslice, 16) for sb in range(nrof_subbands)]
            for ch in range(2)]
    ch, sb = 0, 0
    while bitcount < bitpool and sb < nrof_subbands:
        if 2 <= bits[ch][sb] < 16:
            bits[ch][sb] += 1
            bitcount += 1
        elif need[ch][sb] == bitslice + 1 and bitpool > bitcount + 1:
            bits[ch][sb] = 2
            bitcount += 2
        ch, sb = (0, sb + 1) if ch == 1 else (1, sb)
    ch, sb = 0, 0
    while bitcount < bitpool and sb < nrof_subbands:
        if bits[ch][sb] < 16:
            bits[ch][sb] += 1
            bitcount += 1
        ch, sb = (0, sb + 1) if ch == 1 else (1, sb)
    return bits


def allocate(config: Config, scale_factor: list[list[int]]) -> list[list[int]]:
    """bits[ch][sb] of B.6.3 from the scale factors."""
    need = bitneeds(config, scale_factor)
    if config.mode in ("mono", "dual"):
        return [allocate_channel(need[ch], config.bitpool, config.subbands) for ch in range(config.channels)]
    return allocate_stereo(need, config.bitpool, config.subbands)


class BitReader:
    """Reads a frame's fields, the most significant bit first."""

    def __init__(self, octets: bytes):
        self.octets = octets
        self.position = 0

    def read(self, count: int) -> int:
        value = 0
        for _ in range(count):
            assert self.position < 8 * len(self.octets), "the frame ends inside a field"
            octet = self.octets[self.position // 8]
            value = (value << 1) | ((octet >> (7 - self.position % 8)) & 1)
            self.position += 1
        return value


@dataclass
class Frame:
    """A frame as the syntax of B.4 reads it."""

    config: Config
    crc_check: int
    crc: int                                   # the CRC computed over the bits B.6.1.1 names
    join: list[int]                            # join[sb]; the last is the RFU bit
    scale_factor: list[list[int]]
    bits: list[list[int]]                      # the allocation recomputed from the scale factors
    audio_sample: list[list[list[int]]]        # [blk][ch][sb]
    syntax_bits: int                           # bits up to the padding
    padding: list[int] = field(default_factory=list)   # the padding bits, up to the octet boundary
    tail: bytes = b""                          # octets after the syntax's end, up to frame_length


def parse(octets: bytes) -> Frame:
    """Read one frame from @octets, which hold exactly frame_length octets of it; AssertionError for a frame the
    syntax refuses."""
    reader = BitReader(octets)
    assert reader.read(8) == SYNCWORD, "no syncword"
    frequency, blocks, mode, allocation, subbands = (reader.read(2), reader.read(2), reader.read(2), reader.read(1),
                                                     reader.read(1))
    bitpool = reader.read(8)
    config = Config(FREQUENCIES[frequency], BLOCKS[blocks], SUBBANDS[subbands], MODES[mode], ALLOCATIONS[allocation],
                    bitpool)
    crc_check = reader.read(8)
    protected = bits_of(octets[1], 8) + bits_of(octets[2], 8)
    join = []
    if config.mode == "joint":
        join = [reader.read(1) for _ in range(config.subbands)]
        protected += join
    scale_factor = [[reader.read(4) for _ in range(config.subbands)] for _ in range(config.channels)]
    protected += [bit for row in scale_factor for value in row for bit in bits_of(value, 4)]
    bits = allocate(config, scale_factor)
    audio_sample = [[[reader.read(bits[ch][sb]) if bits[ch][sb] else 0 for sb in range(config.subbands)]
                     for ch in range(config.channels)] for _ in range(config.blocks)]
    syntax_bits = reader.position
    padding = [reader.read(1) for _ in range((8 - syntax_bits % 8) % 8)]
    return Frame(config, crc_check, crc8(protected), join, scale_factor, bits, audio_sample, syntax_bits, padding,
                 bytes(octets[reader.position // 8:]))


def reconstruct(frame: Frame) -> list[list[list[float]]]:
    """sb_sample[blk][ch][sb] of B.6.4, with the joint processing of B.6.5, in units of a 16-bit sample step."""
    config = frame.config
    levels = [[2 ** frame.bits[ch][sb] - 1 for sb in range(config.subbands)] for ch in range(config.channels)]
    scalefactor = [[2.0 ** (frame.scale_factor[ch][sb] + 1) for sb in range(config.subbands)]
                   for ch in range(config.channels)]
    samples = []
    for blk in range(config.blocks):
        block = [[scalefactor[ch][sb] * ((frame.audio_sample[blk][ch][sb] * 2.0 + 1.0) / levels[ch][sb] - 1.0)
                  if levels[ch][sb] > 0 else 0.0 for sb in range(config.subbands)] for ch in range(config.channels)]
        for sb in range(config.subbands):
            if config.mode == "joint" and frame.join[sb] == 1:
                block[0][sb] = block[0][sb] + block[1][sb]
                block[1][sb] = block[0][sb] - 2 * block[1][sb]
        samples.append(block)
    return samples


class Synthesis:
    """The synthesis filter of one channel (B.6.6, Figure 8.3)."""

    def __init__(self, subbands: int):
        m = subbands
        self.m = m
        self.v = [0.0] * (20 * m)
        self.d = [c * -m for c in (PROTO_4_40 if m == 4 else PROTO_8_80)]
        self.n = [[math.cos((i + 0.5) * (k + m / 2) * math.pi / m) for i in range(m)] for k in range(2 * m)]

    def block(self, s: list[float]) -> list[float]:
        m = self.m
        self.v = [sum(self.n[k][i] * s[i] for i in range(m)) for k in range(2 * m)] + self.v[:-2 * m]
        u = [0.0] * (10 * m)
        for i in range(5):
            for j in range(m):
                u[i * 2 * m + j] = self.v[i * 4 * m + j]
                u[i * 2 * m + m + j] = self.v[i * 4 * m + 3 * m + j]
        w = [u[i] * self.d[i] for i in range(10 * m)]
        return [sum(w[j + m * i] for i in range(10)) for j in range(m)]


class Analysis:
    """The analysis filter of one channel (B.7.1, Figure 8.5), in floating point."""

    def __init__(self, subbands: int):
        m = subbands
        self.m = m
        self.x = [0.0] * (10 * m)
        self.c = PROTO_4_40 if m == 4 else PROTO_8_80
        self.matrix = [[math.cos((i + 0.5) * (k - m / 2) * math.pi / m) for k in range(2 * m)] for i in range(m)]

    def block(self, samples: list[float]) -> list[float]:
        """The subband samples of the next @samples (m of them, the oldest first)."""
        m = self.m
        self.x = list(reversed(samples)) + self.x[:-m]          # X[0] is the newest
        z = [self.c[i] * self.x[i] for i in range(10 * m)]
        y = [sum(z[i + k * 2 * m] for k in range(5)) for i in range(2 * m)]
        return [sum(self.matrix[i][k] * y[k] for k in range(2 * m)) for i in range(m)]


def split_frames(octets: bytes, config: Config) -> list[bytes]:
    """The frames of one encode step, each frame_length octets."""
    size = frame_length(config)
    assert len(octets) % size == 0, f"{len(octets)} octets are no whole number of {size}-octet frames"
    return [octets[start:start + size] for start in range(0, len(octets), size)]


def decode(frames: list[Frame], subbands: int, channels: int) -> list[list[float]]:
    """The decoded output of each channel."""
    filters = [Synthesis(subbands) for _ in range(channels)]
    out: list[list[float]] = [[] for _ in range(channels)]
    for frame in frames:
        for block in reconstruct(frame):
            for ch in range(channels):
                out[ch].extend(filters[ch].block(block[ch]))
    return out


def analyse(config: Config, pcm: list[list[int]]) -> list[list[list[float]]]:
    """The floating-point subband samples [frame block][ch][sb] of the input, each channel's samples in a list."""
    filters = [Analysis(config.subbands) for _ in range(config.channels)]
    m = config.subbands
    return [[filters[ch].block([float(v) for v in pcm[ch][start:start + m]]) for ch in range(config.channels)]
            for start in range(0, len(pcm[0]), m)]


def scale_factor_of(largest: float) -> int:
    """The smallest scale factor whose scalefactor 2^(sf + 1) (B.6.2) is above @largest (B.7.2); 15 at most."""
    for scale_factor in range(16):
        if largest < 2.0 ** (scale_factor + 1):
            return scale_factor
    return 15


def reference_round_trip(config: Config, pcm: list[list[int]]) -> list[list[float]]:
    """A floating-point encoder from B.7 (analysis, scale factors, the joint criterion of B.7.3 on the scale factors,
    the allocation, the quantiser of B.7.5) whose quantised samples go straight to the reference decoder."""
    subband_samples = analyse(config, pcm)
    frames = []
    for start in range(0, len(subband_samples), config.blocks):
        blocks = [[list(channel) for channel in block] for block in subband_samples[start:start + config.blocks]]
        frames.append(quantise(config, blocks))
    return decode(frames, config.subbands, config.channels)


def quantise(config: Config, blocks: list[list[list[float]]]) -> Frame:
    """One frame of the floating-point encoder, as a Frame the decoder takes."""
    def factors(samples):
        return [[scale_factor_of(max(abs(block[ch][sb]) for block in samples)) for sb in range(config.subbands)]
                for ch in range(config.channels)]

    scale_factor = factors(blocks)
    join = [0] * config.subbands
    if config.mode == "joint":
        joint = [[[(block[0][sb] + block[1][sb]) / 2 for sb in range(config.subbands)],
                  [(block[0][sb] - block[1][sb]) / 2 for sb in range(config.subbands)]] for block in blocks]
        joint_factor = factors(joint)
        for sb in range(config.subbands - 1):
            if scale_factor[0][sb] + scale_factor[1][sb] > joint_factor[0][sb] + joint_factor[1][sb]:
                join[sb] = 1
                for block, mid_side in zip(blocks, joint):
                    block[0][sb], block[1][sb] = mid_side[0][sb], mid_side[1][sb]
                scale_factor[0][sb], scale_factor[1][sb] = joint_factor[0][sb], joint_factor[1][sb]
    bits = allocate(config, scale_factor)
    audio_sample = [[[math.floor((block[ch][sb] / 2.0 ** (scale_factor[ch][sb] + 1) + 1.0) * (2 ** bits[ch][sb] - 1)
                                 / 2.0) for sb in range(config.subbands)] for ch in range(config.channels)]
                    for block in blocks]
    return Frame(config, 0, 0, join, scale_factor, bits, audio_sample, 0)


def snr(reference: list[float], decoded: list[float], delay: int, skip: int) -> float:
    """The signal-to-noise ratio in dB of @decoded against @reference, which it lags by @delay samples; the first
    @skip samples, while the filters fill, are left out."""
    signal = noise = 0.0
    for index in range(skip, len(decoded) - delay):
        signal += reference[index] ** 2
        noise += (decoded[index + delay] - reference[index]) ** 2
    if noise == 0.0:
        return math.inf
    return 10 * math.log10(signal / noise)


def delay(subbands: int) -> int:
    """How far the filter bank's output lags its input: 10M taps of analysis and of synthesis, less the M - 1
    samples a block waits for (test_the_reference_filter_bank_reconstructs_its_input checks it)."""
    return 9 * subbands + 1


def sine(count: int, frequency: float, rate: int, amplitude: float, phase: float = 0.0) -> list[int]:
    """A sine wave rounded to 16-bit samples."""
    return [max(-32768, min(32767, round(amplitude * math.sin(2 * math.pi * frequency * n / rate + phase))))
            for n in range(count)]


def noise(count: int, amplitude: float, seed: int) -> list[int]:
    """White noise rounded to 16-bit samples, uniform in +-@amplitude."""
    generator = random.Random(seed)
    return [round(generator.uniform(-amplitude, amplitude)) for _ in range(count)]


def interleave(pcm: list[list[int]]) -> str:
    """The samples of every channel interleaved, as LogicSbc's encode step takes them: four hexadecimal digits a
    sample, two's complement."""
    return "".join(f"{pcm[ch][index] & 0xFFFF:04x}" for index in range(len(pcm[0])) for ch in range(len(pcm)))


def encode_step(config: Config, pcm: list[list[int]]) -> str:
    """LogicSbc's encode step for whole frames of @pcm."""
    assert len(pcm) == config.channels and len(pcm[0]) % config.samples == 0
    return f"encode={len(pcm[0]) // config.samples},{interleave(pcm)}"


def octets_of(step) -> bytes:
    """The frames an encode step printed, as one run of octets."""
    from emu68test.vamos import listed

    return bytes.fromhex("".join(listed(step.facts, "octets")))


@lru_cache(maxsize=64)
def cached_reference(config: Config, pcm: tuple[tuple[int, ...], ...]) -> tuple[tuple[float, ...], ...]:
    """reference_round_trip(), kept for the run under the other build."""
    return tuple(tuple(channel) for channel in reference_round_trip(config, [list(channel) for channel in pcm]))
