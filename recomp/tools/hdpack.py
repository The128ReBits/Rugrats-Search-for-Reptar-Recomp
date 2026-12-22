#!/usr/bin/env python3
"""Makes an HD texture pack (a mod folder) from your own disc with an AI upscaling model.

    python recomp/tools/hdpack.py <mod folder> --model <4x model file> [--grain-model <another>] [--disc <your .bin>]
                                  [--extra <textures_dump>] [--level <db>] [--only <n>]

Needs PyTorch, NumPy, Pillow and spandrel (pip install spandrel; ComfyUI's own Python has all of them). Takes any 4x
model spandrel reads; on this game's drawings 4xTextureDAT2_otf gave the cleanest lines of those tried, but it makes
worms of speckled spots (carpet, grass) and flat patches of softly shaded ones (water, cloth, light). --grain-model
gives both to another model (4x-UltraSharpV2) and plain smoothing, half and half.
A texture block is a small sheet of unrelated tiles, so every tile a face shows is enlarged on its own: nothing bleeds
in from its neighbours unless one picture goes on there, and tiles that repeat stay seamless. --extra adds a folder of
the game's own texture dump (menus, letters, faces), enlarged as whole pictures. Pictures already in the folder are
kept: run it again to go on after a stop, or delete the ones to make again.
The result is made of the game's pictures: for your own use, never commit or share it (PUBLISHING.md)."""
import argparse
import os
import sys
from functools import partial

import numpy as np
import torch
from PIL import Image
from spandrel import ModelLoader
from torch.nn import functional as F

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from modkit import Game, find_disc  # noqa: E402
from textures import SHEET_H, SHEET_W, SHEET_Y, level_blocks  # noqa: E402

SCALE, PAD = 4, 10
GRAIN = 0.12, 0.18           # share of speckles where the grain model starts / has taken over
COARSE = 0.30, 0.42          # the same for coarser speckles
SHADE = 0.45, 0.60           # share of gentle steps where the soft recipe starts / has taken over
GROUP = 400                  # pictures worked on together: equal sizes share a batch
BATCH_PIXELS = 160_000      # per batch, padding included: about 1.5 GB on the graphics card
MOD_INI = """[mod]
name = HD textures
description = Every texture of the game at 4x, made from your own disc
version = 1
api = 3

[textures]
folder = textures
"""


def load_model(path, device):
    model = ModelLoader(device="cpu").load_from_file(path)
    if model.scale != SCALE or model.input_channels != 3 or model.output_channels != 3:
        sys.exit("a 4x model for colour pictures is needed, such as 4xTextureDAT2_otf")
    return model.to(device, torch.float16 if device == "cuda" and model.supports_half else torch.float32).eval()


# ---- tiles -------------------------------------------------------------------------------------------------------
def fill_holes(rgb, solid):
    """See-through texels take their neighbours' colour, so no black fringe is enlarged with the edge."""
    rgb, known = rgb.astype(np.float32) * solid[..., None], solid.astype(np.float32)
    while known.any() and not known.all():
        c, k = np.pad(rgb, ((1, 1), (1, 1), (0, 0))), np.pad(known, 1)
        s = sum(np.roll(c, d, (0, 1)) for d in ((0, 1), (0, -1), (1, 0), (-1, 0)))[1:-1, 1:-1]
        n = sum(np.roll(k, d, (0, 1)) for d in ((0, 1), (0, -1), (1, 0), (-1, 0)))[1:-1, 1:-1]
        new = (known == 0) & (n > 0)
        rgb[new] = s[new] / n[new][:, None]
        known[new] = 1
    return rgb


def surround(tile, beside):
    """The tile with PAD texels on every side, as the model should see it. A repeating tile goes on with itself; at any
    other edge the texels next to it on the sheet follow if the picture goes on there (a poster cut into tiles), else
    the edge is repeated. "Goes on" / "repeats": the step across is no bigger than the steps inside the tile.
    beside(axis, side) gives what may follow, seen from the edge: PAD lines x the tile's length x RGBA."""
    bare = tile.astype(np.int16)
    for axis in (0, 1):
        lines = np.moveaxis(bare, axis, 0)
        limit = (np.abs(np.diff(lines, axis=0)).mean() if len(lines) > 1 else 0) * 1.3 + 1
        pads = [(PAD, PAD) if i == axis else (0, 0) for i in range(3)]
        if np.abs(lines[0] - lines[-1]).mean() <= limit:
            tile = np.pad(tile, pads, mode="wrap")
            continue
        tile = np.pad(tile, pads, mode="edge")
        out = np.moveaxis(tile, axis, 0)
        for side, edge in ((0, lines[0]), (1, lines[-1])):
            best, least = None, limit
            for strip in beside(axis, side):
                step = np.abs(strip[side - 1] - edge).mean()   # its line that touches the tile: last / first
                if step <= least:
                    best, least = strip, step
            if best is not None:
                if axis == 1:   # the rows were padded already
                    best = np.pad(best, ((0, 0), (PAD, PAD), (0, 0)), mode="edge")
                out[slice(-PAD, None) if side else slice(PAD)] = best
    return tile


def nothing_beside(part, axis, side):
    return ()


class Level:
    """What lies next to a tile on its level's sheet. The pieces of one picture often have a palette each, so the
    neighbours are shown with the palettes of the faces that use them, not only with the tile's own."""
    def __init__(self, sheet, blocks):
        raw = np.frombuffer(sheet.raw[:SHEET_W * SHEET_H * 2].ljust(SHEET_W * SHEET_H * 2, b"\0"), np.uint8)
        self.sheet, wide = sheet, raw.reshape(SHEET_H, SHEET_W * 2)
        self.texels = np.stack([wide & 15, wide >> 4], -1).reshape(SHEET_H, -1), wide   # 4 and 8 bits per texel
        self.palettes = {}
        self.used = [[], []]
        for (depth, x, y, w, h, cx, cy), parts in blocks.items():
            x, y = x * (4 >> depth), y - SHEET_Y
            self.used[depth] += [(x + u0, y + v0, x + u1, y + v1, cx, cy) for u0, v0, u1, v1 in parts]
        self.used = [np.array(sorted(set(u)), np.int32).reshape(-1, 6) for u in self.used]

    def palette(self, depth, cx, cy):
        key = depth, cx, cy
        if key not in self.palettes:
            words = self.sheet.words(cx, cy, 256 if depth else 16)
            c = None if words is None else np.frombuffer(words, "<u2").astype(np.int16)
            self.palettes[key] = None if c is None else np.stack(
                [(c & 31) * 8, (c >> 5 & 31) * 8, (c >> 10 & 31) * 8, (c != 0) * 255], -1).astype(np.uint8)
        return self.palettes[key]

    def beside(self, block, part, axis, side):
        depth, x, y, w, h, cx, cy = block
        texels, (u0, v0, u1, v1) = self.texels[depth], part
        x, y = x * (4 >> depth), y - SHEET_Y
        low, high = [y + v0, x + u0], [y + v1, x + u1]
        low[axis], high[axis] = (high[axis], high[axis] + PAD) if side else (low[axis] - PAD, low[axis])
        near = low[axis] if side else high[axis] - 1            # the line that touches the tile
        if near < 0 or near >= texels.shape[axis]:
            return
        rows, cols = (np.clip(np.arange(a, b), 0, n - 1) for a, b, n in zip(low, high, texels.shape))
        piece = np.moveaxis(texels[np.ix_(rows, cols)], axis, 0)
        low[axis], high[axis] = near, near + 1
        f = self.used[depth]
        over = f[(f[:, 0] < high[1]) & (f[:, 2] > low[1]) & (f[:, 1] < high[0]) & (f[:, 3] > low[0])]
        for key in {(cx, cy), *map(tuple, over[:, 4:].tolist())}:
            pal = self.palette(depth, *key)
            if pal is not None:
                yield pal[piece].astype(np.int16)


def spots(light):
    """Which texels are in a run of up to 3 across that is a little lighter, or darker, than what is on its sides."""
    found = torch.zeros_like(light)
    for n in (1, 2, 3):
        runs = F.pad(light, (n, n, 0, 0), mode="replicate").unfold(-1, n + 2, 1)
        run, sides = runs[..., 1:-1], runs[..., [0, -1]]
        out = torch.maximum(run.amin(-1) - sides.amax(-1), sides.amin(-1) - run.amax(-1))
        found = torch.maximum(found, F.max_pool2d(((out > 0.012) & (out < 0.25)).float(), (1, n), 1))
    return found


def grain(x, solid):
    """0..1 for each texel: is this spot speckled (carpet, grass, sand)? There many texels are lighter or darker than
    the ones on both sides, across and down; in drawings, lines and smooth shades hardly any are. Coarser speckles, of
    up to 3 texels, look like small letters: those count only where they stand out little."""
    light = (x * x.new_tensor([0.3, 0.59, 0.11]).view(1, 3, 1, 1)).sum(1, keepdim=True)
    p = F.pad(light, (1, 1, 1, 1), mode="replicate")
    across, down = (torch.stack([light - p[..., 1:-1, :-2], light - p[..., 1:-1, 2:]]),
                    torch.stack([light - p[..., :-2, 1:-1], light - p[..., 2:, 1:-1]]))
    d = torch.cat([across, down])
    peak = ((d.amin(0) > 0.012) | (d.amax(0) < -0.012)).float()
    coarse = spots(light) * spots(light.transpose(2, 3)).transpose(2, 3)
    mild = (d.abs().amax(0) < 0.25).float()     # not the black line around a carpet

    def share(which, among, least, low, high):
        s = F.avg_pool2d(which * among, 13, 1, 6) / F.avg_pool2d(among, 13, 1, 6).clamp(min=least)
        return ((s - low) / (high - low)).clamp(0, 1)
    return torch.maximum(share(peak, solid, 0.2, *GRAIN), share(coarse, solid * mild, 0.4, *COARSE))


def smooth(x):
    """Plain enlarging, a little sharpened: invents nothing."""
    y = F.interpolate(x, scale_factor=SCALE, mode="bicubic")
    y = y + 0.6 * (y - F.avg_pool2d(F.pad(y, (4, 4, 4, 4), mode="replicate"), 9, 1))
    return within(y, x)


def within(y, x):
    """No colour that isn't around that spot in the original."""
    low, high = (F.interpolate(s * F.max_pool2d(s * x, 3, 1, 1), scale_factor=SCALE) for s in (-1, 1))
    return y.clamp(low, high)


def shade(x, solid):
    """0..1 for each texel: is this spot softly shaded, like a photo or a painting (water, cloth, lit walls)? There
    most neighbours differ a little and hardly any a lot; drawings are flat colours with hard lines between them."""
    p = F.pad(x, (0, 1, 0, 1), mode="replicate")
    step = torch.maximum((p[..., :-1, 1:] - x).abs().amax(1, keepdim=True), (p[..., 1:, :-1] - x).abs().amax(1, keepdim=True))
    room = F.avg_pool2d(solid, 13, 1, 6).clamp(min=0.2)
    gentle, hard = (F.avg_pool2d(s.float() * solid, 13, 1, 6) / room for s in ((step > 0.01) & (step < 0.1), step > 0.16))
    return ((gentle - SHADE[0]) / (SHADE[1] - SHADE[0])).clamp(0, 1) * (1 - hard / 0.08).clamp(0, 1)


class Upscaler:
    """Collects tiles, enlarges equal sizes together, each different picture once."""
    def __init__(self, path, grain_path=None):
        self.device = "cuda" if torch.cuda.is_available() else "cpu"
        self.net = load_model(path, self.device)
        self.grain_net = load_model(grain_path, self.device) if grain_path else None
        self.todo, self.done = {}, {}

    def add(self, pic, beside, part):
        """part (u0, v0, u1, v1) of a picture; beside(part, axis, side) = what may go on next to it."""
        u0, v0, u1, v1 = part
        tile = surround(pic[v0:v1, u0:u1], partial(beside, part))
        key = tile.shape[:2] + (tile.tobytes(),)
        self.todo.setdefault(key, tile)
        return key

    def run(self):
        sizes = {}
        for key, tile in self.todo.items():
            sizes.setdefault(tile.shape[:2], []).append((key, tile))
        for (h, w), tiles in sizes.items():
            n = max(1, BATCH_PIXELS // (h * w))
            for i in range(0, len(tiles), n):
                self.batch(tiles[i:i + n])
            if self.device == "cuda":       # kept for each size, it ends up taking the computer's memory too
                torch.cuda.empty_cache()
        self.todo = {}

    @staticmethod
    def enlarge(net, x):
        y = net(x.to(net.dtype)).float()
        # the model may shift a tile's overall colour a little: give it back the original's
        y += F.interpolate(F.avg_pool2d(x - F.avg_pool2d(y, SCALE), 5, 1, 2, count_include_pad=False),
                           scale_factor=SCALE, mode="bilinear")
        y = within(y, x)        # the model darkens outlines and adds halos
        # details of a single texel (pupils, teeth) may be gone altogether: put back what is far off
        for _ in range(2):
            off = x - F.avg_pool2d(y, SCALE)
            y += F.interpolate(off * ((off.abs().amax(1, keepdim=True) - 0.25) / 0.2).clamp(0, 1),
                               scale_factor=SCALE, mode="bilinear")
        return within(y, x)

    def outline(self, a):
        """The solid part's shape. Drawn by the model too, as a white picture on black: smoothing alone leaves the
        steps of the texels in every silhouette. Dotted patterns (the game's fake see-through) keep their dots."""
        shape = F.interpolate(a, scale_factor=SCALE, mode="bicubic")
        some = a.amin((1, 2, 3)) < a.amax((1, 2, 3))
        if some.any():
            x = a[some].expand(-1, 3, -1, -1)
            dots = F.interpolate(grain(x, torch.ones_like(a[some])), scale_factor=SCALE, mode="bilinear")
            shape[some] = torch.lerp(self.enlarge(self.net, x).mean(1, keepdim=True), shape[some], dots)
        return shape

    def batch(self, tiles):
        rgbs, alphas = [], []
        for _, t in tiles:
            solid = t[..., 3] > 0
            rgbs.append(fill_holes(t[..., :3], solid))
            alphas.append(solid.astype(np.float32))
        x = torch.from_numpy(np.stack(rgbs)).permute(0, 3, 1, 2).to(self.device) / 255
        a = torch.from_numpy(np.stack(alphas))[:, None].to(self.device)
        with torch.inference_mode():
            y = self.enlarge(self.net, x)
            if self.grain_net:
                g = torch.maximum(grain(x, a), shade(x, a))
                some = g.amax((1, 2, 3)) > 0
                if some.any():      # half of it plain: on its own this model too draws lines that aren't there
                    real = (self.enlarge(self.grain_net, x[some]) + smooth(x[some])) / 2
                    y[some] = torch.lerp(y[some], real, F.interpolate(g[some], scale_factor=SCALE, mode="bilinear"))
            a = self.outline(a)
        out = torch.cat([y, (a >= 0.5).float()], 1).clamp(0, 1).mul(255).round().byte()
        cut = PAD * SCALE
        out = out[:, :, cut:-cut, cut:-cut].permute(0, 2, 3, 1).cpu().numpy()
        for (key, _), picture in zip(tiles, out):
            self.done[key] = picture


def main_parts(parts):
    """The parts without those that are another one short of a texel (faces end at texel 63 or 64)."""
    def short(p, q):
        return p != q and all(0 <= d <= 1 for d in (p[0] - q[0], p[1] - q[1], q[2] - p[2], q[3] - p[3]))
    return [p for p in parts if not any(short(p, q) for q in parts)]


def rgba(picture):
    _, w, h, rows = picture
    return np.frombuffer(b"".join(rows), np.uint8).reshape(h, w, 4)


def disc_pictures(game, levels):
    """{pack name: (RGBA array, what lies beside its parts, set of parts)} of the levels."""
    pictures = {}
    for db in levels:
        sheet, blocks = level_blocks(game, db)
        level = Level(sheet, blocks)
        for block, parts in blocks.items():
            pic = sheet.picture(block)
            if pic:
                if pic[0] not in pictures:
                    pictures[pic[0]] = rgba(pic), partial(level.beside, block), set()
                pictures[pic[0]][2].update(parts)
    return pictures


def write_list(folder, game, names):
    """The pictures a complete pack has: with it a launcher can tell when a copy lacks some."""
    with open(os.path.join(folder, "files.txt"), "w", encoding="ascii", newline="\n") as f:
        f.write(f"# {game}\n" + "".join(n + "\n" for n in sorted(names)))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("folder")
    ap.add_argument("--model", required=True)
    ap.add_argument("--grain-model", help="another 4x model for speckled and softly shaded spots, such as 4x-UltraSharpV2")
    ap.add_argument("--disc", help="your Rugrats .bin")
    ap.add_argument("--extra", help="a textures_dump folder: what the level files don't hold")
    ap.add_argument("--level", type=int, help="only this level (0..31)")
    ap.add_argument("--only", type=int, help="only the first n pictures (a quick look)")
    ap.add_argument("--threads", type=int, help="processor threads (default: all)")
    a = ap.parse_args()
    if a.threads:
        torch.set_num_threads(a.threads)

    pictures = disc_pictures(Game(find_disc(a.disc)), range(32) if a.level is None else [a.level])
    if a.extra:
        for name in os.listdir(a.extra):
            if name.endswith(".png") and name not in pictures:
                pic = np.asarray(Image.open(os.path.join(a.extra, name)).convert("RGBA"))
                pictures[name] = pic, nothing_beside, set()
    out = os.path.join(a.folder, "textures")
    os.makedirs(out, exist_ok=True)
    have = {n for n in os.listdir(out) if n.endswith(".png")}
    names = [n for n in sorted(pictures)[:a.only] if n not in have]
    with open(os.path.join(a.folder, "mod.ini"), "w", encoding="utf-8") as f:
        f.write(MOD_INI)
    if a.level is None and not a.only:
        write_list(a.folder, "reptar", pictures)

    up = Upscaler(a.model, a.grain_model)
    print(f"{len(names)} textures, on {up.device}", flush=True)
    for i in range(0, len(names), GROUP):
        plan = []
        for name in names[i:i + GROUP]:
            pic, beside, parts = pictures[name]
            h, w = pic.shape[:2]
            order = sorted(main_parts(parts), key=lambda p: (p[0] - p[2]) * (p[3] - p[1]))
            tiles = [(p, up.add(pic, beside, p)) for p in order]
            whole = None if any(p == (0, 0, w, h) for p in parts) else up.add(pic, beside, (0, 0, w, h))
            plan.append((name, whole, tiles, (h * SCALE, w * SCALE, 4)))
        up.run()
        for name, whole, tiles, shape in plan:   # largest tile first, smaller ones on top
            big = np.zeros(shape, np.uint8) if whole is None else up.done[whole].copy()
            for (u0, v0, u1, v1), key in tiles:
                big[v0 * SCALE:v1 * SCALE, u0 * SCALE:u1 * SCALE] = up.done[key]
            part = os.path.join(out, name + ".part")   # a cut run leaves no half picture behind
            Image.fromarray(big, "RGBA").save(part, "PNG", compress_level=4)
            os.replace(part, os.path.join(out, name))
        up.done = {}
        print(f"  {min(i + GROUP, len(names))}/{len(names)}", flush=True)


if __name__ == "__main__":
    main()
