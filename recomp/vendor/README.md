# Third-party code

Code in this folder is **not ours**. Each library keeps its own licence and copyright, kept verbatim next to it;
the project's MIT licence (`LICENSE` at the repo root) does not cover it. Rules for adding anything here are in
`PUBLISHING.md` ("Third-party code"): permissive licence only (never GPL/LGPL), files unmodified from a tagged release,
licence text kept, listed below.

## rcheevos

| | |
|---|---|
| What | RetroAchievements' C library: achievement logic, server API, disc hashing. Used by `recomp/runtime/ra.c` |
| Licence | MIT, `rcheevos/LICENSE.txt` (upstream `LICENSE`, renamed only for the file-type allow-list) |
| Copyright | Copyright (c) 2018 RetroAchievements.org |
| Upstream | https://github.com/RetroAchievements/rcheevos |
| Version | tag `v12.5.0`, commit `1433173220a7eaede6a9ed7a18e94117be1821e0` |
| Changes | none (git stores line endings as LF, per .gitattributes). Kept: `include/` and `src/` (`.c` / `.h` only). Left out: tests, validator, build files, `.natvis`, `module.modulemap`, `Package.swift`, upstream README / CHANGELOG |

`build.py` compiles all of `src/` except `rc_libretro.c` and `rc_client_raintegration.c` (not needed here).

Update to a new release:
```
git clone --depth 1 --branch <tag> https://github.com/RetroAchievements/rcheevos <scratch folder>
```
then replace `rcheevos/include` and `rcheevos/src` with the new ones (delete `.natvis` and `module.modulemap`), copy
its `LICENSE` to `rcheevos/LICENSE.txt`, update the tag and commit above, rebuild, and run
`python -I recomp/tools/release_check.py` on the staged files. Read the upstream CHANGELOG for API changes `ra.c` uses.
