#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""Write harald.audio's AHI mode file (DEVS:AudioModes/HARALD).

An IFF FORM AHIM: the chunk AUDN names the driver, and a chunk AUDM holds a
mode's tags (TagItems, big-endian, ending in TAG_DONE) with the mode's name
behind them. A tag whose value is a text holds the text's offset from the
start of the chunk's data. ahi.device reads every file in DEVS:AudioModes at
its first open, opens the driver AUDN names and lists the modes.

There is one mode: the sink it plays to is chosen in Harald's Prefs program,
not by the mode.

Usage: modefile.py <output file>
"""
import struct
import sys

# Tags of the AHI developer kit's devices/ahi.h. A tag with a pointer for its
# value is in the range AHI_TagBaseR.
AHI_TAG_BASE = 0x80000000
AHI_TAG_BASE_R = AHI_TAG_BASE | 0x8000
AHIDB_AUDIO_ID = AHI_TAG_BASE + 100
AHIDB_VOLUME = AHI_TAG_BASE + 103
AHIDB_PANNING = AHI_TAG_BASE + 104
AHIDB_STEREO = AHI_TAG_BASE + 105
AHIDB_HIFI = AHI_TAG_BASE + 106
AHIDB_NAME = AHI_TAG_BASE_R + 109
TAG_DONE = 0
TAG_ITEM_SIZE = 8                   # ti_Tag and ti_Data

DRIVER = "harald"                   # without ".audio": ahi.device opens DEVS:AHI/harald.audio
# The upper word of an audio ID is the hardware's: 0x0B1E, on no list of allocated ones
# (the user's choice, 2026-11-20). The lower word's bits 0 to 4 are the mode.
MODES = [(0x0B1E0001, "Harald:HiFi 16 bit stereo++")]


def chunk(name: bytes, data: bytes) -> bytes:
    """An IFF chunk: its ID, its size and its data, padded to an even length."""
    return name + struct.pack(">I", len(data)) + data + (b"\0" if len(data) & 1 else b"")


def mode(audio_id: int, name: str) -> bytes:
    """A mode's chunk: AHI's mixer sets volume and panning, the driver takes stereo HiFi buffers."""
    tags = [(AHIDB_AUDIO_ID, audio_id), (AHIDB_VOLUME, 1), (AHIDB_PANNING, 1), (AHIDB_STEREO, 1), (AHIDB_HIFI, 1)]
    tags.append((AHIDB_NAME, (len(tags) + 1) * TAG_ITEM_SIZE + 4))      # behind the tags and TAG_DONE
    data = b"".join(struct.pack(">II", tag, value) for tag, value in tags) + struct.pack(">I", TAG_DONE)
    return chunk(b"AUDM", data + name.encode("ascii") + b"\0")


def main() -> int:
    body = b"AHIM" + chunk(b"AUDN", DRIVER.encode("ascii") + b"\0") + b"".join(mode(*entry) for entry in MODES)
    with open(sys.argv[1], "wb") as file:
        file.write(b"FORM" + struct.pack(">I", len(body)) + body)
    return 0


if __name__ == "__main__":
    sys.exit(main())
