#!/usr/bin/env python3
"""Makes an HD texture pack (a mod folder) from your own disc, quickly and without AI or downloads.

    python -I recomp/tools/quickpack.py <mod folder> [--disc <your .bin>] [--extra <textures_dump>] [--cc clang]
                                        [--level <db>] [--only <n>] [--jobs <n>]

Every level texture (tools/textures.py, any of the seven discs) is enlarged 4 times by tools/upscale.c, an
xBR-style enlarger built here with clang: lines stay sharp and lose their steps, shaded spots are interpolated.
It is much faster than tools/hdpack.py and needs nothing but the compiler the game is built with; the AI pack looks
better. --extra adds the game's own texture dump (menus, letters, faces) as whole pictures. Pictures already in the
folder are kept: run it again to go on after a stop, or delete the ones to make again.
The result is made of the game's pictures: for your own use, never commit or share it (PUBLISHING.md)."""
import argparse
import concurrent.futures
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import threading

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from modkit import Game, _png, find_disc, png_read  # noqa: E402
from textures import level_blocks  # noqa: E402

SCALE = 4
NO_WINDOW = 0x08000000 if os.name == "nt" else 0
MOD_INI = """[mod]
name = HD textures (quick)
description = Every texture of the game at 4x, made from your own disc without AI (Mods tab: Make HD textures)
version = 1
api = 3

[textures]
folder = textures
"""


def find_cc(name):
    for c in ([name] if name else []) + ["clang", os.path.join(os.path.dirname(os.path.dirname(HERE)), "toolchain", "bin", "clang.exe"),
                                         os.path.expanduser("~/.local/share/retcomm/toolchains/cmake-clang-v1/latest/bin/clang.exe")]:
        p = shutil.which(c) or (c if os.path.isfile(c) else None)
        if p:
            return p
    sys.exit("no C compiler (clang) found: pass --cc")


def build_upscaler(cc, out_dir):
    exe = os.path.join(out_dir, "upscale.exe" if os.name == "nt" else "upscale")
    r = subprocess.run([cc, "-O2", "-std=c11", os.path.join(HERE, "upscale.c"), "-o", exe] + ([] if os.name == "nt" else ["-lm"]),
                       capture_output=True, text=True, creationflags=NO_WINDOW)
    if r.returncode:
        sys.exit("building upscale.c failed:\n" + r.stdout + r.stderr)
    return exe


def main_parts(parts):
    """The parts without those that are another one short of a texel (faces end at texel 63 or 64); hdpack.py's."""
    def short(p, q):
        return p != q and all(0 <= d <= 1 for d in (p[0] - q[0], p[1] - q[1], q[2] - p[2], q[3] - p[3]))
    return [p for p in parts if not any(short(p, q) for q in parts)]


def disc_pictures(game, levels):
    """{pack name: (w, h, RGBA bytes, set of parts)}"""
    out = {}
    for db in levels:
        sheet, blocks = level_blocks(game, db)
        for block, parts in blocks.items():
            pic = sheet.picture(block)
            if pic:
                name, w, h, rows = pic
                if name not in out:
                    out[name] = (w, h, b"".join(rows), set())
                out[name][3].update(parts)
    return out


def rgba_of_png(path):
    p = png_read(open(path, "rb").read())
    w, h, ct, rows = p["w"], p["h"], p["ctype"], p["rows"]
    if ct == 6:
        return w, h, b"".join(rows)
    if ct == 2:
        return w, h, b"".join(r[i:i + 3] + b"\xff" for r in rows for i in range(0, len(r), 3))
    if ct == 3:
        pal, tr = p["plte"], p["trns"]
        cols = [pal[3 * i:3 * i + 3] + bytes([tr[i] if i < len(tr) else 255]) for i in range(len(pal) // 3)]
        return w, h, b"".join(cols[v] for r in rows for v in r)
    raise ValueError("unsupported PNG colour type")


class Worker:
    """One upscale process, used by one thread at a time: send a picture, read its enlargement."""
    def __init__(self, exe):
        self.p = subprocess.Popen([exe], stdin=subprocess.PIPE, stdout=subprocess.PIPE, creationflags=NO_WINDOW)

    def enlarge(self, w, h, rgba, parts):
        self.p.stdin.write(struct.pack("<III", w, h, len(parts)) + b"".join(struct.pack("<4H", *p) for p in parts) + rgba)
        self.p.stdin.flush()
        hd = self.p.stdout.read(8)
        if len(hd) != 8:
            raise RuntimeError("the upscaler stopped")
        ow, oh = struct.unpack("<II", hd)
        return ow, oh, self.p.stdout.read(ow * oh * 4)

    def close(self):
        try:
            self.p.stdin.write(struct.pack("<III", 0, 0, 0))
            self.p.stdin.close()
        except OSError:
            pass
        self.p.wait()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("folder")
    ap.add_argument("--disc", help="your Rugrats .bin")
    ap.add_argument("--extra", help="a textures_dump folder: what the level files don't hold")
    ap.add_argument("--cc", default="", help="clang to build the upscaler with")
    ap.add_argument("--level", type=int, help="only this level (0..31)")
    ap.add_argument("--only", type=int, help="only the first n pictures (a quick look)")
    ap.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 2) - 1), help="pictures at once")
    a = ap.parse_args()

    pictures = disc_pictures(Game(find_disc(a.disc)), range(32) if a.level is None else [a.level])
    if a.extra and os.path.isdir(a.extra):
        for name in sorted(os.listdir(a.extra)):
            if name.endswith(".png") and name not in pictures:
                try:
                    w, h, rgba = rgba_of_png(os.path.join(a.extra, name))
                except (OSError, ValueError, KeyError, IndexError):
                    continue
                pictures[name] = (w, h, rgba, set())
    out = os.path.join(a.folder, "textures")
    os.makedirs(out, exist_ok=True)
    with open(os.path.join(a.folder, "mod.ini"), "w", encoding="utf-8", newline="\n") as f:
        f.write(MOD_INI)
    have = {n for n in os.listdir(out) if n.endswith(".png")}
    names = [n for n in sorted(pictures)[:a.only] if n not in have]
    print(f"{len(names)} textures to make ({len(have)} already there), {a.jobs} at once", flush=True)
    if not names:
        return

    tmp = tempfile.mkdtemp(prefix="rugrats_upscale_")
    try:
        exe = build_upscaler(find_cc(a.cc), tmp)
        local, workers, lock = threading.local(), [], threading.Lock()

        def one(name):
            if not hasattr(local, "w"):
                local.w = Worker(exe)
                with lock:
                    workers.append(local.w)
            w, h, rgba, parts = pictures[name]
            order = sorted(main_parts(parts), key=lambda p: (p[0] - p[2]) * (p[3] - p[1]))   # largest first
            if not any(p == (0, 0, w, h) for p in parts):
                order.insert(0, (0, 0, w, h))   # the whole block under its tiles: texels no face shows
            ow, oh, big = local.w.enlarge(w, h, rgba, order)
            stride = ow * 4
            part = os.path.join(out, name + ".part")   # a cut run leaves no half picture behind
            with open(part, "wb") as f:
                f.write(_png(ow, oh, 6, [big[y * stride:(y + 1) * stride] for y in range(oh)]))
            os.replace(part, os.path.join(out, name))

        done = 0
        with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, a.jobs)) as ex:
            for _ in ex.map(one, names):
                done += 1
                if done % 25 == 0 or done == len(names):
                    print(f"  {done}/{len(names)}", flush=True)
        for w in workers:
            w.close()
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
