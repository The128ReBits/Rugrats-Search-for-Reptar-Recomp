#!/usr/bin/env python3
"""Every level and model texture of the game, straight from your own disc, under its texture pack name.

    python recomp/tools/textures.py <folder> [--disc <your .bin>] [--level <db>]

The game's own dump mode (runtime/texpack.c) only writes what was drawn; this reads the texture tables, so nothing has
to be walked past. Same block rule, hashes and colours as texpack.c: files with the same name are the same picture.
The pictures are the game's: for your own use, never commit or share them (PUBLISHING.md).

Layouts (runtime/hubrooms.c): DBxxA.RAW is a 576 x 256 halfword sheet at VRAM 0,256. LEVELxx.BIN ends with its texture
table {u32 count, count x 12 bytes}; DBxxMOD.BIN is a bank of models whose textured faces hold the same 12 bytes:
uv0, clut, uv1, tpage, uv2, uv3."""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from modkit import Game, _png, find_disc  # noqa: E402

FILES = {"level": "/DATA/DB%02d/LEVEL%02d.BIN", "models": "/DATA/DB%02d/DB%02dMOD.BIN", "sheet": "/DATA/DB%02d/DB%02dA.RAW"}
SHEET_W, SHEET_H, SHEET_Y = 576, 256, 256
UV_AT = (0, 4, 8, 10)
FACE_SIZE = {0x24: 24, 0x2C: 24, 0x34: 24, 0x3C: 24, 0x20: 12, 0x28: 12, 0x30: 12, 0x38: 12}
QUADS = (0x2C, 0x3C)


def fnv(data, h=0xCBF29CE484222325):
    for b in data:
        h = (h ^ b) * 0x100000001B3 & 0xFFFFFFFFFFFFFFFF
    return h


def level_entries(d):
    """The texture table that ends a level file."""
    for n in range(1, 4096):
        at = len(d) - 4 - 12 * n
        if at < 0:
            return []
        if struct.unpack_from("<I", d, at)[0] == n:
            return [d[at + 4 + 12 * i:at + 16 + 12 * i] for i in range(n)]
    return []


def model_entries(d):
    """(texture, is a quad) of every textured face in a model bank."""
    if len(d) < 8 or struct.unpack_from("<I", d)[0] != 0xC0DE0001:
        return
    n = struct.unpack_from("<I", d, 4)[0]
    starts = [v & 0x1FFFFF for v in struct.unpack_from(f"<{n}I", d, 8)] + [len(d)]
    for start, end in zip(starts, starts[1:]):
        if end - start < 0x20:
            continue
        at = start + struct.unpack_from("<I", d, start + 0x1C)[0]
        while at + 4 <= end:
            kind, count = struct.unpack_from("<HH", d, at)
            at += 4
            size = FACE_SIZE.get(kind)
            if not count or not size or at + count * size > end:
                break
            if size == 24:
                for k in range(count):
                    yield d[at + 24 * k + 12:at + 24 * k + 24], kind in QUADS
            at += count * size


def span(a, b):
    """texpack.c span(): the smallest aligned 64 / 128 / 256 texels that hold a..b."""
    for p in (64, 128, 256):
        if a // p == b // p:
            return a // p * p, p


class Sheet:
    def __init__(self, raw):
        self.raw = raw

    def words(self, x, y, n):
        y -= SHEET_Y
        if not (0 <= y < SHEET_H and 0 <= x and x + n <= SHEET_W) or (y * SHEET_W + x + n) * 2 > len(self.raw):
            return None
        return self.raw[(y * SHEET_W + x) * 2:(y * SHEET_W + x + n) * 2]

    def block(self, entry, quad):
        """(block, part): the texture block a face draws from and the piece of it (u0, v0, u1, v1) it shows."""
        clut, page = struct.unpack_from("<H", entry, 2)[0], struct.unpack_from("<H", entry, 6)[0]
        depth = page >> 7 & 3
        if depth > 1:
            return None, None
        us, vs = zip(*((entry[o], entry[o + 1]) for o in UV_AT[:4 if quad else 3]))
        (u, w), (v, h) = span(min(us), max(us)), span(min(vs), max(vs))
        per = 4 >> depth
        block = depth, (page & 15) * 64 + u // per, (page >> 4 & 1) * 256 + v, w // per, h, (clut & 63) * 16, clut >> 6 & 511
        return block, (min(us) - u, min(vs) - v, max(us) - u + 1, max(vs) - v + 1)

    def picture(self, key):
        """(pack name, width, height, RGBA rows) of a block, colours as texpack.c dumps them."""
        depth, x, y, w, h, cx, cy = key
        rows = [self.words(x, y + r, w) for r in range(h)]
        pal = self.words(cx, cy, 16 if depth == 0 else 256)
        if pal is None or None in rows:
            return None
        name = "%016x-%016x.png" % (fnv(b"".join([struct.pack("<HH", w, h)] + rows)), fnv(pal))
        rgba = [bytes(((c & 31) * 8, (c >> 5 & 31) * 8, (c >> 10 & 31) * 8, 255 if c else 0))
                for c in struct.unpack(f"<{len(pal) // 2}H", pal)]
        if depth == 0:
            out = [b"".join(rgba[b & 15] + rgba[b >> 4] for b in row) for row in rows]
        else:
            out = [b"".join(rgba[b] for b in row) for row in rows]
        return name, w * (4 >> depth), h, out


def level_blocks(game, db):
    """The sheet of a level and the blocks its rooms and models use: {block: set of parts}."""
    data = {}
    for part, name in FILES.items():   # by name: the file table's places differ between the seven discs
        lba, size, _ = game.disc.files.get(name % (db, db), (0, 0, 0))
        data[part] = game.disc.read_extent(lba, size) if lba and size else b""
    sheet = Sheet(data["sheet"])
    if not data["sheet"]:
        return sheet, {}
    blocks = {}
    for entry, quad in [(e, True) for e in level_entries(data["level"])] + list(model_entries(data["models"])):
        block, part = sheet.block(entry, quad)
        if block:
            blocks.setdefault(block, set()).add(part)
    return sheet, blocks


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("folder")
    ap.add_argument("--disc", help="your Rugrats .bin")
    ap.add_argument("--level", type=int, help="only this level (0..31)")
    a = ap.parse_args()
    os.makedirs(a.folder, exist_ok=True)
    game, seen = Game(find_disc(a.disc)), set()
    for db in range(32) if a.level is None else [a.level]:
        sheet, keys = level_blocks(game, db)
        new = off = 0
        for key in sorted(keys):
            pic = sheet.picture(key)
            if pic is None:
                off += 1
            elif pic[0] not in seen:
                seen.add(pic[0])
                new += 1
                with open(os.path.join(a.folder, pic[0]), "wb") as f:
                    f.write(_png(pic[1], pic[2], 6, pic[3]))
        print(f"level {db:2}: {len(keys):4} textures, {new:4} new" + (f", {off} outside the level's sheet" if off else ""), flush=True)
    print(f"{len(seen)} textures in {a.folder}")


if __name__ == "__main__":
    main()
