# SPDX-License-Identifier: MPL-2.0
"""What the remote control's tests share (LogicRemote, tests/logic/remote.c): AVCTP packets, AV/C frames and AVRCP
PDUs built and taken apart as AVCTP 1.4 (6.1), AVRCP 1.6.3 (4, 6, 24, 29) and the AV/C frames those show lay them
out, independently of the code under test, and a reader of SDP data elements for the service records."""
from __future__ import annotations

from typing import NamedTuple

from emu68test.vamos import listed

# AVCTP (AVCTP 1.4, 6.1): the packet types, the profile ID, the PSM.
SINGLE, START, CONTINUE, END = 0, 1, 2, 3
PROFILE = 0x110E                # A/V Remote Control
PSM = 0x0017                    # AVCTP
PSM_BROWSING = 0x001B           # AVCTP_Browsing
SECURITY = 2                    # HARALD_SECURITY_MEDIUM
MTU = 672
FIRST = 100                     # the first channel LogicRemote's platform gives the remote; the next is one more
FOREVER = 0xFFFFFFFF            # REMOTE_WAIT_FOREVER

# AV/C (AVRCP 24, 29; the ctype and response codes of 24.10 and 24.16).
CONTROL, STATUS, NOTIFY = 0x0, 0x1, 0x3
NOT_IMPLEMENTED, ACCEPTED, REJECTED, STABLE, CHANGED, INTERIM = 0x8, 0x9, 0xA, 0xC, 0xD, 0xF
UNIT = 0xFF                     # subunit type Unit (0x1F), ID Ignore (7)
PANEL = 0x48                    # subunit type Panel (9), ID 0
VENDOR_DEPENDENT, UNIT_INFO, SUBUNIT_INFO, PASS_THROUGH = 0x00, 0x30, 0x31, 0x7C
COMPANY = 0x001958              # the Bluetooth SIG (AVRCP 4.3.1)

# AVRCP PDUs, capabilities, events and error codes (AVRCP 4.5, 6.4, 27, 6.15.3).
GET_CAPABILITIES, GET_ELEMENT_ATTRIBUTES, GET_PLAY_STATUS, REGISTER_NOTIFICATION = 0x10, 0x20, 0x30, 0x31
SET_ABSOLUTE_VOLUME = 0x50
INFORM_DISPLAYABLE_CHARACTER_SET = 0x17
CAPABILITY_COMPANY, CAPABILITY_EVENTS = 0x02, 0x03
EVENT_PLAYBACK_STATUS, EVENT_TRACK_CHANGED, EVENT_VOLUME = 0x01, 0x02, 0x0D
INVALID_COMMAND, INVALID_PARAMETER, PARAMETER_CONTENT = 0x00, 0x01, 0x02
STOPPED, PLAYING, PAUSED = 0, 1, 2

# The operation IDs of PASS THROUGH (the AV/C Panel's; AVRCP 24.3 shows play, 24.10 the vendor unique one).
VOLUME_UP, VOLUME_DOWN, MUTE, PLAY, STOP, PAUSE = 0x41, 0x42, 0x43, 0x44, 0x45, 0x46
REWIND, FAST_FORWARD, EJECT, FORWARD, BACKWARD, VENDOR_UNIQUE = 0x48, 0x49, 0x4A, 0x4B, 0x4C, 0x7E
OPERATIONS = {"volume up": VOLUME_UP, "volume down": VOLUME_DOWN, "mute": MUTE, "play": PLAY, "stop": STOP,
              "pause": PAUSE, "rewind": REWIND, "fast forward": FAST_FORWARD, "forward": FORWARD,
              "backward": BACKWARD}
RELEASE = 0x80                  # the state flag of a release (AVRCP 24.3)

# The timers (audio/remote.h).
DELAY_MS, RESPONSE_MS, PRESS_MS = 2000, 3000, 2000
RETRY_MIN_MS, RETRY_MAX_MS = 100, 1000
FRAME_MAX = 512
SEND_MAX = 48
OUTBOX = 4


class Packet(NamedTuple):
    """An AVCTP packet taken apart."""
    label: int
    kind: int                   # SINGLE, START, CONTINUE or END
    response: bool
    ipid: bool                  # only a single or a start packet has it
    count: int                  # a start packet's number of packets, else 0
    pid: int | None             # a single or a start packet's profile ID
    payload: bytes              # the message information


class Frame(NamedTuple):
    """An AV/C frame taken apart."""
    code: int                   # the ctype of a command, the response code of an answer
    address: int
    opcode: int
    operands: bytes


class Pdu(NamedTuple):
    """An AVRCP PDU taken apart."""
    pdu: int
    packet: int                 # the packet type: 0 for a PDU in one frame
    length: int                 # the parameter length as the PDU says
    parameters: bytes


def avctp(label: int, response: bool, frame: bytes, pid: int = PROFILE, ipid: bool = False) -> bytes:
    """A single AVCTP packet (AVCTP 6.1.1): the header octet, the profile ID, the message."""
    return bytes([label << 4 | SINGLE << 2 | response << 1 | ipid]) + pid.to_bytes(2, "big") + frame


def fragments(label: int, response: bool, frame: bytes, size: int, pid: int = PROFILE) -> list[bytes]:
    """A message as the packets of AVCTP 6.1.2: a start packet of @size octets, continue packets of the same size,
    an end packet that is the rest."""
    first = size - 4                                    # the start packet: header, number of packets, profile ID
    rest = size - 1                                     # the others: the header octet
    pieces = [frame[:first]]
    for at in range(first, len(frame), rest):
        pieces.append(frame[at:at + rest])
    count = len(pieces)
    packets = [bytes([label << 4 | START << 2 | response << 1, count]) + pid.to_bytes(2, "big") + pieces[0]]
    for number, piece in enumerate(pieces[1:], start=1):
        kind = END if number == count - 1 else CONTINUE
        packets.append(bytes([label << 4 | kind << 2 | response << 1]) + piece)
    return packets


def packet(data: bytes) -> Packet:
    """Take an AVCTP packet apart."""
    header = data[0]
    kind = header >> 2 & 3
    common = dict(label=header >> 4, kind=kind, response=bool(header & 2))
    if kind == SINGLE:
        return Packet(**common, ipid=bool(header & 1), count=0, pid=int.from_bytes(data[1:3], "big"),
                      payload=data[3:])
    if kind == START:
        return Packet(**common, ipid=bool(header & 1), count=data[1], pid=int.from_bytes(data[2:4], "big"),
                      payload=data[4:])
    return Packet(**common, ipid=False, count=0, pid=None, payload=data[1:])


def frame(code: int, address: int, opcode: int, operands: bytes = b"") -> bytes:
    """An AV/C frame: ctype or response, address, opcode, operands (AVRCP 29)."""
    return bytes([code, address, opcode]) + operands


def avc(data: bytes) -> Frame:
    """Take an AV/C frame apart."""
    return Frame(data[0] & 0x0F, data[1], data[2], data[3:])


def vendor(code: int, pdu: int, parameters: bytes, *, address: int = PANEL, company: int = COMPANY, packet_type: int = 0,
           length: int | None = None) -> bytes:
    """A VENDOR DEPENDENT frame with an AVRCP PDU (AVRCP 6.3.1, Table 6.2): company ID, PDU ID, the packet type
    octet, the parameter length, the parameters. @length when it is to be wrong."""
    size = len(parameters) if length is None else length
    return frame(code, address, VENDOR_DEPENDENT,
                 company.to_bytes(3, "big") + bytes([pdu, packet_type]) + size.to_bytes(2, "big") + parameters)


def pdu(data: bytes) -> Pdu:
    """Take the PDU out of a VENDOR DEPENDENT frame, checking the company ID."""
    parsed = avc(data)
    assert parsed.opcode == VENDOR_DEPENDENT, "not a vendor dependent frame"
    assert int.from_bytes(parsed.operands[:3], "big") == COMPANY, "not the Bluetooth SIG's company ID"
    return Pdu(parsed.operands[3], parsed.operands[4], int.from_bytes(parsed.operands[5:7], "big"),
               parsed.operands[7:])


def pass_through(operation: int, *, release: bool = False, code: int = CONTROL, address: int = PANEL,
                 data: bytes = b"", length: int | None = None) -> bytes:
    """A PASS THROUGH frame (AVRCP 24.3): the state flag and the operation ID, the data length, the data."""
    size = len(data) if length is None else length
    return frame(code, address, PASS_THROUGH, bytes([release * RELEASE | operation, size]) + data)


def command(label: int, data: bytes, pid: int = PROFILE) -> str:
    """A data= step: a command of the device, as one AVCTP packet."""
    return data_step(avctp(label, False, data, pid))


def answer(label: int, data: bytes) -> str:
    """A data= step: a response of the device, as one AVCTP packet."""
    return data_step(avctp(label, True, data))


def data_step(octets: bytes, channel: int = FIRST) -> str:
    """A data= step for a channel."""
    return f"data={channel}:{octets.hex()}"


def volume_answer(label: int, code: int, volume: int) -> str:
    """The device's answer to RegisterNotification of the volume event (AVRCP 24.17)."""
    return answer(label, vendor(code, REGISTER_NOTIFICATION, bytes([EVENT_VOLUME, volume])))


def set_answer(label: int, code: int, volume: int) -> str:
    """The device's answer to SetAbsoluteVolume (AVRCP 24.16)."""
    return answer(label, vendor(code, SET_ABSOLUTE_VOLUME, bytes([volume])))


class RemoteStep:
    """The state LogicRemote printed after one step."""

    def __init__(self, step):
        self.facts = step.facts

    def __getitem__(self, key: str) -> str:
        return self.facts[key]

    def __contains__(self, key: str) -> bool:
        return key in self.facts

    @property
    def calls(self) -> list[str]:
        """What the remote called in this step, in order."""
        return listed(self.facts, "call")

    @property
    def wait(self) -> int:
        return int(self.facts["wait"])

    @property
    def devices(self) -> int:
        return int(self.facts["devices"])

    @property
    def result(self) -> str:
        return self.facts["result"]

    @property
    def record(self) -> bytes:
        """The record the step made."""
        return bytes.fromhex(self.facts["record.hex"])

    @property
    def sent(self) -> list[tuple[int, bytes]]:
        """The packets the remote sent in this step: the channel and the octets."""
        return [(int(call.split()[1]), bytes.fromhex(call.split()[2] if len(call.split()) > 2 else ""))
                for call in self.calls if call.split()[0] == "send"]

    @property
    def packets(self) -> list[bytes]:
        """The octets of what was sent, on any channel."""
        return [octets for _, octets in self.sent]

    def group(self, name: str) -> dict[str, str]:
        """The facts name.*, without the prefix."""
        return {key[len(name) + 1:]: value for key, value in self.facts.items() if key.startswith(name + ".")}


def calls(steps: list[RemoteStep]) -> list[str]:
    """What the remote called over @steps, in order."""
    return [call for step in steps for call in step.calls]


def sent(steps: list[RemoteStep]) -> list[bytes]:
    """The packets the remote sent over @steps, in order."""
    return [octets for step in steps for octets in step.packets]


def open_call(device: int, channel: int) -> str:
    """The remote's open of a control channel, as LogicRemote prints it."""
    return f"open {device} {PSM} {SECURITY} {channel}"


def connect(device: int = 1, channel: int = FIRST) -> list[str]:
    """The steps that bring a device to an open channel, the remote opening it."""
    return [f"audio_up={device},1", f"opened={channel},{MTU}"]


def registration(steps: list[RemoteStep]) -> Packet:
    """The volume registration among the packets sent over @steps: the first packet, which must be one."""
    first = packet(sent(steps)[0])
    body = avc(first.payload)
    assert (first.kind, first.response, first.pid, body.code, body.address) == (SINGLE, False, PROFILE, NOTIFY, PANEL)
    assert pdu(first.payload) == Pdu(REGISTER_NOTIFICATION, 0, 5, bytes([EVENT_VOLUME, 0, 0, 0, 0]))
    return first


# SDP data elements (Core Specification Volume 3 Part B, 3): read independently of the code under test.
def element(data: bytes, at: int = 0) -> tuple[object, int]:
    """Read one data element: an unsigned number as an int, a UUID as ("uuid", number), a sequence as a list.
    Returns it and where the next one starts."""
    header = data[at]
    kind, size_index = header >> 3, header & 7
    at += 1
    if size_index < 5:
        size = 1 << size_index
    else:
        width = {5: 1, 6: 2, 7: 4}[size_index]
        size = int.from_bytes(data[at:at + width], "big")
        at += width
    body = data[at:at + size]
    assert len(body) == size, "an element runs past the end"
    if kind == 1:
        return int.from_bytes(body, "big"), at + size
    if kind == 3:
        return ("uuid", int.from_bytes(body, "big")), at + size
    assert kind == 6, f"an element of type {kind} is not one a record has"
    items, inner = [], 0
    while inner < size:
        value, inner = element(body, inner)
        items.append(value)
    return items, at + size


def attributes(record: bytes) -> dict[int, object]:
    """A service record's AttributeList (SDP 4.7): one sequence of attribute ID and value in turn, that fills the
    record exactly. The attribute IDs must be in ascending order."""
    parsed, end = element(record)
    assert end == len(record), "the record is longer than its sequence"
    assert isinstance(parsed, list) and len(parsed) % 2 == 0
    found = dict(zip(parsed[0::2], parsed[1::2]))
    assert list(found) == sorted(found) and len(found) == len(parsed) // 2
    return found
