# SPDX-License-Identifier: MPL-2.0
"""What the HID host's LE tests share (LogicHid, tests/logic/hid.c): an LE HID device's attribute database laid
out as HID Service 1.1 lays one out (its Appendix A), the GATT results as LogicHid's scripts write them, the LE
bond block as hid/cache.c lays it out, and the scripts that take a device through its discovery.

The host's discovery asks in this order (hid/gatt.c): the HID Service, its characteristics, HID Information, each
Report characteristic's descriptors and Report Reference, Protocol Mode, each Input Report's Client
Characteristic Configuration, the Report Map. Database.requests() gives each request with its answer in that
order."""
from __future__ import annotations

import struct
import zlib
from dataclasses import dataclass, field

# 16-bit identifiers (Assigned Numbers 3.4, 3.7, 3.8).
HID_SERVICE, BATTERY_SERVICE = 0x1812, 0x180F
HID_INFORMATION, REPORT_MAP, HID_CONTROL_POINT, REPORT, PROTOCOL_MODE = 0x2A4A, 0x2A4B, 0x2A4C, 0x2A4D, 0x2A4E
BOOT_KEYBOARD_INPUT, BOOT_KEYBOARD_OUTPUT, BOOT_MOUSE_INPUT = 0x2A22, 0x2A32, 0x2A33
CONFIGURATION, EXTERNAL_REPORT_REFERENCE, REPORT_REFERENCE = 0x2902, 0x2907, 0x2908
# Characteristic properties (Core Volume 3 Part G, 3.3.1.1).
READ, COMMAND, WRITE, NOTIFY = 0x02, 0x04, 0x08, 0x10
# Report types of a Report Reference (HID Service 1.1, table 2.7).
INPUT_REPORT, OUTPUT_REPORT, FEATURE_REPORT = 1, 2, 3
# Attribute protocol error codes (Core Volume 3 Part F, 3.4.1.1).
INVALID_HANDLE, WRITE_NOT_PERMITTED, ATTRIBUTE_NOT_FOUND, UNLIKELY_ERROR = 0x01, 0x03, 0x0A, 0x0E
# enum HidHostGattStatus.
GATT_OK, GATT_ERROR, GATT_FAILED, GATT_LINK_LOST = 0, 1, 2, 3
# Values the host writes: notifications on (Core Volume 3 Part G, 3.3.3.3, little-endian), Report Protocol (HID
# Service 1.1, 2.4.1.1).
NOTIFICATIONS_ON = "0100"
REPORT_PROTOCOL = "01"
# HID Information: bcdHID 1.11 little-endian, no country, no flags (HID Service 1.1, 2.10.2).
INFORMATION = bytes([0x11, 0x01, 0x00, 0x00])
NORMALLY_CONNECTABLE = 0x02
# The host's side: enum HidHostFlag, the LE block (hid/cache.c), the requests' numbers (hid.c), the capacities.
FLAG_CONNECTABLE, FLAG_LE = 4, 16
LE_BLOCK_VERSION = 2
LE_BLOCK_OVERHEAD = 16
LE_ENTRY = 7
BLOCK_MAX = 1024
LE_REPORTS_MAX = 32
FIRST_REQUEST = 1000
PARSER_DEFAULT = 0x0100
ALL = (1, 0xFFFF)

BASE_UUID = bytes.fromhex("00000000" "0000" "1000" "8000" "00805f9b34fb")


def gatt_uuid(value: int) -> bytes:
    """The UUID of a 16-bit identifier, most significant octet first."""
    return BASE_UUID[:2] + value.to_bytes(2, "big") + BASE_UUID[4:]


def own_uuid(value: int) -> bytes:
    """A UUID off the Bluetooth base: a vendor's characteristic."""
    return bytes([0x12, 0x34]) + value.to_bytes(2, "big") + bytes(range(12))


def service_entry(first: int, last: int, uuid: bytes | int = HID_SERVICE) -> bytes:
    """One service of a search's result as LogicHid reads it: first and last handle, big-endian, and the UUID."""
    return struct.pack(">HH", first, last) + (gatt_uuid(uuid) if isinstance(uuid, int) else uuid)


def characteristic_entry(handle: int, value: int, properties: int, uuid: bytes | int) -> bytes:
    """One characteristic: its declaration's and value's handle, its properties, 0, its UUID."""
    return struct.pack(">HHBB", handle, value, properties, 0) + (gatt_uuid(uuid) if isinstance(uuid, int) else uuid)


def descriptor_entry(handle: int, uuid: bytes | int) -> bytes:
    """One descriptor: its handle and its UUID."""
    return struct.pack(">H", handle) + (gatt_uuid(uuid) if isinstance(uuid, int) else uuid)


@dataclass
class Report:
    """A Report characteristic. @properties defaults to what HID Service 1.1, table 2.4 makes mandatory for its
    type; an Input Report has a Client Characteristic Configuration unless @configuration says not; @reference
    False leaves its Report Reference out."""
    kind: int
    id: int = 0
    properties: int | None = None
    configuration: bool | None = None
    reference: bool = True
    value: int = 0          # the handles the database gives it
    ccc: int = 0
    ref: int = 0

    def __post_init__(self):
        if self.properties is None:
            self.properties = {INPUT_REPORT: READ | NOTIFY, OUTPUT_REPORT: READ | WRITE | COMMAND}.get(self.kind,
                                                                                                       READ | WRITE)
        if self.configuration is None:
            self.configuration = self.kind == INPUT_REPORT

    @property
    def used(self) -> bool:
        """Whether the host keeps it: an Input or Output Report with a Report Reference."""
        return self.reference and self.kind in (INPUT_REPORT, OUTPUT_REPORT)

    @property
    def notifying(self) -> bool:
        """Whether the host switches its notifications on."""
        return self.used and self.kind == INPUT_REPORT and self.configuration and bool(self.properties & NOTIFY)


@dataclass
class Characteristic:
    """A characteristic of the database, with its descriptors' UUIDs."""
    uuid: bytes | int
    properties: int
    descriptors: list = field(default_factory=list)
    report: Report | None = None
    handle: int = 0
    value: int = 0
    descriptor_handles: list = field(default_factory=list)


class Database:
    """An LE HID device's HID Service from handle @first: HID Information (None leaves it out), the Report Map
    (None leaves it out), the Report characteristics, @extra characteristics (uuid, properties, descriptor uuids),
    and Protocol Mode with @protocol as its properties (None leaves it out)."""

    def __init__(self, report_map: bytes | None, reports: list[Report] = (), *, first: int = 0x0010,
                 information: bytes | None = INFORMATION, protocol: int | None = READ | COMMAND, extra: tuple = ()):
        self.report_map = report_map
        self.reports = list(reports)
        self.information = information
        self.protocol = protocol
        self.first = first
        self.characteristics: list[Characteristic] = []
        if information is not None:
            self.characteristics.append(Characteristic(HID_INFORMATION, READ))
        if report_map is not None:
            self.characteristics.append(Characteristic(REPORT_MAP, READ))
        for report in self.reports:
            descriptors = ([CONFIGURATION] if report.configuration else []) + (
                [REPORT_REFERENCE] if report.reference else [])
            self.characteristics.append(Characteristic(REPORT, report.properties, descriptors, report))
        for uuid, properties, descriptors in extra:
            self.characteristics.append(Characteristic(uuid, properties, list(descriptors)))
        if protocol is not None:
            self.characteristics.append(Characteristic(PROTOCOL_MODE, protocol))
        handle = first + 1
        for characteristic in self.characteristics:
            characteristic.handle, characteristic.value = handle, handle + 1
            characteristic.descriptor_handles = list(range(handle + 2, handle + 2 + len(characteristic.descriptors)))
            handle += 2 + len(characteristic.descriptors)
            if characteristic.report is not None:
                characteristic.report.value = characteristic.value
                kinds = dict(zip(characteristic.descriptors, characteristic.descriptor_handles))
                characteristic.report.ccc = kinds.get(CONFIGURATION, 0)
                characteristic.report.ref = kinds.get(REPORT_REFERENCE, 0)
        self.last = handle - 1

    def value_of(self, uuid: int) -> int:
        """The value handle of the first characteristic of @uuid."""
        return next(c.value for c in self.characteristics if c.uuid == uuid)

    @property
    def map_handle(self) -> int:
        return self.value_of(REPORT_MAP)

    @property
    def used(self) -> list[Report]:
        """The reports the host keeps, in their order."""
        return [report for report in self.reports if report.used]

    def services(self) -> bytes:
        return service_entry(self.first, self.last)

    def found_characteristics(self) -> bytes:
        return b"".join(characteristic_entry(c.handle, c.value, c.properties, c.uuid) for c in self.characteristics)

    def found_descriptors(self, characteristic: Characteristic) -> bytes:
        return b"".join(descriptor_entry(handle, uuid)
                        for handle, uuid in zip(characteristic.descriptor_handles, characteristic.descriptors))

    def requests(self, device: int = 1) -> list[tuple[str, str]]:
        """Each request the host's discovery makes, as LogicHid prints it, with the step that answers it."""
        found = [(f"gatt {device} services {ALL[0]} {ALL[1]} {HID_SERVICE:04x}", answer(self.services())),
                 (f"gatt {device} characteristics {self.first} {self.last}", answer(self.found_characteristics()))]
        if self.information is not None:
            found.append((f"gatt {device} read {self.value_of(HID_INFORMATION)}", answer(self.information)))
        for characteristic in self.characteristics:
            report = characteristic.report
            if report is None or not characteristic.descriptors:
                continue
            first, last = characteristic.descriptor_handles[0], characteristic.descriptor_handles[-1]
            found.append((f"gatt {device} descriptors {first} {last}", answer(self.found_descriptors(characteristic))))
            if report.reference:
                found.append((f"gatt {device} read {report.ref}", answer(bytes([report.id, report.kind]))))
        found += [(f"gatt {device} write {report.ccc} {NOTIFICATIONS_ON}", "answer")
                  for report in self.used if report.notifying]
        if self.report_map is not None:
            found.append((f"gatt {device} read {self.map_handle}", answer(self.report_map)))
            if self.sets_protocol:
                kind = "command" if self.protocol & COMMAND else "write"
                found.append((f"gatt {device} {kind} {self.value_of(PROTOCOL_MODE)} {REPORT_PROTOCOL}", "answer"))
        return found

    @property
    def sets_protocol(self) -> bool:
        """Whether the host sets Report Protocol: the last request of its discovery, after the Report Map."""
        return self.protocol is not None and bool(self.protocol & (COMMAND | WRITE))

    def flags(self) -> int:
        """The enum HidHostFlag bits the host gives the device."""
        connectable = self.information is not None and len(self.information) >= 4 and \
            self.information[3] & NORMALLY_CONNECTABLE
        return FLAG_LE | (FLAG_CONNECTABLE if connectable else 0)

    def block(self) -> bytes:
        """The LE block the host keeps for this database."""
        information = self.information if self.information is not None and len(self.information) >= 4 else None
        version = int.from_bytes(information[:2], "little") if information else PARSER_DEFAULT
        country = information[2] if information else 0
        return le_block(self.report_map, [(r.value, r.ccc, r.properties, r.id, r.kind) for r in self.used],
                        first=self.first, last=self.last, flag_bits=self.flags(), country=country, hid=version)

    def output(self, index: int = 0) -> Report:
        """The @index-th Output Report the host keeps."""
        return [report for report in self.used if report.kind == OUTPUT_REPORT][index]

    def input(self, index: int = 0) -> Report:
        """The @index-th Input Report the host keeps."""
        return [report for report in self.used if report.kind == INPUT_REPORT][index]


def le_block(report_map: bytes, entries: list[tuple], *, first: int, last: int, flag_bits: int = FLAG_LE,
             country: int = 0, hid: int = 0x0111, version: int = LE_BLOCK_VERSION, count: int | None = None,
             map_length: int | None = None) -> bytes:
    """The LE block, as hid/cache.c lays it out: version, flags, country, report count, bcdHID, the service's first
    and last handle and the map's length (16 bits, big-endian; @count and @map_length when they are to be wrong),
    an entry (value, configuration, properties, ID, type) a report, the map, and the Adler-32 checksum."""
    body = struct.pack(">BBBBHHHH", version, flag_bits, country, len(entries) if count is None else count, hid, first,
                       last, len(report_map) if map_length is None else map_length)
    body += b"".join(struct.pack(">HHBBB", *entry) for entry in entries) + report_map
    return body + struct.pack(">I", zlib.adler32(body))


def answer(result: bytes) -> str:
    """The step that answers the oldest request with @result."""
    return f"answer={result.hex()}" if result else "answer"


def gatt_present(device: int = 1, kept: bytes | None = None) -> str:
    return f"gatt_present={device}" + (f":{kept.hex()}" if kept is not None else "")


def value(device: int, handle: int, payload: bytes) -> str:
    """A notification: @payload from the attribute @handle."""
    return f"gatt_value={device},{handle}:{payload.hex()}"


def discover(database: Database, device: int = 1) -> list[str]:
    """The steps of a new device's whole discovery: its presence and every answer."""
    return [gatt_present(device)] + [step for _, step in database.requests(device)]


def ready_calls(database: Database, device: int = 1, leds: str | None = "00") -> list[str]:
    """What the host calls when the discovery's last answer comes: the notifications taken, the device ready, and
    the lights to its first Output Report (@leds None: it has none). A device whose Protocol Mode is not written
    is ready with the Report Map's answer, and its block is stored first."""
    found = [] if database.sets_protocol else [f"store {device} {len(database.block())}"]
    found += [f"subscribe {device} {database.first} {database.last}", f"notify {device} ready"]
    return found + ([led_call(database, leds, device)] if leds is not None else [])


def stored(steps):
    """The step of a discovery that stored the device's block: the one that took the Report Map."""
    return [step for step in steps if any(call.startswith("store ") for call in step.calls)][-1]


def requested(steps) -> list[str]:
    """The GATT requests the host made over @steps, in order."""
    return [call for step in steps for call in step.calls if call.startswith("gatt ")]


def led_call(database: Database, leds: str, device: int = 1, index: int = 0) -> str:
    """The write of the lights @leds (the report's octets, without an ID) to an Output Report."""
    report = database.output(index)
    kind = "command" if report.properties & COMMAND else "write"
    return f"gatt {device} {kind} {report.value} {leds}"


def check_calls(database: Database, device: int = 1) -> list[str]:
    """The writes that switch a cached device's notifications on again, in order."""
    return [f"gatt {device} write {report.ccc} {NOTIFICATIONS_ON}" for report in database.used if report.notifying]
