# Third-party code

Code in this folder is **not ours**. Each library keeps its own licence and copyright, kept verbatim next to it;
the project's MIT licence (`LICENSE` at the repo root) does not cover it. Rules for adding anything here are in
`PUBLISHING.md` ("Third-party code"): permissive licence only (never GPL/LGPL), files unmodified from upstream (a
tagged release, or a pinned commit when another library here needs it), licence text kept, listed below.

## rcheevos

| | |
|---|---|
| What | RetroAchievements' C library: achievement logic, server API, disc hashing. Used by `recomp/runtime/ra.c`, and by the Recomp Achievements library below for its rules |
| Licence | MIT, `rcheevos/LICENSE.txt` (upstream `LICENSE`, renamed only for the file-type allow-list) |
| Copyright | Copyright (c) 2018 RetroAchievements.org |
| Upstream | https://github.com/RetroAchievements/rcheevos |
| Version | commit `eea6461f172d37d36b0d56568f13a505e0a9fd86` (master, 2026-11-05; 29 commits after tag `v12.5.0`). Not a tagged release: the Recomp Achievements library is built against this commit (it uses the new memory-read call, `rc_read_memory_func_t`, from 2026-09-20) and one game can't link two copies of rcheevos. Move to the first tagged release that contains it |
| Changes | none (git stores line endings as LF, per .gitattributes). Kept: `include/` and `src/` (`.c` / `.h` only). Left out: `src/libretro/`, `rc_client_raintegration.c` / `_internal.h` (not needed here), `rc_hash_encrypted.c`, `rc_hash_zip.c`, `aes.c` / `aes.h` (3DS and zipped-file hashing; built with `RC_HASH_NO_ENCRYPTED` / `RC_HASH_NO_ZIP`), tests, validator, build files, `.natvis`, `module.modulemap`, `Package.swift`, upstream README / CHANGELOG |

`build.py` compiles all of `src/api`, `src/client`, `src/hash`, `src/runtime` and `src/util`.

Update to a new release:
```
git clone --depth 1 --branch <tag> https://github.com/RetroAchievements/rcheevos <scratch folder>
```
then replace `rcheevos/include` and `rcheevos/src` with the new ones (delete what "Changes" leaves out), copy its
`LICENSE` to `rcheevos/LICENSE.txt`, update the tag and commit above, rebuild, and run
`python -I recomp/tools/release_check.py` on the staged files. Read the upstream CHANGELOG for API changes `ra.c` uses
(2026-09: "core" / "unofficial" became "promoted" / "unpromoted"), and check that `rl_achievements` still builds.

## rl_achievements (Recomp Achievements)

| | |
|---|---|
| What | RecompLauncher's achievement library: talks to RecompLauncher over a local pipe (socket on Linux / Android) and checks the launcher's list of rules with rcheevos. Used by `recomp/runtime/rla.c`; does nothing unless RecompLauncher started the game |
| Licence | Recomp Achievements License 1.0, `rl_achievements/LICENSE.txt` (upstream `LICENSE`, renamed only). Free for any game, source and compiled; a game under an OSI licence (ours: MIT) may also use it under that licence. Not for launchers or front-ends without the authors' written permission (its section 3) |
| Copyright | Copyright (c) 2026 Ripalda (github.com/elripalda) |
| Upstream | https://github.com/elripalda/RecompAchievements |
| Version | commit `3b95f14d195a56e24cc12608d52b408398bd561a` (main, 2026-12-11; the library's own version 1.2, SDK format 1). No tags upstream |
| Changes | none. Kept: `sdk/include/rl_achievements.h`, `sdk/include/rl_retroachievements.h` (rl_ra.c includes it), `sdk/src/rl_achievements.c`, `sdk/src/rl_ra.c`, `sdk/src/rl_ra_http.c`, `sdk/src/rl_internal.h`. Left out: bridges, tests, samples, docs, their copies of rcheevos and cJSON (we use the ones here) |

`build.py` (and the Android installer) compiles `rl_achievements.c`, `rl_ra.c` and `rl_ra_http.c` with `RL_ACH_WITH_RA`:
`runtime/rla.c` uses the Recomp Achievements part, `runtime/ra.c` the RetroAchievements part. `ra.c` gives the library
its own HTTP (`rl_ra_set_http`), so `rl_ra_http.c` is linked but not used. Compiled only when rcheevos is here.

## cJSON

| | |
|---|---|
| What | JSON reader / writer, used by `rl_achievements.c` for the launcher's messages |
| Licence | MIT, `cjson/LICENSE.txt` (upstream `LICENSE`, renamed only) |
| Copyright | Copyright (c) 2009-2017 Dave Gamble and cJSON contributors |
| Upstream | https://github.com/DaveGamble/cJSON |
| Version | commit `6d9f2443ab071f86e5d9b43025a40929ec41c46c` (master, 2026-09-16; after tag `v1.7.19`, with its nesting-limit fixes). The copy the Recomp Achievements library ships, checked byte for byte against upstream |
| Changes | none. Kept: `cJSON.c`, `cJSON.h` |
