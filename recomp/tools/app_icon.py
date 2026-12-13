"""App icon for the Android build, drawn in code (no image file in the repo): a toy alphabet block with an "R" and a
star on a purple background (the launcher's accent colour). Pure Python, no Pillow: polygons filled with
anti-aliasing (exact horizontal coverage, 4 sub-rows), written as PNG.

  python -I recomp/tools/app_icon.py <out dir>     writes Android mipmap resources into <out dir>/res (build.py
                                                   make_apk calls write_res directly)

Resources: mipmap-<density>/ic_launcher.png (rounded square), ic_launcher_round.png (circle),
ic_launcher_foreground.png + ic_launcher_background.png (108 dp adaptive layers) and
mipmap-anydpi-v26/ic_launcher(_round).xml (adaptive icon, Android 8+).
"""
import math
import os
import struct
import sys
import zlib

DENSITIES = {"mdpi": 1.0, "hdpi": 1.5, "xhdpi": 2.0, "xxhdpi": 3.0, "xxxhdpi": 4.0}


def _hex(c):
    return (int(c[1:3], 16) / 255, int(c[3:5], 16) / 255, int(c[5:7], 16) / 255)


class Canvas:
    """size x size RGBA, premultiplied floats; shapes are drawn in 108-unit coordinates mapped by (scale, offset)"""

    def __init__(self, size, units=108.0, origin=0.0):
        self.n = size
        self.k = size / units
        self.o = origin
        self.px = [[0.0, 0.0, 0.0, 0.0] for _ in range(size * size)]

    def _xy(self, p):
        return ((p[0] - self.o) * self.k, (p[1] - self.o) * self.k)

    def fill(self, contours, color, alpha=1.0):
        """even-odd fill of one shape (a list of closed point lists, in units)"""
        cr, cg, cb = _hex(color) if isinstance(color, str) else color
        edges = []
        for c in contours:
            pts = [self._xy(p) for p in c]
            for i in range(len(pts)):
                (x0, y0), (x1, y1) = pts[i], pts[(i + 1) % len(pts)]
                if y0 != y1:
                    edges.append((x0, y0, x1, y1))
        if not edges:
            return
        ymin = max(0, int(min(min(e[1], e[3]) for e in edges)))
        ymax = min(self.n - 1, int(max(max(e[1], e[3]) for e in edges)) + 1)
        sub = 4
        n = self.n
        for y in range(ymin, ymax + 1):
            cov = {}
            for s in range(sub):
                sy = y + (s + 0.5) / sub
                xs = []
                for x0, y0, x1, y1 in edges:
                    if (y0 <= sy < y1) or (y1 <= sy < y0):
                        xs.append(x0 + (sy - y0) * (x1 - x0) / (y1 - y0))
                xs.sort()
                for i in range(0, len(xs) - 1, 2):
                    a, b = max(0.0, xs[i]), min(float(n), xs[i + 1])
                    if b <= a:
                        continue
                    ia, ib = int(a), int(b)
                    if ia == ib:
                        cov[ia] = cov.get(ia, 0) + (b - a) / sub
                        continue
                    cov[ia] = cov.get(ia, 0) + (ia + 1 - a) / sub
                    for x in range(ia + 1, ib):
                        cov[x] = cov.get(x, 0) + 1.0 / sub
                    if ib < n:
                        cov[ib] = cov.get(ib, 0) + (b - ib) / sub
            row = y * n
            for x, c in cov.items():
                if 0 <= x < n:
                    a = min(1.0, c) * alpha
                    p = self.px[row + x]
                    p[0] = cr * a + p[0] * (1 - a)
                    p[1] = cg * a + p[1] * (1 - a)
                    p[2] = cb * a + p[2] * (1 - a)
                    p[3] = a + p[3] * (1 - a)

    def gradient(self, c0, c1, shape=None):
        """background: diagonal gradient c0 (top left) -> c1 (bottom right), clipped to shape (contours) if given"""
        a, b = _hex(c0), _hex(c1)
        if shape is None:
            for y in range(self.n):
                for x in range(self.n):
                    t = (x + y) / (2 * self.n - 2)
                    self.px[y * self.n + x] = [a[i] + (b[i] - a[i]) * t for i in range(3)] + [1.0]
            return
        mask = Canvas(self.n, 1, 0)   # coverage of the shape in a scratch canvas (same pixel grid)
        mask.k, mask.o = self.k, self.o
        mask.fill(shape, (1, 1, 1))
        for i, m in enumerate(mask.px):
            al = m[3]
            if al <= 0:
                continue
            y, x = divmod(i, self.n)
            t = (x + y) / (2 * self.n - 2)
            p = self.px[i]
            for ch in range(3):
                p[ch] = (a[ch] + (b[ch] - a[ch]) * t) * al + p[ch] * (1 - al)
            p[3] = al + p[3] * (1 - al)

    def png(self, path):
        raw = bytearray()
        for y in range(self.n):
            raw.append(0)
            for x in range(self.n):
                r, g, b, a = self.px[y * self.n + x]
                if a > 0:   # un-premultiply
                    r, g, b = r / a, g / a, b / a
                raw += bytes(max(0, min(255, int(v * 255 + 0.5))) for v in (r, g, b, a))
        def chunk(t, d):
            return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as f:
            f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", self.n, self.n, 8, 6, 0, 0, 0))
                    + chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b""))


def _arc(cx, cy, r, a0, a1, steps=24):
    return [(cx + r * math.cos(a0 + (a1 - a0) * i / steps), cy + r * math.sin(a0 + (a1 - a0) * i / steps))
            for i in range(steps + 1)]


def _rrect(x0, y0, x1, y1, r):
    pts = []
    for cx, cy, a in ((x1 - r, y0 + r, -math.pi / 2), (x1 - r, y1 - r, 0), (x0 + r, y1 - r, math.pi / 2),
                      (x0 + r, y0 + r, math.pi)):
        pts += _arc(cx, cy, r, a, a + math.pi / 2, 8)
    return [pts]


def _circle(cx, cy, r):
    return [_arc(cx, cy, r, 0, 2 * math.pi, 64)[:-1]]


def _on_face(o, du, dv, contours):
    """unit-square shapes (u right, v down) placed on a block face: o + u*du + v*dv"""
    return [[(o[0] + u * du[0] + v * dv[0], o[1] + u * du[1] + v * dv[1]) for u, v in c] for c in contours]


def _glyph_r():
    stem = [[(0.26, 0.18), (0.41, 0.18), (0.41, 0.82), (0.26, 0.82)]]
    outer = [(0.30, 0.18), (0.56, 0.18)] + _arc(0.56, 0.355, 0.175, -math.pi / 2, math.pi / 2) + [(0.30, 0.53)]
    inner = [(0.41, 0.31), (0.56, 0.31)] + _arc(0.56, 0.355, 0.045, -math.pi / 2, math.pi / 2) + [(0.41, 0.40)]
    leg = [[(0.47, 0.49), (0.63, 0.49), (0.78, 0.82), (0.61, 0.82)]]
    return [stem, [outer, inner], leg]


def _star(cx, cy, r0, r1, n=5):
    return [[(cx + (r0 if i % 2 == 0 else r1) * math.cos(-math.pi / 2 + i * math.pi / n),
              cy + (r0 if i % 2 == 0 else r1) * math.sin(-math.pi / 2 + i * math.pi / n)) for i in range(2 * n)]]


def draw_block(cv):
    """the toy block, centred in the 108-unit adaptive canvas (inside the 66-unit safe circle)"""
    cx, top, w, h = 54.0, 29.0, 23.0, 12.0   # iso cube: top vertex, half width, face slope
    T, L, R, C = (cx, top), (cx - w, top + h), (cx + w, top + h), (cx, top + 2 * h)
    side = 27.0
    BL, BR, B = (L[0], L[1] + side), (R[0], R[1] + side), (C[0], C[1] + side)
    cv.fill([[(cx + 25 * math.cos(a), B[1] - 1 + 4.5 * math.sin(a)) for a in [i * math.pi / 32 for i in range(64)]]],
            "#1E0B3A", 0.35)   # shadow
    hexo = [T, R, BR, B, BL, L]
    cv.fill([[(cx + (x - cx) * 1.075, 55.5 + (y - 55.5) * 1.075) for x, y in hexo]], "#2A124F")   # outline
    cv.fill([[T, R, C, L]], "#FFF1C9")    # top
    cv.fill([[L, C, B, BL]], "#F0503C")   # left face
    cv.fill([[C, R, BR, B]], "#3B7BF6")   # right face
    cv.fill([[(T[0], T[1] + 3.2), (R[0] - 5.5, R[1]), (C[0], C[1] - 3.2), (L[0] + 5.5, L[1])]], "#FFE39A")  # top inset
    du, dv = (C[0] - L[0], C[1] - L[1]), (BL[0] - L[0], BL[1] - L[1])
    for s in _glyph_r():
        cv.fill(_on_face(L, du, dv, s), "#FFFFFF")
    du, dv = (R[0] - C[0], R[1] - C[1]), (B[0] - C[0], B[1] - C[1])
    cv.fill(_on_face(C, du, dv, _star(0.5, 0.52, 0.33, 0.14)), "#FFE066")
    cv.fill([[L, C, (C[0], C[1] + 0.9), (L[0], L[1] + 0.9)]], "#FFFFFF", 0.35)   # light on the top edges
    cv.fill([[C, R, (R[0], R[1] + 0.9), (C[0], C[1] + 0.9)]], "#FFFFFF", 0.35)


BG = ("#7C3AED", "#C084FC")


def write_res(res_dir):
    """all icon resources under res_dir (an aapt2 compile --dir input)"""
    for name, f in DENSITIES.items():
        d = os.path.join(res_dir, "mipmap-" + name)
        legacy = round(48 * f)
        for fname, shape in (("ic_launcher.png", _rrect(0, 0, 48, 48, 10)), ("ic_launcher_round.png", _circle(24, 24, 24))):
            cv = Canvas(legacy, units=72.0, origin=18.0)   # legacy: the middle 72 units of the 108-unit art
            shape = [[(x * 1.5 + 18, y * 1.5 + 18) for x, y in c] for c in shape]
            cv.gradient(*BG, shape=shape)
            draw_block(cv)
            cv.png(os.path.join(d, fname))
        big = round(108 * f)
        cv = Canvas(big)
        draw_block(cv)
        cv.png(os.path.join(d, "ic_launcher_foreground.png"))
        cv = Canvas(big)
        cv.gradient(*BG)
        cv.png(os.path.join(d, "ic_launcher_background.png"))
    d = os.path.join(res_dir, "mipmap-anydpi-v26")
    os.makedirs(d, exist_ok=True)
    xml = ('<?xml version="1.0" encoding="utf-8"?>\n'
           '<adaptive-icon xmlns:android="http://schemas.android.com/apk/res/android">\n'
           '  <background android:drawable="@mipmap/ic_launcher_background"/>\n'
           '  <foreground android:drawable="@mipmap/ic_launcher_foreground"/>\n'
           '</adaptive-icon>\n')
    for n in ("ic_launcher.xml", "ic_launcher_round.xml"):
        with open(os.path.join(d, n), "w", encoding="utf-8") as f:
            f.write(xml)


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    write_res(os.path.join(sys.argv[1], "res"))
    print("icon resources in", os.path.join(sys.argv[1], "res"))
