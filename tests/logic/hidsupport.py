# SPDX-License-Identifier: MPL-2.0
"""What the HID host's tests share (LogicHid, tests/logic/hid.c): report descriptors built item by item as the
USB HID specification encodes them, HID service records and the bond block as their specifications lay them
out, the HID protocol's messages, and the scripts that bring a device to a connection."""
from __future__ import annotations

import struct
import zlib

from emu68test.vamos import listed

from support import SDP_TEXT, attributes, boolean, element, seq, u8, u16, uuid16

# Short items (USB HID 1.11, 6.2.2.2): the prefix octet is the tag and the type; its low two bits are the size.
INPUT, OUTPUT, FEATURE, COLLECTION, END_COLLECTION = 0x80, 0x90, 0xB0, 0xA0, 0xC0
USAGE_PAGE, LOGICAL_MINIMUM, LOGICAL_MAXIMUM, REPORT_SIZE, REPORT_ID, REPORT_COUNT = 0x04, 0x14, 0x24, 0x74, 0x84, 0x94
USAGE, USAGE_MINIMUM, USAGE_MAXIMUM = 0x08, 0x18, 0x28
# Main item data (6.2.2.5) and collection types (6.2.2.6).
DATA_ARRAY, CONSTANT, DATA_VARIABLE, DATA_VARIABLE_RELATIVE = 0x00, 0x01, 0x02, 0x06
NULL_STATE = 0x40
PHYSICAL, APPLICATION = 0x00, 0x01
# Usage pages and usages (HID Usage Tables 1.5).
GENERIC_DESKTOP, KEYBOARD, LEDS, BUTTONS, CONSUMER = 0x01, 0x07, 0x08, 0x09, 0x0C
POINTER, MOUSE, GAMEPAD, KEYBOARD_DEVICE, X, Y, WHEEL = 0x01, 0x02, 0x05, 0x06, 0x30, 0x31, 0x38
CONSUMER_CONTROL, AC_PAN, VOLUME = 0x01, 0x238, 0xE0
VOLUME_UP, VOLUME_DOWN, MUTE, PLAY_PAUSE, NEXT_TRACK = 0xE9, 0xEA, 0xE2, 0xCD, 0xB5
KEY_A, KEY_B, KEY_C, KEY_CAPS_LOCK, ROLLOVER = 0x04, 0x05, 0x06, 0x39, 0x01
LEFT_CONTROL, LEFT_SHIFT, RIGHT_GUI = 0xE0, 0xE1, 0xE7

# The HID protocol (Human Interface Device Profile 1.1.1, 3.1): header octets.
HANDSHAKE_OK, HANDSHAKE_UNSUPPORTED = "00", "03"
UNPLUG = "15"
SET_PROTOCOL_REPORT = "71"
DATA_INPUT, DATA_OUTPUT = "a1", "a2"
PSM_CONTROL, PSM_INTERRUPT = 0x11, 0x13
SECURITY = 2                    # HARALD_SECURITY_MEDIUM
MTU = 672
FIRST = 100                     # the first channel LogicHid's platform gives the host; the next is one more

# The attributes of a HID service record (profile, 5.3.3).
PARSER_VERSION, SUBCLASS, COUNTRY, VIRTUAL_CABLE, RECONNECT_INITIATE, DESCRIPTOR_LIST = range(0x0201, 0x0207)
NORMALLY_CONNECTABLE, BOOT_DEVICE = 0x020D, 0x020E
REPORT_DESCRIPTOR = 0x22
# enum HidHostFlag, and the bond block's layout (hid/cache.c).
FLAG_VIRTUAL_CABLE, FLAG_RECONNECT, FLAG_CONNECTABLE, FLAG_BOOT = 1, 2, 4, 8
BLOCK_VERSION = 1
BLOCK_MAX = 1024
BLOCK_OVERHEAD = 12
DESCRIPTOR_MAX = 2048


def item(prefix: int, value: int | None = None, size: int | None = None) -> bytes:
    """One short item: the prefix with its size code, and the value in 0, 1, 2 or 4 octets, little-endian, the
    smallest that holds it (signed when negative) unless @size says otherwise."""
    if value is None:
        return bytes([prefix])
    if size is None:
        if value < 0:
            size = 1 if value >= -0x80 else 2 if value >= -0x8000 else 4
        else:
            size = 1 if value < 0x100 else 2 if value < 0x10000 else 4
    code = {1: 1, 2: 2, 4: 3}[size]
    return bytes([prefix | code]) + (value & (1 << 8 * size) - 1).to_bytes(size, "little")


def items(*parts: tuple) -> bytes:
    """A run of items, each given as (prefix[, value[, size]])."""
    return b"".join(item(*part) for part in parts)


# The boot keyboard's descriptor, as USB HID 1.11 gives it in B.1: the modifier byte, a reserved byte, five
# LEDs and their padding as an output report, and an array of six keys.
BOOT_KEYBOARD = items(
    (USAGE_PAGE, GENERIC_DESKTOP), (USAGE, KEYBOARD_DEVICE), (COLLECTION, APPLICATION),
    (REPORT_SIZE, 1), (REPORT_COUNT, 8), (USAGE_PAGE, KEYBOARD), (USAGE_MINIMUM, 224), (USAGE_MAXIMUM, 231),
    (LOGICAL_MINIMUM, 0), (LOGICAL_MAXIMUM, 1), (INPUT, DATA_VARIABLE),
    (REPORT_COUNT, 1), (REPORT_SIZE, 8), (INPUT, CONSTANT),
    (REPORT_COUNT, 5), (REPORT_SIZE, 1), (USAGE_PAGE, LEDS), (USAGE_MINIMUM, 1), (USAGE_MAXIMUM, 5),
    (OUTPUT, DATA_VARIABLE),
    (REPORT_COUNT, 1), (REPORT_SIZE, 3), (OUTPUT, CONSTANT),
    (REPORT_COUNT, 6), (REPORT_SIZE, 8), (LOGICAL_MINIMUM, 0), (LOGICAL_MAXIMUM, 255),
    (USAGE_PAGE, KEYBOARD), (USAGE_MINIMUM, 0), (USAGE_MAXIMUM, 255), (INPUT, DATA_ARRAY),
    (END_COLLECTION,))

# The boot mouse's descriptor, as USB HID 1.11 gives it in B.2: three buttons, padding, X and Y.
BOOT_MOUSE = items(
    (USAGE_PAGE, GENERIC_DESKTOP), (USAGE, MOUSE), (COLLECTION, APPLICATION),
    (USAGE, POINTER), (COLLECTION, PHYSICAL),
    (REPORT_COUNT, 3), (REPORT_SIZE, 1), (USAGE_PAGE, BUTTONS), (USAGE_MINIMUM, 1), (USAGE_MAXIMUM, 3),
    (LOGICAL_MINIMUM, 0), (LOGICAL_MAXIMUM, 1), (INPUT, DATA_VARIABLE),
    (REPORT_COUNT, 1), (REPORT_SIZE, 5), (INPUT, CONSTANT),
    (REPORT_SIZE, 8), (REPORT_COUNT, 2), (USAGE_PAGE, GENERIC_DESKTOP), (USAGE, X), (USAGE, Y),
    (LOGICAL_MINIMUM, -127), (LOGICAL_MAXIMUM, 127), (INPUT, DATA_VARIABLE_RELATIVE),
    (END_COLLECTION,), (END_COLLECTION,))

# A keyboard with a pointing stick and media keys, as such devices are made: three reports with IDs.
#   1  keyboard: modifiers, a reserved byte, six keys; output: five LEDs
#   2  mouse: five buttons, X and Y in 16 bits, a wheel, a horizontal wheel (AC Pan)
#   3  consumer control: two 16-bit usages
COMBO_KEYBOARD, COMBO_MOUSE, COMBO_CONSUMER = 1, 2, 3
COMBO = items(
    (USAGE_PAGE, GENERIC_DESKTOP), (USAGE, KEYBOARD_DEVICE), (COLLECTION, APPLICATION), (REPORT_ID, COMBO_KEYBOARD),
    (USAGE_PAGE, KEYBOARD), (USAGE_MINIMUM, 224), (USAGE_MAXIMUM, 231), (LOGICAL_MINIMUM, 0), (LOGICAL_MAXIMUM, 1),
    (REPORT_SIZE, 1), (REPORT_COUNT, 8), (INPUT, DATA_VARIABLE),
    (REPORT_COUNT, 1), (REPORT_SIZE, 8), (INPUT, CONSTANT),
    (USAGE_PAGE, LEDS), (USAGE_MINIMUM, 1), (USAGE_MAXIMUM, 5), (REPORT_COUNT, 5), (REPORT_SIZE, 1),
    (OUTPUT, DATA_VARIABLE), (REPORT_COUNT, 1), (REPORT_SIZE, 3), (OUTPUT, CONSTANT),
    (USAGE_PAGE, KEYBOARD), (USAGE_MINIMUM, 0), (USAGE_MAXIMUM, 164), (LOGICAL_MINIMUM, 0), (LOGICAL_MAXIMUM, 164),
    (REPORT_COUNT, 6), (REPORT_SIZE, 8), (INPUT, DATA_ARRAY),
    (END_COLLECTION,),
    (USAGE_PAGE, GENERIC_DESKTOP), (USAGE, MOUSE), (COLLECTION, APPLICATION), (REPORT_ID, COMBO_MOUSE),
    (USAGE, POINTER), (COLLECTION, PHYSICAL),
    (USAGE_PAGE, BUTTONS), (USAGE_MINIMUM, 1), (USAGE_MAXIMUM, 5), (LOGICAL_MINIMUM, 0), (LOGICAL_MAXIMUM, 1),
    (REPORT_COUNT, 5), (REPORT_SIZE, 1), (INPUT, DATA_VARIABLE),
    (REPORT_COUNT, 1), (REPORT_SIZE, 3), (INPUT, CONSTANT),
    (USAGE_PAGE, GENERIC_DESKTOP), (USAGE, X), (USAGE, Y), (LOGICAL_MINIMUM, -32767), (LOGICAL_MAXIMUM, 32767),
    (REPORT_SIZE, 16), (REPORT_COUNT, 2), (INPUT, DATA_VARIABLE_RELATIVE),
    (USAGE, WHEEL), (LOGICAL_MINIMUM, -127), (LOGICAL_MAXIMUM, 127), (REPORT_SIZE, 8), (REPORT_COUNT, 1),
    (INPUT, DATA_VARIABLE_RELATIVE),
    (USAGE_PAGE, CONSUMER), (USAGE, AC_PAN), (INPUT, DATA_VARIABLE_RELATIVE),
    (END_COLLECTION,), (END_COLLECTION,),
    (USAGE_PAGE, CONSUMER), (USAGE, CONSUMER_CONTROL), (COLLECTION, APPLICATION), (REPORT_ID, COMBO_CONSUMER),
    (USAGE_MINIMUM, 0), (USAGE_MAXIMUM, 0x3FF), (LOGICAL_MINIMUM, 0), (LOGICAL_MAXIMUM, 0x3FF),
    (REPORT_SIZE, 16), (REPORT_COUNT, 2), (INPUT, DATA_ARRAY),
    (END_COLLECTION,))


class HidStep:
    """The state LogicHid printed after one step."""

    def __init__(self, step):
        self.facts = step.facts

    def __getitem__(self, key: str) -> str:
        return self.facts[key]

    def __contains__(self, key: str) -> bool:
        return key in self.facts

    @property
    def calls(self) -> list[str]:
        """What the host called in this step, in order."""
        return listed(self.facts, "call")

    @property
    def wait(self) -> int:
        return int(self.facts["wait"])

    @property
    def devices(self) -> int:
        return int(self.facts["devices"])

    @property
    def block(self) -> bytes:
        """The block the host stored in this step."""
        return bytes.fromhex("".join(listed(self.facts, "block")))

    def group(self, name: str) -> dict[str, str]:
        """The facts name.*, without the prefix."""
        return {key[len(name) + 1:]: value for key, value in self.facts.items() if key.startswith(name + ".")}


def calls(steps: list[HidStep]) -> list[str]:
    """What the host called over @steps, in order."""
    return [call for step in steps for call in step.calls]


def inputs(steps: list[HidStep]) -> list[str]:
    """The input events over @steps: the key, consumer, buttons and motion calls."""
    return [call for call in calls(steps) if call.split()[0] in ("key", "consumer", "buttons", "motion")]


def record(descriptor: bytes | None, *, virtual_cable: bool | None = True, reconnect: bool | None = True,
           connectable: bool | None = None, boot: bool | None = False, subclass: int | None = 0x40,
           country: int | None = 0, parser: int | None = 0x0111, descriptors: bytes | None = None,
           more: tuple = ()) -> bytes:
    """A HID service record's attribute list (profile, table 5.3); None leaves an attribute out. @descriptors
    replaces the whole HIDDescriptorList value, @more adds attributes."""
    pairs = [(0x0001, seq(uuid16(0x1124)))]
    pairs += [(PARSER_VERSION, u16(parser))] if parser is not None else []
    pairs += [(SUBCLASS, u8(subclass))] if subclass is not None else []
    pairs += [(COUNTRY, u8(country))] if country is not None else []
    pairs += [(VIRTUAL_CABLE, boolean(virtual_cable))] if virtual_cable is not None else []
    pairs += [(RECONNECT_INITIATE, boolean(reconnect))] if reconnect is not None else []
    if descriptors is not None:
        pairs += [(DESCRIPTOR_LIST, descriptors)]
    elif descriptor is not None:
        pairs += [(DESCRIPTOR_LIST, seq(class_descriptor(REPORT_DESCRIPTOR, descriptor)))]
    pairs += [(NORMALLY_CONNECTABLE, boolean(connectable))] if connectable is not None else []
    pairs += [(BOOT_DEVICE, boolean(boot))] if boot is not None else []
    return attributes(*pairs, *more)


def class_descriptor(kind: int, data: bytes) -> bytes:
    """One HIDDescriptor: the class descriptor type and the descriptor's octets as a text string (5.3.4.7)."""
    return seq(u8(kind), element(SDP_TEXT, data))


def answer(*records: bytes) -> bytes:
    """A service query's answer: a sequence of attribute lists."""
    return seq(*records)


def flags(virtual_cable=True, reconnect=True, connectable=False, boot=False) -> int:
    """The enum HidHostFlag bits of a record."""
    return (FLAG_VIRTUAL_CABLE * virtual_cable | FLAG_RECONNECT * reconnect | FLAG_CONNECTABLE * connectable
            | FLAG_BOOT * boot)


def block(descriptor: bytes, *, flag_bits: int = FLAG_VIRTUAL_CABLE | FLAG_RECONNECT, subclass: int = 0x40,
          country: int = 0, parser: int = 0x0111, version: int = BLOCK_VERSION, length: int | None = None) -> bytes:
    """The block kept with a bond, as hid/cache.c lays it out: version, flags, subclass, country, parser version
    and descriptor length (16 bits each, big-endian; @length when it is to be wrong), the descriptor, and the
    Adler-32 checksum of all that."""
    body = struct.pack(">BBBBHH", version, flag_bits, subclass, country, parser,
                       len(descriptor) if length is None else length) + descriptor
    return body + struct.pack(">I", zlib.adler32(body))


def present(device: int = 1, kept: bytes | None = None) -> str:
    return f"present={device}" + (f":{kept.hex()}" if kept is not None else "")


def services(device: int, *records: bytes) -> str:
    return f"services={device}:{answer(*records).hex()}"


def incoming(device: int, psm: int, channel: int, mtu: int = MTU) -> str:
    return f"incoming={device},{psm},{channel},{mtu}"


def opened(channel: int, mtu: int = MTU) -> str:
    return f"opened={channel},{mtu}"


def data(channel: int, message: str | bytes) -> str:
    """A message from the device; @message as hex, or octets."""
    return f"data={channel}:{message.hex() if isinstance(message, bytes) else message}"


def report(channel: int, payload: bytes) -> str:
    """An input report on a channel: DATA|Input and the report as transferred."""
    return data(channel, DATA_INPUT + payload.hex())


def open_call(device: int, psm: int, channel: int) -> str:
    """The host's open of a channel, as LogicHid prints it."""
    return f"open {device} {psm} {SECURITY} {channel}"


def by_host(descriptor: bytes, device: int = 1, first: int = FIRST, **attributes_of) -> list[str]:
    """The steps that connect a new device, the host opening both channels: its control channel is @first,
    its interrupt channel the next. A boot device's Set_Protocol is answered."""
    steps = [present(device), services(device, record(descriptor, **attributes_of)), opened(first)]
    if attributes_of.get("boot"):
        steps.append(data(first, HANDSHAKE_OK))
    return steps + [opened(first + 1)]


def by_device(descriptor: bytes, device: int = 1, control: int = 7, interrupt: int = 8, **block_of) -> list[str]:
    """The steps of a reconnection: the device is known from its block and opens both channels itself."""
    return [present(device, block(descriptor, **block_of)), incoming(device, PSM_CONTROL, control),
            incoming(device, PSM_INTERRUPT, interrupt)]
