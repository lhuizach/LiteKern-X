#!/usr/bin/env python3
"""The picture GRUB shows while it loads Linux: assets/logo.png on the boot
screen's grey, where linux/debian/bootsplash/litekernx.script puts it.
It is drawn for a 1024x600 screen and GRUB stretches it to whatever picture
size the PC gives, which a full-screen panel scales back.

    python3 tools/make-grub-logo.py      (from the repository's top folder)
"""
from lkx_png import read_rgba, write_rgba

W, H = 1024, 600
GREY = (34, 34, 38)

lw, lh, logo = read_rgba("assets/logo.png")
rows = [[GREY + (255,)] * W for _ in range(H)]
left, top = (W - lw) // 2, H // 2 - lh // 2 - 40
for y in range(lh):
    for x in range(lw):
        r, g, b, a = logo[y][x]
        rows[top + y][left + x] = tuple(
            (c * a + under * (255 - a) + 127) // 255 for c, under in zip((r, g, b), GREY)) + (255,)
write_rgba("linux/debian/bootsplash/grub-logo.png", W, H, rows)
