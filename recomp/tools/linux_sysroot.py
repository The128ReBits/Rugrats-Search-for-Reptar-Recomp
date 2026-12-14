"""A Linux (x86_64, glibc) sysroot for cross-compiling the game on Windows: build.py --target linux.

usage: python -I linux_sysroot.py [--fetch]

Unpacks pinned Debian 13 "trixie" amd64 packages into recomp/thirdparty/linux-sysroot: glibc (libc6, libc6-dev),
kernel headers, libgcc (crt files, libgcc.a, libgcc_s) and SDL3 (libsdl3-0 + libsdl3-dev: headers and libSDL3.so
to link against). The .debs are downloaded into recomp/thirdparty/dl-linux only with --fetch, and each must match
its SHA256 below (taken from the trixie Packages index, whose own SHA256 matched the InRelease file). A file that
does not match is kept and reported, never deleted. Nothing here goes in the repo (thirdparty/ is ignored).

Debian removes superseded versions from deb.debian.org after a point release; the same files stay on
https://snapshot.debian.org (search the package name and version) - download them into dl-linux by hand.

The game links against SDL 3.2 (Debian's): it then runs with any SDL3 >= 3.2 the player's distro has.
Debian is merged-/usr, but glibc's linker scripts name /lib/x86_64-linux-gnu/...: the files they name are copied
to lib/ as well (Windows has no symlinks).
"""
import argparse
import os
import shutil
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
RECOMP = os.path.dirname(HERE)
TP = os.path.join(RECOMP, "thirdparty")
SYSROOT = os.path.join(TP, "linux-sysroot")
DL = os.path.join(TP, "dl-linux")
sys.path.insert(0, HERE)
from make_installer import sha256, deb_data  # noqa: E402

DEBIAN = "https://deb.debian.org/debian/"
DEBS = [
    ("pool/main/g/glibc/libc6_2.41-12+deb13u5_amd64.deb", "b59b0625cd1a791375d40dab23a4d5d3d0641e3d0a773501becdc3725b7f99cf"),
    ("pool/main/g/glibc/libc6-dev_2.41-12+deb13u5_amd64.deb", "858f4d477cc39324f3c6582cdebcf38928fb385bb17b40518c77a7dccd296428"),
    ("pool/main/l/linux/linux-libc-dev_6.12.117-1_all.deb", "8b4848725a2705e5b1612f2135c44300716690ba762368ab87df127e9a5ed416"),
    ("pool/main/g/gcc-14/libgcc-14-dev_14.2.0-19_amd64.deb", "ca6f2d36d96b19b3eb71405b0b80134d8c89380b02204a2512e5c58ceb090628"),
    ("pool/main/g/gcc-14/libgcc-s1_14.2.0-19_amd64.deb", "3c71917b490d1a17aed43196a2787a256ecf060526cdb20216a74bedc061b150"),
    ("pool/main/libs/libsdl3/libsdl3-0_3.2.10+ds-1_amd64.deb", "61a129998d64240b912b1cf0339e7033af1aa9fd4095a2430f2f7ce2fd3ab3e4"),
    ("pool/main/libs/libsdl3/libsdl3-dev_3.2.10+ds-1_amd64.deb", "3d56d1d11760173b067a2868a3ec7805e55beabc6d49f77d007bfbf2c8b1c6fb"),
]
MARK = os.path.join(SYSROOT, ".unpacked")


def sysroot(fetch=False):
    """the sysroot folder, unpacked from the pinned .debs when missing"""
    if os.path.exists(MARK):
        return SYSROOT
    os.makedirs(DL, exist_ok=True)
    for rel, want in DEBS:
        p = os.path.join(DL, os.path.basename(rel))
        if not os.path.exists(p):
            if not fetch:
                sys.exit(f"missing {p}: run recomp/tools/linux_sysroot.py --fetch to download the pinned Debian packages")
            import urllib.request
            print("download", DEBIAN + rel)
            urllib.request.urlretrieve(DEBIAN + rel, p + ".part")
            os.replace(p + ".part", p)
        if sha256(p) != want:
            sys.exit(f"{p}: SHA256 mismatch (want {want}); the file is kept, remove it yourself to download again")
    links = []
    for rel, _ in DEBS:
        with deb_data(os.path.join(DL, os.path.basename(rel))) as t:
            for m in t.getmembers():
                parts = [x for x in m.name.replace("\\", "/").split("/") if x not in ("", ".")]
                if not parts or ".." in parts or parts[0] not in ("usr", "lib", "lib64"):
                    continue
                out = os.path.join(SYSROOT, *parts)
                if m.issym() or m.islnk():   # resolved after every package is unpacked
                    tgt = m.linkname if m.islnk() or m.linkname.startswith("/") else "/".join(parts[:-1] + [m.linkname])
                    links.append((out, tgt.lstrip("/")))
                    continue
                if not m.isfile():
                    continue
                os.makedirs(os.path.dirname(out), exist_ok=True)
                with t.extractfile(m) as f, open(out, "wb") as o:
                    shutil.copyfileobj(f, o)
        print("unpacked", os.path.basename(rel))
    for _ in range(4):   # links to links
        left = []
        for out, tgt in links:
            src = os.path.join(SYSROOT, *os.path.normpath(tgt).replace("\\", "/").split("/"))
            if os.path.isfile(src):
                os.makedirs(os.path.dirname(out), exist_ok=True)
                shutil.copy(src, out)
            else:
                left.append((out, tgt))
        links = left
    # merged /usr: the paths glibc's linker scripts and the ELF interpreter use
    usrlib = os.path.join(SYSROOT, "usr", "lib", "x86_64-linux-gnu")
    for name in ("libc.so.6", "libc_nonshared.a", "libm.so.6", "libmvec.so.1", "ld-linux-x86-64.so.2"):
        if os.path.isfile(os.path.join(usrlib, name)):
            d = os.path.join(SYSROOT, "lib", "x86_64-linux-gnu")
            os.makedirs(d, exist_ok=True)
            shutil.copy(os.path.join(usrlib, name), d)
    ld = os.path.join(usrlib, "ld-linux-x86-64.so.2")
    if os.path.isfile(ld):
        os.makedirs(os.path.join(SYSROOT, "lib64"), exist_ok=True)
        shutil.copy(ld, os.path.join(SYSROOT, "lib64"))
    with open(MARK, "w") as f:
        f.write("\n".join(r for r, _ in DEBS) + "\n")
    return SYSROOT


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--fetch", action="store_true")
    print(sysroot(ap.parse_args().fetch))
