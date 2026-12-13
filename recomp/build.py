"""Build a native Windows executable from Rugrats: Search for Reptar (USA) disc image.

usage: python -I build.py <path to .bin> [--out DIR] [--cc clang] [--host win32|sdl] [--sdl DIR]

--host sdl builds with the SDL3 platform layer (runtime/host_sdl.c) instead of host_win32.c; --sdl is the SDL3
MinGW folder holding include/ lib/ bin/ (default: the newest recomp/thirdparty/sdl3/SDL3-*/x86_64-w64-mingw32).
--plat posix uses runtime/plat_posix.c (pthreads, the Linux / Android layer) instead of plat_win32.c, to test it here.
--no-d3d11 (needs --host sdl) leaves out the D3D11 renderer + texture packs (runtime/gpu_none.c stubs, CPU renderer),
as every non-Windows build does.
"""
import argparse
import concurrent.futures
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.join(HERE, "tools")
RUNTIME = os.path.join(HERE, "runtime")
# platform layers: each build compiles exactly one (both define main)
HOST_FILES = {"win32": ["host_win32.c", "pad_dualsense.c"], "sdl": ["host_sdl.c"]}


FPS_INI = """; Frames per second during gameplay (menus and cutscenes keep their own rate).
; The game's clock runs at 300 Hz, so 60, 75, 100, 150 and 300 give perfectly even motion.
; 120/144/240 work at correct speed with slight unevenness. F8 cycles the rate in game.
fps=60
; Virtual PS1 CPU multiplier: headroom so heavy scenes keep up at high fps. 1 = original console.
overclock=4
; 1 = game time follows real elapsed time (fixes the game running 2x fast when frames finish early).
realtime_step=1
"""


def run(cmd):
    print(">", " ".join(cmd))
    r = subprocess.run(cmd)
    if r.returncode:
        sys.exit(f"step failed: {' '.join(cmd)}")


def find_cc(name):
    p = shutil.which(name)
    if p:
        return p
    cand = os.path.expanduser("~/.local/share/retcomm/toolchains/cmake-clang-v1/latest/bin/" + name + ".exe")
    if os.path.exists(cand):
        return cand
    sys.exit(f"C compiler '{name}' not found; pass --cc")


def find_sdl():
    root = os.path.join(HERE, "thirdparty", "sdl3")
    cands = sorted(d for d in (os.listdir(root) if os.path.isdir(root) else []) if d.startswith("SDL3-"))
    for d in reversed(cands):
        p = os.path.join(root, d, "x86_64-w64-mingw32")
        if os.path.isfile(os.path.join(p, "include", "SDL3", "SDL.h")):
            return p
    sys.exit("SDL3 not found: unpack SDL3-devel-<version>-mingw.zip into recomp/thirdparty/sdl3/ or pass --sdl")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("disc")
    ap.add_argument("--out", default=os.path.join(os.path.dirname(HERE), "build"))
    ap.add_argument("--cc", default="clang")
    ap.add_argument("--debug", action="store_true")
    ap.add_argument("--host", choices=sorted(HOST_FILES), default="win32")
    ap.add_argument("--sdl", default="")
    ap.add_argument("--plat", choices=["native", "posix"], default="native")
    ap.add_argument("--no-d3d11", action="store_true")
    a = ap.parse_args()
    if a.no_d3d11 and a.host != "sdl":
        sys.exit("--no-d3d11 needs --host sdl (host_win32.c presents with D3D11 / GDI)")
    disc = os.path.abspath(a.disc)
    out = os.path.abspath(a.out)
    ext, gen, obj = (os.path.join(out, d) for d in ("extract", "gen", "obj"))
    py = sys.executable

    run([py, "-I", os.path.join(TOOLS, "extract.py"), disc, ext])
    run([py, "-I", os.path.join(TOOLS, "analyze.py"), ext])
    if os.path.isdir(gen):
        shutil.rmtree(gen)
    run([py, "-I", os.path.join(TOOLS, "recomp.py"), ext, gen])

    cc = find_cc(a.cc)
    os.makedirs(obj, exist_ok=True)
    opt = ["-O0", "-g"] if a.debug else ["-O2"]
    common = ["-std=c11", "-I", RUNTIME, "-I", gen, "-w", "-fwrapv", "-fno-strict-aliasing"] + opt
    srcs = [os.path.join(gen, f) for f in sorted(os.listdir(gen)) if f.endswith(".c")]
    if a.plat == "posix":
        common += ["-DPLAT_POSIX", "-pthread"]
    if a.no_d3d11:
        common += ["-DPLAT_NO_D3D11"]
    skip = {f for h, fs in HOST_FILES.items() if h != a.host for f in fs} - set(HOST_FILES[a.host])
    srcs += [os.path.join(RUNTIME, f) for f in sorted(os.listdir(RUNTIME)) if f.endswith(".c") and f not in skip]
    sdl = ""
    if a.host == "sdl":
        sdl = os.path.abspath(a.sdl) if a.sdl else find_sdl()
        common += ["-I", os.path.join(sdl, "include")]

    def compile_one(src):
        o = os.path.join(obj, os.path.basename(src) + ".o")
        flags = list(common)
        if os.path.basename(src).startswith("recomp_") and not a.debug:
            flags = [f for f in flags if f != "-O2"] + ["-O1"]  # huge generated functions: keep compile time sane
        r = subprocess.run([cc] + flags + ["-c", src, "-o", o], capture_output=True, text=True)
        return src, o, r.returncode, r.stderr

    objs = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as ex:
        for src, o, rc, err in ex.map(compile_one, srcs):
            print("cc", os.path.basename(src), "ok" if rc == 0 else "FAILED")
            if rc:
                print(err)
                sys.exit(1)
            objs.append(o)

    exe = os.path.join(out, "Rugrats.exe")
    libs = ["-L", os.path.join(sdl, "lib"), "-lSDL3"] if sdl else []
    if a.plat == "posix":
        libs += ["-pthread"]
    win = ["-lgdi32", "-luser32", "-lwinmm"]
    if not a.no_d3d11:
        win += ["-ld3d11", "-ldxgi", "-ldxguid", "-lwindowscodecs", "-lole32"]
    if a.host == "win32":
        win += ["-lhid", "-lsetupapi"]   # pad_dualsense.c
    if a.plat == "posix" and a.no_d3d11:
        win = []   # the closest to a Linux build: only SDL3, the C runtime and pthreads (+ kernel32 for discord.c)
    run([cc] + objs + ["-o", exe] + libs + win + ([] if a.debug else ["-s"]))

    if sdl:
        shutil.copy2(os.path.join(sdl, "bin", "SDL3.dll"), out)
    ini = os.path.join(out, "rugrats.ini")
    if not os.path.exists(ini):
        with open(ini, "w") as f:
            f.write(f"[game]\ndisc={disc}\n\n[video]\n; 1 = 16:9 widescreen, 0 = original 4:3\nwidescreen=1\nscale=3\n"
                    + FPS_INI)
    print(f"\nbuilt {exe}\nconfig {ini}")


if __name__ == "__main__":
    main()
