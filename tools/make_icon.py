"""Draws the PSP-Projector application icon and writes it as a Windows .ico file.

Usage: python make_icon.py <output.ico>

Pure Python (no imaging library): shapes are drawn from signed-distance
functions, which gives smooth edges at every size.
"""
import struct
import sys
import zlib


def rounded_box(px, py, cx, cy, hx, hy, r):
    """Signed distance from (px, py) to a rounded rectangle."""
    qx = abs(px - cx) - (hx - r)
    qy = abs(py - cy) - (hy - r)
    ox, oy = max(qx, 0.0), max(qy, 0.0)
    return (ox * ox + oy * oy) ** 0.5 + min(max(qx, qy), 0.0) - r


def circle(px, py, cx, cy, r):
    return ((px - cx) ** 2 + (py - cy) ** 2) ** 0.5 - r


def over(dst, src, a):
    """Blend colour `src` with coverage `a` over premultiplied-free RGBA `dst`."""
    r, g, b, da = dst
    oa = a + da * (1 - a)
    if oa <= 0:
        return (0.0, 0.0, 0.0, 0.0)
    return ((src[0] * a + r * da * (1 - a)) / oa,
            (src[1] * a + g * da * (1 - a)) / oa,
            (src[2] * a + b * da * (1 - a)) / oa, oa)


def hexc(s):
    return tuple(int(s[i:i + 2], 16) / 255.0 for i in (1, 3, 5))


def lerp(a, b, t):
    return tuple(a[i] + (b[i] - a[i]) * t for i in range(3))


def render(n):
    """Return n*n RGBA bytes (top row first)."""
    out = bytearray()
    bg0, bg1 = hexc("#343a4a"), hexc("#14161c")
    body = hexc("#eef1f6")
    body_shade = hexc("#c9cfda")
    scr0, scr1 = hexc("#4f9bff"), hexc("#2456d6")
    key = hexc("#8f98a8")
    live = hexc("#ff4d57")
    for y in range(n):
        for x in range(n):
            # Pixel centre in unit coordinates; `aa` is one pixel in those units.
            u, v = (x + 0.5) / n, (y + 0.5) / n
            aa = 1.0 / n

            def cov(d):
                return min(1.0, max(0.0, 0.5 - d / aa))

            c = (0.0, 0.0, 0.0, 0.0)
            c = over(c, lerp(bg0, bg1, v), cov(rounded_box(u, v, 0.5, 0.5, 0.47, 0.47, 0.22)))
            # Console body, slightly shaded towards the bottom.
            c = over(c, lerp(body, body_shade, min(1.0, max(0.0, (v - 0.36) / 0.36))),
                     cov(rounded_box(u, v, 0.5, 0.54, 0.40, 0.185, 0.185)))
            # Screen.
            c = over(c, lerp(scr0, scr1, min(1.0, max(0.0, (v - 0.42) / 0.24))),
                     cov(rounded_box(u, v, 0.5, 0.54, 0.205, 0.122, 0.025)))
            # Controls.
            c = over(c, key, cov(circle(u, v, 0.195, 0.54, 0.045)))
            c = over(c, key, cov(circle(u, v, 0.805, 0.54, 0.045)))
            # "Live" dot with a dark ring so it reads on the light body.
            c = over(c, bg1, cov(circle(u, v, 0.79, 0.24, 0.105)))
            c = over(c, live, cov(circle(u, v, 0.79, 0.24, 0.075)))
            out += bytes((int(c[0] * 255 + 0.5), int(c[1] * 255 + 0.5),
                          int(c[2] * 255 + 0.5), int(c[3] * 255 + 0.5)))
    return bytes(out)


def png(n, rgba):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))
    raw = b"".join(b"\0" + rgba[y * n * 4:(y + 1) * n * 4] for y in range(n))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", n, n, 8, 6, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def dib(n, rgba):
    """32-bit bitmap as stored inside an .ico: bottom-up BGRA plus an empty mask."""
    head = struct.pack("<IiiHHIIiiII", 40, n, n * 2, 1, 32, 0, 0, 0, 0, 0, 0)
    rows = []
    for y in range(n - 1, -1, -1):
        row = bytearray()
        for x in range(n):
            r, g, b, a = rgba[(y * n + x) * 4:(y * n + x) * 4 + 4]
            row += bytes((b, g, r, a))
        rows.append(bytes(row))
    mask_row = b"\0" * (((n + 31) // 32) * 4)
    return head + b"".join(rows) + mask_row * n


def main():
    sizes = [16, 20, 24, 32, 40, 48, 64, 256]
    images = []
    for n in sizes:
        rgba = render(n)
        images.append(png(n, rgba) if n >= 256 else dib(n, rgba))
    header = struct.pack("<HHH", 0, 1, len(sizes))
    offset = 6 + 16 * len(sizes)
    entries = b""
    for n, img in zip(sizes, images):
        entries += struct.pack("<BBBBHHII", n % 256, n % 256, 0, 0, 1, 32, len(img), offset)
        offset += len(img)
    with open(sys.argv[1], "wb") as f:
        f.write(header + entries + b"".join(images))


if __name__ == "__main__":
    main()
