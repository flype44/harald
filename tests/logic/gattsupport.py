# SPDX-License-Identifier: MPL-2.0
"""What the attribute protocol and GATT client tests (test_gatt.py) build: attribute PDUs as the Core Specification
lays them out (Volume 3 Part F, 3.4), UUIDs on the Bluetooth base UUID (Volume 3 Part B, 2.5.1), the steps of
LogicCore's gatt calls, and an LE link whose MTU exchange is over."""
from __future__ import annotations

import struct

from support import ATTRIBUTE_CID, LeController, le_linked, le_out, le_rx

# Attribute opcodes (Volume 3 Part F, Table 3.42).
ERROR_RSP = 0x01
EXCHANGE_MTU_REQ, EXCHANGE_MTU_RSP = 0x02, 0x03
FIND_INFORMATION_REQ, FIND_INFORMATION_RSP = 0x04, 0x05
FIND_BY_TYPE_VALUE_REQ, FIND_BY_TYPE_VALUE_RSP = 0x06, 0x07
READ_BY_TYPE_REQ, READ_BY_TYPE_RSP = 0x08, 0x09
READ_REQ, READ_RSP = 0x0A, 0x0B
READ_BLOB_REQ, READ_BLOB_RSP = 0x0C, 0x0D
READ_MULTIPLE_REQ, READ_MULTIPLE_RSP = 0x0E, 0x0F
READ_BY_GROUP_TYPE_REQ, READ_BY_GROUP_TYPE_RSP = 0x10, 0x11
WRITE_REQ, WRITE_RSP = 0x12, 0x13
PREPARE_WRITE_REQ, EXECUTE_WRITE_REQ = 0x16, 0x18
NOTIFICATION, INDICATION, CONFIRMATION = 0x1B, 0x1D, 0x1E
READ_MULTIPLE_VARIABLE_REQ, MULTIPLE_NOTIFICATION = 0x20, 0x23
WRITE_CMD, SIGNED_WRITE_CMD = 0x52, 0xD2

# Error codes (Table 3.4).
INVALID_HANDLE, INVALID_PDU, INSUFFICIENT_AUTHENTICATION, REQUEST_NOT_SUPPORTED = 0x01, 0x04, 0x05, 0x06
INVALID_OFFSET, ATTRIBUTE_NOT_FOUND, ATTRIBUTE_NOT_LONG = 0x07, 0x0A, 0x0B

# The Format of a Find Information Response (Table 3.9).
FORMAT_16, FORMAT_128 = 0x01, 0x02

# GATT declarations (Volume 3 Part G, 3.4).
PRIMARY_SERVICE, CHARACTERISTIC = 0x2800, 0x2803

DEFAULT_MTU = 23                    # ATT_MTU on LE before an exchange (Volume 3 Part G, 5.2.1)
MTU = 247                           # CORE_ATT_MTU: what the core offers
BASE_UUID = bytes.fromhex("0000000000001000800000805f9b34fb")   # Bluetooth_Base_UUID, most significant octet first

# enum CoreGattKind, enum CoreGattStatus and the enum CoreResult LogicCore prints.
SERVICES, CHARACTERISTICS, DESCRIPTORS, READ, WRITE, COMMAND = range(6)
STATUS_OK, STATUS_ERROR, STATUS_MALFORMED, STATUS_TIMEOUT, STATUS_TOO_LARGE, STATUS_LINK_LOST = range(6)
OK, BUSY, UNKNOWN, ARGUMENT = "0", "2", "4", "5"


def alias(value: int) -> bytes:
    """The 128-bit UUID of a 16-bit or 32-bit one, most significant octet first: value x 2^96 + the base UUID."""
    return (value << 96 | int.from_bytes(BASE_UUID, "big")).to_bytes(16, "big")


def wire16(value: int) -> bytes:
    """A 16-bit UUID as an attribute PDU carries it: least significant octet first."""
    return struct.pack("<H", value)


def wire128(uuid: bytes) -> bytes:
    """A 128-bit UUID (most significant octet first) as an attribute PDU carries it: least significant octet first."""
    return uuid[::-1]


def att_rx(pdu: bytes) -> str:
    """An rx= step for an attribute PDU from the device."""
    return le_rx(ATTRIBUTE_CID, pdu)


def att_out(pdu: bytes) -> dict[str, str]:
    """What LogicCore prints for an attribute PDU the core sends."""
    return le_out(ATTRIBUTE_CID, pdu)


def exchange_request(mtu: int = MTU) -> bytes:
    """ATT_EXCHANGE_MTU_REQ: Client Rx MTU."""
    return struct.pack("<BH", EXCHANGE_MTU_REQ, mtu)


def exchange_response(mtu: int = MTU) -> bytes:
    """ATT_EXCHANGE_MTU_RSP: Server Rx MTU."""
    return struct.pack("<BH", EXCHANGE_MTU_RSP, mtu)


def error_response(request: int, handle: int, code: int) -> bytes:
    """ATT_ERROR_RSP: Request Opcode In Error, Attribute Handle In Error, Error Code."""
    return struct.pack("<BBHB", ERROR_RSP, request, handle, code)


def read_by_group_type_request(first: int, last: int, uuid: bytes = wire16(PRIMARY_SERVICE)) -> bytes:
    """ATT_READ_BY_GROUP_TYPE_REQ: Starting Handle, Ending Handle, Attribute Group Type."""
    return struct.pack("<BHH", READ_BY_GROUP_TYPE_REQ, first, last) + uuid


def read_by_group_type_response(*groups: tuple[int, int, bytes]) -> bytes:
    """ATT_READ_BY_GROUP_TYPE_RSP: Length, then each (Attribute Handle, End Group Handle, Attribute Value)."""
    data = b"".join(struct.pack("<HH", handle, end) + value for handle, end, value in groups)
    return bytes([READ_BY_GROUP_TYPE_RSP, 4 + len(groups[0][2])]) + data


def find_by_type_value_request(first: int, last: int, value: bytes, kind: int = PRIMARY_SERVICE) -> bytes:
    """ATT_FIND_BY_TYPE_VALUE_REQ: Starting Handle, Ending Handle, Attribute Type (16 bits), Attribute Value."""
    return struct.pack("<BHHH", FIND_BY_TYPE_VALUE_REQ, first, last, kind) + value


def find_by_type_value_response(*ranges: tuple[int, int]) -> bytes:
    """ATT_FIND_BY_TYPE_VALUE_RSP: each Handles Information (Found Attribute Handle, Group End Handle)."""
    return bytes([FIND_BY_TYPE_VALUE_RSP]) + b"".join(struct.pack("<HH", found, end) for found, end in ranges)


def read_by_type_request(first: int, last: int, uuid: bytes = wire16(CHARACTERISTIC)) -> bytes:
    """ATT_READ_BY_TYPE_REQ: Starting Handle, Ending Handle, Attribute Type."""
    return struct.pack("<BHH", READ_BY_TYPE_REQ, first, last) + uuid


def characteristics_response(*declarations: tuple[int, int, int, bytes]) -> bytes:
    """ATT_READ_BY_TYPE_RSP for «Characteristic»: Length, then each (Attribute Handle, and the declaration's value:
    Characteristic Properties, Characteristic Value Handle, Characteristic UUID) (Volume 3 Part G, 3.3.1)."""
    data = b"".join(struct.pack("<HBH", handle, properties, value) + uuid
                    for handle, properties, value, uuid in declarations)
    return bytes([READ_BY_TYPE_RSP, 5 + len(declarations[0][3])]) + data


def find_information_request(first: int, last: int) -> bytes:
    """ATT_FIND_INFORMATION_REQ: Starting Handle, Ending Handle."""
    return struct.pack("<BHH", FIND_INFORMATION_REQ, first, last)


def find_information_response(form: int, *pairs: tuple[int, bytes]) -> bytes:
    """ATT_FIND_INFORMATION_RSP: Format, then each (Handle, UUID)."""
    return bytes([FIND_INFORMATION_RSP, form]) + b"".join(struct.pack("<H", handle) + uuid for handle, uuid in pairs)


def read_request(handle: int) -> bytes:
    """ATT_READ_REQ: Attribute Handle."""
    return struct.pack("<BH", READ_REQ, handle)


def read_response(value: bytes) -> bytes:
    """ATT_READ_RSP: Attribute Value."""
    return bytes([READ_RSP]) + value


def read_blob_request(handle: int, offset: int) -> bytes:
    """ATT_READ_BLOB_REQ: Attribute Handle, Value Offset."""
    return struct.pack("<BHH", READ_BLOB_REQ, handle, offset)


def read_blob_response(part: bytes) -> bytes:
    """ATT_READ_BLOB_RSP: Part Attribute Value."""
    return bytes([READ_BLOB_RSP]) + part


def write_request(handle: int, value: bytes) -> bytes:
    """ATT_WRITE_REQ: Attribute Handle, Attribute Value."""
    return struct.pack("<BH", WRITE_REQ, handle) + value


def write_response() -> bytes:
    """ATT_WRITE_RSP: no parameters."""
    return bytes([WRITE_RSP])


def write_command(handle: int, value: bytes) -> bytes:
    """ATT_WRITE_CMD: Attribute Handle, Attribute Value."""
    return struct.pack("<BH", WRITE_CMD, handle) + value


def notification(handle: int, value: bytes) -> bytes:
    """ATT_HANDLE_VALUE_NTF: Attribute Handle, Attribute Value."""
    return struct.pack("<BH", NOTIFICATION, handle) + value


def indication(handle: int, value: bytes) -> bytes:
    """ATT_HANDLE_VALUE_IND: Attribute Handle, Attribute Value."""
    return struct.pack("<BH", INDICATION, handle) + value


def confirmation() -> bytes:
    """ATT_HANDLE_VALUE_CFM: no parameters."""
    return bytes([CONFIRMATION])


def ask(kind: int, first: int = 0x0001, last: int = 0xFFFF, uuid: bytes | None = None, link: int = 0) -> str:
    """A gatt= step: core_gatt_request() of a search or a read; @uuid (16 octets) filters a search for services."""
    return f"gatt={link},{kind},{first},{last}" + (f",{uuid.hex()}" if uuid is not None else "")


def write(handle: int, value: bytes, answered: bool = True, link: int = 0) -> str:
    """A gatt_write= step: a Write Request when @answered, else a Write Command."""
    return f"gatt_write={link},{handle},{int(answered)}:{value.hex()}"


def done(status: int, link: int = 0) -> str:
    """The event of a request on @link ending with @status."""
    return f"gatt_done={link},0x{status:02x}"


def value_event(link: int = 0) -> str:
    """The event of a notification or indication waiting on @link."""
    return f"gatt_value={link},0x00"


def service(first: int, last: int, uuid: bytes) -> str:
    """How gatt_result prints a struct CoreGattService."""
    return f"{first:04x},{last:04x},{uuid.hex()}"


def characteristic(handle: int, value: int, properties: int, uuid: bytes) -> str:
    """How gatt_result prints a struct CoreGattCharacteristic."""
    return f"{handle:04x},{value:04x},{properties:02x},{uuid.hex()}"


def descriptor(handle: int, uuid: bytes) -> str:
    """How gatt_result prints a struct CoreGattDescriptor."""
    return f"{handle:04x},{uuid.hex()}"


def entries(step) -> list[str]:
    """The entries gatt_result printed, in order."""
    return [step[f"gatt.{index}"] for index in range(int(step["gatt.count"]))]


def roomy() -> LeController:
    """An LE controller with room for 255 packets: tests that send many requests never wait for credits."""
    controller = LeController()
    controller.le_packets = 255
    return controller


def gatt_linked(*steps: str, mtu: int = MTU, controller: LeController | None = None) -> list[str]:
    """An LE link (link 0) whose MTU exchange the device answered with @mtu, then @steps."""
    return le_linked(att_rx(exchange_response(mtu)), *steps, controller=controller or roomy())
