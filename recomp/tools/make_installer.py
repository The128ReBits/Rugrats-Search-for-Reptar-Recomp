"""Make the Android installer APK: an app that builds the game ON THE PHONE from the user's own disc image.
No game data and no game code goes in it (checked before signing), so this APK may be published.

usage: python -I recomp/tools/make_installer.py [--out DIR] [--debuggable] [--fetch] [--dxc PATH]

Result: <out>/RugratsInstaller.apk (default out: build_installer/ next to recomp/; never committed). Inside:
  classes.dex        recomp/android/Builder.java (picker + build steps) + Game.java + SDL's Java activity
  lib/arm64-v8a/     librecomp_exe.so  recomp/tools/recomp.c built with the NDK (disc -> C, checks the SHA1)
                     libclang_exe.so, liblld_exe.so + their small libraries: Termux's clang / lld for aarch64
  assets/llvm.zip    libLLVM.so + libclang-cpp.so (clang's big libraries), deflated: unpacked on the phone per build
                     libSDL3.so        SDL3 for Android, as in build.py --target android
  assets/src.zip     our runtime sources (the SDL host, not the Win32 one), gpu_sdl.hlsl compiled to SPIR-V
                     (gpu_sdl_spv.h, made here with dxc), the SDL3 headers, tools/tagsites.txt
  assets/sys.zip     C headers (Termux ndk-sysroot, no C++) + clang's own headers, crt objects, compiler-rt builtins

Executables in the APK are named lib*_exe.so: Android only installs lib*.so files into the app's native library
folder (the one place an app may run programs from), and extractNativeLibs=true puts them there. Termux names with
a version suffix (libz.so.1 ...) are renamed to lib*_N.so of the same length and patched in place (NEEDED/SONAME).
Every library is stored uncompressed and 16 KB aligned (Android 15+ page size check).

The Termux packages are pinned below (packages.termux.dev, SHA256 checked). --fetch downloads the missing .deb
files into recomp/thirdparty/dl-termux and unpacks them into thirdparty/termux-clang + termux-sysroot; without it
those folders must already exist. The NDK, SDK, JDK, SDL3 and the signing key come from recomp/thirdparty like
build.py --target android (same package name and key: the installer replaces a build.py APK and keeps its folder).
"""
import argparse
import hashlib
import io
import os
import shutil
import subprocess
import sys
import tarfile
import urllib.request
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
RECOMP = os.path.dirname(HERE)
ROOT = os.path.dirname(RECOMP)
TP = os.path.join(RECOMP, "thirdparty")
sys.path.insert(0, RECOMP)
sys.path.insert(0, HERE)
import release_check  # noqa: E402
import build  # noqa: E402  (newest, find_ndk, find_dxc, build_shaders, run, APK_PACKAGE, ANDROID_API, ANDROID_TARGET)

TERMUX = "https://packages.termux.dev/apt/termux-main/"
# (path in the repository, SHA256). sysroot = unpacked into termux-sysroot, the rest into termux-clang.
DEBS = [
    ("pool/main/c/clang/clang_21.1.8-3_aarch64.deb", "9fb565013b96ce10abd8f8f217aaebb48f72873f53acbf8886329bcea841a21c"),
    ("pool/main/libc/libcompiler-rt/libcompiler-rt_21.1.8-3_aarch64.deb", "89de02f642e34fa6494ad16105bd08510bd1dbdbe4fdb2b297aaa4f4e8e534b6"),
    ("pool/main/libc/libc++/libc++_30_aarch64.deb", "53d0b84a7ba7459024257cb94d5b136fe13ef858567f65a8064b35950799f2ca"),
    ("pool/main/l/lld/lld_21.1.8-3_aarch64.deb", "6299c8fdff59dcff972f6b444805bcdb211c2bd797a64d2ddb3875e699f30630"),
    ("pool/main/libl/libllvm/libllvm_21.1.8-3_aarch64.deb", "5056a73f2645fc9c0759e6f94a1bd6edcf36305acaef58dc685211ced9cc2a02"),
    ("pool/main/libf/libffi/libffi_3.8.3_aarch64.deb", "b02d4d1ce52c70c621f2c550d4b79b465b5ab4b89a0f29719657ccef946de73b"),
    ("pool/main/libx/libxml2/libxml2_2.15.4-1_aarch64.deb", "d315861bbcf716cfb088f53cddab9fb6a96430cc66769f79774cc69c2f53bcff"),
    ("pool/main/libi/libiconv/libiconv_1.19.1_aarch64.deb", "a1c6323eff4f660e16ae6f5832356444b3269c19a4f61146355a49e7c4be5ed1"),
    ("pool/main/z/zlib/zlib_1.4_aarch64.deb", "e3027565ae50bcd8ba5113c988b589754ae192c9cc3e6afbe3e4ed7c06b2598e"),
    ("pool/main/z/zstd/zstd_1.6.0_aarch64.deb", "c487af7d68664585cc5187330acc7a7a054614cb742fcbb1d8a62e214bb3368a"),
    ("pool/main/n/ndk-sysroot/ndk-sysroot_30_aarch64.deb", "73502f9b04fce210c430c83bf9ae2b8e332ba5c319f3eb94a61ba5cef090f787"),
]
CLANG_VER = "21"
# Termux library names with a version suffix -> same-length lib*.so names Android installs
RENAME = {b"libz.so.1": b"libz_1.so", b"libzstd.so.1": b"libzstd_1.so", b"libxml2.so.16": b"libxml2_16.so"}
LIBS = {"libclang_exe.so": "bin/clang-" + CLANG_VER, "liblld_exe.so": "bin/lld"}
# clang's two big libraries (~200 MB) go compressed into assets/llvm.zip instead (~60 MB); Builder unpacks them to
# files/llvm for a build (a program run from the native library folder may load libraries from the app's files)
BIG = ("libLLVM.so", "libclang-cpp.so")
for _n in ("libLLVM.so", "libclang-cpp.so", "libc++_shared.so", "libffi.so", "libiconv.so"):
    LIBS[_n] = "lib/" + _n
for _o, _n in RENAME.items():
    LIBS[_n.decode()] = "lib/" + _o.decode()
SKIP_RUNTIME = set(build.HOST_FILES["win32"])   # Win32 host + DualSense HID: not on Android

MANIFEST = f"""<?xml version="1.0" encoding="utf-8"?>
<manifest xmlns:android="http://schemas.android.com/apk/res/android" package="{build.APK_PACKAGE}"
    android:versionCode="2" android:versionName="1.1" android:installLocation="auto">
  <uses-feature android:name="android.hardware.vulkan.version" android:version="0x400003" android:required="true"/>
  <uses-feature android:name="android.hardware.touchscreen" android:required="false"/>
  <uses-feature android:name="android.hardware.gamepad" android:required="false"/>
  <uses-feature android:name="android.hardware.usb.host" android:required="false"/>
  <uses-feature android:name="android.hardware.bluetooth" android:required="false"/>
  <uses-permission android:name="android.permission.VIBRATE"/>
  <uses-permission android:name="android.permission.INTERNET"/>
  <!-- BuildService: keeps the on-phone build running while the user is in another app. Both are install-time
       permissions (nothing to ask the user); no POST_NOTIFICATIONS on purpose: no permission prompt -->
  <uses-permission android:name="android.permission.FOREGROUND_SERVICE"/>
  <uses-permission android:name="android.permission.FOREGROUND_SERVICE_SPECIAL_USE"/>
  <application android:label="Babygames" android:icon="@mipmap/ic_launcher" android:roundIcon="@mipmap/ic_launcher_round"
      android:extractNativeLibs="true" android:allowBackup="false" android:hasFragileUserData="true" @@DEBUG@@
      android:hardwareAccelerated="true" android:isGame="true" android:appCategory="game"
      android:theme="@android:style/Theme.NoTitleBar.Fullscreen" android:enableOnBackInvokedCallback="false">
    <activity android:name="recomp.rugrats.Builder" android:exported="true" android:screenOrientation="sensorLandscape"
        android:launchMode="singleTask">
      <intent-filter><action android:name="android.intent.action.MAIN"/>
        <category android:name="android.intent.category.LAUNCHER"/></intent-filter>
      <meta-data android:name="android.app.shortcuts" android:resource="@xml/shortcuts"/>
    </activity>
    <service android:name="recomp.rugrats.BuildService" android:exported="false" android:foregroundServiceType="specialUse">
      <property android:name="android.app.PROPERTY_SPECIAL_USE_FGS_SUBTYPE"
          android:value="Compiles the game from the user's own disc image on the device (about a minute)"/>
    </service>
    <activity android:name="recomp.rugrats.Game" android:label="Search for Reptar" android:exported="false"
        android:alwaysRetainTaskState="true" android:launchMode="singleInstance"
        android:screenOrientation="sensorLandscape" android:preferMinimalPostProcessing="true"
        android:configChanges="layoutDirection|locale|grammaticalGender|fontScale|fontWeightAdjustment|orientation|uiMode|screenLayout|screenSize|smallestScreenSize|keyboard|keyboardHidden|navigation">
      <intent-filter>
        <action android:name="android.hardware.usb.action.USB_DEVICE_ATTACHED"/>
      </intent-filter>
    </activity>
  </application>
</manifest>
"""


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for blk in iter(lambda: f.read(1 << 20), b""):
            h.update(blk)
    return h.hexdigest()


def deb_data(path):
    """the data.tar.* member of a .deb (an ar archive)"""
    b = open(path, "rb").read()
    if not b.startswith(b"!<arch>\n"):
        sys.exit(f"{path}: not a .deb")
    i = 8
    while i + 60 <= len(b):
        name, size = b[i:i + 16].decode().strip().rstrip("/"), int(b[i + 48:i + 58].decode().strip())
        if name.startswith("data.tar"):
            return tarfile.open(fileobj=io.BytesIO(b[i + 60:i + 60 + size]))
        i += 60 + size + (size & 1)
    sys.exit(f"{path}: no data.tar")


def termux(fetch):
    """thirdparty/termux-clang/usr and termux-sysroot/usr, unpacked from the pinned .debs when missing"""
    clang, sysroot = os.path.join(TP, "termux-clang", "usr"), os.path.join(TP, "termux-sysroot", "usr")
    if os.path.isfile(os.path.join(clang, "bin", "clang-" + CLANG_VER)) and os.path.isdir(os.path.join(sysroot, "include")):
        return clang, sysroot
    dl = os.path.join(TP, "dl-termux")
    os.makedirs(dl, exist_ok=True)
    for rel, want in DEBS:
        p = os.path.join(dl, os.path.basename(rel))
        if not os.path.exists(p):
            if not fetch:
                sys.exit(f"missing {p}: run with --fetch to download the pinned Termux packages ({TERMUX})")
            print("download", TERMUX + rel)
            urllib.request.urlretrieve(TERMUX + rel, p + ".part")
            os.replace(p + ".part", p)
        if sha256(p) != want:
            sys.exit(f"{p}: SHA256 mismatch (want {want}); the file is kept, remove it yourself to download again")
    later = []
    for rel, _ in DEBS:
        dst = sysroot if "ndk-sysroot" in rel else clang
        with deb_data(os.path.join(dl, os.path.basename(rel))) as t:
            for m in t.getmembers():
                n = m.name.replace("\\", "/")
                pfx = "./data/data/com.termux/files/usr/"
                if not n.startswith(pfx) or not (m.isfile() or m.issym() or m.islnk()):
                    continue
                out = os.path.join(dst, *n[len(pfx):].split("/"))
                if ".." in n[len(pfx):].split("/"):
                    continue
                try:
                    f = t.extractfile(m)   # links resolved: Windows gets a plain copy
                except KeyError:           # link into another package: copied once all are unpacked
                    tgt = m.linkname if m.islnk() else os.path.join(os.path.dirname(n), m.linkname)
                    later.append((out, dst, os.path.normpath(tgt).replace("\\", "/")))
                    continue
                if f is None:
                    continue
                os.makedirs(os.path.dirname(out), exist_ok=True)
                with open(out, "wb") as o:
                    shutil.copyfileobj(f, o)
        print("unpacked", os.path.basename(rel))
    for out, dst, tgt in later:
        if tgt.startswith("data/data/com.termux/files/usr/"):
            src = os.path.join(dst, *tgt[len("data/data/com.termux/files/usr/"):].split("/"))
            if os.path.isfile(src):
                os.makedirs(os.path.dirname(out), exist_ok=True)
                shutil.copy(src, out)
    return clang, sysroot


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--out", default=os.path.join(ROOT, "build_installer"))
    ap.add_argument("--debuggable", action="store_true", help="adb run-as / profiling; Android then warns at start")
    ap.add_argument("--fetch", action="store_true", help="download missing pinned Termux packages")
    ap.add_argument("--dxc", default="")
    a = ap.parse_args()
    exe = ".exe" if os.name == "nt" else ""
    sdk = os.path.join(TP, "android-sdk")
    jdk = build.newest(os.path.join(TP, "jdk"), "jdk-")
    bt = build.newest(os.path.join(sdk, "build-tools"))
    jar = os.path.join(sdk, "platforms", f"android-{build.ANDROID_TARGET}", "android.jar")
    sdl = os.path.join(TP, "sdl3-android", "arm64-v8a")
    sdl_java = os.path.join(build.newest(os.path.join(TP, "sdl3-src"), "SDL3-"), "android-project", "app", "src", "main", "java")
    for what, p in (("android.jar", jar), ("build-tools", bt), ("JDK", jdk), ("SDL3 for Android", sdl), ("SDL3 source Java", sdl_java)):
        if not p or not os.path.exists(p):
            sys.exit(f"no {what} ({p or 'not found'}): see build.py --target android")
    ks, kp = (os.path.join(TP, "android-keystore", n) for n in ("rugrats.keystore", "rugrats.keystore.pass"))
    if not os.path.exists(ks):
        sys.exit("no signing key yet: build.py --target android makes it once (the installer must use the same key)")
    java, javac = (os.path.join(jdk, "bin", n + exe) for n in ("java", "javac"))
    clang, sysroot = termux(a.fetch)

    out = os.path.abspath(a.out)
    work = os.path.join(out, "work")
    if os.path.isdir(work):
        shutil.rmtree(work)
    cls, dex, libs, assets = (os.path.join(work, d) for d in ("classes", "dex", "lib", "assets"))
    for d in (cls, dex, libs, assets):
        os.makedirs(d)

    # native: Termux clang/lld + libraries, SDL3, the recompiler
    for dst, src in LIBS.items():
        b = open(os.path.join(clang, src), "rb").read()
        for o, n in RENAME.items():
            b = b.replace(b"\0" + o + b"\0", b"\0" + n + b"\0")
        open(os.path.join(libs, dst), "wb").write(b)
    ndk = build.find_ndk("")
    host = {"nt": "windows-x86_64", "posix": "linux-x86_64" if sys.platform != "darwin" else "darwin-x86_64"}[os.name]
    ncc = os.path.join(ndk, "toolchains", "llvm", "prebuilt", host, "bin", "clang" + exe)
    # stripped: SDL's debug info holds this PC's folder names (its __FILE__ strings need -ffile-prefix-map when SDL is
    # built, see recomp/README.md "Android"); release_check.package_personal() refuses the APK if any are left
    build.run([os.path.join(os.path.dirname(ncc), "llvm-strip" + exe), "--strip-unneeded", "-o",
               os.path.join(libs, "libSDL3.so"), os.path.join(sdl, "lib", "libSDL3.so")])
    build.run([ncc, f"--target=aarch64-linux-android{build.ANDROID_API}", "-std=c11", "-O2", "-Wall", "-Wextra", "-fPIE", "-pie",
               "-s", "-Wl,-z,max-page-size=16384", "-o", os.path.join(libs, "librecomp_exe.so"), os.path.join(HERE, "recomp.c")])

    # assets: headers for the phone's clang, our sources
    with zipfile.ZipFile(os.path.join(assets, "llvm.zip"), "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for n in BIG:
            z.write(os.path.join(libs, n), n)
            os.remove(os.path.join(libs, n))
    with zipfile.ZipFile(os.path.join(assets, "sys.zip"), "w", zipfile.ZIP_DEFLATED) as z:
        for r, _, fs in os.walk(os.path.join(sysroot, "include")):
            rel = os.path.relpath(r, sysroot).replace(os.sep, "/")
            if rel == "include/c++" or rel.startswith("include/c++/"):
                continue
            for f in fs:
                z.write(os.path.join(r, f), "usr/" + rel + "/" + f)
        res = os.path.join(clang, "lib", "clang", CLANG_VER)
        for r, _, fs in os.walk(os.path.join(res, "include")):
            rel = os.path.relpath(r, res).replace(os.sep, "/")
            for f in fs:
                z.write(os.path.join(r, f), "res/" + rel + "/" + f)
        for n in ("crtbegin_so.o", "crtend_so.o"):
            z.write(os.path.join(sysroot, "lib", n), "lib/" + n)
        n = "libclang_rt.builtins-aarch64-android.a"
        z.write(os.path.join(res, "lib", "linux", n), "lib/" + n)
    build.build_shaders(build.find_dxc(a.dxc), os.path.join(work, "shaders"), "spv")
    with zipfile.ZipFile(os.path.join(assets, "src.zip"), "w", zipfile.ZIP_DEFLATED) as z:
        for n in sorted(os.listdir(build.RUNTIME)):
            if n.endswith((".c", ".h")) and n not in SKIP_RUNTIME:
                z.write(os.path.join(build.RUNTIME, n), "runtime/" + n)
        z.write(os.path.join(work, "shaders", "gpu_sdl_spv.h"), "shaders/gpu_sdl_spv.h")
        inc = os.path.join(sdl, "include")
        for r, _, fs in os.walk(inc):
            for f in fs:
                z.write(os.path.join(r, f), "sdlinc/" + os.path.relpath(os.path.join(r, f), inc).replace(os.sep, "/"))
        z.write(os.path.join(HERE, "tagsites.txt"), "tagsites.txt")
        # Third-party code compiled on the phone too (Builder): rcheevos (RetroAchievements, MIT), the Recomp Achievements
        # library and cJSON (vendor/README.md)
        for lib in ("rcheevos", "rl_achievements", "cjson"):
            rcv = os.path.join(RECOMP, "vendor", lib)
            for r, _, fs in os.walk(rcv):
                for f in fs:
                    if f.endswith((".c", ".h")) or f == "LICENSE.txt":
                        z.write(os.path.join(r, f), lib + "/" + os.path.relpath(os.path.join(r, f), rcv).replace(os.sep, "/"))
        names = z.namelist()
    bad = [n for n in names if "/gen/" in n or n.startswith("gen/") or "recomp_exe" in n or n.endswith((".bin", ".exe", ".so"))]
    if bad:
        sys.exit(f"refused: game-derived files in src.zip: {bad}")

    # Java: SDL's activity + ours
    srcs = [os.path.join(r, n) for d in (sdl_java, os.path.join(RECOMP, "android")) for r, _, fs in os.walk(d)
            for n in fs if n.endswith(".java")]
    lst = os.path.join(work, "sources.txt")
    with open(lst, "w", encoding="utf-8") as f:
        f.writelines('"%s"\n' % s.replace("\\", "/") for s in srcs)
    build.run([javac, "-source", "8", "-target", "8", "-bootclasspath", jar, "-Xlint:-options", "-nowarn", "-encoding", "UTF-8",
               "-d", cls, "@" + lst])
    cjar = os.path.join(work, "classes.jar")
    with zipfile.ZipFile(cjar, "w") as z:
        for r, _, fs in os.walk(cls):
            for f in fs:
                z.write(os.path.join(r, f), os.path.relpath(os.path.join(r, f), cls).replace(os.sep, "/"))
    build.run([java, "-cp", os.path.join(bt, "lib", "d8.jar"), "com.android.tools.r8.D8", "--release", "--min-api",
               str(build.ANDROID_API), "--lib", jar, "--output", dex, cjar])

    # manifest + icon -> APK, libraries stored, 16 KB aligned, signed
    man = os.path.join(work, "AndroidManifest.xml")
    with open(man, "w", encoding="utf-8") as f:
        f.write(MANIFEST.replace("@@DEBUG@@", 'android:debuggable="true"' if a.debuggable else ""))
    import app_icon
    resd = os.path.join(work, "res")
    app_icon.write_res(resd)
    # launcher shortcut (long-press the icon): "Saves" opens Builder's saves screen (export / import)
    os.makedirs(os.path.join(resd, "xml"))
    os.makedirs(os.path.join(resd, "values"))
    with open(os.path.join(resd, "values", "strings.xml"), "w", encoding="utf-8") as f:
        f.write('<?xml version="1.0" encoding="utf-8"?>\n<resources>\n  <string name="saves_short">Saves</string>\n'
                '  <string name="saves_long">Export or import saves</string>\n</resources>\n')
    with open(os.path.join(resd, "xml", "shortcuts.xml"), "w", encoding="utf-8") as f:
        f.write(f"""<?xml version="1.0" encoding="utf-8"?>
<shortcuts xmlns:android="http://schemas.android.com/apk/res/android">
  <shortcut android:shortcutId="saves" android:enabled="true" android:icon="@mipmap/ic_launcher"
      android:shortcutShortLabel="@string/saves_short" android:shortcutLongLabel="@string/saves_long">
    <intent android:action="recomp.rugrats.SAVES" android:targetPackage="{build.APK_PACKAGE}"
        android:targetClass="recomp.rugrats.Builder"/>
  </shortcut>
</shortcuts>
""")
    flat = os.path.join(work, "res.zip")
    build.run([os.path.join(bt, "aapt2" + exe), "compile", "--dir", resd, "-o", flat])
    base = os.path.join(work, "base.apk")
    build.run([os.path.join(bt, "aapt2" + exe), "link", "-o", base, "-I", jar, "--manifest", man, "-A", assets,
               "--min-sdk-version", str(build.ANDROID_API), "--target-sdk-version", str(build.ANDROID_TARGET), flat])
    raw = os.path.join(work, "unaligned.apk")
    with zipfile.ZipFile(base) as zi, zipfile.ZipFile(raw, "w") as zo:
        for i in zi.infolist():
            zo.writestr(i, zi.read(i))
        zo.write(os.path.join(dex, "classes.dex"), "classes.dex", zipfile.ZIP_DEFLATED)
        for n in sorted(os.listdir(libs)):
            zo.write(os.path.join(libs, n), "lib/arm64-v8a/" + n, zipfile.ZIP_STORED)
    with zipfile.ZipFile(raw) as z:
        bad = [n for n in z.namelist() if n.endswith("libmain.so") or "recomp_" in n.replace("librecomp_exe", "")]
    if bad:
        sys.exit(f"refused: game code in the APK: {bad}")
    bad = release_check.package_personal(raw)
    if bad:
        sys.exit("refused: personal strings / local paths in the APK:\n" + "\n".join(bad))
    print("package check ok (no personal strings or local paths)")
    aligned = os.path.join(work, "aligned.apk")
    build.run([os.path.join(bt, "zipalign" + exe), "-f", "-P", "16", "4", raw, aligned])
    apk = os.path.join(out, "RugratsInstaller.apk")
    build.run([java, "-jar", os.path.join(bt, "lib", "apksigner.jar"), "sign", "--ks", ks, "--ks-pass", "file:" + kp,
               "--min-sdk-version", str(build.ANDROID_API), "--out", apk, aligned])
    build.run([java, "-jar", os.path.join(bt, "lib", "apksigner.jar"), "verify", "--min-sdk-version", str(build.ANDROID_API), apk])
    print(f"wrote {apk} ({os.path.getsize(apk) // 1048576} MB){' (debuggable)' if a.debuggable else ''}")


if __name__ == "__main__":
    main()
