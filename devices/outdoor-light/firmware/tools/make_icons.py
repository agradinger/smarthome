"""Generate the web app icons main/web/icon-192.png and icon-512.png (standard library only: zlib).

A round "LED matrix" of glowing dots (amber to rose) on a dark background. The content stays inside the
central 80 % so the icon also works as a maskable icon.

    python tools/make_icons.py
"""
import math
import os
import struct
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "..", "main", "web")

BG_IN = (0x1E, 0x25, 0x36)
BG_OUT = (0x0A, 0x0D, 0x13)
WARM = (0xFF, 0xB8, 0x4D)
ROSE = (0xFF, 0x5E, 0x8A)
GRID = 7              # dots per row/column
SS = 3                # supersampling per axis


def mix(a, b, t):
    t = max(0.0, min(1.0, t))
    return tuple(a[i] + (b[i] - a[i]) * t for i in range(3))


def over(dst, src, alpha):
    return tuple(dst[i] * (1 - alpha) + src[i] * alpha for i in range(3))


def shade(x, y):
    """Colour at normalised coordinates x, y in [0, 1)."""
    dx, dy = x - 0.5, y - 0.5
    r = math.hypot(dx, dy)
    col = mix(BG_IN, BG_OUT, r / 0.71)

    # soft halo behind the lamp
    halo = max(0.0, 1.0 - r / 0.42)
    col = over(col, mix(WARM, ROSE, (x + y) / 2), 0.35 * halo * halo)

    # dot grid inside a circle of radius 0.33
    pitch = 0.66 / GRID
    gx = (x - 0.17) / pitch
    gy = (y - 0.17) / pitch
    if 0 <= gx < GRID and 0 <= gy < GRID:
        cx = (math.floor(gx) + 0.5) * pitch + 0.17
        cy = (math.floor(gy) + 0.5) * pitch + 0.17
        if math.hypot(cx - 0.5, cy - 0.5) <= 0.335:
            d = math.hypot(x - cx, y - cy)
            dot_r = pitch * 0.36
            tint = mix(WARM, ROSE, (cx + cy - 0.34) / 1.32)
            bright = mix(tint, (255, 255, 255), 0.35 * max(0.0, 1 - d / dot_r))
            if d <= dot_r:
                col = over(col, bright, 1.0)
            elif d <= dot_r * 1.9:
                g = 1 - (d - dot_r) / (dot_r * 0.9)
                col = over(col, tint, 0.45 * g * g)
    return col


def render(size):
    rows = []
    for py in range(size):
        row = bytearray([0])  # filter type 0
        for px in range(size):
            acc = [0.0, 0.0, 0.0]
            for sy in range(SS):
                for sx in range(SS):
                    c = shade((px + (sx + 0.5) / SS) / size, (py + (sy + 0.5) / SS) / size)
                    acc[0] += c[0]
                    acc[1] += c[1]
                    acc[2] += c[2]
            n = SS * SS
            row += bytes((int(acc[0] / n + 0.5), int(acc[1] / n + 0.5), int(acc[2] / n + 0.5)))
        rows.append(bytes(row))
    return b"".join(rows)


def png(size, raw):
    def chunk(kind, data):
        body = kind + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)

    ihdr = struct.pack(">IIBBBBB", size, size, 8, 2, 0, 0, 0)  # 8 bit RGB
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b"")


def main():
    for size in (192, 512):
        path = os.path.join(OUT, "icon-%d.png" % size)
        with open(path, "wb") as f:
            f.write(png(size, render(size)))
        print("wrote", os.path.normpath(path))


if __name__ == "__main__":
    main()
