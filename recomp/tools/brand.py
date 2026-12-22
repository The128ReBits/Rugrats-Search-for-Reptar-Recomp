"""The Babygames name and logo, drawn in code: no font file, no picture file. One source for the Windows launcher
(launcher.py), the Android app's icon and header (app_icon.py) and the Linux app (make_linux.py).

  python -I recomp/tools/brand.py <out dir>     writes block.png and header.png there, to look at
"""
import math
import os
import struct
import sys
import zlib

NAME, SUB = "Babygames", "Rugrats Recomps"
PLUM, ACCENT, LAVENDER = "#2a1c4c", "#7a48e6", "#d6caf2"   # as launcher.py's C: rail, accent, rail_text


def art(w, h, *parts):
    """A small antialiased picture as PNG bytes. parts, painted in order: ("box", x0, y0, x1, y1, radius, colour),
    ("dot", cx, cy, radius, colour), ("line", width, colour, (x, y), (x, y), ...), ("poly", colour, (x, y), ...) convex,
    ("face", (ox, oy, ux, uy, vx, vy), part): the part in 0-100 units on the slanted side o, o+u, o+u+v, o+v.
    Transparent where nothing is."""
    def dist(p, x, y):
        if p[0] == "box":
            _, x0, y0, x1, y1, r, _ = p
            dx, dy = abs(x - (x0 + x1) / 2) - (x1 - x0) / 2 + r, abs(y - (y0 + y1) / 2) - (y1 - y0) / 2 + r
            return (max(dx, 0) ** 2 + max(dy, 0) ** 2) ** 0.5 + min(max(dx, dy), 0) - r
        if p[0] == "dot":
            return ((x - p[1]) ** 2 + (y - p[2]) ** 2) ** 0.5 - p[3]
        if p[0] == "face":
            ox, oy, ux, uy, vx, vy = p[1]
            det = ux * vy - uy * vx
            x, y = x - ox, y - oy
            return dist(p[2], (x * vy - y * vx) / det * 100, (y * ux - x * uy) / det * 100) * abs(det) ** 0.5 / 100
        if p[0] == "poly":   # corners clockwise
            return max(((x - ax) * (by - ay) - (y - ay) * (bx - ax)) / ((bx - ax) ** 2 + (by - ay) ** 2) ** 0.5
                       for (ax, ay), (bx, by) in zip(p[2:], p[3:] + p[2:3]))
        best = 1e9
        for (ax, ay), (bx, by) in zip(p[3:], p[4:]):
            dx, dy = bx - ax, by - ay
            t = max(0.0, min(1.0, ((x - ax) * dx + (y - ay) * dy) / ((dx * dx + dy * dy) or 1)))
            best = min(best, ((x - ax - t * dx) ** 2 + (y - ay - t * dy) ** 2) ** 0.5)
        return best - p[1] / 2

    def area(p):   # where the part can be: x0, y0, x1, y1
        if p[0] == "box":
            return p[1:5]
        if p[0] == "dot":
            return p[1] - p[3], p[2] - p[3], p[1] + p[3], p[2] + p[3]
        if p[0] == "face":
            ox, oy, ux, uy, vx, vy = p[1]
            x0, y0, x1, y1 = (v / 100 for v in area(p[2]))
            pts, r = [(ox + x * ux + y * vx, oy + x * uy + y * vy) for x in (x0, x1) for y in (y0, y1)], 0
        else:
            pts, r = (p[3:], p[1] / 2) if p[0] == "line" else (p[2:], 0)
        xs, ys = [q[0] for q in pts], [q[1] for q in pts]
        return min(xs) - r, min(ys) - r, max(xs) + r, max(ys) + r

    def colour(p):
        return colour(p[2]) if p[0] == "face" else p[2] if p[0] == "line" else p[1] if p[0] == "poly" else p[-1]

    dots = [(0.0, 0.0, 0.0, 0.0)] * (w * h)
    for p in parts:
        c = bytes.fromhex(colour(p)[1:])
        x0, y0, x1, y1 = area(p)
        for y in range(max(0, int(y0) - 1), min(h, int(y1) + 2)):
            for x in range(max(0, int(x0) - 1), min(w, int(x1) + 2)):
                k = max(0.0, min(1.0, 0.5 - dist(p, x + 0.5, y + 0.5)))
                if k == 1:
                    dots[y * w + x] = (*c, 1.0)
                elif k:
                    r, g, b, a = dots[y * w + x]
                    n = k + a * (1 - k)
                    dots[y * w + x] = (*((c[i] * k + o * a * (1 - k)) / n for i, o in enumerate((r, g, b))), n)
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        for r, g, b, a in dots[y * w:(y + 1) * w]:
            raw += bytes((round(r), round(g), round(b), round(a * 255)))

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(bytes(raw))) + chunk(b"IEND", b""))


def place(parts, k=1.0, dx=0.0, dy=0.0):
    """art() parts made k times as big, then moved by dx, dy"""
    out = []
    for p in parts:
        if p[0] == "face":
            m = tuple(v * k for v in p[1])
            out.append(("face", (m[0] + dx, m[1] + dy) + m[2:], p[2]))
        elif p[0] in ("line", "poly"):
            n = 3 if p[0] == "line" else 2
            out.append((p[:2] if n == 2 else ("line", p[1] * k, p[2])) + tuple((x * k + dx, y * k + dy) for x, y in p[n:]))
        elif p[0] == "dot":
            out.append(("dot", p[1] * k + dx, p[2] * k + dy, p[3] * k, p[4]))
        else:
            out.append(("box", p[1] * k + dx, p[2] * k + dy, p[3] * k + dx, p[4] * k + dy, p[5] * k, p[6]))
    return tuple(out)


def arc(cx, cy, rx, ry, a0, a1, n=12):
    """Points along an ellipse from angle a0 to a1 (degrees, clockwise on screen, 0 = right)"""
    return tuple((cx + rx * math.cos(math.radians(a0 + (a1 - a0) * i / n)),
                  cy + ry * math.sin(math.radians(a0 + (a1 - a0) * i / n))) for i in range(n + 1))


# Pen strokes of each letter: baseline y = 0, small letters 23 high, 6.4 wide pen; (advance, strokes)
_BOWL = arc(8, -11.5, 8, 8, 0, 360, 20)
LETTERS = {
    "B": (16, [((0, -29), (8, -29), *arc(8, -23, 6.5, 6, -90, 90, 8), (0, -17)),
               ((0, -17), (9, -17), *arc(9, -10.25, 7, 6.75, -90, 90, 8), (0, -3.5), (0, -29))]),
    "a": (16, [_BOWL, ((16, -19.5), (16, -3.5))]),
    "b": (16, [_BOWL, ((0, -30), (0, -3.5))]),
    "y": (16, [((0, -19.5), (8, -5)), ((16, -19.5), (8, -5), (3.5, 4.5), (0, 5.5))]),
    "g": (16, [_BOWL, ((16, -19.5), *arc(8, -1.5, 8, 7.5, 0, 145, 9))]),
    "m": (22, [((0, -19.5), (0, -3.5)), (*arc(5.5, -14, 5.5, 5.5, 180, 360, 9), (11, -3.5)),
               (*arc(16.5, -14, 5.5, 5.5, 180, 360, 9), (22, -3.5))]),
    "e": (16, [((0.5, -11.5), (16, -11.5), *arc(8, -11.5, 8, 8, 0, -310, 18))]),
    "s": (12, [(*arc(6, -15.6, 5.6, 4, -25, -270, 10), *arc(6, -7.5, 6, 4.1, -90, 155, 10))]),
    "R": (15, [((0, -3.5), (0, -29), (8, -29), *arc(8, -22.5, 6.5, 6.5, -90, 90, 8), (0, -16)), ((7, -16), (15, -3.5))]),
    "u": (16, [((0, -19.5), *arc(8, -11.5, 8, 8, 180, 0, 10), (16, -19.5)), ((16, -11.5), (16, -3.5))]),
    "r": (10, [((0, -19.5), (0, -3.5)), arc(7, -12.5, 7, 7, 180, 295, 7)]),
    "t": (11, [((5, -27), *arc(9.5, -8, 4.5, 4.5, 180, 75, 5)), ((0, -19.5), (11, -19.5))]),
    "c": (14, [arc(8, -11.5, 8, 8, -45, -315, 14)]),
    "o": (16, [_BOWL]),
    "p": (16, [_BOWL, ((0, -19.5), (0, 5.5))]),
    "C": (19, [arc(11.5, -16.25, 11.5, 12.75, -48, -312, 16)]),
    "i": (0, [((0, -19.5), (0, -3.5)), ((0, -29), (0, -28.9))]),
    "n": (16, [((0, -19.5), (0, -3.5)), (*arc(8, -11.5, 8, 8, 180, 360, 10), (16, -3.5))]),
    "!": (0, [((0, -29), (0, -14)), ((0, -3.6), (0, -3.5))]),
    " ": (5, []),
}


def wordmark(word, width, face, shade=None):
    """The word in fat toy letters as art() parts; returns (height, parts). With a shade colour the letters get an edge in
    it and bounce a little, without one they stand straight."""
    x, out = 5, ([], [])
    for i, ch in enumerate(word):
        adv, strokes = LETTERS[ch]
        turn, lift = math.radians((-5, 4, -3, 5, -4, 3, -3, 4, -5)[i % 9]), (0, -1.5, 1, -1, 0, -2, 0.5, -1.5, 0)[i % 9]
        if not shade:
            turn = lift = 0
        cos, sin = math.cos(turn), math.sin(turn)
        for s in strokes:
            pts = [(x + adv / 2 + (px - adv / 2) * cos - (py + 11.5) * sin,
                    24 + lift + (px - adv / 2) * sin + (py + 11.5) * cos) for px, py in s]
            for side, d in ((0, 2.2), (1, 0)):
                out[side].append([(px + d * 0.6, py + d) for px, py in pts])
        x += adv + 8
    k = width / (x - 8 + 3.2 + 1.6)
    parts = tuple(("line", 6.4 * k, c, *((px * k, py * k) for px, py in s))
                  for c, strokes in ((shade, out[0]), (face, out[1])) if c for s in strokes)
    return math.ceil(48 * k), parts


def block(s, small=False):
    """The logo, s wide and high: an alphabet block seen from the corner, B and G on the two front sides"""
    k = s / 64
    left, right = (tuple(v * k for v in f) for f in ((1, 13.5, 31, 12.5, 0, 37), (32, 26, 31, -12.5, 0, 37)))
    slab = 13 if small else 11
    B = [((30, 26), (56, 26), *arc(56, 37, 13, 11, -90, 90, 8), (40, 48)),
         ((40, 48), (58, 48), *arc(58, 61, 14, 13, -90, 90, 8), (30, 74)), ((40, 26), (40, 74))]
    G = [(*arc(50, 50, 22, 25, -42, -335, 20), (71, 54), (54, 54)), ((66, 26), (66, 38))]
    parts = [("poly", "#efd3b0", *((x * k, y * k) for x, y in ((32, 1), (63, 13.5), (32, 26), (1, 13.5))))]
    for f, frame, dark, paper, strokes in ((left, "#8a5cf0", "#5a2fb8", "#fbf8f2", B), (right, "#5b9a35", "#386a1c", "#e6e0d6", G)):
        parts.append(("face", f, ("box", 0, 0, 100, 100, 0, frame)))
        m = 9 if small else 14
        parts.append(("face", f, ("box", m, m, 100 - m, 100 - m, 3, paper)))
        for c, d in ((dark, 3),) * (not small) + ((frame if not small else dark, 0),):
            parts += [("face", f, ("line", slab, c, *((x + d, y + d) for x, y in q))) for q in strokes]
    return tuple(parts)


HEADER = (186, 48)   # header()'s size at k = 1


def header(k):
    """The logo with the name beside it on two lines, for a dark background: PNG bytes, 186k x 48k"""
    parts = place(block(46), 1, 0, 1)
    for text, y, look in ((NAME, 0, ("#ffffff", ACCENT)), (SUB, 28.5, (LAVENDER,))):
        parts += place(wordmark(text, 130, *look)[1], 1, 55, y)
    return art(round(HEADER[0] * k), round(HEADER[1] * k), *place(parts, k))


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    for name, png in (("block.png", art(512, 512, *block(512))), ("header.png", header(4))):
        with open(os.path.join(sys.argv[1], name), "wb") as f:
            f.write(png)
