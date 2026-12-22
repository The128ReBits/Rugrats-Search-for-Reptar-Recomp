"""Write recomplauncher.json (repo root) for RecompLauncher (https://recomplauncher.com), from the launcher's own
settings table, so the settings shown there always match the game's.

usage: python -I recomp/tools/recomplauncher_json.py           write it
       python -I recomp/tools/recomplauncher_json.py --check   exit 1 if the file in the repo is out of date

How it plays from RecompLauncher (the guide: https://recomplauncher.com/sdk-files/recomplauncher-agent.md):
  setup step  RecompLauncher.cmd --prepare --game=<disc> --dir={data}/game  (launcher.py prepare(): SHA1 check, build,
              copies the disc to {data}/game/disc so it can rebuild after an update without asking again)
  Play        RecompLauncher.cmd --play --dir={data}/game  (launcher.py play(): starts the built Rugrats.exe)
  RecompLauncher.cmd only runs the bundled python/python.exe (console build, so the output reaches the launcher):
  RugratsLauncher.exe stays byte for byte the exe already checked on VirusTotal.
Everything the game writes (rugrats.ini, saves/, mods/, rugrats.log) is next to the built Rugrats.exe, so in
{data}/game: nothing under the release's own files, nothing outside the game's folder.
make_bundle.py runs --check, and the file goes into the release zip next to RugratsLauncher.exe.

The Linux download carries its own version, linux_text(), which make_linux.py puts in the package (a release file's
recomplauncher.json counts for that download only). Its programs are RugratsRecomp --prepare / --play, which behave alike.
"""
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
OUT = os.path.join(ROOT, "recomplauncher.json")
sys.path.insert(0, os.path.dirname(HERE))
import launcher  # noqa: E402
import regions  # noqa: E402  (launcher.py put tools on the path)

GAME = "{data}/game"
# rows that make no sense on the launcher's page (quick-save slot is picked in game with F6)
SKIP = {("game", "slot")}
# rows for testers and texture-pack makers: behind "Show Advanced Options"
ADVANCED = {("video", "overclock"), ("video", "realtime_step"), ("textures", "dump"), ("video", "overlap"),
            ("video", "renderer"), ("video", "fps_counter")}
# rows that only apply when another one has a value (greyed out otherwise)
WHEN = {("video", "scale"): {"video/fullscreen": "0"},
        ("video", "stretch2d"): {"video/widescreen": "1"},
        ("audio", "voice_hub"): {"audio/voice_restore": "1"},
        ("input", "fp_limbs"): {"input/first_person": "1"},
        ("input", "rstick_invert"): {"input/rstick_camera": "1"}}


def label_of(names, v, i):
    if names is None:
        return str(v)
    if callable(names):
        return " ".join(names(v).split())
    return names[i]


def settings():
    rows = []
    for tab, label, sec, key, default, values, names, hint in launcher.SETTINGS:
        if (sec, key) in SKIP:
            continue
        k = f"{sec}/{key}"
        row = {"id": f"{sec}_{key}", "label": label, "help": hint, "group": tab}
        if values == launcher.VOL:   # volumes: a slider (steps of 5; F1 shows such a value as it is and snaps to 10s)
            row["slider"] = {"key": k, "min": 0, "max": 100, "step": 5, "format": "%d"}
        else:
            row["choices"] = [{"label": label_of(names, v, i), "set": {k: str(v)}} for i, v in enumerate(values)]
        row["defaults"] = {k: str(default)}
        if (sec, key) in WHEN:
            row["when"] = WHEN[(sec, key)]
        if (sec, key) in ADVANCED:
            row["advanced"] = True
        rows.append(row)
    return rows


def manifest():
    return {
        "$schema": "https://recomplauncher.com/schema/recomplauncher.json",
        "format": 1,
        "name": "Rugrats: Search for Reptar",
        "handles_discord_presence": True,
        # no "repo": optional, and the owner's handle stays out of published files (release_private_patterns.txt)
        "inputs": [{
            "id": "game",
            "role": "game",
            "label": "Your disc image of Rugrats: Search for Reptar, any region: the .bin (or its .cue), or a .chd.",
            "help": "The game is in the language of the disc. Redump, single-track .bin, or a CHD made from it; PBP and ISO don't work.",
            "formats": [{"type": "file", "extensions": ["bin", "cue", "chd"]}],
            "check": {"ids": [r.serial for r in regions.REGIONS]},
            # the Redump images (the USA one is http://redump.org/disc/6228/), as in regions.txt
            "dumps": [{"name": r.name, "size": r.size, "crc32": r.crc32} for r in regions.REGIONS],
        }],
        "prepare": {
            "program": ["RecompLauncher.cmd"],
            "args": ["--prepare", "--game={input:game}", "--dir=" + GAME],
            "label": "Building the game from your disc (a few minutes)",
            "done": [GAME + "/Rugrats.exe", GAME + "/disc/rugrats.bin", GAME + "/" + launcher.RL_MARK],
            "keeps_copy": True,
        },
        "start": {"program": ["RecompLauncher.cmd"], "args": ["--play", "--dir=" + GAME]},
        "config": [{"id": "main", "format": "ini", "file": [{"path": GAME + "/rugrats.ini"}]}],
        "settings": settings(),
        "saves": [GAME + "/saves"],
        "folders": {"game": [{"path": GAME}], "mods": [{"path": GAME + "/mods"}], "logs": [{"path": GAME}]},
        "actions": [{"id": "mods", "label": "Open Mods Folder", "open": "mods"}],
        # 2: launcher.py play(); 10 / 11: RT_EXIT_* in runtime/hw.h
        "exit_codes": {"2": "The game hasn't been built yet. Press Set Up Again on its page.",
                       "10": "The game doesn't know where your disc image is. Press Set Up Again on its page.",
                       "11": "The game couldn't use its copy of your disc image. Press Set Up Again on its page "
                             "and pick your .bin again."},
        "system": {"windows": {"version": "10", "graphics": {"d3d11": "10_0"}}},
        # the game signs in to RetroAchievements itself (casual), through the library's RetroAchievements part (ra.c)
        "retroachievements": True,
    }


def text(m=None):
    return json.dumps(m or manifest(), indent=2, ensure_ascii=False) + "\n"


def linux_text():
    m = manifest()
    # the first name is the AppImage's (the launcher unpacks it and starts its AppRun), the second the .tar.xz's program
    m["prepare"]["program"] = m["start"]["program"] = ["RugratsRecomp-Linux-x64.AppImage", "RugratsRecomp"]
    m["prepare"]["done"][0] = GAME + "/rugrats"
    m["system"] = {"linux": {"glibc": "2.31", "graphics": {"vulkan": "1.0"}}}
    m["settings"] = [s for s in m["settings"] if s["id"] != "discord_enabled"]   # Windows only so far
    return text(m).replace("GPU (D3D11)", "GPU (Vulkan)")


def main():
    t = text()
    if "--check" in sys.argv:
        try:
            with open(OUT, encoding="utf-8") as f:
                old = f.read()
        except OSError:
            old = ""
        if old != t:
            sys.exit("recomplauncher.json is out of date: run python -I recomp/tools/recomplauncher_json.py")
        print("recomplauncher.json ok")
        return
    with open(OUT, "w", encoding="utf-8", newline="\n") as f:
        f.write(t)
    print("wrote", OUT)


if __name__ == "__main__":
    main()
