#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""Draw Harald.png, the Prefs program's icon: a blue key cap with a white H.

Original art, made by this script so that it can be changed and made again.
It is deliberately not the Bluetooth logo, which Harald does not use.

Usage:   python3 draw_harald.py    (needs pypng)
"""
import os

import png

WIDTH, HEIGHT = 48, 40
CLEAR = (0, 0, 0, 0)
EDGE = (16, 40, 96, 255)
FACE = (48, 104, 200, 255)
LIGHT = (120, 168, 240, 255)
SHADE = (28, 64, 140, 255)
WHITE = (255, 255, 255, 255)


def inside(x: int, y: int, left: int, top: int, right: int, bottom: int, radius: int) -> bool:
    """Whether (x, y) is in the rectangle with rounded corners."""
    if not (left <= x <= right and top <= y <= bottom):
        return False
    cx = min(max(x, left + radius), right - radius)
    cy = min(max(y, top + radius), bottom - radius)
    return (x - cx) ** 2 + (y - cy) ** 2 <= radius ** 2


def pixel(x: int, y: int) -> tuple[int, int, int, int]:
    """The colour of one pixel."""
    if not inside(x, y, 2, 2, WIDTH - 3, HEIGHT - 3, 7):
        return CLEAR
    if not inside(x, y, 4, 4, WIDTH - 5, HEIGHT - 5, 5):
        return EDGE
    letter = 14 <= y <= 27 and (16 <= x <= 19 or 28 <= x <= 31 or (20 <= x <= 27 and 19 <= y <= 22))
    if letter:
        return WHITE
    if y <= 6 or x <= 6:
        return LIGHT
    if y >= HEIGHT - 9:
        return SHADE
    return FACE


def main() -> None:
    rows = [[channel for x in range(WIDTH) for channel in pixel(x, y)] for y in range(HEIGHT)]
    out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "Harald.png")
    png.Writer(WIDTH, HEIGHT, greyscale=False, alpha=True, bitdepth=8).write(open(out, "wb"), rows)
    print("wrote", out)


if __name__ == "__main__":
    main()
