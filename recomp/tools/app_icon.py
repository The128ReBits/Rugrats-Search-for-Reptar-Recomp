"""App pictures for the Android build, drawn in code by brand.py (no image file in the repo): the Babygames alphabet block
on the launcher's plum as the icon, and the logo + name for the top of the app's screen. Pure Python, no Pillow.

  python -I recomp/tools/app_icon.py <out dir>     writes the Android resources into <out dir>/res (build.py make_apk
                                                   and make_installer.py call write_res directly)

Resources: mipmap-<density>/ic_launcher.png (rounded square), ic_launcher_round.png (circle),
ic_launcher_foreground.png + ic_launcher_background.png (108 dp adaptive layers),
mipmap-anydpi-v26/ic_launcher(_round).xml (adaptive icon, Android 8+) and drawable-nodpi/babygames.png (header).
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import brand  # noqa: E402

DENSITIES = {"mdpi": 1.0, "hdpi": 1.5, "xhdpi": 2.0, "xxhdpi": 3.0, "xxxhdpi": 4.0}


def icon(size, back=(), part=1.0):
    """PNG bytes: the block, part of the picture's size, centred on back (art() parts for a 1 x 1 picture)"""
    b = size * part
    return brand.art(size, size, *brand.place(back, size), *brand.place(brand.block(b), 1, (size - b) / 2, (size - b) / 2))


def write_res(res_dir):
    """all icon resources under res_dir (an aapt2 compile --dir input)"""
    def write(folder, name, data):
        os.makedirs(os.path.join(res_dir, folder), exist_ok=True)
        with open(os.path.join(res_dir, folder, name), "wb") as f:
            f.write(data)

    for name, f in DENSITIES.items():
        d, legacy, big = "mipmap-" + name, round(48 * f), round(108 * f)
        write(d, "ic_launcher.png", icon(legacy, (("box", 0, 0, 1, 1, 0.21, brand.PLUM),), 0.76))
        write(d, "ic_launcher_round.png", icon(legacy, (("dot", 0.5, 0.5, 0.5, brand.PLUM),), 0.68))
        write(d, "ic_launcher_foreground.png", icon(big, (), 56 / 108))   # inside the 66 dp safe circle
        write(d, "ic_launcher_background.png", brand.art(big, big, ("box", -9, -9, big + 9, big + 9, 0, brand.PLUM)))
    write("drawable-nodpi", "babygames.png", brand.header(4))
    xml = ('<?xml version="1.0" encoding="utf-8"?>\n'
           '<adaptive-icon xmlns:android="http://schemas.android.com/apk/res/android">\n'
           '  <background android:drawable="@mipmap/ic_launcher_background"/>\n'
           '  <foreground android:drawable="@mipmap/ic_launcher_foreground"/>\n'
           '</adaptive-icon>\n')
    for n in ("ic_launcher.xml", "ic_launcher_round.xml"):
        write("mipmap-anydpi-v26", n, xml.encode())


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    write_res(os.path.join(sys.argv[1], "res"))
    print("resources in", os.path.join(sys.argv[1], "res"))
