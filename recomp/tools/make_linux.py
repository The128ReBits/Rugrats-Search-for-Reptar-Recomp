"""Make the Linux download: an app that builds the game ON THE PLAYER'S PC from their own disc image.
No game data and no game code goes in it (checked at the end), so this package may be published.

usage: python -I recomp/tools/make_linux.py [--out DIR] [--dxc PATH]

Result: <out>/RugratsRecomp-Linux-x64.tar.xz and .AppImage (default out: dist/; never committed). The AppImage is the
same files (plus an icon, a .desktop file and the AppImage runtime's licences) as one program. The folder:
  RugratsRecomp       the installer / Play window (recomp/linux/installer.c, which describes the folder)
  lib/libSDL3.so.0    SDL3 for Linux x86_64 (thirdparty/sdl3-linux/, built by its sdlbuild.sh)
  tools/              recomp (disc -> C, checks the SHA1) and chd2bin, static programs
  zig/                the pinned Zig release (its C compiler), files unchanged, what building C for x86_64 Linux
                      doesn't need left out
  src/                our runtime + recomp/vendor sources, gpu_sdl.hlsl compiled to SPIR-V (dxc), the SDL3 headers,
                      tagsites.txt, BUILD_ID (changes when anything that goes into a built game changes)
  licenses/           licence texts of all of the above
  recomplauncher.json RecompLauncher's setup file, Linux version (recomplauncher_json.py)

Our own files pass release_check first; the finished package is read back and refused when it holds a piece of the
game's EXE, generated game code, a file type that could be game data, or a personal string (see check()).
Runs on Windows (bake_font.py draws the window's letters with GDI). Needs in recomp/thirdparty/ (never published):
  dl-zig/<ZIG>.tar.xz (pinned) and zig-win/ (the same version for Windows), sdl3-linux/, sdl3-src/, font-noto/, dl-appimage/ (the pinned
  AppImage runtime, its LICENSE, LGPL-2.1.txt)
"""
import argparse
import hashlib
import io
import os
import re
import shutil
import subprocess
import sys
import tarfile

HERE = os.path.dirname(os.path.abspath(__file__))
RC = os.path.dirname(HERE)
ROOT = os.path.dirname(RC)
TP = os.path.join(RC, "thirdparty")
sys.path[:0] = [HERE, RC]
import bake_font  # noqa: E402
import brand  # noqa: E402
import build  # noqa: E402
import make_bundle  # noqa: E402
import recomplauncher_json  # noqa: E402
import release_check  # noqa: E402
import squashfs  # noqa: E402

TOP = "RugratsRecomp-Linux-x64"
ZIG = "zig-x86_64-linux-0.17.1"   # https://ziglang.org/download/
ZIG_SHA256 = "3581863e3cbcfd0fce0efc682ce7e9e93da96668a977791d356a26d2a7e9b17a"
GLIBC = "x86_64-linux-gnu.2.31"   # = ZIG_TARGET in linux/installer.c
# Of Zig's folder: the program, its licences, its C headers and runtime sources for x86_64 glibc.
ZIG_KEEP = re.compile(r"zig$|LICENSE$|lib/(?!libc/|libcxx|libtsan|libunwind|docs/|init/)|lib/libc/musl/COPYRIGHT$|"
                      r"lib/libc/(glibc/|include/(generic-glibc|x86-linux-gnu|x86_64-linux-gnu|any-linux-any|x86-linux-any|x86_64-linux-any)/)")
RUNTIME_URL = "https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-x86_64"
RUNTIME_SHA256 = "2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d"
MTIME = 1766188800
EXEC = {"RugratsRecomp", "tools/recomp", "tools/chd2bin", "zig/zig"}
GAME_TYPES = re.compile(r"\.(bin|cue|iso|img|chd|pbp|ecm|exe|dll|state|mcd|mcr|sav|str|xa|tim|vab|vh|vb|ini|log|bps|ips|xdelta|"
                        r"tex|fnt|bmp|png|jpg|wav|mp3|mp4|pyc)$", re.I)
LICENSES = """Third-party parts of this download, none of them changed:

zig/                      Zig 0.17.1, https://ziglang.org (Zig-LICENSE.txt), used as a C compiler. Files that building
                          C for x86_64 Linux doesn't need are left out. It contains LLVM, clang and lld
                          (https://llvm.org, Apache 2.0 with LLVM exceptions, LLVM-LICENSE.txt) and headers and start-up sources
                          of the GNU C Library (glibc-LICENSES.txt; the files name their own licences)
lib/, src/sdlinc/         SDL 3.4.22, https://libsdl.org (SDL3-LICENSE.txt)
tools/                    our programs, linked with musl (musl-COPYRIGHT.txt) and, in chd2bin, libchdr with the LZMA SDK,
                          miniz, Zstandard and dr_flac (libchdr-LICENSE.txt)
src/vendor/               rcheevos, rl_achievements, cJSON: a LICENSE.txt in each folder
RugratsRecomp             our program (LICENSE.txt); its letters are drawn from Noto Sans, (c) Google
                          (Noto-Sans-OFL.txt)

The game itself is not included: it is built from your own disc image.
"""


def read(*p):
    with open(os.path.join(*p), "rb") as f:
        return f.read()


def one_dir(d, prefix):
    p = build.newest(os.path.join(TP, d), prefix)
    if not p:
        sys.exit(f"nothing named {prefix}* in recomp/thirdparty/{d} (see the top of make_linux.py)")
    return p


def our_sources():
    """repo path -> bytes of every file git would publish, after the release check"""
    priv, files, bad = release_check.private_patterns(), {}, []
    for rel in make_bundle.source_files():
        files[rel] = read(ROOT, rel)
        bad += [f"  {rel}: {why}" for why in release_check.check_file(rel, files[rel], priv)]
    if bad:
        sys.exit("refused: these files may not be published (same rules as release_check.py)\n" + "\n".join(bad))
    return files


def collect(work, dxc):
    """package path -> bytes, all but zig/"""
    zig = os.path.join(one_dir("zig-win", "zig-"), "zig.exe")
    sdl = os.path.join(TP, "sdl3-linux", "x86_64")
    env = dict(os.environ, ZIG_GLOBAL_CACHE_DIR=os.path.join(work, "cache"), ZIG_LOCAL_CACHE_DIR=os.path.join(work, "cache"))

    def cc(out, target, *args):
        r = subprocess.run([zig, "cc", "-target", target, "-O2", "-fno-sanitize=undefined", f"-ffile-prefix-map={ROOT}=.",
                            *args, "-o", os.path.join(work, out), "-s"], env=env, capture_output=True, text=True, errors="replace")
        if r.returncode:
            sys.exit(f"building {out} failed:\n{r.stderr[-3000:]}")
        return read(work, out)

    src = our_sources()
    bake_font.bake(os.path.join(TP, "font-noto"), os.path.join(work, "installer_font.h"))
    png = brand.header(2)   # logo + name for the window's top, as C bytes
    with open(os.path.join(work, "installer_brand.h"), "w", newline="\n") as h:
        h.write("static const unsigned char brand_png[] = {" + ",".join(map(str, png)) + "};\n")
    lib = os.path.join(sdl, "lib", "libSDL3.so.0")
    f = {"RugratsRecomp": cc("RugratsRecomp", GLIBC, "-std=c11", "-Wall", "-Wextra", "-DPLAT_POSIX", "-I", work, "-I", build.RUNTIME,
                             "-I", os.path.join(sdl, "include"), os.path.join(RC, "linux", "installer.c"),
                             os.path.join(build.RUNTIME, "plat_posix.c"), lib, "-lm", "-ldl", "-pthread", "-Wl,-rpath,$ORIGIN/lib"),
         "tools/recomp": cc("recomp", "x86_64-linux-musl", "-std=c11", os.path.join(HERE, "recomp.c")),
         "tools/chd2bin": cc("chd2bin", "x86_64-linux-musl", "-w", "-I", os.path.join(RC, "vendor", "libchdr", "include"),
                             "-DWANT_RAW_DATA_SECTOR=1", "-DWANT_SUBCODE=1", "-DVERIFY_BLOCK_CRC=1",
                             os.path.join(HERE, "chd2bin.c"), os.path.join(RC, "vendor", "libchdr", "unity.c")),
         "lib/libSDL3.so.0": read(lib)}
    for rel, data in src.items():
        n = rel.rsplit("/", 1)[-1]
        if re.fullmatch(r"recomp/runtime/[^/]+\.[ch]", rel) and n not in build.HOST_FILES["win32"]:
            f["src/runtime/" + n] = data
        elif re.match(r"recomp/vendor/(rcheevos|rl_achievements|cjson)/", rel):
            f["src/" + rel[7:]] = data
    f["src/tagsites.txt"] = src["recomp/tools/tagsites.txt"]
    shaders = os.path.join(work, "shaders")
    build.build_shaders(build.find_dxc(dxc), shaders, "spv")
    f["src/shaders/gpu_sdl_spv.h"] = read(shaders, "gpu_sdl_spv.h")
    for n in os.listdir(os.path.join(sdl, "include", "SDL3")):
        f["src/sdlinc/SDL3/" + n] = read(sdl, "include", "SDL3", n)

    h = hashlib.sha256((ZIG + GLIBC).encode())
    for k, data in sorted({**{k: v for k, v in f.items() if k.startswith(("src/", "lib/"))},
                           "recomp.c": src["recomp/tools/recomp.c"], "installer.c": src["recomp/linux/installer.c"]}.items()):
        h.update(k.encode() + b"\0" + hashlib.sha256(data).digest())
    f["src/BUILD_ID"] = (h.hexdigest() + "\n").encode()

    ofl = read(TP, "font-noto", "copyright.txt").decode()   # Debian's copyright file: keep the font's own part
    text = ofl[ofl.index("License: OFL-1.1\n PREAMBLE"):]
    f["licenses/Noto-Sans-OFL.txt"] = ("Noto Sans, Copyright 2010, 2012-2020 Google Inc.\nSIL OPEN FONT LICENSE Version 1.1\n\n"
                                       + re.sub(r"(?m)^ \.?", "", text.split("\n", 1)[1].split("\nLicense:")[0])).encode()
    f["licenses/SDL3-LICENSE.txt"] = read(one_dir("sdl3-src", "SDL3-"), "LICENSE.txt")
    f["licenses/libchdr-LICENSE.txt"] = b"\n\n".join(v for k, v in sorted(src.items())
                                                     if re.match(r"recomp/vendor/libchdr/.*LICENSE", k))
    f["licenses/LICENSE.txt"] = src["LICENSE"]
    f["recomplauncher.json"] = recomplauncher_json.linux_text().encode()
    f["licenses/README.txt"] = LICENSES.encode()
    return f


def zig_files():
    path = os.path.join(TP, "dl-zig", ZIG + ".tar.xz")
    if not os.path.isfile(path) or hashlib.sha256(read(path)).hexdigest() != ZIG_SHA256:
        sys.exit(f"{path}: missing or not the pinned file (https://ziglang.org/download/)")
    f = {}
    with tarfile.open(path) as t:
        for m in t:
            rel = m.name[len(ZIG) + 1:]
            if m.isfile() and (ZIG_KEEP.match(rel) or rel == "lib/libcxx/LICENSE.TXT"):
                f["zig/" + rel] = t.extractfile(m).read()
    return f


def pack(out, files):
    with tarfile.open(out, "w:xz", format=tarfile.GNU_FORMAT, preset=9) as t:
        for name in sorted(files):
            i = tarfile.TarInfo(TOP + "/" + name)
            i.size, i.mode, i.mtime = len(files[name]), 0o755 if name in EXEC else 0o644, MTIME
            t.addfile(i, io.BytesIO(files[name]))


def check(path):
    """Read the finished package back; the reasons it may not be published."""
    bad = release_check.package_personal(path, foreign=re.compile(TOP + "/zig/"))
    exe = read(ROOT, "build", "extract", "game.exe.bin") if os.path.isfile(os.path.join(ROOT, "build", "extract", "game.exe.bin")) else b""
    if not exe:
        return bad + ["  build/extract/game.exe.bin is missing: can't check for pieces of the game (run build.py once)"]
    chunks = {c for c in (exe[i:i + 32] for i in range(0x800, len(exe) - 31, 32)) if len(set(c)) > 12}
    seen = set()
    with tarfile.open(path) as t:
        for m in t:
            rel = m.name[len(TOP) + 1:]
            seen.add(rel)
            if not m.isfile():
                bad.append(f"  {rel}: not a plain file")
                continue
            if rel.startswith("zig/"):   # unchanged files of the pinned archive
                continue
            data = t.extractfile(m).read()
            if GAME_TYPES.search(rel):
                bad.append(f"  {rel}: file type that could be game data")
            if release_check.GEN_LABEL.search(data) or release_check.GEN_FUNC.search(data):
                bad.append(f"  {rel}: generated game code")
            if re.search(rb"/home/[a-z]", data) and not rel.startswith("src/"):
                bad.append(f"  {rel}: a /home/ path")
            if any(data[i:i + 32] in chunks for i in range(len(data) - 31)):
                bad.append(f"  {rel}: holds a piece of the game's EXE")
    want = {"licenses/" + n for n in ("README.txt", "LICENSE.txt", "Zig-LICENSE.txt", "LLVM-LICENSE.txt", "glibc-LICENSES.txt", "musl-COPYRIGHT.txt",
                                      "SDL3-LICENSE.txt", "libchdr-LICENSE.txt", "Noto-Sans-OFL.txt")}
    want |= {f"src/vendor/{n}/LICENSE.txt" for n in ("rcheevos", "rl_achievements", "cjson")} | EXEC
    return bad + [f"  {n}: missing" for n in sorted(want - seen)]


DESKTOP = """[Desktop Entry]
Type=Application
Name=Babygames: Rugrats Recomps
Comment=Build and play Rugrats: Search for Reptar from your own disc image
Exec=RugratsRecomp
Icon=RugratsRecomp
Categories=Game;
Terminal=false
"""
RUNTIME_NOTE = """This AppImage starts with the AppImage runtime (type2-runtime 20251108, unchanged), which opens the rest of the file:
https://github.com/AppImage/type2-runtime/tree/20251108  (source, build scripts and the libraries it is built from)

It is under the MIT licence below and is linked with libfuse (GNU LGPL 2.1, https://github.com/libfuse/libfuse, text in
LGPL-2.1.txt), squashfuse (BSD 2-clause, https://github.com/vasi/squashfuse), musl (MIT), mimalloc (MIT), zlib (zlib
licence) and Zstandard (BSD).

"""


def appimage(out, tar, work):
    """the checked .tar.xz's own files + icon and .desktop file, behind the AppImage runtime"""
    d = os.path.join(TP, "dl-appimage")
    runtime = read(d, "runtime-x86_64")
    if hashlib.sha256(runtime).hexdigest() != RUNTIME_SHA256:
        sys.exit("recomp/thirdparty/dl-appimage/runtime-x86_64 is not the pinned file: " + RUNTIME_URL)
    with tarfile.open(tar) as t:
        files = {m.name[len(TOP) + 1:]: t.extractfile(m).read() for m in t}
    files["RugratsRecomp.png"] = brand.art(256, 256, *brand.block(256))
    files["RugratsRecomp.desktop"] = DESKTOP.encode()
    files["licenses/AppImage-runtime.txt"] = RUNTIME_NOTE.encode() + read(d, "LICENSE")
    files["licenses/LGPL-2.1.txt"] = read(d, "LGPL-2.1.txt")
    img = squashfs.make(files, {"AppRun": "RugratsRecomp", ".DirIcon": "RugratsRecomp.png"}, EXEC, MTIME)
    with open(out, "wb") as f:
        f.write(runtime + img)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--out", default=os.path.join(ROOT, "dist"))
    ap.add_argument("--dxc", default="")
    a = ap.parse_args()
    out = os.path.abspath(a.out)
    work = os.path.join(out, "work-linux")
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    files = collect(work, a.dxc)
    files.update(zig_files())
    for k, v in (("Zig-LICENSE", "LICENSE"), ("glibc-LICENSES", "lib/libc/glibc/LICENSES"), ("musl-COPYRIGHT", "lib/libc/musl/COPYRIGHT")):
        files[f"licenses/{k}.txt"] = files["zig/" + v]
    files["licenses/LLVM-LICENSE.txt"] = files.pop("zig/lib/libcxx/LICENSE.TXT")   # LLVM's own text
    raw, final = os.path.join(work, TOP + ".tar.xz"), os.path.join(out, TOP + ".tar.xz")
    pack(raw, files)
    bad = check(raw)
    if bad:
        sys.exit("refused: this package may not be published\n" + "\n".join(bad))
    app = final[:-len(".tar.xz")] + ".AppImage"
    appimage(app + ".part", raw, work)
    os.replace(raw, final)
    os.replace(app + ".part", app)
    shutil.rmtree(work)
    print(f"{app}: {os.path.getsize(app) / 2**20:.1f} MB")
    print(f"{final}: {len(files)} files, {sum(map(len, files.values())) >> 20} MB unpacked, {os.path.getsize(final) / 2**20:.1f} MB; check ok")


if __name__ == "__main__":
    main()
