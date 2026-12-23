# Rugrats: Search for Reptar — native PC port (static recompilation)

<a href="https://recomplauncher.com/game/rugrats-search-for-reptar-recomp"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

An unofficial native Windows version of the 1998 PlayStation game *Rugrats: Search for Reptar*. It is not a
traditional emulator: a build tool statically recompiles the game's code from **your own disc image** into C ahead
of time, which is compiled into a native x86 Windows program. A runtime recreates the PS1 hardware the game talks to
(graphics, sound, CD, video), the same approach as other recompilation projects such as N64Recomp.

## How to play

1. **You need:** your own disc image of *Rugrats: Search for Reptar* as `.bin` + `.cue`, from any of its
   [seven discs](#which-discs-work) (the game is in the language of your disc), and Windows 10 or 11. A `.chd` made from that `.bin` works too (it is unpacked into the install folder, about 600 MB).
   PBP/ISO files don't work.
2. Download `RugratsRecomp-…-Windows-x64.zip` from the [releases](../../releases), extract the whole zip into a folder,
   and double-click **`RugratsLauncher.exe`**. The launcher, *Babygames: Rugrats Recomps*, opens.
3. Pick your `.bin`, `.cue` or `.chd` (it can stay where it is), press **Install**, then **Play**. F1 in game opens the options.

Or install it from [RecompLauncher](#recomplauncher), which does all of this for you.

What it adds:

- **Display:** 16:9 and 21:9 widescreen, or the shape of your window (the 3D world is really wider, not
  stretched; HUD and menus can stay 4:3 with *Stretch 2D* Off), high frame rates (60–240 fps at correct game speed,
  smooth character animation in between).
- **Video:** internal resolution up to 4K, a GPU (Direct3D 11) renderer, anti-aliasing (downsampling, FXAA, MSAA),
  anisotropic filtering, sub-pixel 3D (no PS1 wobble), perspective-correct textures, no dithering / full colour, and
  fixes for the original's draw-order glitches.
- **Play:** quick save/load (F5/F7, 4 slots), native DualSense / DualShock 4 / Xbox pad support, a right-stick
  camera, optional gameplay tweaks (Enhancements page), and an options menu in game (F1).
- **Audio:** Music / Sound effects / Dialogue volumes, adjustable chatter frequency, and voice lines that are on the
  disc but never played by the original, put back where they belong (*Restored Lines*: random chatter, the deli
  clerks in the pie gallery, Phil's line on the circus trike target; *Golf Reactions*: score lines after each hole).
- **Mods:** RAM-patch mods, disc file replacements and texture packs, with a Mods tab in the launcher and a Mods page in F1
  (see [recomp/MODDING.md](recomp/MODDING.md)).
- **HD textures:** the launcher's Mods tab makes a 4x texture pack from your own disc: quick (no AI, nothing to
  download, under a minute) or with an AI upscaling model you pick (PyTorch is downloaded once).

## This repository contains no game data

No game code, graphics, sound, video or disc files are included or ever will be. You need your own copy of the game.
Everything the build produces from your disc (the extracted files, the generated C code and `Rugrats.exe`) stays on
your computer.

## What you need

- Windows 10 or 11 (x64)
- [Python 3](https://www.python.org/) and clang for Windows, e.g. [llvm-mingw](https://github.com/mstorsjo/llvm-mingw)
  (on `PATH`, or pass `--cc <path>`). **The release zip brings both** (folders `python/` and `toolchain/`, licences in
  `licenses/`), so with it there is nothing to install: unzip, double-click `RugratsLauncher.exe`.
- A disc image of **Rugrats: Search for Reptar**, dumped from your own disc as `.bin` + `.cue`. The build checks its
  SHA1; modified images are refused.

### Which discs work

| Disc | Language | SHA1 of the `.bin` |
|---|---|---|
| USA, SLUS-00650 | English | `b547ef42310a5b04ccfd62d12aa9c41af1c5d6f5` |
| Europe, SLES-01538 | English | `a08a5ebfd5151908059ae1acff40466288adaee1` |
| France, SLES-01669 (*Les Razmoket*) | French | `4bb8ac29abdf773ae3c10ac0590b5fe56d05bd49` |
| Germany, SLES-01670 | German | `aa96777096e5bdbf6c391017044d8a14f81586f1` |
| Italy, SLES-01671 | Italian | `94566a70f4c0302e9e14eb05d4626bf90b7bb183` |
| Netherlands, SLES-01672 | Dutch | `3f8e6d3bd7f41c284173004882526a34c6dd53a7` |
| Spain, SLES-02049 | Spanish | `9568d6474e51f5a7d5fc4aaa39c48b93a1a51bbb` |

One install holds the game of one disc. To change the language, install again with the other disc, or into another
folder. Quick saves only load in the game of the disc they were made with. The Linux and Android installers know
only the USA disc for now.

## Install and play (launcher)

The launcher is called **Babygames: Rugrats Recomps**. The games are listed on the left: *Search for Reptar* is this one,
*Studio Tour* is only a "Coming soon!" page for now. A game's page has three tabs: **Play**, **Settings** and **Mods**.

From the release zip: extract the whole zip into a folder, then double-click **`RugratsLauncher.exe`**
(`Launcher.bat` does the same). Windows may warn that the app is from an unknown publisher (it is not code-signed):
choose *More info* > *Run anyway*. If an antivirus blocks or removes `RugratsLauncher.exe`, that is a false positive
on a small unsigned program (its whole source is `recomp/tools/launcher_stub.c`; it only starts
`python\pythonw.exe recomp\launcher.py`): double-click `Launcher.bat` instead. From a source checkout: double-click `Launcher.bat`, or run:

```
python -I recomp/launcher.py
```

The first time, the **Play** tab asks for your disc image (`.bin`, `.cue` or `.chd`). **Install** checks its SHA1, builds
the game from it and puts `Rugrats.exe` + `rugrats.ini` in an install folder of your choice. After that:

- **Play** starts the game; the launcher comes back when you quit it. To update or change the disc, open **Reinstall or
  update** on the same tab: your settings and saves are kept.
- **Settings** has the options of the in-game menu (F1) without starting the game. Point at one to read what it does and
  its default. Changes count once you press **Save**; the launcher asks if you press Play or close it with unsaved ones.
- **Mods** adds mods, switches them on or off, sets their order and makes HD textures.

**Create shortcut...** asks where to put a shortcut that starts the game directly (no launcher).
**Add to Steam** adds the game to your Steam library as a non-Steam game; if Steam is running, the launcher closes it,
adds the game and starts it again (Steam would undo the change otherwise). **Uninstall...** removes the game
and asks whether to keep your settings and saves; your disc image is never touched. Paths with characters outside
your Windows language's character set don't work for the install folder (for the disc image, tick "Copy the disc
image into the install folder").

Without the window: `python -I recomp/launcher.py --install <disc> [--dir DIR] [--cc clang]`, `--shortcut [--shortcut-at X.lnk]`,
`--steam` (Steam closed), `--uninstall [--purge]`.

## RecompLauncher

The game is also in [RecompLauncher](https://recomplauncher.com/game/rugrats-search-for-reptar-recomp). There you pick
your disc image (`.bin` or `.cue`) once: the launcher checks it, builds the game from it with the same release zip
(`RecompLauncher.cmd --prepare`, no window), and Play starts the game directly. The settings are on the game's page
there, and saves are backed up. Everything lives in the game's own folder (`recompdata\game`: `Rugrats.exe`,
`rugrats.ini`, `saves\`, `mods\`, a copy of your disc so a new release can be built again without asking for it).
`recomplauncher.json` in the release zip tells the launcher all this.
Started from RecompLauncher's Big Picture (controller) mode, the game opens fullscreen; your Fullscreen setting is
left as it is. If it can't find or open your disc, the launcher says so instead of reporting a crash.

Started from RecompLauncher, the game also reports to [Recomp Achievements](https://recomplauncher.com/achievements),
RecompLauncher's own achievements (separate from RetroAchievements, which keeps working however you start the game:
log in from the game, F1 > Game/Input > RetroAchievements login...).
Quick loads, the Debug page tools and mods with RAM codes make that session's unlocks count as Casual there.

The game keeps the logs of its last three runs next to `Rugrats.exe`: `rugrats.log` (newest), `rugrats.1.log`,
`rugrats.2.log`.

## Build by hand

```
python -I recomp/build.py "path/to/Rugrats - Search for Reptar.bin"
```

This writes `build/Rugrats.exe` and `build/rugrats.ini` (the disc path is stored there; the disc is only read,
never changed). Run `build/Rugrats.exe`. Press **F1** for options, **F5/F7** for quick save/load, **F8** to change
the frame rate, **F9** for widescreen, **F11** for fullscreen.

## TempleOS Edition (experimental)

A novelty: the game also runs inside [TempleOS](https://templeos.org), in 16 colours, with sound and saves. It is a
separate download, `RugratsRecomp-TempleOS-Edition.zip`; the normal one does not have it. Unpack it, install the game as
usual, get VMware Workstation Pro (free), then press **Play in TempleOS** in the launcher. It is built on your PC from your
own disc image like everything else. Details and limits: `recomp/templeos/README.md`.

To make that download: `python -I recomp/tools/make_bundle.py --templeos`.

## Android

`RugratsInstaller.apk` (arm64, Vulkan, Android 7+; the app is called **Babygames** on your phone) builds the game on the phone itself; no PC needed. On first start
it asks for your disc image (`.bin`, same SHA1 check as above), copies it into the app's folder, translates it to C
and compiles it with the compiler the app carries (about 30 seconds on a Pixel 7 Pro), then starts the game. Later
starts go straight to the game. Your saves and settings survive updates. Uninstalling asks whether to keep the app's
data (Android 10+: tick it to keep saves, settings and the disc copy). Long-press the app icon > **Saves** to export
your memory card, quick saves and settings to one `.zip` or import them back (also a `.mcd` memory card from the PC
version or an emulator); the disc screen offers **Import saves** too. The APK contains no game data or game code. To make it from source:
`python -I recomp/tools/make_installer.py` (details in [recomp/README.md](recomp/README.md#android)).

Full details (controls, every option, how the recompiler and runtime work, debugging switches):
[recomp/README.md](recomp/README.md).

## Linux

`recomp/tools/make_linux.py` makes `RugratsRecomp-Linux-x64.AppImage` (55 MB: allow it to run, then start it) and the same
thing as `RugratsRecomp-Linux-x64.tar.xz` (44 MB: unpack it, start `RugratsRecomp`). No game data in either. Pick your disc image (`.bin`, `.cue` or `.chd`), and it builds the game on your PC and becomes the Play
button. In your app menu it is *Babygames: Rugrats Recomps*. Nothing else has to be installed. x86_64 only. Tested in a Debian 13 virtual machine so far, not on a real
graphics card.

For development: `python -I recomp/build.py <disc.bin> --target linux --out build_linux` cross-compiles a Linux (x86_64)
build on Windows after `python -I recomp/tools/linux_sysroot.py --fetch`. It needs SDL3 (3.4 for the GPU
renderer, else the CPU one) and Vulkan on the Linux machine. See recomp/README.md.

## Licence

The code and documentation in this repository are under the [MIT licence](LICENSE). That covers only our own work:
the game itself (code, data, characters, trademarks) belongs to its owners and is not part of this project.
Third-party code in `recomp/vendor/` keeps its own licence: [rcheevos](https://github.com/RetroAchievements/rcheevos)
(MIT, Copyright (c) 2018 RetroAchievements.org, [licence](recomp/vendor/rcheevos/LICENSE.txt)),
[Recomp Achievements](https://github.com/elripalda/RecompAchievements) (Recomp Achievements License 1.0, Copyright (c)
2026 Ripalda, [licence](recomp/vendor/rl_achievements/LICENSE.txt)), [cJSON](https://github.com/DaveGamble/cJSON)
(MIT, Copyright (c) 2009-2017 Dave Gamble and cJSON contributors, [licence](recomp/vendor/cjson/LICENSE.txt)) and
[libchdr](https://github.com/rtissera/libchdr) (BSD 3-clause, Copyright Romain Tisserand,
[licence](recomp/vendor/libchdr/LICENSE.txt); with the LZMA SDK (public domain), miniz (MIT), Zstandard (BSD) and
dr_flac (public domain / MIT-0), each licence in its files).

## Credits

- PS1 hardware behaviour was written from the [psx-spx](https://psx-spx.consoledev.net/) documentation (Martin
  "nocash" Korth and contributors).
- [PCSX-Redux](https://github.com/grumpycoders/pcsx-redux) was used as a reference to compare behaviour while
  debugging; none of its code is included.
- TempleOS Edition: [TempleOS](https://templeos.org) is the work of Terry A. Davis, who put it in the public domain. Its
  own source and documentation, read through the
  [cia-foundation archive](https://github.com/cia-foundation/TempleOS/tree/archive), showed how to load and run the game
  there, and `tos_play.py` carries part of its 8x8 font.
- Jack Whitham's 2015 [port of Frotz to TempleOS](https://github.com/jwhitham/frotz) and his article
  [Porting third-party programs to TempleOS](https://www.jwhitham.org/2015/07/porting-third-party-programs-to-templeos.html)
  showed that a compiled C program can be started there by a small HolyC loader, the approach used here. None of his code
  is included.
- Pull requests: [The128ReBits](https://github.com/The128ReBits) (every disc in its own language, HD texture packs,
  ambient occlusion, steadier pacing) and [Xarishark](https://github.com/Xarishark) (Discord status in RecompLauncher).
- Bug reports, ideas and feedback on GitHub: [flamespeedy](https://github.com/flamespeedy),
  [IdentFan101](https://github.com/IdentFan101), [Illiynion](https://github.com/Illiynion) and [Masonarial1](https://github.com/Masonarial1).
- RetroAchievements support is Powered by RetroAchievements ([retroachievements.org](https://retroachievements.org/)):
  their [rcheevos](https://github.com/RetroAchievements/rcheevos) library (MIT), included unmodified in `recomp/vendor/`.
- [Recomp Achievements](https://github.com/elripalda/RecompAchievements) (Ripalda): RecompLauncher's achievements and
  the RetroAchievements sign-in use their library, included unmodified in `recomp/vendor/`.

## Disclaimer

Rugrats, Reptar and related titles and characters are trademarks of their respective owners (Nickelodeon).
*Rugrats: Search for Reptar* was developed by n-Space and published by THQ. This project is not affiliated with, endorsed by or connected to any of
them. It contains only original code (plus the open-source library listed under Licence); you must own the game to use it.
