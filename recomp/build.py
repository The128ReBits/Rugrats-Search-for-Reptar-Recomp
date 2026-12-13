"""Build a native Windows executable from Rugrats: Search for Reptar (USA) disc image.

usage: python -I build.py <path to .bin> [--out DIR] [--cc clang] [--host win32|sdl] [--sdl DIR] [--sdlgpu] [--dxc PATH]
                         [--dxc-dxil PATH|none]

--host sdl builds with the SDL3 platform layer (runtime/host_sdl.c) instead of host_win32.c; --sdl is the SDL3
MinGW folder holding include/ lib/ bin/ (default: the newest recomp/thirdparty/sdl3/SDL3-*/x86_64-w64-mingw32).
--plat posix uses runtime/plat_posix.c (pthreads, the Linux / Android layer) instead of plat_win32.c, to test it here.
--no-d3d11 (needs --host sdl) leaves out the D3D11 renderer + texture packs (runtime/gpu_none.c stubs, CPU renderer),
as every non-Windows build does.
--sdlgpu (needs --host sdl, implies --no-d3d11) adds the SDL_GPU renderer (runtime/gpu_sdl.c). Its shaders
(runtime/gpu_sdl.hlsl) are compiled to SPIR-V with dxc from the Vulkan SDK (--dxc, else $VULKAN_SDK/Bin, else PATH)
into <out>/shaders/gpu_sdl_spv.h; the compiled shaders never go in the repo. On Windows they are also compiled to
signed DXIL for SDL_GPU's D3D12 driver (<out>/shaders/gpu_sdl_dxil.h, -DSDLGPU_DXIL) with the Windows SDK's dxc,
which signs with the dxil.dll next to it (--dxc-dxil, else the newest Windows Kits/10/bin/<ver>/x64; none = skip).
--target android cross-compiles for arm64 Android (= --host sdl --plat posix --sdlgpu, Vulkan only) with the NDK's
clang (--ndk, else the newest recomp/thirdparty/android-ndk/android-ndk-*) against SDL3 built for Android (--sdl,
else recomp/thirdparty/sdl3-android/arm64-v8a: include/ lib/libSDL3.so) into <out>/libmain.so, the library SDL's
Java activity loads; packaging it as an APK is separate.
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


ANDROID_API = 24   # Android 7.0: the oldest with Vulkan 1.0 in the platform


def find_ndk(given):
    if given:
        return os.path.abspath(given)
    root = os.path.join(HERE, "thirdparty", "android-ndk")
    cands = sorted(d for d in (os.listdir(root) if os.path.isdir(root) else []) if d.startswith("android-ndk-"))
    if not cands:
        sys.exit("Android NDK not found: unpack it into recomp/thirdparty/android-ndk/ or pass --ndk")
    return os.path.join(root, cands[-1])


def find_sdl():
    root = os.path.join(HERE, "thirdparty", "sdl3")
    cands = sorted(d for d in (os.listdir(root) if os.path.isdir(root) else []) if d.startswith("SDL3-"))
    for d in reversed(cands):
        p = os.path.join(root, d, "x86_64-w64-mingw32")
        if os.path.isfile(os.path.join(p, "include", "SDL3", "SDL.h")):
            return p
    sys.exit("SDL3 not found: unpack SDL3-devel-<version>-mingw.zip into recomp/thirdparty/sdl3/ or pass --sdl")


SDLGPU_SHADERS = [("vs_main", "vs_6_0")] + [(e, "ps_6_0") for e in (
    "ps_main", "ps_test", "ps_h", "ps_to", "ps_ow", "ps_oc", "ps_och", "ps_rt", "ps_rh", "ps_r", "ps_om", "ps_omh",
    "ps_pw", "ps_toe", "ps_owe", "ps_oce", "ps_ome")] + [("vs_res", "vs_6_0"), ("ps_res", "ps_6_0"),
    ("vs_pres", "vs_6_0"), ("ps_area", "ps_6_0"), ("ps_fxaa", "ps_6_0"), ("cs_occ", "cs_6_0")]
# (same order as gpu_sdl.c SH_*; the *_res supersampling resolve shaders are built with -D RES, the present filters
# vs_pres / ps_area / ps_fxaa with -D PRES, the occlusion box test cs_occ with -D OCC)


def find_dxc(given):
    if given:
        return given
    sdk = os.environ.get("VULKAN_SDK", "")
    for c in ([os.path.join(sdk, "Bin", "dxc.exe"), os.path.join(sdk, "bin", "dxc")] if sdk else []):
        if os.path.isfile(c):
            return c
    p = shutil.which("dxc")
    if p:
        return p
    sys.exit("dxc not found (install the Vulkan SDK or pass --dxc): --sdlgpu compiles runtime/gpu_sdl.hlsl with it")


def find_dxc_dxil(given):
    """dxc that writes signed DXIL: the Windows SDK's (dxil.dll beside it). None = no DXIL build."""
    if given:
        return None if given == "none" else given
    if os.name != "nt":
        return None
    base = os.path.join(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)"), "Windows Kits", "10", "bin")
    vers = sorted((d for d in (os.listdir(base) if os.path.isdir(base) else []) if d[:1].isdigit()),
                  key=lambda v: [int(x) for x in v.split(".") if x.isdigit()], reverse=True)
    for v in vers:
        d = os.path.join(base, v, "x64")
        if os.path.isfile(os.path.join(d, "dxc.exe")) and os.path.isfile(os.path.join(d, "dxil.dll")):
            return os.path.join(d, "dxc.exe")
    return None


def build_shaders(dxc, out_dir, fmt="spv"):
    """gpu_sdl.hlsl -> SPIR-V (fmt spv) or DXIL (fmt dxil) per entry point -> one C header of byte arrays
    (<fmt>_<entry>, <fmt>_<entry>_len) in gpu_sdl_<fmt>.h."""
    os.makedirs(out_dir, exist_ok=True)
    src = os.path.join(RUNTIME, "gpu_sdl.hlsl")
    lines = [f"/* generated by build.py from runtime/gpu_sdl.hlsl (dxc, {'SPIR-V' if fmt == 'spv' else 'DXIL'}); do not edit */"]
    for entry, prof in SDLGPU_SHADERS:
        spv = os.path.join(out_dir, entry + "." + fmt)
        if fmt == "spv":
            cmd = [dxc, "-nologo", "-spirv", "-fspv-target-env=vulkan1.0", "-O3", "-T", prof, "-E", entry]
        else:
            cmd = [dxc, "-nologo", "-O3", "-T", prof, "-E", entry, "-Wno-ignored-attributes"]   # (the [[vk::...]] ones)
        if prof.startswith("vs"):
            cmd += ["-D", "VS"]   # (no -fvk-invert-y: SDL_GPU already gives Vulkan the D3D y direction)
        if entry.endswith("_res"):
            cmd += ["-D", "RES"]
        if entry in ("vs_pres", "ps_area", "ps_fxaa"):
            cmd += ["-D", "PRES"]
        if entry == "cs_occ":
            cmd += ["-D", "OCC"]
        run(cmd + [src, "-Fo", spv])
        data = open(spv, "rb").read()
        lines.append(f"static const unsigned char {fmt}_{entry}[] = {{")
        for i in range(0, len(data), 24):
            lines.append("    " + ",".join(str(b) for b in data[i:i + 24]) + ",")
        lines.append("};")
        lines.append(f"static const size_t {fmt}_{entry}_len = {len(data)};")
    with open(os.path.join(out_dir, f"gpu_sdl_{fmt}.h"), "w", newline="\n") as f:
        f.write("\n".join(lines) + "\n")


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
    ap.add_argument("--sdlgpu", action="store_true")
    ap.add_argument("--dxc", default="")
    ap.add_argument("--dxc-dxil", default="")
    ap.add_argument("--target", choices=["native", "android"], default="native")
    ap.add_argument("--ndk", default="")
    a = ap.parse_args()
    android = a.target == "android"
    if android:
        a.host, a.plat, a.sdlgpu, a.dxc_dxil = "sdl", "posix", True, "none"
        if not a.sdl:
            a.sdl = os.path.join(HERE, "thirdparty", "sdl3-android", "arm64-v8a")
    if a.sdlgpu:
        if a.host != "sdl":
            sys.exit("--sdlgpu needs --host sdl")
        a.no_d3d11 = True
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

    if android:
        ndk = find_ndk(a.ndk)
        cc = os.path.join(ndk, "toolchains", "llvm", "prebuilt", "windows-x86_64", "bin", "clang.exe")
        if not os.path.isfile(cc):
            sys.exit(f"no NDK clang at {cc}")
    else:
        cc = find_cc(a.cc)
    os.makedirs(obj, exist_ok=True)
    opt = ["-O0", "-g"] if a.debug else ["-O2"]
    common = ["-std=c11", "-I", RUNTIME, "-I", gen, "-w", "-fwrapv", "-fno-strict-aliasing"] + opt
    srcs = [os.path.join(gen, f) for f in sorted(os.listdir(gen)) if f.endswith(".c")]
    if android:
        common += [f"--target=aarch64-linux-android{ANDROID_API}", "-fPIC"]
    if a.plat == "posix":
        common += ["-DPLAT_POSIX", "-pthread"]
    if a.no_d3d11:
        common += ["-DPLAT_NO_D3D11"]
    if a.sdlgpu:
        shaders = os.path.join(out, "shaders")
        build_shaders(find_dxc(a.dxc), shaders)
        common += ["-DPLAT_SDLGPU", "-I", shaders]
        dxil = find_dxc_dxil(a.dxc_dxil)
        if dxil:
            build_shaders(dxil, shaders, "dxil")
            common += ["-DSDLGPU_DXIL"]
        elif not android:
            print("sdlgpu: no DXIL shaders (Windows SDK dxc + dxil.dll not found): Vulkan only")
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

    exe = os.path.join(out, "libmain.so" if android else "Rugrats.exe")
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
    if android:   # a shared library for SDL's Java activity (SDL_main); the C runtime and libm come with the NDK
        win = [f"--target=aarch64-linux-android{ANDROID_API}", "-shared", "-Wl,--no-undefined", "-landroid", "-llog", "-lm"]
    run([cc] + objs + ["-o", exe] + libs + win + ([] if a.debug else ["-s"]))

    if android:
        shutil.copy2(os.path.join(sdl, "lib", "libSDL3.so"), out)
        print(f"\nbuilt {exe} (+ libSDL3.so; no APK yet)")
        return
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
