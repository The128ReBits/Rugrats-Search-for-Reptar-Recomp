"""Build a native Windows executable from a Rugrats: Search for Reptar disc image: the USA game or any of the six
European ones (tools/regions.py), each in its own language.

usage: python -I build.py <path to .bin> [--out DIR] [--cc clang] [--host win32|sdl] [--sdl DIR] [--sdlgpu] [--dxc PATH]
                         [--dxc-dxil PATH|none] [--jobs N]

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
Java activity loads, then packages <out>/Rugrats.apk (see make_apk) with the Android SDK (--android-sdk, else
recomp/thirdparty/android-sdk: platforms/android-35, build-tools/<ver>), a JDK (--jdk, else recomp/thirdparty/jdk/jdk-*)
and SDL's Java code (--sdl-src, else recomp/thirdparty/sdl3-src/SDL3-*). No Gradle.
--target linux cross-compiles for x86_64 Linux (glibc; = --host sdl --plat posix --sdlgpu, Vulkan only) with the
NDK's clang (any clang with lld: --cc) against the Debian sysroot of tools/linux_sysroot.py (--sysroot, else
recomp/thirdparty/linux-sysroot; SDL 3.2 headers + libSDL3.so from it) into <out>/rugrats. The player's system
provides SDL3 (>= 3.2: libsdl3-0 / sdl3 package) and a Vulkan driver.
"""
import argparse
import concurrent.futures
import json
import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.join(HERE, "tools")
RUNTIME = os.path.join(HERE, "runtime")
sys.path.insert(0, TOOLS)
import regions  # noqa: E402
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


def region_of(extract_dir):
    """the disc extract.py last took apart there; None = none yet"""
    try:
        return regions.by_boot(json.load(open(os.path.join(extract_dir, "disc.json"))).get("region", regions.USA.boot))
    except (OSError, ValueError):
        return None


def regional_runtime(region, out_dir):
    """The runtime names the game's functions and variables by their USA address: for another region's program,
    compile a copy with the addresses moved. Compiler messages keep pointing at the original file."""
    os.makedirs(out_dir, exist_ok=True)
    for f in sorted(os.listdir(RUNTIME)):
        if not f.endswith((".c", ".h")):
            continue
        src = os.path.join(RUNTIME, f)
        text = regions.move_c(open(src, encoding="utf-8").read(), region, f)
        with open(os.path.join(out_dir, f), "w", encoding="utf-8", newline="\n") as o:
            o.write(f'#line 1 "{src.replace(os.sep, "/")}"\n' + text)
    with open(os.path.join(out_dir, "region_map.h"), "w", encoding="ascii", newline="\n") as o:   # region_addr()
        o.writelines(f"{{ 0x{a & 0xFFFFFF:06X}, 0x{end & 0xFFFFFF:06X}, {shift} }},\n" for a, end, shift in region.ranges)
    return out_dir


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


ANDROID_TARGET = 35   # the platform android.jar the APK compiles against and targets
APK_PACKAGE = "recomp.rugrats"
APK_MANIFEST = f"""<?xml version="1.0" encoding="utf-8"?>
<manifest xmlns:android="http://schemas.android.com/apk/res/android" package="{APK_PACKAGE}"
    android:versionCode="1" android:versionName="1.0" android:installLocation="auto">
  <uses-feature android:name="android.hardware.vulkan.version" android:version="0x400003" android:required="true"/>
  <uses-feature android:name="android.hardware.touchscreen" android:required="false"/>
  <uses-feature android:name="android.hardware.gamepad" android:required="false"/>
  <uses-feature android:name="android.hardware.usb.host" android:required="false"/>
  <uses-feature android:name="android.hardware.bluetooth" android:required="false"/>
  <uses-permission android:name="android.permission.VIBRATE"/>
  <uses-permission android:name="android.permission.INTERNET"/>
  <application android:label="Babygames" android:icon="@mipmap/ic_launcher"
      android:roundIcon="@mipmap/ic_launcher_round" android:allowBackup="false" android:hasFragileUserData="true" android:extractNativeLibs="false"
      android:hardwareAccelerated="true" android:isGame="true" android:appCategory="game"
      android:theme="@android:style/Theme.NoTitleBar.Fullscreen" android:enableOnBackInvokedCallback="false">
    <activity android:name="org.libsdl.app.SDLActivity" android:label="Babygames" android:exported="true"
        android:alwaysRetainTaskState="true" android:launchMode="singleInstance"
        android:screenOrientation="sensorLandscape" android:preferMinimalPostProcessing="true"
        android:configChanges="layoutDirection|locale|grammaticalGender|fontScale|fontWeightAdjustment|orientation|uiMode|screenLayout|screenSize|smallestScreenSize|keyboard|keyboardHidden|navigation">
      <intent-filter>
        <action android:name="android.intent.action.MAIN"/>
        <category android:name="android.intent.category.LAUNCHER"/>
      </intent-filter>
      <intent-filter>
        <action android:name="android.hardware.usb.action.USB_DEVICE_ATTACHED"/>
      </intent-filter>
    </activity>
  </application>
</manifest>
"""


def newest(root, prefix=""):
    cands = sorted(d for d in (os.listdir(root) if os.path.isdir(root) else []) if d.startswith(prefix))
    return os.path.join(root, cands[-1]) if cands else ""


def make_apk(out, a):
    """Package <out>/libmain.so + libSDL3.so into <out>/Rugrats.apk with the SDK's own tools (no Gradle): SDL's Java
    activity (from the SDL3 source) is compiled with javac and d8, the manifest linked with aapt2, the libraries
    stored uncompressed and 16 KB aligned (zipalign -P 16), then signed with a local key made on first use.
    Returns the APK path, or "" when a tool is missing."""
    import secrets
    import zipfile
    tp = os.path.join(HERE, "thirdparty")
    sdk = a.android_sdk or os.path.join(tp, "android-sdk")
    jdk = a.jdk or newest(os.path.join(tp, "jdk"), "jdk-")
    src = a.sdl_src or newest(os.path.join(tp, "sdl3-src"), "SDL3-")
    jar = os.path.join(sdk, "platforms", f"android-{ANDROID_TARGET}", "android.jar")
    bt = newest(os.path.join(sdk, "build-tools"))
    java_dir = os.path.join(src, "android-project", "app", "src", "main", "java")
    for what, p in (("android.jar", jar), ("build-tools", bt), ("JDK", jdk), ("SDL3 source Java", java_dir)):
        if not p or not os.path.exists(p):
            print(f"APK skipped: no {what} ({p or 'not found'}); pass --android-sdk / --jdk / --sdl-src")
            return ""
    exe = ".exe" if os.name == "nt" else ""
    java, javac, keytool = (os.path.join(jdk, "bin", n + exe) for n in ("java", "javac", "keytool"))
    work = os.path.join(out, "apk")
    if os.path.isdir(work):
        shutil.rmtree(work)
    cls, dex = os.path.join(work, "classes"), os.path.join(work, "dex")
    os.makedirs(cls)
    os.makedirs(dex)
    lst = os.path.join(work, "sources.txt")
    with open(lst, "w", encoding="utf-8") as f:
        f.writelines('"%s"\n' % os.path.join(r, n).replace("\\", "/") for r, _, fs in os.walk(java_dir)
                     for n in fs if n.endswith(".java"))
    run([javac, "-source", "8", "-target", "8", "-bootclasspath", jar, "-Xlint:-options", "-nowarn", "-encoding", "UTF-8",
         "-d", cls, "@" + lst])
    cjar = os.path.join(work, "classes.jar")
    with zipfile.ZipFile(cjar, "w") as z:
        for r, _, fs in os.walk(cls):
            for f in fs:
                z.write(os.path.join(r, f), os.path.relpath(os.path.join(r, f), cls).replace(os.sep, "/"))
    run([java, "-cp", os.path.join(bt, "lib", "d8.jar"), "com.android.tools.r8.D8", "--release",
         "--min-api", str(ANDROID_API), "--lib", jar, "--output", dex, cjar])
    man = os.path.join(work, "AndroidManifest.xml")
    with open(man, "w", encoding="utf-8") as f:
        f.write(APK_MANIFEST)
    sys.path.insert(0, os.path.join(HERE, "tools"))
    import app_icon   # launcher icon, drawn in code (tools/app_icon.py)
    res = os.path.join(work, "res")
    shutil.rmtree(res, ignore_errors=True)
    app_icon.write_res(res)
    flat = os.path.join(work, "res.zip")
    run([os.path.join(bt, "aapt2" + exe), "compile", "--dir", res, "-o", flat])
    base = os.path.join(work, "base.apk")
    run([os.path.join(bt, "aapt2" + exe), "link", "-o", base, "-I", jar, "--manifest", man,
         "--min-sdk-version", str(ANDROID_API), "--target-sdk-version", str(ANDROID_TARGET), flat])
    raw = os.path.join(work, "unaligned.apk")
    with zipfile.ZipFile(base) as zi, zipfile.ZipFile(raw, "w") as zo:
        for i in zi.infolist():
            zo.writestr(i, zi.read(i))
        zo.write(os.path.join(dex, "classes.dex"), "classes.dex", zipfile.ZIP_DEFLATED)
        for lib in ("libmain.so", "libSDL3.so"):   # stored: loaded straight from the APK (extractNativeLibs=false)
            zo.write(os.path.join(out, lib), "lib/arm64-v8a/" + lib, zipfile.ZIP_STORED)
    aligned = os.path.join(work, "aligned.apk")
    run([os.path.join(bt, "zipalign" + exe), "-f", "-P", "16", "4", raw, aligned])
    # The signing key stays on this machine (git-ignored thirdparty/); a new key would force an uninstall, which
    # deletes the app's folder (saves, ini) on the device, so it is made once and kept.
    kdir = os.path.join(tp, "android-keystore")
    ks, kp = os.path.join(kdir, "rugrats.keystore"), os.path.join(kdir, "rugrats.keystore.pass")
    if not os.path.exists(ks):
        os.makedirs(kdir, exist_ok=True)
        with open(kp, "w") as f:
            f.write(secrets.token_urlsafe(24))
        run([keytool, "-genkeypair", "-keystore", ks, "-storetype", "PKCS12", "-alias", "rugrats", "-keyalg", "RSA",
             "-keysize", "3072", "-validity", "10000", "-dname", "CN=Rugrats recomp", "-storepass:file", kp])
    apk = os.path.join(out, "Rugrats.apk")
    run([java, "-jar", os.path.join(bt, "lib", "apksigner.jar"), "sign", "--ks", ks, "--ks-pass", "file:" + kp,
         "--min-sdk-version", str(ANDROID_API), "--out", apk, aligned])
    run([java, "-jar", os.path.join(bt, "lib", "apksigner.jar"), "verify", "--min-sdk-version", str(ANDROID_API), apk])
    return apk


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
    ap.add_argument("--target", choices=["native", "android", "linux"], default="native")
    ap.add_argument("--sysroot", default="")
    ap.add_argument("--ndk", default="")
    ap.add_argument("--android-sdk", default="")
    ap.add_argument("--jdk", default="")
    ap.add_argument("--sdl-src", default="")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4, help="files compiled at once")
    a = ap.parse_args()
    android = a.target == "android"
    linux = a.target == "linux"
    if linux:
        a.host, a.plat, a.sdlgpu, a.dxc_dxil = "sdl", "posix", True, "none"
        if not a.sysroot:
            import linux_sysroot
            a.sysroot = linux_sysroot.sysroot()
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

    before = region_of(ext)
    run([py, "-I", os.path.join(TOOLS, "extract.py"), disc, ext])
    region = region_of(ext)
    run([py, "-I", os.path.join(TOOLS, "analyze.py"), ext])
    if os.path.isdir(gen):
        shutil.rmtree(gen)
    run([py, "-I", os.path.join(TOOLS, "recomp.py"), ext, gen])
    runtime = RUNTIME if region.usa else regional_runtime(region, os.path.join(gen, "runtime"))

    if android:
        ndk = find_ndk(a.ndk)
        cc = os.path.join(ndk, "toolchains", "llvm", "prebuilt", "windows-x86_64", "bin", "clang.exe")
        if not os.path.isfile(cc):
            sys.exit(f"no NDK clang at {cc}")
    elif linux and a.cc == "clang":   # the NDK's clang + lld target any platform
        cc = os.path.join(find_ndk(a.ndk), "toolchains", "llvm", "prebuilt", "windows-x86_64", "bin", "clang.exe")
        if not os.path.isfile(cc):
            cc = find_cc(a.cc)
    else:
        cc = find_cc(a.cc)
    os.makedirs(obj, exist_ok=True)
    opt = ["-O0", "-g"] if a.debug else ["-O2"]
    common = ["-std=c11", "-I", runtime, "-I", gen, "-w", "-fwrapv", "-fno-strict-aliasing"] + opt + region.defines()
    srcs = [os.path.join(gen, f) for f in sorted(os.listdir(gen)) if f.endswith(".c")]
    if android:
        common += [f"--target=aarch64-linux-android{ANDROID_API}", "-fPIC"]
    if linux:
        common += ["--target=x86_64-linux-gnu", "--sysroot=" + os.path.abspath(a.sysroot),
                   "-D_GNU_SOURCE"]   # glibc hides POSIX calls (fseeko, ...) under -std=c11; Android's libc does not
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
        elif not android and not linux:
            print("sdlgpu: no DXIL shaders (Windows SDK dxc + dxil.dll not found): Vulkan only")
    skip = {f for h, fs in HOST_FILES.items() if h != a.host for f in fs} - set(HOST_FILES[a.host])
    srcs += [os.path.join(runtime, f) for f in sorted(os.listdir(runtime)) if f.endswith(".c") and f not in skip]
    # RetroAchievements (runtime/ra.c, casual mode only): rcheevos, RetroAchievements' MIT C library, vendored unmodified
    # in recomp/vendor/rcheevos (see recomp/vendor/README.md). Every target: HTTP via WinHTTP (Windows), the system's
    # libcurl loaded at run time (Linux), HttpURLConnection through JNI (Android). Without the folder ra.c builds as stubs.
    rcv = os.path.join(HERE, "vendor", "rcheevos")
    use_ra = os.path.isfile(os.path.join(rcv, "include", "rc_client.h"))
    if use_ra:
        common += ["-DRA_ENABLED", "-DRC_CLIENT_SUPPORTS_HASH", "-DRC_HASH_NO_ENCRYPTED", "-DRC_HASH_NO_ZIP",   # disc hashing only
                   "-I", os.path.join(rcv, "include")]
        if a.host == "sdl":
            common += ["-DRA_SDL_HOST"]   # ra.c: SDL threads, the toast drawn by host_sdl.c
        for sub in ("api", "client", "hash", "runtime", "util"):
            d = os.path.join(rcv, "src", sub)
            srcs += [os.path.join(d, f) for f in sorted(os.listdir(d)) if f.endswith(".c")]
        print("retroachievements: rcheevos found, compiled in")
        # The Recomp Achievements library (vendor/rl_achievements, unmodified; cJSON in vendor/cjson) on top of it:
        # runtime/rla.c (RecompLauncher's own achievements, reported to the launcher over a local pipe; nothing unless
        # RecompLauncher started the game) and runtime/ra.c (RetroAchievements through its RetroAchievements part,
        # rl_ra.c with RL_ACH_WITH_RA; works with or without the launcher). rl_ra_http.c is linked but unused (ra.c
        # gives its own HTTP). Without the library ra.c builds as stubs.
        rlv = os.path.join(HERE, "vendor", "rl_achievements")
        cjv = os.path.join(HERE, "vendor", "cjson")
        if os.path.isfile(os.path.join(rlv, "include", "rl_achievements.h")) and os.path.isfile(os.path.join(cjv, "cJSON.c")):
            common += ["-DRLA_ENABLED", "-DRL_ACH_WITH_RA", "-I", os.path.join(rlv, "include"), "-I", cjv]
            srcs += [os.path.join(rlv, "src", f) for f in ("rl_achievements.c", "rl_ra.c", "rl_ra_http.c")]
            srcs += [os.path.join(cjv, "cJSON.c")]
            print("recomp achievements: library found, compiled in")
    sdl = ""
    if a.host == "sdl" and not linux:   # linux: SDL3 headers + library come from the sysroot
        sdl = os.path.abspath(a.sdl) if a.sdl else find_sdl()
        common += ["-I", os.path.join(sdl, "include")]

    def compile_one(src):
        o = os.path.join(obj, ("rcv_" if os.sep + "rcheevos" + os.sep in src else "") + os.path.basename(src) + ".o")
        flags = list(common)
        if os.path.basename(src).startswith("recomp_") and not a.debug:
            flags = [f for f in flags if f != "-O2"] + ["-O1"]  # huge generated functions: keep compile time sane
        r = subprocess.run([cc] + flags + ["-c", src, "-o", o], capture_output=True, text=True)
        return src, o, r.returncode, r.stderr

    objs = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, a.jobs)) as ex:
        for src, o, rc, err in ex.map(compile_one, srcs):
            print("cc", os.path.basename(src), "ok" if rc == 0 else "FAILED")
            if rc:
                print(err)
                sys.exit(1)
            objs.append(o)

    exe = os.path.join(out, "libmain.so" if android else "rugrats" if linux else "Rugrats.exe")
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
    if use_ra and not android and not linux:
        win += ["-lwinhttp", "-l:libwinpthread.a"]   # ra.c (rcheevos calls clock_gettime: static winpthread, no extra DLL)
    if android:   # a shared library for SDL's Java activity (SDL_main); the C runtime and libm come with the NDK
        win = [f"--target=aarch64-linux-android{ANDROID_API}", "-shared", "-Wl,--no-undefined", "-landroid", "-llog", "-lm",
               "-Wl,-z,max-page-size=16384"]   # 16 KB pages (Android 15+ devices may use them)
    if linux:
        libs = ["-lSDL3"]
        win = ["--target=x86_64-linux-gnu", "--sysroot=" + os.path.abspath(a.sysroot), "-fuse-ld=lld", "-lm", "-ldl"]
    run([cc] + objs + ["-o", exe] + libs + win + ([] if a.debug else ["-s"]))

    if android:
        shutil.copy2(os.path.join(sdl, "lib", "libSDL3.so"), out)
        apk = make_apk(out, a)
        print(f"\nbuilt {exe} (+ libSDL3.so)" + (f"\napk   {apk}" if apk else "; no APK (see above)"))
        return
    if sdl:
        shutil.copy2(os.path.join(sdl, "bin", "SDL3.dll"), out)
    ini = os.path.join(out, "rugrats.ini")
    if not os.path.exists(ini):
        with open(ini, "w") as f:
            f.write(f"[game]\ndisc={disc}\n\n[video]\n; 1 = 16:9 widescreen, 0 = original 4:3\nwidescreen=1\nscale=3\n"
                    + FPS_INI)
    elif before and before is not region:   # the same folder, now the game of another disc
        text = open(ini, encoding="utf-8", errors="surrogateescape").read()
        with open(ini, "w", encoding="utf-8", errors="surrogateescape") as f:
            f.write(re.sub(r"(?m)^disc[ \t]*=.*$", lambda m: "disc=" + disc, text, count=1))
    print(f"\nbuilt {exe}\nconfig {ini}")


if __name__ == "__main__":
    main()
