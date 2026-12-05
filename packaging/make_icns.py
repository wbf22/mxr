#!/usr/bin/env python3
"""Render packaging/mxr.icns from the same design as packaging/mxr.svg.

Only needs Pillow. macOS ships `iconutil`, but this keeps the icon reproducible
from Linux/CI without an SVG rasterizer.
"""
import io
import struct

from PIL import Image, ImageDraw

DESIGN = 256.0
BASE = 1024
BG_TOP = (0x2A, 0x2D, 0x3A)
BG_BOTTOM = (0x16, 0x18, 0x21)
BG_BORDER = (0x45, 0x4B, 0x63)
WAVE_TOP = (0x4D, 0xAB, 0xF7)
WAVE_BOTTOM = (0x1C, 0x7E, 0xD6)

BARS = [
    (46, 104, 18, 48),
    (76, 76, 18, 104),
    (106, 52, 18, 152),
    (136, 84, 18, 88),
    (166, 64, 18, 128),
    (196, 108, 18, 40),
]


def lerp(a, b, t):
    return tuple(round(x + (y - x) * t) for x, y in zip(a, b))


def vertical_gradient(size, top, bottom):
    grad = Image.new("RGB", (1, size))
    for y in range(size):
        grad.putpixel((0, y), lerp(top, bottom, y / max(1, size - 1)))
    return grad.resize((size, size))


def render(target):
    scale = BASE / DESIGN
    canvas = target * 4
    s = canvas / DESIGN
    image = Image.new("RGBA", (canvas, canvas), (0, 0, 0, 0))

    bg_mask = Image.new("L", (canvas, canvas), 0)
    ImageDraw.Draw(bg_mask).rounded_rectangle(
        [8 * s, 8 * s, 248 * s, 248 * s], radius=48 * s, fill=255
    )
    image.paste(vertical_gradient(canvas, BG_TOP, BG_BOTTOM), (0, 0), bg_mask)

    draw = ImageDraw.Draw(image)
    draw.rounded_rectangle(
        [8 * s, 8 * s, 248 * s, 248 * s],
        radius=48 * s,
        outline=BG_BORDER,
        width=round(6 * s),
    )

    for x, y, w, h in BARS:
        bar_mask = Image.new("L", (canvas, canvas), 0)
        ImageDraw.Draw(bar_mask).rounded_rectangle(
            [x * s, y * s, (x + w) * s, (y + h) * s], radius=9 * s, fill=255
        )
        image.paste(vertical_gradient(canvas, WAVE_TOP, WAVE_BOTTOM), (0, 0), bar_mask)

    return image.resize((target, target), Image.LANCZOS)


def png_bytes(image):
    buffer = io.BytesIO()
    image.save(buffer, "PNG")
    return buffer.getvalue()


def chunk(kind, data):
    return kind + struct.pack(">I", len(data) + 8) + data


def main():
    types = [
        (b"ic07", 128),
        (b"ic08", 256),
        (b"ic09", 512),
        (b"ic10", 1024),
        (b"ic11", 32),
        (b"ic12", 64),
        (b"ic13", 256),
        (b"ic14", 512),
    ]
    cache = {}

    body = b""
    for kind, size in types:
        if size not in cache:
            cache[size] = png_bytes(render(size))
        body += chunk(kind, cache[size])

    with open("packaging/mxr.icns", "wb") as handle:
        handle.write(b"icns" + struct.pack(">I", len(body) + 8) + body)


if __name__ == "__main__":
    main()
