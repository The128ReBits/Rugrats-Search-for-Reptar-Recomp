"""Pose kit: export the game's characters from a save state for the pose editor (recomp/tools/posekit.html).

  python -I recomp/tools/posekit.py <save.state | slot number> [out.json]   run the game on the state, export
  python -I recomp/tools/posekit.py --dump <dir> [out.json]                     export from an existing RUGRATS_EXPORT dir

A slot number means build/saves/rugrats_slot<N>.state. The default output is build/posekit/<state name>.json.
The output holds game data (models, textures from VRAM): it is for local use only, never commit or share it
(PUBLISHING.md). Only the pose files the editor saves are ours.

What is exported, per character object in the level (type obj+0xa6 == 1 with a skeleton at obj+0x154):
  - its skeleton (part = skel + 0x34 + slot * 40: +0 depth << 16, +4 quaternion x y z w (4096 = 1), +0x14 offset
    x y z from the parent joint, +0x24 mesh), the bone -> slot byte map at skel + 0x14 (bone numbers are what
    cutscene records and the runtime's posed actors use), position obj+0x18, facing obj+0x24..0x28 (4096 = 360)
  - each part's mesh (model record: +0x10 nverts | ncolours << 16, +0x14 vertices 8 B, +0x18 colour table,
    +0x1c face groups)
  - the current pose (the quaternions in the skeleton at the moment of the save)
plus VRAM (1024 x 512 x 16 bit) for the textures.

Rotation convention (checked against the game's own joint matrices, 2026-12-14): a part's world matrix
W = W_parent * transpose(R(q)), R = the textbook quaternion matrix; child joint = parent joint + W_parent * offset;
mesh vertex in the world = W * v + joint. The PS1 y axis points down.
"""
import base64
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))

# script id -> name, for the characters we know (hub, db 1). Others are named by their skeleton number.
NAMES = {0x0: "Tommy", 0xd: "Grandpa", 0xf: "Stu", 0x10: "DiDi"}
SKEL_NAMES = {1: "Tommy", 2: "Chuckie", 3: "Angelica", 4: "Phil", 5: "Lil", 6: "Spike"}


def run_game(state, outdir):
    """Load the state in a copy of the dev build in a temp dir and let RUGRATS_EXPORT write ram/vram/regs."""
    exe = os.path.join(ROOT, "build", "Rugrats.exe")
    ini = os.path.join(ROOT, "build", "rugrats.ini")
    if not os.path.isfile(exe):
        sys.exit("no build/Rugrats.exe: build the game first")
    tmp = tempfile.mkdtemp(prefix="posekit_")
    try:
        os.makedirs(os.path.join(tmp, "saves"))
        shutil.copy(exe, tmp)
        if os.path.isfile(ini):
            shutil.copy(ini, tmp)
        shutil.copy(state, os.path.join(tmp, "saves", "rugrats_slot1.state"))
        env = dict(os.environ, RUGRATS_HIDDEN="1", RUGRATS_STATE="load1@300", RUGRATS_SKIPINTRO="1", RUGRATS_TESTBTN="0",
                   RUGRATS_INPUT="0:0", RUGRATS_EXPORT=outdir, RUGRATS_EXPORT_N="1", RUGRATS_TEST="500,500")
        subprocess.run([os.path.join(tmp, "Rugrats.exe")], cwd=tmp, env=env, timeout=300,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    if not os.path.isfile(os.path.join(outdir, "ram.bin")):
        sys.exit("the game did not export the state (is it a state of this build's game?)")


class Ram:
    def __init__(self, data):
        self.d = data

    def u32(self, a): return struct.unpack_from("<I", self.d, a & self.m)[0]
    def s32(self, a): return struct.unpack_from("<i", self.d, a & self.m)[0]
    def s16(self, a): return struct.unpack_from("<h", self.d, a & self.m)[0]
    def u16(self, a): return struct.unpack_from("<H", self.d, a & self.m)[0]
    def u8(self, a): return self.d[a & self.m]

    @property
    def m(self): return len(self.d) - 1   # 2 MB, or the port's 8 MB (ram_full.bin: heap extensions above 2 MB)

    def ok(self, a): return 0x80000000 <= a < 0x80000000 + len(self.d)


def mesh(r, m):
    """model record at m -> {v: [x,y,z,...], f: [faces]}; face = {i: [3|4 indices], ds: double sided, and either
    t: [tpage, clut, u0,v0,u1,v1,u2,v2(,u3,v3)] or c: [r,g,b per corner]}"""
    w = r.u32(m + 0x10)
    nv, nc = w & 0xFFFF, w >> 16
    vo, co, a = r.u32(m + 0x14), r.u32(m + 0x18), r.u32(m + 0x1C)
    if not (r.ok(vo) and r.ok(a)) or nv > 2000:
        return None
    V = []
    for i in range(nv):
        V += [r.s16(vo + 8 * i), r.s16(vo + 8 * i + 2), r.s16(vo + 8 * i + 4)]
    C = [[r.u8(co + 4 * i + k) for k in range(3)] for i in range(nc)] if nc and r.ok(co) else []
    F = []
    for _ in range(64):
        t, c = r.u16(a), r.u16(a + 2)
        a += 4
        if t == 0xFF or not c:
            break
        if t not in (0x20, 0x24, 0x28, 0x2C, 0x30, 0x34, 0x38, 0x3C):
            break
        st = 0x18 if t in (0x24, 0x2C, 0x34, 0x3C) else 0xC
        n = 4 if t in (0x28, 0x2C, 0x38, 0x3C) else 3
        for _ in range(c):
            idx = [r.u8(a + 4 + k) for k in range(n)]
            face = {"i": idx, "ds": r.u32(a) & 1}
            if max(idx) < nv:
                if st == 0x18:
                    e = a + 0xC
                    uv = [r.u8(e), r.u8(e + 1), r.u8(e + 4), r.u8(e + 5), r.u8(e + 8), r.u8(e + 9)]
                    if n == 4:
                        uv += [r.u8(e + 10), r.u8(e + 11)]
                    face["t"] = [r.u16(e + 6), r.u16(e + 2)] + uv
                elif t in (0x30, 0x38):
                    face["c"] = [C[r.u8(a + 8 + k)] if r.u8(a + 8 + k) < len(C) else [200, 0, 200] for k in range(n)]
                else:
                    face["c"] = [[r.u8(a + 8), r.u8(a + 9), r.u8(a + 10)]] * n
                F.append(face)
            a += st
    return {"v": V, "f": F}


def disc_path():
    ini = os.path.join(ROOT, "build", "rugrats.ini")
    if os.path.isfile(ini):
        for line in open(ini, errors="replace"):
            if line.strip().lower().startswith("disc="):
                return line.split("=", 1)[1].strip()
    return ""


def hie_skeletons(db):
    """the level's skeleton file (DBnnHIE.BIN) from the user's disc: number -> [(depth, offset)], or {}"""
    try:
        sys.path.insert(0, HERE)
        from psxdisc import Disc
        hie = Disc(disc_path()).read_file("/DATA/DB%02d/DB%02dHIE.BIN" % (db, db))
    except Exception:
        return {}
    out = {}
    for i in range(min(256, len(hie) // 4)):
        o = struct.unpack_from("<I", hie, 4 * i)[0]
        if not o or o + 2 > len(hie):
            continue
        n = struct.unpack_from("<H", hie, o)[0]
        if o + 52 + 40 * n > len(hie):
            continue
        out[i] = [(struct.unpack_from("<H", hie, o + 52 + 40 * k + 2)[0],
                   list(struct.unpack_from("<3i", hie, o + 52 + 40 * k + 20))) for k in range(n)]
    return out


POSE_IDS = {0x5D4, 0x6F0, 0x261, 0x260, 0x258, 0xD, 0xE, 0xF, 0x10}   # the hub's characters (script ids)


def sx13(v):
    v &= 0x1FFF
    return v - 0x2000 if v & 0x1000 else v


def cutscene_poses(step=45):
    """A pose library from the cutscenes on the user's disc: every `step`-th packet (30 packets/s) of OPEN.BIN (the
    intro) and the CINEPAK files (4 interleaved streams, u32 stream id before each packet). Packet: u32 number (low
    16 bits), +0x10 object count << 26, +0x14 character count << 26, 0x18-byte object records, then character
    records {+0xc u16 id, +0xe u8 bone count, 8 bytes per bone: index << 26 | x, y, z, w as 13-bit numbers}."""
    try:
        sys.path.insert(0, HERE)
        from psxdisc import Disc
        disc = Disc(disc_path())
    except Exception:
        return []
    files = ["/DATA/CINEMAT/OPEN.BIN"] + sorted(k for k in disc.files if k.startswith("/DATA/CINEMAT/CINEPAK/"))
    out = []
    for name in files:
        lba, size = disc.files[name][:2]
        pre = 0 if name.endswith("OPEN.BIN") else 4
        short = os.path.splitext(os.path.basename(name))[0]
        for s in range((size + 2047) // 2048):
            sec = disc.raw(lba + s)
            if sec[18] != 0x08:
                continue
            p = sec[24 + pre: 24 + 2048]
            w0 = struct.unpack_from("<I", p, 0)[0]
            if w0 in (0, 0xDDDDDDDD, 0xF00DBABE, 0xBABED00D) or (w0 & 0xFFFF) % step:
                continue
            stream = struct.unpack_from("<I", sec, 24)[0] if pre else 0
            if stream > 8:
                continue
            no, nc = struct.unpack_from("<I", p, 0x10)[0] >> 26, struct.unpack_from("<I", p, 0x14)[0] >> 26
            o = 0x18 + no * 0x18
            for _ in range(nc):
                if o + 0x10 > len(p):
                    break
                nb = p[o + 0xE]
                if nb > 24 or o + 0x10 + nb * 8 > len(p):
                    break
                cid = struct.unpack_from("<I", p, o + 0xC)[0] & 0xFFFF
                if cid in POSE_IDS and nb >= 10:
                    bones = {}
                    for b in range(nb):
                        a, c = struct.unpack_from("<II", p, o + 0x10 + b * 8)
                        bones[a >> 26] = [sx13(a), sx13(a >> 13), sx13(c), sx13(c >> 13)]
                    out.append({"src": "%s %s#%d" % (short, "s%d " % stream if pre else "", w0 & 0xFFFF), "id": cid, "bones": bones})
                o += 0x10 + nb * 8
    return out


def level(r):
    """The level as loaded (LEVELnn.BIN in RAM, so the hub's added rooms are in it): room table *0x800C4A8C
    (count *0x800C4A9C), 112-byte records (+0 origin x y z = the room's centre; vertices are relative to it), then a
    byte per room (+ that many extra bytes), 4-aligned (always at least 1 byte of padding), a u32 blob length per
    room, the blobs, and the texture table {u32 count, 12-byte entries: u0 v0 clut u1 v1 tpage u2 v2 u3 v3}.
    Blob: u32 sections, u32 size each; section = 28-byte header (+20 vertex count, +24 face list offset), 12-byte
    vertices {s16 x y z, u16 0, u8 r g b (light, 128 = 1.0), u8}, face groups {u16 type 97 quad / 96 tri, u16 count}
    + count x {4 vertex index bytes, u32 texture index}, type 0xff ends. -> (rooms, textures) or None."""
    tbl, nr = r.u32(0x800C4A8C), r.u32(0x800C4A9C)
    if not r.ok(tbl) or not 1 <= nr <= 128:
        return None
    e0 = tbl + 112 * nr
    e1 = e0 + nr + sum(r.u8(e0 + i) for i in range(nr))
    for x in [e1 + 4 - (e1 % 4)] + list(range((e0 + nr + 3) & ~3, e0 + nr + 260, 4)):
        lens = [r.u32(x + 4 * i) for i in range(nr)]
        if any(n_ > 0x100000 for n_ in lens):
            continue
        b = x + 4 * nr + sum(lens)
        nt = r.u32(b)
        if 1 <= nt <= 16384 and r.ok(b + 4 + 12 * nt):
            break
    else:
        return None
    tex = []
    for i in range(nt):
        e = b + 4 + 12 * i
        tex.append([r.u16(e + 6), r.u16(e + 2), r.u8(e), r.u8(e + 1), r.u8(e + 4), r.u8(e + 5), r.u8(e + 8), r.u8(e + 9),
                    r.u8(e + 10), r.u8(e + 11)])
    rooms, p = [], x + 4 * nr
    for i in range(nr):
        rec = tbl + 112 * i
        room = {"o": [r.s32(rec), r.s32(rec + 4), r.s32(rec + 8)], "v": [], "c": [], "f": []}
        blob, end = p, p + lens[i]
        p = end
        ns = r.u32(blob)
        if ns > 64:
            rooms.append(room)
            continue
        q = blob + 4 + 4 * ns
        for k in range(ns):
            size = r.u32(blob + 4 + 4 * k)
            nv, fo = r.u32(q + 20), r.u32(q + 24)
            if q + size > end or nv > 4096 or fo != 28 + 12 * nv:
                q += size
                continue
            base = len(room["v"]) // 3
            for v in range(nv):
                a = q + 28 + 12 * v
                room["v"] += [r.s16(a), r.s16(a + 2), r.s16(a + 4)]
                room["c"] += [r.u8(a + 8), r.u8(a + 9), r.u8(a + 10)]
            g = q + fo
            while g + 4 <= q + size:
                t, c = r.u16(g), r.u16(g + 2)
                if t not in (96, 97):
                    break
                n_ = 4 if t == 97 else 3
                for j in range(c):
                    fa = g + 4 + 8 * j
                    idx = [r.u8(fa + m) for m in range(n_)]
                    ti = r.u32(fa + 4)
                    if max(idx) < nv and ti < nt:
                        room["f"].append([base + m for m in idx] + [ti])
                g += 4 + 8 * c
            q += size
        rooms.append(room)
    return rooms, tex


def props(r, mesh_ix, meshes):
    """Objects in the rooms' prop lists (room record +0x48: nodes {+4 next, +8 object}) that have a model
    (obj+0x88): position obj+0x18, rotation matrix obj+4 (3 x 3, 4096 = 1, stored transposed: world = M^T v, as the
    joint records; hooks.c fp toy notes), model id obj+150."""
    tbl, nr = r.u32(0x800C4A8C), r.u32(0x800C4A9C)
    out, seen = [], set()
    for ri in range(nr if r.ok(tbl) and nr <= 128 else 0):
        nd, g = r.u32(tbl + 112 * ri + 0x48), 0
        while nd and r.ok(nd) and g < 1024:
            o, nd, g = r.u32(nd + 8), r.u32(nd + 4), g + 1
            if not r.ok(o) or o in seen or r.u8(o + 0xA6) == 1:
                continue
            seen.add(o)
            m = r.u32(o + 0x88)
            if not r.ok(m):
                continue
            if m not in mesh_ix:
                me = mesh(r, m)
                mesh_ix[m] = len(meshes) if me and me["f"] else -1
                if mesh_ix[m] >= 0:
                    meshes.append(me)
            if mesh_ix[m] < 0:
                continue
            out.append({"mesh": mesh_ix[m], "room": ri, "model": r.u16(o + 150),
                        "pos": [r.s32(o + 0x18 + 4 * k) for k in range(3)],
                        "m": [r.s16(o + 4 + 2 * k) for k in range(9)]})
    return out


def export(dump, out):
    full = os.path.join(dump, "ram_full.bin")
    r = Ram(open(full if os.path.isfile(full) else os.path.join(dump, "ram.bin"), "rb").read())
    regs = [int(x, 16) for x in open(os.path.join(dump, "regs.txt")).read().split()]
    gp = regs[1 + 28]
    db = r.u32(0x800C5678)
    n = r.s16(gp + 0x2C4)
    ids, objs = r.u32(gp + 0x2BC), r.u32(gp + 0x2C0)
    chars, meshes, mesh_ix = [], [], {}
    for k in range(max(0, min(n, 1024))):
        sid, obj = r.s16(ids + 2 * k), r.u32(objs + 4 * k)
        if not r.ok(obj) or r.u8(obj + 0xA6) != 1:
            continue
        sk = r.u32(obj + 0x154)
        if not r.ok(sk):
            continue
        np_ = r.s16(sk)
        if not 1 <= np_ <= 40:
            continue
        parts = []
        for s in range(np_):
            p = sk + 0x34 + s * 40
            m = r.u32(p + 0x24)
            mi = -1
            if m and r.ok(m):
                if m not in mesh_ix:
                    me = mesh(r, m)
                    mesh_ix[m] = len(meshes) if me else -1
                    if me:
                        meshes.append(me)
                mi = mesh_ix[m]
            parts.append({"depth": r.u32(p) >> 16, "q": [r.s32(p + 4 + 4 * i) for i in range(4)],
                          "off": [r.s32(p + 0x14 + 4 * i) for i in range(3)], "mesh": mi})
        bmap = [r.u8(sk + 0x14 + b) for b in range(24)]
        name = NAMES.get(sid) or "character %x" % sid
        chars.append({"id": sid, "name": name, "obj": "%08x" % obj, "room": r.u8(obj + 0x3B),
                      "pos": [r.s32(obj + 0x18 + 4 * i) for i in range(3)],
                      "rot": [r.s16(obj + 0x24 + 2 * i) for i in range(3)],
                      "bones": bmap, "parts": parts})
    hie = hie_skeletons(db)
    for c in chars:
        sig = [(p["depth"], p["off"]) for p in c["parts"]]
        c["skeleton"] = next((k for k, v in hie.items() if v == sig), -1)
        if c["name"].startswith("character") and c["skeleton"] in SKEL_NAMES:
            c["name"] = SKEL_NAMES[c["skeleton"]]
    vram = open(os.path.join(dump, "vram.bin"), "rb").read()
    lv = level(r)
    pr = props(r, mesh_ix, meshes)
    poses = cutscene_poses()
    doc = {"posekit": 1, "db": db, "characters": chars, "meshes": meshes, "poses": poses,
           "level": {"rooms": lv[0], "tex": lv[1]} if lv else None, "props": pr,
           "vram": base64.b64encode(vram).decode("ascii")}
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    with open(out, "w") as f:
        json.dump(doc, f, separators=(",", ":"))
    print("db %d: %d characters, %d meshes, %d cutscene poses -> %s" % (db, len(chars), len(meshes), len(poses), out))
    if lv:
        print("  level: %d rooms, %d faces, %d textures, %d props" % (len(lv[0]), sum(len(x["f"]) for x in lv[0]), len(lv[1]), len(pr)))
    else:
        print("  level: not found in RAM")
    for c in chars:
        print("  id %-3x %-14s skeleton %-3d room %-3d at %s, %d parts" % (c["id"], c["name"], c["skeleton"], c["room"],
                                                                         c["pos"], len(c["parts"])))


def main():
    a = sys.argv[1:]
    if not a or a[0] in ("-h", "--help"):
        sys.exit(__doc__)
    if a[0] == "--dump":
        dump = a[1]
        out = a[2] if len(a) > 2 else os.path.join(ROOT, "build", "posekit", os.path.basename(dump.rstrip("/\\")) + ".json")
        return export(dump, out)
    st = a[0]
    if st.isdigit():
        st = os.path.join(ROOT, "build", "saves", "rugrats_slot%s.state" % st)
    if not os.path.isfile(st):
        sys.exit("no such state: " + st)
    out = a[1] if len(a) > 1 else os.path.join(ROOT, "build", "posekit", os.path.splitext(os.path.basename(st))[0] + ".json")
    dump = tempfile.mkdtemp(prefix="posekit_dump_")
    try:
        run_game(st, dump)
        export(dump, out)
    finally:
        shutil.rmtree(dump, ignore_errors=True)


if __name__ == "__main__":
    main()
