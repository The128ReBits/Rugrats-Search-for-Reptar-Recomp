"""Build the TempleOS version from your own disc image: <out>/rugrats.iso, the CD the virtual machine's second drive
holds, and an empty save disk (tos_play.py makes that one).

usage: python -I tos_build.py <disc .bin> <out folder> [--cc clang] [--state FILE]

The game's code is translated to C (tools/recomp.py), compiled with the runtime and the TempleOS host in this folder to
one flat program, and put on a raw CD image (512-byte blocks):
  0 loader.HC, 64 a volume header, 72 the icon, 256 the file directory, 264 the program, then the files.
THE RESULT HOLDS THE GAME (its program and the whole disc): it is for the person who owns the disc, never to be shared.
Needs only clang and ld.lld (the release bundle's toolchain)."""
import argparse
import concurrent.futures as cf
import os
import re
import shutil
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
RECOMP = os.path.dirname(HERE)
RT, TOOLS = os.path.join(RECOMP, "runtime"), os.path.join(RECOMP, "tools")
RUNTIME = ("core bios gte gpu gpu_none spu cdrom hw mdec misc hooks savestate host_common mods rla icecream hubrooms crbath "
           "ltbl_oven eggrival garage seasonal posefile ra region").split()
INI = b"[game]\nwall_bonk=1\n[video]\nwidescreen=0\ninternal=1\nrenderer=0\nfps=30\noverclock=1\n[discord]\nenabled=0\n"
IMGBLK, DIRBLK, ICONBLK = 264, 256, 72
R_RELATIVE = 8


def icon():
    """icon.txt: one text line per picture row, one hex digit (TempleOS colour 0-15) per pixel (mkicon.py writes it)"""
    rows = open(os.path.join(HERE, "icon.txt")).read().split()
    b = struct.pack("<II", len(rows[0]), len(rows)) + bytes(int(c, 16) for r in rows for c in r)
    assert len(rows[0]) % 8 == 0 and len({len(r) for r in rows}) == 1 and len(b) <= (DIRBLK - ICONBLK) * 512 and len(b) <= 65536
    return b, (len(rows) + 7) // 8


def read_elf(path):
    """-> (flat image, {symbol: address}); refuses anything start.S can't relocate"""
    d = open(path, "rb").read()
    phoff, shoff = struct.unpack_from("<QQ", d, 32)
    phn, = struct.unpack_from("<H", d, 56)
    shn, = struct.unpack_from("<H", d, 60)
    img = bytearray()
    for i in range(phn):
        typ, _, off, va, _, fsz, _, _ = struct.unpack_from("<IIQQQQQQ", d, phoff + 56 * i)
        if typ == 1 and fsz:
            img += bytes(max(0, va + fsz - len(img)))
            img[va:va + fsz] = d[off:off + fsz]
    secs = [struct.unpack_from("<IIQQQQIIQQ", d, shoff + 64 * i) for i in range(shn)]
    sym = {}
    for name, typ, _, _, off, size, link, _, _, ent in secs:
        if typ == 4:       # relocations
            for o in range(off, off + size, ent):
                if struct.unpack_from("<I", d, o + 8)[0] != R_RELATIVE:
                    sys.exit("unexpected relocation type in the program")
        elif typ == 2:     # symbols
            st = secs[link][4]
            for o in range(off, off + size, ent):
                n, _, _, _, val, _ = struct.unpack_from("<IBBHQQ", d, o)
                sym[d[st + n:d.index(b"\0", st + n)].decode()] = val
    return bytes(img), sym


def blocks(n):
    return (n + 2047) // 2048 * 4


def write_cd(path, img, sym, disc, state):
    files = [("rugrats.ini", INI)] + ([("rugrats_slot1.state", state)] if state else []) + [("disc.bin", disc)]
    blk, d, plan = IMGBLK + blocks(len(img)), b"", []
    for n, s in files:
        size = len(s) if isinstance(s, bytes) else os.path.getsize(s)
        d += struct.pack("<40sQQ", n.encode(), blk, size)
        plan.append((blk, s))
        blk += blocks(size)
    ic, icon_rows = icon()
    ld = open(os.path.join(HERE, "loader.HC"), encoding="ascii").read()
    for k, v in dict(TOTAL=sym["__image_end"], IMGK=len(img) // 1024, IMGBLKS=blocks(len(img)), IMGBLK=IMGBLK, DIRBLK=DIRBLK,
                     IMGSIZE=len(img), NFILES=len(files), ICONBLK=ICONBLK, ICONROWS=icon_rows, NBLKS=blk + 256).items():
        ld = ld.replace(f"@{k}@", str(v))
    assert "@" not in ld and len(ld) < 64 * 512
    with open(path + ".part", "wb") as f:
        f.write(ld.encode() + b"\0")
        nsec = (blk * 512 + 131072) // 2048
        f.seek(64 * 512)      # sector 16: a volume header TempleOS accepts, so BlkRead works on the drive
        f.write(b"\2CD001\1" + bytes(72) + struct.pack("<I", nsec) + struct.pack(">I", nsec))
        for b, s in [(ICONBLK, ic), (DIRBLK, d), (IMGBLK, img)] + plan:
            f.seek(b * 512)
            if isinstance(s, bytes):
                f.write(s)
            else:
                with open(s, "rb") as g:
                    shutil.copyfileobj(g, f, 1 << 20)
        f.seek(blk * 512 + 131072 - 1)
        f.write(b"\0")        # the C side reads whole 64 KB lines
    os.replace(path + ".part", path)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("disc")
    ap.add_argument("out")
    ap.add_argument("--cc", default="clang")
    ap.add_argument("--state", default="", help="a save state to put on the CD (Rugrats(0,1); starts from it)")
    a = ap.parse_args()
    out = os.path.abspath(a.out)
    tmp = os.path.join(out, "_build")
    ext, gen, obj = (os.path.join(tmp, x) for x in ("extract", "gen", "obj"))
    cc = shutil.which(a.cc) or sys.exit(f"no compiler at {a.cc}")
    lld = shutil.which("ld.lld.exe" if os.name == "nt" else "ld.lld", path=os.path.dirname(os.path.abspath(cc))) or sys.exit("no ld.lld next to clang")
    shutil.rmtree(tmp, ignore_errors=True)
    os.makedirs(obj)
    for args in (["extract.py", os.path.abspath(a.disc), ext], ["analyze.py", ext], ["recomp.py", ext, gen]):
        if subprocess.call([sys.executable, "-I", os.path.join(TOOLS, args[0])] + args[1:]):
            sys.exit(f"{args[0]} failed")
    res = subprocess.check_output([cc, "-print-resource-dir"], text=True).strip()
    flags = ["--target=x86_64-unknown-none-elf", "-nostdinc", "-isystem", os.path.join(HERE, "include"),
             "-isystem", os.path.join(res, "include"), "-I", RT, "-I", gen, "-I", HERE, "-DPLAT_POSIX", "-D_GNU_SOURCE",
             "-std=gnu11", "-fPIE", "-fvisibility=hidden", "-mno-red-zone", "-fno-stack-protector",
             "-fno-asynchronous-unwind-tables", "-ffunction-sections", "-w", "-fwrapv", "-fno-strict-aliasing"]
    jobs = [(os.path.join(gen, f), "-O1") for f in sorted(os.listdir(gen)) if f.endswith(".c")]
    jobs += [(os.path.join(RT, f + ".c"), "-O2") for f in RUNTIME]
    jobs += [(os.path.join(HERE, f), "-O2 -fno-builtin") for f in ("host_tos.c", "menu_tos.c", "libc_tos.c", "math_tos.c", "sound_tos.c", "start.S")]

    def one(j):
        o = os.path.join(obj, os.path.basename(j[0]) + ".o")
        r = subprocess.run([cc] + flags + j[1].split() + ["-c", j[0], "-o", o], capture_output=True, text=True)
        return j[0], o, r.returncode, r.stderr
    objs = []
    with cf.ThreadPoolExecutor(os.cpu_count() or 4) as ex:
        for src, o, rc, err in ex.map(one, jobs):
            print("cc", os.path.basename(src), "ok" if rc == 0 else "FAILED", flush=True)
            if rc:
                sys.exit(err[:3000])
            objs.append(o)
    elf = os.path.join(tmp, "rugrats.elf")
    rsp = os.path.join(tmp, "link.rsp")
    with open(rsp, "w", encoding="utf-8") as f:
        f.write("\n".join('"' + o.replace("\\", "/") + '"' for o in objs))
    r = subprocess.run([lld, "-pie", "--no-dynamic-linker", "-z", "notext", "-z", "norelro", "--gc-sections", "-T",
                        os.path.join(HERE, "link.ld"), "-o", elf, "@" + rsp], capture_output=True, text=True)
    if r.returncode:
        sys.exit("link failed:\n" + r.stderr[:3000])
    img, sym = read_elf(elf)
    assert sym["_start"] == 0 and len(img) <= sym["__file_end"]
    print(f"program: {len(img)} bytes, in memory {sym['__image_end']}")
    print("writing the CD image (about 620 MB)", flush=True)
    write_cd(os.path.join(out, "rugrats.iso"), img, sym, os.path.abspath(a.disc), a.state and os.path.abspath(a.state))
    shutil.rmtree(tmp, ignore_errors=True)
    print("built", os.path.join(out, "rugrats.iso"))


if __name__ == "__main__":
    main()
