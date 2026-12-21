# SPDX-License-Identifier: MPL-2.0
"""What the hands-free service's tests share (LogicHfp, tests/logic/hfp.c): RFCOMM frames and control messages
built and taken apart as RFCOMM 1.2 (4, 5, 6.5) and TS 07.10 (5.2, 5.4.6) lay them out, AT command lines as HFP 1.10
(5.1) frames them, and SDP records, independently of the code under test."""
from __future__ import annotations

from typing import NamedTuple

from emu68test.vamos import listed

PSM = 0x0003                    # RFCOMM
SECURITY = 2                    # HARALD_SECURITY_MEDIUM
MTU = 672
FIRST = 100                     # the first channel LogicHfp's platform gives; the next is one more
FOREVER = 0xFFFFFFFF            # RFCOMM_WAIT_FOREVER

# Frame types without P/F (TS 07.10 5.2.1.3, Table 2) and the P/F bit.
SABM, UA, DM, DISC, UIH = 0x2F, 0x63, 0x0F, 0x43, 0xEF
PF = 0x10

# Control message types without EA and C/R (TS 07.10 5.4.6.3).
PN, PSC, CLD, TEST, FCON, FCOFF, MSC, NSC, RPN, RLS = 0x80, 0x40, 0xC0, 0x20, 0xA0, 0x60, 0xE0, 0x10, 0x90, 0x50
CL_OFFER, CL_TAKEN = 0xF, 0xE   # PN's convergence layer: credits offered, taken (RFCOMM 5.5.3)
READY = 0x8D                    # MSC's signals as hfp/rfcomm.h sends them: EA, RTC, RTR, DV

# The timers and sizes of hfp/rfcomm.h.
T1_MS, T1_DLC_MS, T2_MS = 20000, 60000, 20000
FRAME_SIZE = 256
CREDITS = 7
CREDITS_LOW = 2
OUTBOX = 512


def fcs(octets: bytes) -> int:
    """The FCS of TS 07.10 5.2.1.6: x^8 + x^2 + x + 1 over the bits as they are sent, least significant first,
    the register preset to ones, the ones complement sent. Done here a bit at a time from the polynomial."""
    register = 0xFF
    for octet in octets:
        for bit in range(8):
            incoming = (octet >> bit) & 1
            top = register & 1
            register >>= 1
            if top ^ incoming:
                register ^= 0xE0    # the polynomial's x^0, x^1, x^2 terms, seen from the end the bits leave
    return 0xFF - register


def address(dlci: int, cr: bool) -> int:
    """The address octet: EA, C/R, the DLCI (TS 07.10 5.2.1.2)."""
    return 1 | cr << 1 | dlci << 2


def length_field(length: int) -> bytes:
    """The length field: one octet up to 127, else two (TS 07.10 5.2.1.5)."""
    if length <= 127:
        return bytes([length << 1 | 1])
    return bytes([(length & 0x7F) << 1, length >> 7])


def frame(dlci: int, cr: bool, control: int, info: bytes = b"", pf: bool = True, credit: int | None = None) -> bytes:
    """A frame without its flags (RFCOMM 5.1, 6.5.2): the FCS covers address and control of a UIH frame, and the
    length too for the others."""
    head = bytes([address(dlci, cr), control | (PF if pf else 0)])
    size = length_field(len(info))
    covered = head if control == UIH else head + size
    return head + size + (bytes([credit]) if credit is not None else b"") + info + bytes([fcs(covered)])


def sabm(dlci: int, cr: bool) -> bytes:
    return frame(dlci, cr, SABM)


def ua(dlci: int, cr: bool) -> bytes:
    return frame(dlci, cr, UA)


def dm(dlci: int, cr: bool) -> bytes:
    return frame(dlci, cr, DM)


def disc(dlci: int, cr: bool) -> bytes:
    return frame(dlci, cr, DISC)


def uih(dlci: int, cr: bool, info: bytes = b"", credit: int | None = None) -> bytes:
    """A UIH frame; with credits it has P/F set and the credit octet."""
    return frame(dlci, cr, UIH, info, pf=credit is not None, credit=credit)


def message(kind: int, command: bool, values: bytes) -> bytes:
    """A control message: type with EA and C/R, length, values (TS 07.10 5.4.6.1)."""
    return bytes([kind | command << 1 | 1, len(values) << 1 | 1]) + values


def control(cr: bool, kind: int, command: bool, values: bytes) -> bytes:
    """A control message in a UIH frame on DLCI 0."""
    return uih(0, cr, message(kind, command, values))


def pn(dlci: int, cl: int, n1: int, k: int, priority: int = 7) -> bytes:
    """PN's values (TS 07.10 5.4.6.3.1, RFCOMM 5.5.3)."""
    return bytes([dlci, cl << 4, priority, 0, n1 & 0xFF, n1 >> 8, 0, k])


def msc(dlci: int, signals: int = READY) -> bytes:
    """MSC's values: the DLCI octet (EA, bit 2 set) and the signals (TS 07.10 5.4.6.3.7)."""
    return bytes([dlci << 2 | 3, signals])


def at(text: str) -> bytes:
    """A command line as the HF sends it: the text and CR (HFP 5.1)."""
    return text.encode() + b"\r"


def results(*texts: str) -> bytes:
    """What the gateway answers: each result framed by CR LF (HFP 5.1)."""
    return b"".join(b"\r\n" + text.encode() + b"\r\n" for text in texts)


def data(channel: int, octets: bytes) -> str:
    """A data= step."""
    return f"data={channel}:{octets.hex()}"


def ag_data(port: int, octets: bytes) -> str:
    """An ag_data= step."""
    return f"ag_data={port}:{octets.hex()}"


def send(channel: int, octets: bytes) -> str:
    """A send call as LogicHfp prints it."""
    return f"send {channel} {octets.hex()}"


def open_call(device: int, channel: int) -> str:
    """The multiplexer's open of an L2CAP channel, as LogicHfp prints it."""
    return f"open {device} {PSM} {SECURITY} {channel}"


class Frame(NamedTuple):
    """A frame taken apart."""
    dlci: int
    cr: bool
    control: int
    pf: bool
    credit: int | None
    info: bytes


def parse(octets: bytes, credit_based: bool = True) -> Frame:
    """Take a frame apart and check its FCS and length."""
    dlci, cr = octets[0] >> 2, bool(octets[0] & 2)
    control, pf = octets[1] & ~PF & 0xFF, bool(octets[1] & PF)
    at_ = 3 if octets[2] & 1 else 4
    length = octets[2] >> 1 if octets[2] & 1 else (octets[2] >> 1) | octets[3] << 7
    credit = None
    if control == UIH and pf and dlci != 0 and credit_based:
        credit, at_ = octets[at_], at_ + 1
    info = octets[at_:at_ + length]
    assert len(octets) == at_ + length + 1, "the frame's length is not what it says"
    covered = octets[:2] if control == UIH else octets[:3 if octets[2] & 1 else 4]
    assert octets[-1] == fcs(covered), "wrong FCS"
    return Frame(dlci, cr, control, pf, credit, info)


class HfpStep:
    """The state LogicHfp printed after one step."""

    def __init__(self, step):
        self.facts = step.facts

    def __getitem__(self, key: str) -> str:
        return self.facts[key]

    def __contains__(self, key: str) -> bool:
        return key in self.facts

    @property
    def calls(self) -> list[str]:
        """What the parts called in this step, in order."""
        return listed(self.facts, "call")

    @property
    def wait(self) -> int:
        return int(self.facts["wait"])

    @property
    def ports(self) -> int:
        return int(self.facts["ports"])

    @property
    def result(self) -> str:
        return self.facts["result"]

    @property
    def record(self) -> bytes:
        return bytes.fromhex(self.facts["record.hex"])

    @property
    def sent(self) -> list[bytes]:
        """The frames sent in this step."""
        return [bytes.fromhex(call.split()[2] if len(call.split()) > 2 else "")
                for call in self.calls if call.split()[0] == "send"]

    def group(self, name: str) -> dict[str, str]:
        """The facts name.*, without the prefix."""
        return {key[len(name) + 1:]: value for key, value in self.facts.items() if key.startswith(name + ".")}


def calls(steps: list[HfpStep]) -> list[str]:
    """What the parts called over @steps, in order."""
    return [call for step in steps for call in step.calls]
