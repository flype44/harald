# SPDX-License-Identifier: MPL-2.0
"""The device's side of the service discovery server (core/sdp_server.c), written from the Core Specification,
Volume 3 Part B: the requests a client sends (4.5-4.7), the reading of the responses and of the data elements in
them (3, 4.2-4.4), the channel a device opens to the server, and records to publish.

LogicCore runs a script, so a client that goes on with the continuation state of the last response cannot be
scripted ahead: a Conversation runs the steps so far again for each request, with the new request added."""
from __future__ import annotations

import struct
from dataclasses import dataclass

from emu68test.vamos import listed

from support import (FIRST_CID, HANDLE, PEER_CID, SDP_PSM, SDP_SEQUENCE, Controller, acl, attributes, l2cap,
                     linked, sdp_pdu, seq, sig_configuration_request, sig_configuration_response,
                     sig_connection_request, sig_mtu, sig_rx, text, u16, u32, u8, uuid16)

# PDU IDs (4.2) and error codes (4.4.1).
ERROR_RESPONSE = 0x01
SEARCH_REQUEST, SEARCH_RESPONSE = 0x02, 0x03
ATTRIBUTE_REQUEST, ATTRIBUTE_RESPONSE = 0x04, 0x05
SEARCH_ATTRIBUTE_REQUEST, SEARCH_ATTRIBUTE_RESPONSE = 0x06, 0x07
INVALID_HANDLE, INVALID_SYNTAX, INVALID_PDU_SIZE, INVALID_CONTINUATION = 0x0002, 0x0003, 0x0004, 0x0005

HEADER_SIZE = 5                 # PDU ID, TransactionID, ParameterLength
STATE_MAX = 16                  # the longest continuation state (4.3)
ALL = (0x0000, 0xFFFF)          # the range of every attribute ID
SERVER_HANDLE = 0x00000000      # the server's own record (5.2.1)
ROUNDS_MAX = 64                 # requests a test makes for one answer before it calls the server endless

# 16-bit UUIDs and attribute IDs (Assigned Numbers).
SDP, L2CAP, RFCOMM, HIDP, AVDTP = 0x0001, 0x0100, 0x0003, 0x0011, 0x0019
SERVER_CLASS, PUBLIC_BROWSE_ROOT = 0x1000, 0x1002
SERIAL_PORT, AUDIO_SOURCE, ADVANCED_AUDIO, HID = 0x1101, 0x110A, 0x110D, 0x1124
CLASS_LIST, PROTOCOL_LIST, BROWSE_LIST, PROFILE_LIST, MORE_PROTOCOL_LISTS = 0x0001, 0x0004, 0x0005, 0x0009, 0x000D
SERVICE_NAME, VERSION_LIST, SUPPORTED_FEATURES = 0x0100, 0x0200, 0x0311

# Records as a profile would publish them: attribute lists without the handle.
AUDIO_RECORD = attributes(
    (CLASS_LIST, seq(uuid16(AUDIO_SOURCE))),
    (PROTOCOL_LIST, seq(seq(uuid16(L2CAP), u16(AVDTP)), seq(uuid16(AVDTP), u16(0x0103)))),
    (BROWSE_LIST, seq(uuid16(PUBLIC_BROWSE_ROOT))),
    (PROFILE_LIST, seq(seq(uuid16(ADVANCED_AUDIO), u16(0x0103)))),
    (SERVICE_NAME, text("Audio Source")),
    (SUPPORTED_FEATURES, u16(0x0001)))
SERIAL_RECORD = attributes(
    (CLASS_LIST, seq(uuid16(SERIAL_PORT))),
    (PROTOCOL_LIST, seq(seq(uuid16(L2CAP)), seq(uuid16(RFCOMM), u8(3)))),
    (BROWSE_LIST, seq(uuid16(PUBLIC_BROWSE_ROOT))),
    (SERVICE_NAME, text("Serial Port")))
HID_RECORD = attributes(
    (CLASS_LIST, seq(uuid16(HID))),
    (PROTOCOL_LIST, seq(seq(uuid16(L2CAP), u16(0x0011)), seq(uuid16(HIDP)))),
    (MORE_PROTOCOL_LISTS, seq(seq(seq(uuid16(L2CAP), u16(0x0013)), seq(uuid16(HIDP))))))

# The server's own record (5.2), as the device reads it: its handle, its class, its browse group, version 1.0.
SERVER_PAIRS = [(0x0000, u32(SERVER_HANDLE)), (CLASS_LIST, seq(uuid16(SERVER_CLASS))),
                (BROWSE_LIST, seq(uuid16(PUBLIC_BROWSE_ROOT))), (VERSION_LIST, seq(u16(0x0100)))]


def roomy() -> Controller:
    """A controller with room for 1000 packets: the responses never wait for credits."""
    controller = Controller()
    controller.acl_packets = 1000
    return controller


def opened(mtu: int | None = None, handle: int = HANDLE, local: int = FIRST_CID, peer: int = PEER_CID,
           identifier: int = 1) -> list[str]:
    """The device opens a channel to the SDP PSM (its end @peer; ours @local), configures its direction (its MTU
    @mtu when given) and accepts our Configuration Request: the link's first request (identifier 1) unless
    @identifier says otherwise."""
    options = sig_mtu(mtu) if mtu is not None else b""
    return [sig_rx(sig_connection_request(0x10 + identifier, SDP_PSM, peer), handle=handle),
            sig_rx(sig_configuration_request(0x30 + identifier, local, options), handle=handle),
            sig_rx(sig_configuration_response(identifier, local), handle=handle)]


def publishing(*records: bytes) -> list[str]:
    """The steps that publish @records."""
    return [f"publish={record.hex()}" for record in records]


def serving(*records: bytes, mtu: int | None = None) -> list[str]:
    """A link up, @records published, the device's channel to the server open."""
    return linked(*publishing(*records), *opened(mtu), controller=roomy())


def ask_step(request: bytes, handle: int = HANDLE, local: int = FIRST_CID) -> str:
    """The step that gives the server @request on the channel @local of the link @handle."""
    return "ask=" + acl(handle, l2cap(local, request)).hex()


def state_parameter(state: bytes) -> bytes:
    """A ContinuationState parameter: the length octet, then the state."""
    return bytes([len(state)]) + state


def id_list(*items: int | tuple[int, int]) -> bytes:
    """An AttributeIDList (4.6.1): a 16-bit unsigned element for an ID, a 32-bit one for a range (first ID in the
    high 16 bits)."""
    return seq(*(u16(item) if isinstance(item, int) else u32(item[0] << 16 | item[1]) for item in items))


def pattern(*uuids: int) -> bytes:
    """A ServiceSearchPattern of 16-bit UUIDs."""
    return seq(*(uuid16(uuid) for uuid in uuids))


def search_request(transaction: int, uuids: bytes, maximum: int = 0xFFFF, state: bytes = b"") -> bytes:
    """SDP_ServiceSearchRequest (4.5.1): ServiceSearchPattern, MaximumServiceRecordCount, ContinuationState."""
    return sdp_pdu(SEARCH_REQUEST, transaction, uuids + struct.pack(">H", maximum) + state_parameter(state))


def attribute_request(transaction: int, handle: int, ids: bytes, maximum: int = 0xFFFF, state: bytes = b"") -> bytes:
    """SDP_ServiceAttributeRequest (4.6.1): ServiceRecordHandle, MaximumAttributeByteCount, AttributeIDList,
    ContinuationState."""
    return sdp_pdu(ATTRIBUTE_REQUEST, transaction, struct.pack(">IH", handle, maximum) + ids + state_parameter(state))


def search_attribute_request(transaction: int, uuids: bytes, ids: bytes, maximum: int = 0xFFFF,
                             state: bytes = b"") -> bytes:
    """SDP_ServiceSearchAttributeRequest (4.7.1): ServiceSearchPattern, MaximumAttributeByteCount, AttributeIDList,
    ContinuationState."""
    return sdp_pdu(SEARCH_ATTRIBUTE_REQUEST, transaction,
                   uuids + struct.pack(">H", maximum) + ids + state_parameter(state))


@dataclass
class Response:
    """One PDU the server sent, read by its header (4.2)."""
    pdu: int
    transaction: int
    parameters: bytes
    size: int           # the whole PDU's length: what the channel carried


def read_response(payload: bytes) -> Response:
    """A PDU from the server: its ParameterLength must be the parameters' length."""
    assert len(payload) >= HEADER_SIZE, f"a PDU shorter than its header: {payload.hex()}"
    pdu, transaction, length = struct.unpack(">BHH", payload[:HEADER_SIZE])
    assert length == len(payload) - HEADER_SIZE, "ParameterLength is the length of the parameters"
    return Response(pdu, transaction, payload[HEADER_SIZE:], len(payload))


def read_state(data: bytes) -> bytes:
    """A ContinuationState that ends a response's parameters: its length octet is at most 16, nothing follows."""
    assert len(data) >= 1 and data[0] <= STATE_MAX and len(data) == 1 + data[0], f"a bad state: {data.hex()}"
    return data[1:]


def search_parts(response: Response) -> tuple[int, list[int], bytes]:
    """A Service Search Response (4.5.2): TotalServiceRecordCount, the handles, the continuation state."""
    assert response.pdu == SEARCH_RESPONSE, f"not a Service Search Response: {response}"
    total, current = struct.unpack(">HH", response.parameters[:4])
    assert current <= total
    handles = list(struct.unpack(f">{current}I", response.parameters[4:4 + 4 * current]))
    return total, handles, read_state(response.parameters[4 + 4 * current:])


def attribute_parts(response: Response, pdu: int) -> tuple[bytes, bytes]:
    """An attribute response of kind @pdu (4.6.2, 4.7.2): the octets its byte count gives, the continuation state."""
    assert response.pdu == pdu, f"not PDU {pdu:#04x}: {response}"
    (count,) = struct.unpack(">H", response.parameters[:2])
    return response.parameters[2:2 + count], read_state(response.parameters[2 + count:])


def error_code(response: Response) -> int:
    """An SDP_ErrorResponse's ErrorCode (4.4.1)."""
    assert response.pdu == ERROR_RESPONSE and len(response.parameters) == 2, f"not an error response: {response}"
    return struct.unpack(">H", response.parameters)[0]


def split(data: bytes) -> list[bytes]:
    """The data elements standing back to back in @data, each whole (3): a header octet with the type in its top five
    bits and the size index in its low three, the size when the index says it follows, the value."""
    found = []
    at = 0
    while at < len(data):
        kind, index = data[at] >> 3, data[at] & 7
        if index <= 4:
            size, used = (0 if kind == 0 else 1 << index), 1
        else:
            width = {5: 1, 6: 2, 7: 4}[index]
            size, used = int.from_bytes(data[at + 1:at + 1 + width], "big"), 1 + width
        assert at + used + size <= len(data), f"an element runs past its end: {data.hex()}"
        found.append(data[at:at + used + size])
        at += used + size
    return found


def contents(item: bytes) -> bytes:
    """The elements a sequence element holds."""
    assert item[0] >> 3 == SDP_SEQUENCE and item[0] & 7 >= 5, f"not a sequence: {item.hex()}"
    used = 1 + {5: 1, 6: 2, 7: 4}[item[0] & 7]
    return item[used:]


def pairs(attribute_list: bytes) -> list[tuple[int, bytes]]:
    """An attribute list (4.6.2), one sequence element, as its (attribute ID, value element) pairs."""
    (whole,) = split(attribute_list)
    items = split(contents(whole))
    assert len(items) % 2 == 0, "an attribute ID without a value"
    for item in items[::2]:
        assert item[0] == 0x09, f"an attribute ID is a 16-bit unsigned integer: {item.hex()}"
    return [(int.from_bytes(item[1:], "big"), value) for item, value in zip(items[::2], items[1::2])]


def lists(attribute_lists: bytes) -> list[list[tuple[int, bytes]]]:
    """AttributeLists (4.7.2), one sequence element of attribute lists, as the pairs of each list."""
    (whole,) = split(attribute_lists)
    return [pairs(item) for item in split(contents(whole))]


def published(record: bytes, handle: int) -> list[tuple[int, bytes]]:
    """What the server must give of a published record: its handle first, then the record's own pairs."""
    return [(0x0000, u32(handle)), *pairs(record)]


def answers(step) -> list[bytes]:
    """The packets an ask step printed whole."""
    return [bytes.fromhex("".join(listed(step.facts, f"answer.{number}"))) for number in range(int(step["answers"]))]


def payload_of(packet: bytes, handle: int, peer: int) -> bytes:
    """The SDP PDU an ACL packet carries on the device's end of its channel."""
    kind, field, length = struct.unpack("<BHH", packet[:5])
    assert kind == 2 and field & 0x0FFF == handle and length == len(packet) - 5, f"not ACL data for {handle:#x}"
    size, cid = struct.unpack("<HH", packet[5:9])
    assert cid == peer and size == len(packet) - 9, f"not on the device's end {peer:#x}: {packet.hex()}"
    return packet[9:]


class Conversation:
    """Devices asking the server: the steps so far, run again for each request with it added at the end."""

    def __init__(self, core, steps: list[str]):
        self.core = core
        self.steps = list(steps)
        self.found = []         # the state after each step, of the last run

    def add(self, *steps: str):
        """Steps that come before the next request."""
        self.steps += steps

    def ask(self, request: bytes, handle: int = HANDLE, local: int = FIRST_CID, peer: int = PEER_CID) -> Response:
        """Give the server @request; it must answer with exactly one PDU."""
        (found,) = self.batch([request], handle, local, peer)
        assert len(found) == 1, f"{len(found)} answers to one request"
        return found[0]

    def batch(self, requests: list[bytes], handle: int = HANDLE, local: int = FIRST_CID,
              peer: int = PEER_CID) -> list[list[Response]]:
        """Give the server @requests one after the other in one run: the PDUs it answered each with."""
        start = len(self.steps)
        self.steps += [ask_step(request, handle, local) for request in requests]
        self.found = self.core(*self.steps)
        return [[read_response(payload_of(packet, handle, peer)) for packet in answers(step)]
                for step in self.found[start:]]

    def handles(self, uuids: bytes, maximum: int = 0xFFFF, **channel) -> tuple[list[int], list[Response]]:
        """Every handle a Service Search for @uuids gives, continued as long as the server says: the handles and the
        responses. Each response's TotalServiceRecordCount is the same."""
        found, responses, state, totals = [], [], b"", set()
        for transaction in range(1, ROUNDS_MAX):
            response = self.ask(search_request(transaction, uuids, maximum, state), **channel)
            assert response.transaction == transaction
            total, handles, state = search_parts(response)
            found += handles
            responses.append(response)
            totals.add(total)
            if not state:
                assert totals == {len(found)}, "TotalServiceRecordCount is what all parts hold"
                return found, responses
        raise AssertionError("the answer does not end")

    def collect(self, build, pdu: int, **channel) -> tuple[bytes, list[Response]]:
        """An attribute answer whole: ask with @build(transaction, state) as long as the server says to go on; the
        answer's octets and the responses."""
        data, responses, state = b"", [], b""
        for transaction in range(1, ROUNDS_MAX):
            response = self.ask(build(transaction, state), **channel)
            assert response.transaction == transaction
            part, state = attribute_parts(response, pdu)
            data += part
            responses.append(response)
            if not state:
                return data, responses
        raise AssertionError("the answer does not end")

    def attributes(self, handle: int, ids: bytes = id_list(ALL), maximum: int = 0xFFFF,
                   **channel) -> tuple[list[tuple[int, bytes]], list[Response]]:
        """A record's attributes by a Service Attribute request, as pairs, and the responses."""
        data, responses = self.collect(lambda transaction, state: attribute_request(transaction, handle, ids, maximum,
                                                                                    state), ATTRIBUTE_RESPONSE,
                                       **channel)
        return pairs(data), responses

    def search_attributes(self, uuids: bytes, ids: bytes = id_list(ALL), maximum: int = 0xFFFF,
                          **channel) -> tuple[bytes, list[Response]]:
        """The AttributeLists of a Service Search Attribute request, whole, and the responses."""
        return self.collect(lambda transaction, state: search_attribute_request(transaction, uuids, ids, maximum,
                                                                                state), SEARCH_ATTRIBUTE_RESPONSE,
                            **channel)
