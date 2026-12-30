#!/usr/bin/env python3
"""Draw ReCrossUO's Workbench icon images and write them as a C header.

    make-art.py icons-art.h [preview-dir]

Four 64x64 ARGB images (program, drawer, installer, text), each with a
selected variant. MakeIcons (makeicons.c) turns them into .info files with
the board's own icon.library. Plain Python, no image libraries; with a
preview directory it also writes PNG previews.
"""
import math
import os
import struct
import sys
import zlib

S = 64
GOLD = (232, 186, 74)
GOLD_DARK = (150, 104, 30)
NAVY = (22, 34, 74)
NAVY_LIGHT = (52, 78, 150)
WOOD = (120, 72, 36)
WOOD_DARK = (74, 42, 20)
PARCH = (236, 220, 178)
PARCH_DARK = (176, 150, 100)
INK = (70, 50, 30)
GREEN = (60, 170, 70)


def blank():
    return [[(0, 0, 0, 0) for _ in range(S)] for _ in range(S)]


def put(img, x, y, rgb, a=1.0):
    if not (0 <= x < S and 0 <= y < S) or a <= 0:
        return
    r0, g0, b0, a0 = img[y][x]
    a = min(1.0, a)
    na = a + a0 / 255.0 * (1 - a)
    if na <= 0:
        return
    mix = lambda c, c0: (c * a + c0 * (a0 / 255.0) * (1 - a)) / na
    img[y][x] = (int(mix(rgb[0], r0)), int(mix(rgb[1], g0)), int(mix(rgb[2], b0)), int(na * 255))


def fill(img, inside, color):
    """inside(x, y) -> coverage 0..1, sampled 4x4 per pixel (antialiased)"""
    for y in range(S):
        for x in range(S):
            cov = 0
            for sy in range(4):
                for sx in range(4):
                    cov += inside(x + (sx + 0.5) / 4, y + (sy + 0.5) / 4)
            if cov:
                c = color(x, y) if callable(color) else color
                put(img, x, y, c, cov / 16.0)


def lerp(a, b, t):
    return tuple(int(a[i] + (b[i] - a[i]) * t) for i in range(3))


def circle(cx, cy, r):
    return lambda x, y: 1 if (x - cx) ** 2 + (y - cy) ** 2 <= r * r else 0


def rect(x0, y0, x1, y1):
    return lambda x, y: 1 if x0 <= x < x1 and y0 <= y < y1 else 0


def ankh(img, cx, cy, s, color, shade):
    """the ankh: a loop over a cross, scaled by s (1.0 = 40 px tall)"""
    loop_r, loop_w = 7.5 * s, 3.2 * s
    ly = cy - 11 * s
    ring = lambda x, y: 1 if loop_r - loop_w <= math.hypot((x - cx) / 0.8, y - ly) <= loop_r else 0
    bar = rect(cx - 13 * s, cy - 3.5 * s, cx + 13 * s, cy + 1 * s)
    stem = lambda x, y: 1 if abs(x - cx) <= (2.2 + 1.6 * max(0, (y - cy) / (20 * s))) * s and cy - 4 * s <= y <= cy + 20 * s else 0
    shape = lambda x, y: max(ring(x, y), bar(x, y), stem(x, y))
    fill(img, lambda x, y: shape(x - 1.2, y - 1.2), shade)  # drop shadow
    fill(img, shape, lambda x, y: lerp(color, GOLD_DARK, max(0.0, min(1.0, (y - (cy - 20 * s)) / (44 * s)))))


def shield(img, light):
    rim = GOLD if not light else lerp(GOLD, (255, 255, 255), 0.35)
    fill(img, circle(32, 32, 29.5), rim)
    fill(img, circle(32, 32, 26), lambda x, y: lerp(NAVY_LIGHT if light else NAVY, (8, 12, 30),
                                                     min(1.0, math.hypot(x - 24, y - 22) / 40)))


def program(light):
    img = blank()
    shield(img, light)
    ankh(img, 32, 33, 1.0, GOLD if not light else (255, 226, 130), (0, 0, 0))
    return img


def drawer(light):
    img = blank()
    top = lerp(WOOD, (255, 255, 255), 0.25) if light else WOOD
    fill(img, rect(6, 22, 58, 56), lambda x, y: lerp(top, WOOD_DARK, (y - 22) / 34))
    fill(img, rect(4, 14, 60, 24), lambda x, y: lerp(top, WOOD_DARK, 0.2))  # lid
    for y0 in (14, 23, 55):
        fill(img, rect(4, y0, 60, y0 + 1.5), GOLD_DARK)
    for x0 in (10, 52):
        fill(img, rect(x0, 14, x0 + 2.5, 56), GOLD_DARK)
    ankh(img, 32, 36, 0.55, GOLD if not light else (255, 226, 130), (0, 0, 0))
    return img


def installer(light):
    img = program(light)
    arrow = lambda x, y: 1 if (40 <= y <= 52 and abs(x - 50) <= 4) or \
        (52 <= y <= 62 and abs(x - 50) <= (62 - y) * 1.0) else 0
    fill(img, lambda x, y: arrow(x - 1, y - 1), (0, 0, 0))
    fill(img, arrow, lerp(GREEN, (255, 255, 255), 0.3) if light else GREEN)
    return img


def text(light):
    img = blank()
    paper = lerp(PARCH, (255, 255, 255), 0.3) if light else PARCH
    fill(img, rect(12, 6, 52, 58), lambda x, y: lerp(paper, PARCH_DARK, (x - 12) / 60))
    fill(img, lambda x, y: 1 if 42 <= x < 52 and 6 <= y < 16 and (x - 42) > (y - 6) else 0, PARCH_DARK)
    for i, y0 in enumerate(range(16, 52, 5)):
        width = 30 if i % 3 != 2 else 20
        fill(img, rect(17, y0, 17 + width, y0 + 1.6), INK)
    return img


ART = [("program", program), ("drawer", drawer), ("installer", installer), ("text", text)]


def argb(img):
    return [(a << 24) | (r << 16) | (g << 8) | b for row in img for (r, g, b, a) in row]


def png(path, img):
    raw = b"".join(b"\0" + bytes(c for px in row for c in px) for row in img)
    chunk = lambda t, d: struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", S, S, 8, 6, 0, 0, 0)) +
                chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def main():
    out = sys.argv[1]
    preview = sys.argv[2] if len(sys.argv) > 2 else None
    lines = ["// generated by make-art.py: ReCrossUO icon images, 64x64 ARGB", "#define ART_SIZE 64", ""]
    for name, draw in ART:
        for state, light in (("normal", False), ("selected", True)):
            img = draw(light)
            px = argb(img)
            lines.append("static const uint32 art_%s_%s[%d] = {" % (name, state, len(px)))
            for i in range(0, len(px), 8):
                lines.append("    " + ", ".join("0x%08x" % v for v in px[i:i + 8]) + ",")
            lines.append("};")
            if preview:
                os.makedirs(preview, exist_ok=True)
                png(os.path.join(preview, "%s-%s.png" % (name, state)), img)
    with open(out, "w") as f:
        f.write("\n".join(lines) + "\n")


if __name__ == "__main__":
    main()
