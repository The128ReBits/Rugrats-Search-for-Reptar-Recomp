# Publishing rules (read before every commit, push or release)

The public repository must contain **only our own source code and docs**. One game file is enough for a DMCA
takedown, and git keeps deleted files in history, so a mistake can't simply be deleted afterwards (the history
would have to be rewritten and the repo may already be copied). These rules are permanent.

## Never commit, push, upload or attach to a release

- the disc image (`.bin`, `.cue`, any other image format) or any file from it
- `build/` — all of it: `extract/` (the game's EXE and file list), `gen/` (the game's code translated to C),
  `obj/`, `Rugrats.exe`, `rugrats.ini`, `retroachievements.json` (a RetroAchievements login token), saves, logs,
  screenshots, audio clips
- **any built `Rugrats.exe`**, including the test build, and any Android `libmain.so` / `.apk` / `.aab`: they contain the game's code. Releases ship source and the
  setup bundle (see "Before a release"), which builds the game on the user's PC from the user's own disc.
- **anything the TempleOS build makes** (`<game folder>/templeos/`): `rugrats.iso` holds the game's whole program and the
  whole disc, `saves*.vmdk` a memory card; also the private `templeos/` folder in the repo root (first version, test
  images). Only `recomp/templeos/` (source) is public
- save states (`.state`) and memory cards (`.mcd`): they hold the game's RAM (code and data)
- screenshots, VRAM dumps, recordings, audio/video clips of the game
- `backup/`, `bench/`, `saves_kept/`, `Rugrats - Test Build/`, `HANDOFF.md` (private dev notes with local paths)
- `recomp/thirdparty/` (SDL3 dev package unpacked for local builds: not ours) and `build_sdl/`, `build_sdlposix/`, `build_nod3d/`, `build_sdlgpu/`, `build_android/`, `build_linux/` (like `build/`), `build_installer/` (the installer APK; it holds no game code, but APKs are
  release downloads, never repo files); `recomp/thirdparty/` also holds the Android NDK, SDK, JDK and SDL3 source / Android build (not ours) and the APK signing key (`android-keystore/`: private, never share), and the Termux clang / lld packages for the installer (`dl-termux/`,
  `termux-clang/`, `termux-sysroot/`: not ours)
- anything with personal info (names, e-mail, local paths)
- code copied from other projects without checking its licence (PCSX-Redux is GPL: use as a reference only).
  Third-party code goes only in `recomp/vendor/` (see "What may be public")

## What may be public

`README.md`, `PUBLISHING.md`, `LICENSE`, `Launcher.bat` (starts `recomp/launcher.py`), `recomplauncher.json`
(RecompLauncher setup file, written by `recomp/tools/recomplauncher_json.py`: paths and settings only),
`RecompLauncher.cmd` (what that file runs: starts `recomp/launcher.py` with the bundled Python), `.gitignore`,
`.gitattributes`, and `recomp/` source files (`.c .h .py
.lua .md .txt .hlsl .java .html .HC .S .ld`; the last three are `recomp/templeos/`; shader source we wrote, never compiled shaders: `.spv` files are build output; `.java` is the
Android installer app in `recomp/android/`; `.html` is the pose editor `recomp/tools/posekit.html`, which loads three.js
from a CDN and never holds game data: character exports from `posekit.py` and saved `.pose.json` projects stay local), plus `recomp/mods/<id>/mod.ini` (example mods we wrote: names, addresses and values only;
never a file from the game, never a mod someone else made without their licence). Example mods may also carry
`.txt` files we wrote ourselves (e.g. `custom_hint/hint01.txt`); never a file extracted from the disc, an edited
copy of one, or a `.bps` patch (patches carry the changed game bytes; they belong to mod authors, not this repo). Hardware constants from the psx-spx docs are fine; tables copied out of the game are not.

`recomp/templeos/icon.txt` is the one picture in the repo: the TempleOS version's icon (one hex digit per pixel), made from
a picture the owner of this repo chose and decided to publish (2026-12-22). It passes `release_check.py` only because it is
text, so nobody checked it for that reason: no other picture may be added this way.
`recomp/templeos/tos_play.py` carries the 94 characters of TempleOS's 8x8 font (public domain) to read its screen.
TempleOS itself is never shipped: the launcher downloads it from templeos.org and checks its SHA256.

**Third-party code: `recomp/vendor/<name>/` only**, and only when all of this holds: a permissive licence that allows
redistribution in a public repo (MIT, BSD, zlib, ...; **never GPL/LGPL**, this repo is MIT); the files are copied
**unmodified** from upstream: a tagged release, or a pinned commit when another vendored library needs it (say why in
`recomp/vendor/README.md`); its licence text is kept next to it (`LICENSE.txt`, verbatim, with the
copyright line); it is listed in `recomp/vendor/README.md` (name, licence, copyright, upstream URL, tag, commit) and in
the README "Licence" section and `LICENSE`'s exception sentence; only source we build is kept (`.c .h` + the licence).
Now: `rcheevos` (MIT, Copyright (c) 2018 RetroAchievements.org; a pinned commit), `rl_achievements` (Recomp Achievements
License 1.0, Copyright (c) 2026 Ripalda: free for any game and usable under an open-source game's own licence; it is not
MIT and gives no permission for launchers or front-ends, so the RecompLauncher-facing code stays in the game, never in
`launcher.py`), `cjson` (MIT, Copyright (c) 2009-2017 Dave Gamble and cJSON contributors), `libchdr` (BSD 3-clause,
Copyright Romain Tisserand, tag v0.3.0; with the LZMA SDK (public domain, `deps/lzma-25.01/LICENSE.txt`), miniz (MIT),
Zstandard (dual BSD / GPLv2: we use it under BSD) and dr_flac (public domain / MIT-0), their licences in their own
files). Vendored files go through the same checks as ours; `release_check.py` lets three single-file libraries of
libchdr be bigger than 256 KB and carry their own decoding tables (`VENDOR_BIG`).

## Safety nets (all three must stay in place)

1. `.gitignore` is an **allow-list**: everything is ignored except the files above.
2. `recomp/tools/release_check.py` refuses: files outside the allow-list, non-source file types, binary data,
   generated game code (`build/gen` style), large numeric tables, encoded blobs, files over 256 KB, local paths and
   the personal strings in `release_private_patterns.txt` (repo root, local only, never committed). It also refuses
   any e-mail address that would become public: commit author / committer and tag tagger must be a GitHub noreply
   address (`<id>+<user>@users.noreply.github.com`, set per repo with `git config --local user.email ...`; GitHub:
   Settings > Emails), and commit / tag messages may contain no other address (noreply trailers are fine).
3. Git hooks run it: `.git/hooks/pre-commit` (staged files + the identity git is about to commit with) and
   `.git/hooks/pre-push` (every commit and annotated tag being pushed, files, addresses and message, not only the
   last). After a fresh clone, set the noreply `user.email` for the clone too. Hooks live in `.git/` and are not part of the repo: after a fresh clone, put them back:
   ```
   printf '#!/bin/sh\nexec python -I "$(git rev-parse --show-toplevel)/recomp/tools/release_check.py"\n' > .git/hooks/pre-commit
   printf '#!/bin/sh\nexec python -I "$(git rev-parse --show-toplevel)/recomp/tools/release_check.py" --push\n' > .git/hooks/pre-push
   ```
   Never use `git commit --no-verify` or `git push --no-verify`. Never `git add -f`.

Manual check of everything committed: `python -I recomp/tools/release_check.py --tree HEAD` (files, addresses and
message of that commit).

## Before a release

- Run the manual check; `git status` must show nothing unexpected.
- Built files carry local paths too (`__FILE__`, debug info). `make_installer.py` scans every file it packs with
  `release_check.package_personal()` and refuses the APK when one is found; never publish an APK that skipped it.
- Release assets: source only, plus the **setup bundle** `dist/RugratsRecomp-Windows-x64.zip` made by
  `python -I recomp/tools/make_bundle.py` and by nothing else. It holds `RugratsLauncher.exe` (our own start stub,
  compiled by the script from `recomp/tools/launcher_stub.c`, icon drawn in code: the only exe of ours that may ship),
  our source (the same files git publishes, each
  passed through the release check), an unchanged copy of Python and of the llvm-mingw compiler with their licence
  texts, and no game data: the user's own disc is still needed. Never build the bundle by hand, never add files to
  it, and never commit `dist/`. Never attach `Rugrats.exe`, game files, saves or screenshots of the game.
- The **TempleOS Edition** `dist/RugratsRecomp-TempleOS-Edition.zip` is made by the same script with `--templeos` and by
  nothing else; the same rules apply. The normal bundle must not hold `recomp/templeos/` (the script checks), and this
  zip's name must not say `Windows-x64` (RecompLauncher would pick it).
- The Linux downloads `dist/RugratsRecomp-Linux-x64.tar.xz` and `.AppImage` are made by
  `python -I recomp/tools/make_linux.py` and by nothing else (the AppImage is packed from the checked .tar.xz); never publish one it refused, never add files to it. It reads the finished package back and refuses pieces of the
  game's EXE, generated game code, game file types, personal strings and missing licence texts. A built Linux game
  (`rugrats`, `_build/`, `build_linux/`, `build_zigtest/`) holds the game's code: never publish it.
- Screenshots or videos for the README/release page: decide case by case (a few gameplay screenshots are common
  for fan projects, but keep them out of the repo itself; link or attach them on the release page only if wanted).
- If something slipped into a commit: do NOT push. If it was already pushed: make the repo private at once, then
  rewrite history (`git filter-repo`) and force-push, and treat the file as leaked.
