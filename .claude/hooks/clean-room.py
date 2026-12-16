#!/usr/bin/env python3
"""Harald clean-room guard (PreToolUse hook).

Harald is written from the Bluetooth specifications and docs/device-behaviour/.
Sessions that write Harald code never read GPL or LGPL Bluetooth source. This
hook refuses any tool call that names such source. It matches text, so a shell
command that merely mentions one of these paths is refused too: use the Edit
and Write tools for notes about them.

With --hid, Linux's HID drivers are off limits as well (for sessions started
in the Harald repository itself).
"""
import json
import re
import sys

PATTERNS = [
    r"linux\S*/net/bluetooth",          # Linux host stack, incl. hidp, rfcomm, bnep
    r"linux\S*/include/net/bluetooth",  # its headers
    r"linux\S*/drivers/bluetooth",      # Linux controller drivers
    r"drivers/bluetooth/",
    r"net/bluetooth/",
    r"bluez(?!-firmware/)[\w.-]*/",     # any BlueZ tree or clone URL, PipeWire's bluez5; not RPi's firmware-only repository
]
HID_PATTERNS = [
    r"linux\S*/drivers/hid",
    r"drivers/hid/",
]

MESSAGE = ("Blocked: Harald is a clean room. Linux, BlueZ and PipeWire Bluetooth "
           "sources are off limits; use the specifications and "
           "harald/docs/device-behaviour/ (harald/docs/design.md section 8).")


def main() -> int:
    patterns = PATTERNS + (HID_PATTERNS if "--hid" in sys.argv[1:] else [])
    try:
        tool_input = json.load(sys.stdin).get("tool_input", {})
    except ValueError:
        return 0
    text = " ".join(str(tool_input.get(key, ""))
                    for key in ("command", "file_path", "path", "pattern", "glob"))
    if any(re.search(pattern, text) for pattern in patterns):
        print(MESSAGE, file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
