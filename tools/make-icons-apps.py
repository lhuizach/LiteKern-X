#!/usr/bin/env python3
"""LiteKern X - draw the Hardware Probe, Terminal and Text Editor app icons
(48x48 RGBA PNG, Adwaita style).

Usage: python3 tools/make-icons-apps.py [OUT_DIR]   (default assets/icons)

The shapes and the 4x4 sampling are tools/icon-placeholders.py's. Only needs
the standard library.
"""
import importlib.util
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from lkx_png import write_rgba  # noqa: E402

_spec = importlib.util.spec_from_file_location("placeholders", os.path.join(HERE, "icon-placeholders.py"))
_p = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(_p)
SIZE, render, round_rect, thick_line, circle = _p.SIZE, _p.render, _p.round_rect, _p.thick_line, _p.circle


def triangle(a, b, c):
    def inside(x, y):
        s = [(q[0] - p[0]) * (y - p[1]) - (q[1] - p[1]) * (x - p[0])
             for p, q in ((a, b), (b, c), (c, a))]
        return min(s) >= 0 or max(s) <= 0
    return inside


def probe():
    """A processor chip under a magnifying glass."""
    layers = []
    for at in (12, 18, 24, 30):                 # pins on all four sides
        layers += [(round_rect(at, 4, at + 3, 10, 1), 0x9a9996),
                   (round_rect(at, 35, at + 3, 41, 1), 0x9a9996),
                   (round_rect(3, at, 9, at + 3, 1), 0x9a9996),
                   (round_rect(36, at, 42, at + 3, 1), 0x9a9996)]
    layers += [
        (round_rect(7, 8, 38, 39, 5), 0x1c7a4a),
        (round_rect(7, 8, 38, 37, 5), 0x26a269),    # its top, above the lower edge
        (round_rect(13, 14, 32, 31, 2), 0x241f31),  # the die
        (circle(31, 31, 11), 0xdeddda),             # the glass's rim
        (thick_line(37, 37, 43, 43, 3), 0x5e5c64),  # handle
        (circle(31, 31, 8), 0x99c1f1),
        (thick_line(27, 29, 30, 26, 1.2), 0xffffff),
    ]
    return render(layers)


def terminal():
    """A screen with a green prompt. No title bar, so that it differs from Log."""
    return render([
        (round_rect(4, 6, 44, 43, 7), 0x77767b),
        (round_rect(4, 6, 44, 41, 7), 0x9a9996),
        (round_rect(7, 9, 41, 38, 4), 0x171421),
        (thick_line(13, 16, 20, 22, 2), 0x57e389),
        (thick_line(20, 22, 13, 28, 2), 0x57e389),
        (round_rect(23, 28, 34, 32, 1), 0xffffff),
    ])


def editor():
    """A written page and a pencil."""
    return render([
        (round_rect(7, 4, 37, 44, 4), 0x9a9996),    # the page's edge
        (round_rect(8, 5, 36, 42, 3), 0xf6f5f4),
        (round_rect(12, 10, 28, 13, 1), 0x3584e4),  # heading
        (round_rect(12, 17, 32, 19, 1), 0x77767b),
        (round_rect(12, 23, 32, 25, 1), 0x77767b),
        (round_rect(12, 29, 24, 31, 1), 0x77767b),
        (thick_line(25, 38, 41, 22, 4.6), 0x241f31),    # the pencil's outline
        (thick_line(26, 37, 39, 24, 3.4), 0xff7800),
        (thick_line(39, 24, 41, 22, 3.4), 0xf66151),    # eraser
        (triangle((20, 43), (22, 35), (28, 41)), 0x241f31),
        (triangle((22, 41), (23.5, 36.5), (26.5, 39.5)), 0xe9c9a0),
    ])


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "..", "assets", "icons")
    for name, draw in (("probe", probe), ("terminal", terminal), ("editor", editor)):
        path = os.path.join(out, name + ".png")
        write_rgba(path, SIZE, SIZE, draw())
        print("wrote", os.path.normpath(path))


if __name__ == "__main__":
    main()
