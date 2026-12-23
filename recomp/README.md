# Rugrats: Search for Reptar — native PC build (static recompilation)

Turns a disc image of the game (any of the seven in `tools/regions.txt`; Linux and Android: the USA one)
into `Rugrats.exe`, a native x86-64 Windows program. No emulator core: the game's MIPS
code is translated to C and compiled. A small native runtime stands in for the PS1 hardware
(GPU, GTE, SPU, CD, pad, BIOS).

## Build

```
python -I recomp/build.py "<path>/Nickelodeon Rugrats - Search for Reptar.bin"
```

Output goes to `build/`: `Rugrats.exe`, `rugrats.ini`, `saves/`, `rugrats.log`.
The build refuses any other disc image (hash check). The original `.bin` is only read.

Needs Python 3 and clang (llvm-mingw). No downloads.

## Run

`build/Rugrats.exe` (disc path comes from `rugrats.ini`, or pass it as the first argument).

| Key | PS1 |
|---|---|
| Arrows | D-pad |
| Z / X / A / S | Cross / Circle / Square / Triangle |
| Enter | Start |
| Backspace | Select |
| Q / E / 1 / 3 | L1 / R1 / L2 / R2 |
| Xbox pad | standard mapping |
| Control Bindings | F1 > Game/Input > Control Bindings... rebinds every PS1 button: one keyboard key and one controller button each (taking one already in use swaps the two; Reset to defaults). Reserved: Esc, Tab, F1-F12, J/L/I/K, L3/R3/PS, right stick; menus keep the default controls. ini `[bindings]` `key_<button>` = Windows VK code, `pad_<button>` = cross/circle/square/triangle/l1/r1/l2/r2/select/start/up/down/left/right (buttons: up down left right cross circle square triangle l1 r1 l2 r2 start select). Menu test `RUGRATS_MENU_BIND=1`. |
| DualSense / DualSense Edge / DualShock 4 | native (USB or Bluetooth, no Steam/DS4Windows needed); same layout as the PS1 pad, Create/Share = Select, Options = Start, PS button = options menu |
| Left stick (Xbox / Sony pad) | Analog Movement (F1 Game/Input row, ini `[input] analog_move`, default 1 On; 0 Off = the stick is only the d-pad, 8 directions, original): walk in any direction, a light push walks slower. The game already supports a DualShock in analog mode; the port shows our pad to it as one (ID 0x73, left stick in LX/LY) before the pad decoder `8001acc0` runs, and while the stick is pushed the movement code ignores the d-pad axis it would otherwise mix in (it takes the larger of d-pad and stick per axis, so even a real DualShock snapped toward 8 directions). The stick still moves through menus as before. Walking in circles: a push past 90% counts as full and a stick length within 5% of full is taken as full in the mover (the game only uses its normal walk, state 2, at exactly full length; anything less is the slow walk, so circles flipped between the two every quarter turn), and while the stick is going round (120..2000 degrees/s, smoothed over ~0.1 s) the game's turn-in-place rule (stops when the stick is over 90 degrees from the facing) is skipped, so he walks a tight circle instead of spinning; holding the stick behind him or flicking it still turns him in place. Debug: `RUGRATS_ANALOG=0/1`, `RUGRATS_ANALOGTURN=0` (original turn-in-place rule), `RUGRATS_ANALOGLOG=1`, `RUGRATS_MOVELOG=1` (player movement fields per game frame), test input `RUGRATS_LSTICK=<t60 from>:<t60 to>:<x>:<y>,...` and `RUGRATS_LSTICKSPIN=[+]<from>:<to>:<deg per s>:<magnitude>` (stick going round; + = after the state load) |
| Right stick (Xbox / Sony pad), J / L / I / K | Turn the camera around the player / look up-down (F1 rows "Right-stick camera" Off / On / On, auto-center and "Camera up/down" Normal / Inverted; ini `[input] rstick_camera` 0/1/2 default 1, `rstick_invert`). Once turned, the camera keeps that world direction and always eases back (about 1 s, walking or not) to the game's own follow distance after walls pushed it in; auto-center hands it back to the game after 1.5 s without the stick. R1 (the game's own "camera behind the player" button, whatever it is bound to) snaps the turned camera behind the player at once, like the original; the stick keeps control afterwards. In tunnels it stops at the walls / ceiling (uses the level's collision grid). Debug: `RUGRATS_RCAM`, test input `RUGRATS_RSTICK=<t60 from>:<t60 to>:<x>:<y>,...` |
| F1, either stick click (pad) | Options menu (pauses the game; saves to `rugrats.ini`) |
| F3 | FPS counter on/off (top-right; also an F1 menu row, ini `[video] fps_counter`) |
| F5 / F7 | quick save / quick load (slot 1-4; also in the F1 menu for pads) |
| F6 | next quick save slot |
| F9 | toggle widescreen (off, and back to the shape it had) |
| F8 | cycle frame rate (60/75/100/120/144/150/240) |
| F11, Alt+Enter | fullscreen (Esc no longer leaves fullscreen) |
| Esc | quit, after a "Quit Rugrats?" Yes/No prompt (No is pre-selected; game paused while it shows). The F1 menu's Quit game row uses the same prompt. Test: `RUGRATS_MENU=<frame> RUGRATS_MENU_ESC=1` (cancel) / `=2` (quit) |
| Tab (hold) | fast forward |

Saves: `build/saves/card1.mcd` (standard 128 KB memory card image, emulator compatible).

## Pipeline

1. `tools/extract.py` — verify SHA1, read ISO9660, pull out the boot program (`SLUS_006.50`).
2. `tools/analyze.py` — instruction stats, BIOS call stubs, pointers.
3. `tools/recomp.py` — find functions (recursive descent, jump tables, setjmp re-entry points,
   code pointers), emit one C function per guest function into `build/gen/`.
4. `runtime/` — CPU state, memory map, HLE BIOS, GTE, software GPU, CD controller (reads the
   `.bin` at runtime), SPU, pad, Win32 host.

`tools/recomp.c` is steps 1-3 in one C program, for places without Python (the phone builds the game itself):
`recomp <disc.bin> <out_dir> [tools/tagsites.txt]` writes the same `gen/` files byte for byte as the three Python
tools (checked on the PC and on a Pixel 7 Pro, ~3 s there). Its hook tables are recomp.py's (`c_tables()`): when
recomp.py's HOOKS / STEP_HOOKS / LOAD_HOOKS / RESUME_POINTS change, paste `c_tables()`'s output between recomp.c's
TABLES markers; `release_check.py` refuses a commit while they differ. Any other rule change goes in both files.

## The European discs

The six European games are the USA program with functions shifted, 50 Hz timing, one more picture and (five of them)
translated texts and more letters per font. All hooks and native code here keep the **USA addresses, file ids and text
numbers**; a build for another disc is the same source, moved:

- `tools/regions.txt`: per disc its hashes and `map`, the ranges of USA addresses with their shift. Only numbers.
  `tools/region_map.py` makes a map by lining up the two boot programs.
- `tools/regions.py`: `move()` for one address, `move_c()` for C source. For a European disc `build.py` compiles a copy
  of `runtime/` in `build/gen/runtime/` with every address moved (`0x800xxxxx`, `f_800xxxxx`, `gp + offset`), and
  `recomp.py` moves its hook tables. An address with no match stops the build and says where it is.
- `runtime/region.h`: what isn't an address. `FID()` / `usa_file()` for file ids, `text_id()` for texts, `disc_lba()` /
  `region_size()` for places on the disc, `region_addr()` for the addresses in mods. All of them do nothing in the USA
  build.
- `gpu.c`: the 50 Hz games draw 256 lines and show the USA game's 240 in the middle of them.

In new native code write USA addresses as plain `0x800xxxxx` numbers or `gp + offset` and file ids through `FID()`;
nothing else is needed. The runtime checks at start that `disc=` is the disc the build came from.

## Android

`build.py --target android` builds `Rugrats.apk` on the PC (the game's code inside: for your own phone only, never
to share). `tools/make_installer.py` makes `build_installer/RugratsInstaller.apk` instead, which may be shared: it
holds no game code and builds the game on the phone (`android/Builder.java`): disc picker -> copy to
`Android/data/recomp.rugrats/files/rugrats.bin` (a file that fails a check is kept, never deleted) -> `recomp.c`
(`librecomp_exe.so`) -> Termux's clang 21 + lld (`libclang_exe.so`, `liblld_exe.so`, pinned `.deb`s, `--fetch`
downloads them) compile `gen/` (-O1) and the runtime (-O2) on every core -> `files/libmain.so` -> `android/Game.java`
(SDL's activity) loads it. Rebuild: start `.Builder` with `--ez rebuild true`. `--debuggable` allows `adb shell
run-as`; Android then shows a test-build warning. Both APKs use the same package and key, so either replaces the
other and keeps the app folder (disc, saves, ini). After an app update the installer builds the game again
before starting it (`libmain.so` older than the APK), so new runtime code reaches the phone. Times on a Pixel 7 Pro: copy 1.8 s, recompile 3 s, compile 25 s,
link 0.2 s. The APK is 76 MB: libraries in `lib/` are stored uncompressed (Android's 16 KB page check), so clang's two
big ones (`libLLVM.so`, `libclang-cpp.so`, ~200 MB) go deflated into `assets/llvm.zip` instead (~62 MB); a build unpacks
them to `files/llvm` (~2 s) and removes them afterwards. One build at a time: reopening the app mid-build shows that
build. A copy or build runs `android/BuildService.java`, a foreground service, so it keeps going while another app
is in front (Android would freeze the app otherwise); compiling in the background takes about twice as long. No
permission is asked for: the service needs only install-time permissions, and without the notification permission
Android lists it under the quick settings' active apps instead of showing a progress notification. A build that
ends in the background does not jump in front: the game starts when you come back to the app.

Local paths: compilers write source paths into programs, so build SDL3 for Android with
`-DCMAKE_C_FLAGS` / `-DCMAKE_CXX_FLAGS` holding `-ffile-prefix-map=<SDL3 source folder>=SDL3`. `make_installer.py`
strips `libSDL3.so` (debug info) and refuses an APK with personal strings or local paths in any packed file
(`release_check.package_personal()`, zips inside it included).

Saves (`Android/data/recomp.rugrats/files`: `saves/card1.mcd`, `saves/rugrats_slotN.state`, `rugrats.ini`) survive an
update (same package and key). Both APKs set `hasFragileUserData`, so Android 10+'s uninstall dialog offers to keep the
app's data. The installer's saves screen (launcher shortcut "Saves" = action `recomp.rugrats.SAVES`, built into
`res/xml/shortcuts.xml` by make_installer.py) exports them to one `.zip` (system save dialog, no permission) and imports
such a `.zip` (only `saves/*.mcd|*.state` and `rugrats.ini` are taken) or a bare 128 KB `.mcd`. Before an import
writes anything, the current files are copied to `saves/before-import-<date>/`. After an import while the game ran
(same process) **Play** restarts the app so the game does not write its old memory card back.

On-screen controls (`[input] touch`): -1 = on (shown until a controller is used, back on the next touch), 0 = off,
2 = hidden (they work, nothing is drawn; the invisible MENU button stays at the top centre, Back also opens the
menu), 1 = always shown. The square gamepad button at the top right of the pause menu (three-bar MENU button, or
Back) cycles Off -> On -> Hidden and saves it: bright = on, dim = hidden, crossed out = off.
The square stick button at the top left of the same menu (`[input] touch_float`, 0 = off, default) makes the
sticks follow your thumb: nothing is drawn at rest and each stick appears where the thumb lands (left half = move,
right half = camera). Off: the sticks are drawn at their rest places. Bright = on, dim = off.

## Linux

**The download for players**: `python -I recomp/tools/make_linux.py` (on Windows) writes
`dist/RugratsRecomp-Linux-x64.tar.xz` and `.AppImage` (the same files; `tools/squashfs.py` packs them, no other program
needed). Both carry a Linux version of `recomplauncher.json`. The app in them (`recomp/linux/installer.c` + `installer_ui.h`) checks the disc,
translates it with `tools/recomp.c`, compiles with the carried Zig (`zig cc`, glibc 2.31 or newer) and starts the game. The
game folder is `~/.local/share/RugratsRecomp/game` (`$RECOMPLAUNCHER_DATA/game` under RecompLauncher). Without a window:
`RugratsRecomp --prepare --game=<disc> --dir=<folder>` and `--play --dir=<folder>`. The script needs, in
`recomp/thirdparty/`: the pinned Zig for Linux (`dl-zig/`) and Windows (`zig-win/`), SDL 3.4 built for Linux
(`sdl3-linux/`), the SDL source (`sdl3-src/`, its licence) Noto Sans (`font-noto/`, the window's letters) and
the pinned AppImage runtime (`dl-appimage/`).

**Development build**:

`python -I recomp/build.py <disc.bin> --target linux --out build_linux` cross-compiles an x86_64 Linux build on
Windows: `build_linux/rugrats` (+ `rugrats.ini`; set `disc=` to the disc's Linux path, or pass it as the first
argument). Same as Android: `--host sdl --plat posix --sdlgpu` (SDL_GPU on Vulkan, SPIR-V shaders), compiled with
the NDK's clang + lld for `x86_64-linux-gnu` against a Debian 13 sysroot. `recomp/tools/linux_sysroot.py --fetch`
downloads it once (7 pinned .debs, SHA256 checked: glibc, kernel headers, libgcc, SDL3 3.2) into
`recomp/thirdparty/linux-sysroot`; `-D_GNU_SOURCE` because glibc hides POSIX calls under `-std=c11`.

The program needs only `libSDL3.so.0`, `libm` and `libc` (glibc >= 2.38, as every distro that packages SDL3:
Debian 13, Ubuntu 25.04, Fedora 42, Arch, SteamOS) plus a Vulkan driver. It links SDL 3.2 and runs with any SDL3 >=
3.2; `runtime/sdl34.h` names the SDL 3.4 calls the GPU renderer needs (`SDL_CreateGPURenderer`, GPU-texture wrapping,
`SDL_LoadPNG`/`SDL_SavePNG` for texture packs) and looks them up at run time. With SDL < 3.4 `host_sdl.c` uses the
CPU renderer (logged). Files live next to the program, as on Windows. Not yet: Discord status (Windows pipe only),
DualSense extras (`pad_dualsense.c`, Windows; SDL still drives the pad), running `build.py` on Linux itself, a
test on a real graphics card (only a virtual machine so far).

## High frame rate

Set `fps=` in `rugrats.ini` (or press F8). Gameplay runs at that rate at correct game speed.

How it works (`runtime/hooks.c`):
- Presentation has its own clock; the 60 Hz vblank interrupt (music, callbacks, counters) is untouched.
- `8001ceb4` (frame pacing) is replaced: one game frame per presented frame.
- `8001ce48` (time step) is replaced: game time = virtual time that really passed. The game keeps time
  in 1/300 s ticks, so 60/75/100/150/300 fps give perfectly even motion; 120/144/240 alternate tick counts.
- Draw and flip (fixed 2026-11-18): the vblank callback `8001d0d8` is a two-step pipeline (`gp+132` bit 1 = the
  finished frame waits to be drawn, `8001c408` sends its lists; bit 0 = the drawn buffer waits to be shown,
  `8001c088`/`8001c020`); on a PS1 one call per vblank does "show N-1, draw N". Above 60 fps it used to run partly
  from the flip-done poll `8001d3c4` (at the end of the NEXT frame) and partly from the real 60 Hz interrupt, so
  presents alternated 2 flips / 0 flips: only half the frames were ever shown (120 fps = 60 distinct pictures) and
  every other present drew two frames (the circus slowdown to 80 fps). Now, in high-fps gameplay, the pacing hook
  runs the callback once at the end of every game frame, before the present, and the interrupt's own calls are
  skipped: one flip and one frame's drawing per present. Menus / intro / title and 60 fps or less: unchanged.
  `RUGRATS_FRAMECB=0` = old behaviour. Debug: `RUGRATS_FLIPLOG=1` (flips per present), `RUGRATS_FRAMEPROF=<from>,<to>`
  (per present: game ms, game frames, projections, polygons, list sends), `RUGRATS_SENDSTACK=<from>,<to>`.
- `overclock=` gives the virtual PS1 CPU headroom; device timings scale with it, so CD/XA stay real-time.

Measured (test script, gameplay in the house hub): 60, 100, 120, 144, 150, 240 fps all at 100% game speed.

Bug fixed on the way: the original pacing assumes `VSync(0)` always waits a full vblank. When a frame
finishes early it doesn't, so the game advanced 2 vblanks of time per 1 real vblank (gameplay at 200% speed).

Slow walking surfaces (hook `8005e134`, fixed 2026-11-09): on the soap floor the game moves the player by
`dir * trunc(speed * ticks * 400 / 4096)`, each axis truncated again. With small high-fps steps the rounding ate
the movement (soap: 454 u/s at 30 fps, 300 at 144, 120 at 240; PCSX-Redux ~463). The hook takes the 30 fps step
(10 ticks, same rounding) and gives `ticks / 10` of it per frame, carrying the remainder: 454 u/s at every rate,
identical to the original at 30 fps. Normal walking does not use this routine. `RUGRATS_WALKSTEP=0` = original.

Reptar landing stomp (hook `8006f644`, fixed 2026-11-10): in the Reptar 2010 level the landing state's per-frame
callback `8005cba8` plays stomp sound 0x5d (2 voices) every game frame. On a PS1 that level runs ~8 fps, so a
landing plays it 3 times (PCSX-Redux); the port played it 10x at 30 fps and 50x at 120 fps. Now at most once per 38
ticks (7.5 vblanks) of game time: 3-4 per landing at any rate. `RUGRATS_STOMPFIX=0` = original, `RUGRATS_STOMPGAP`.
Debug: `RUGRATS_SFXSKIP=<hex id>,...` mutes those sound ids in that wrapper.

SPU mix overflow (fixed 2026-11-10): the PS1 clamps the voice + reverb sum to 16 bits before the main volume. The
port did not, and the int32 `sum * main volume` overflowed once the sum passed ~65535: samples flipped sign, heard
as loud static. A Reptar 2010 landing stacks up to 5 near-full-scale stomp voices (sum ~3x full scale), so every
landing hit it. Now clamped like the hardware (= plain clipping, as in PCSX-Redux) when Clean Sound is off. An Audio Limiter option was
tried the same day and removed again at the user's request once the overflow was fixed.


Limits: menus stay 60 fps; in-engine cutscenes are paced by their CD/audio stream (~19 fps), like on a console.

### Streamed in-engine cutscenes (fixed 2026-11-08)

Player `8007424c`; stream start `80019da4` (Setloc + ReadS, `VSync(3)`, Setfilter channel = stream index, then the
FIRST data sector that arrives is taken as the stream header: magic `BABED00D` / `F00DBABE`, version 3, `DEAD`, frame
count at +8 -> `gp+1376`); CD callback `80019c88` keeps packets of the wanted stream (word at sector data +0) in an
8-buffer ring and sets `gp+104`; `8007412c` takes one packet per frame (frame number -> `gp+3508`) and ends the
cutscene on 0xDDDDDDDD or a frame number below the current one. `DATA/CINEMAT/CINEPAK/CINEPAK*.BIN` interleave 4
cutscenes (data sectors start with stream id 0..3; XA channel = stream id); `OPEN.BIN` (opening cinematic) is one
stream with empty padding sectors after the header. Two port bugs, both checked against PCSX-Redux:
- **CD seek time** (`cdrom.c` `seek_cycles`): ReadN/ReadS after a Setloc to another position now waits like a drive
  (forward hop < 32 sectors: 20 ms + reading through them; else 100 ms + up to 300 ms by distance). Without it the
  first sectors arrived during that `VSync(3)` and the game read the wrong stream's header: Grandpa's Teeth intro
  stopped at 844 of 1491 frames (45 of 80 s), the house intro at 176 of 1001. `RUGRATS_CDSEEK=0` = old.
- **Padding packets** (hook `8007412c`): our fast loop fetched OPEN.BIN's all-zero padding sectors as "frame 0" and
  ended the 1412-frame opening cinematic after one frame (it now plays before the title, as on a PS1). Packets whose
  first 8 bytes are zero are dropped. `RUGRATS_CUTPAD=0` = old. Debug: `RUGRATS_CUTLOG=1`.

### Smooth Cutscenes (2026-11-21, Enhancements row, ini `[video] cut_smooth`, default On)

The stream gives one packet per 4 data sectors (18.75/s in `CINEPAK*.BIN`, ~30/s in `OPEN.BIN`) and the player
renders once per packet. A packet holds only absolute transforms: camera position + quaternion (header), objects
(quaternion -> matrix obj+4, position obj+0x18, id), characters (position + one quaternion per bone into the
skeleton obj+0x154). With the option on (and the real-time step on):
- the cutscene chain (`8001d3e8` called from `0x800745dc`) gets the gameplay pacing (one loop pass per presented
  frame, early flip);
- `8007412c` (hook) returns at once when no packet is ready, after writing camera / object / bone transforms blended
  between the two packet copies around the display position (positions lerp, quaternions nlerp keeping the 13-bit
  range); a ready packet runs the original code (faces, mouths, sounds on time) and is then blended the same way;
- display position: an even frame clock fitted to the last 32 packet arrivals (arrival = the CD callback `80019c88`
  setting the ready flag), trailing the newest packet by the arrival spread + 1.1 frames (~60-90 ms behind the sound);
- no blend over a camera cut (eye moves > 1500 units or turns > 30 degrees in one packet), a frame gap > 4, or an
  object / character that jumps > 2000 units;
- the fridge door halves (0x259 / 0x25a, companions of objects 0x1fe / 0x1ff, drawn from the angle obj+0x24, which
  `80073c34` raises by 50 per packet) are blended from the value after each packet; the true value is put back
  before each packet so the `+= 50` doesn't drift;
- the loop's fade-out step (`s2 += 25` per pass in the last 13 frames) is undone on the extra passes.
Game state after a cutscene is the same as with the option off (checked: fridge cutscene, frames after it identical
apart from random sparkle particles). `RUGRATS_CUTSMOOTH=0` / `RUGRATS_CUTSMOOTHOPT=0` = off;
`RUGRATS_CUTSMLOG=1` (packets, camera deltas) / `2` (+ display position per frame) / `3` (+ record ids) / `4` (+ every
object / bone write); `RUGRATS_CUTSMDBG=<n>` raises blended objects by n (proves the writes reach the screen).
Not handled: the opening cinematic's frame-range callback `8008ea70` (places one object by the integer frame number:
that object still steps at the packet rate and leads the blended picture by ~1 frame).

## Audio and auto frame rate

- Output (`audio_out.c`, shared by the Windows and SDL hosts): the SPU pushes a block per vblank into a queue of ~45 ms
  and the sound card pulls 10 ms pieces from its own thread, so a late picture doesn't stop the sound. The queue is
  held by playing up to ±0.5% faster or slower (the game's sample clock and the sound card never match exactly). When
  the game runs late the last few ms are repeated at the point where the wave matches best, cross-faded; it fades to
  silence only after ~150 ms with nothing new. Before, every late block was a hard 33 ms hole (a pop).
  `RUGRATS_AUDIOLOG=1` logs the queue; `RUGRATS_HIDDEN=2` with `RUGRATS_PACED=1` tests it silently in the background.
- Clean sound (`[audio] clean`, F1 Audio row "Clean Sound", `RUGRATS_CLEAN=0/1`): SPU voices are resampled with an 8-tap
  windowed sinc instead of the PS1's Gaussian table, which dulls the treble, and the mix is not cut to 16 bits before the
  main volume; peaks over the top are bent instead of clipped. Off = as the PS1.
- Root counter interrupts (hw.c `timer_event`) come at the rate the game sets, not once per vblank. Rugrats in Paris
  runs its music sequencer on counter 2 at 120 Hz, so its songs played at half speed. Search for Reptar doesn't use them.
- XA music (37.8/18.9 kHz) is resampled to 44.1 kHz with cubic interpolation (was nearest-neighbour: gritty).
- CD sector reads are strictly periodic too (cdrom.c `cd_event`: next read = previous due time + one sector time).
  Before, each read was timed from the late event that ran it, so the drive ran ~4% slow: XA voice lines played
  faster than they arrived and had a ~7 ms hole every ~170 ms (crackly speech). The SPU also waits 1024 frames
  (23 ms) before playing CD audio that starts after the ring ran empty (`CD_PRIME` in spu.c), so arrival jitter at
  the start of a line doesn't gap. `RUGRATS_XALOG=1` lines show the CD controller volumes too.
- vblank and present are strictly periodic events (`sched_periodic` in hw.c). Before, each fired relative
  to the late safe point that ran it, so the game clock drifted by up to ~2% depending on the frame rate.
- Auto frame rate (`auto_rate` in host_win32.c): if the PC can't present `fps` frames per second, it
  presents fewer (window title shows "PC limit") instead of slowing the whole game and starving the
  audio. It steps back up when there is headroom, straight to what the measured frame time allows (never past
  the display rate on the way up). If a rate above the display's refresh fails while frames still arrive at the
  display rate (fullscreen presents can be capped at the refresh even with VSync off), it stays at the display
  rate and stops trying higher ones until the frame rate option or the display changes.
  When the target is the display's refresh rate (fps = Hz, or capped to it as above), only even shares of the
  refresh are used (120 / 60 / 40 on 120 Hz), so frames always line up with the display: it stays at the refresh
  rate through short misses, drops one share only when frames average over 1.5 refreshes (below ~80 fps at 120 Hz) for 2 s, and
  goes back up when the CPU time and the GPU time (timestamp queries, `hw_gpu_ms` in gpu_d3d11.c) fit 80% of the
  faster frame. A drop soon after going up doubles the wait before the next try (3 s up to 30 s).
  `RUGRATS_LADDER=0` = the old free steps. Debug: `RUGRATS_DTLOG=1` (frame / busy time histograms + GPU ms every
  600 frames), `RUGRATS_WINPOS=x,y` (open the window on another monitor), `RUGRATS_LAGTEST=from:to:pct[:ms],...`
  (that share of presented frames spends extra ms, 9 by default, before the present).

## Presentation / VSync

`runtime/present_d3d11.c`: D3D11 flip-model swap chain; the 320x240 frame is uploaded as a texture and
scaled on the GPU (`smooth=0` sharp / `1` bilinear). GDI is the fallback (no D3D11, or `RUGRATS_GDI=1`).

Anti-aliasing (`[video] aa`, F1 Video row "Anti-aliasing", `RUGRATS_AA=0/1/2`; D3D11 only):
- `0` Off: the plain scaling above.
- `1` Downsample (default): when the picture is bigger than the window (e.g. 9x internal resolution in a 1440p
  window), every source pixel inside a screen pixel is averaged (area filter, in linear light). That is
  supersampling: smooth edges and no broken thin lines. Axes that are scaled up keep Sharp / Smooth. When nothing
  is shrunk, it draws exactly like Off.
- `2` Downsample + FXAA: an FXAA pass (our own code) at the picture's resolution first, then the same scaling.
  Smooths edges at any internal resolution; slightly softer textures and 2D. The F1 menu and the on-screen
  messages are never filtered.

Anisotropic filtering (`[video] aniso` = 1 off / 2 / 4 / 8 / 16 (default), F1 Video row, `RUGRATS_ANISO=<n>`; GPU
renderer only): PS1 textures have no mipmaps and are point-sampled, so far and slanted floors and walls shimmer
when one screen pixel spans several texels. Where that happens, the triangle's pixel averages up to n texels spread
along the squeezed direction (each one the normal PS1 lookup: texture window, CLUT, uv box); elsewhere nothing
changes, so close-up texels stay sharp. The centre texel still decides see-through and semi-transparency, so
cut-outs, depth checks and blending are as with Off. Sprites and texture-pack replacements are not filtered.

Ambient occlusion (`[video] ao` = 0 off (default) / 1 soft / 2 strong, F1 Video row, `RUGRATS_AO=<n>`; GPU renderer
only): contact shadows in corners and where things stand on the floor or against a wall. It is worked out from the
room's depth buffer and the object depths when the picture is shown (`ao_view` in `gpu_d3d11.c`), on a copy of the
shown area, so the picture the game itself reads and copies never changes. Depths are compared as 1/z in opposite
pairs, which gives exactly nothing on a flat face, whatever its angle. The HUD and other 2D are left alone; objects
that leave no depth get none of their own. The reach is 160 camera units (`RUGRATS_AORADIUS`; a room block is 1024).

MSAA (`[video] msaa` = 1 off (default) / 2 / 4 / 8, F1 Video row, `RUGRATS_MSAA=<n>`; GPU renderer only): the
hi-res VRAM target, its depth buffer and the object-depth buffer become multi-sample, so polygon edges are smoothed
at any internal resolution. Shading still runs once per pixel, except the shaders that read the object-depth
buffer (sort fixes), which run per sample. The shown area is resolved (averaged, in linear light) before
presenting; readback (F1 menu, test shots, save states) resolves the whole target; VRAM copies go sample by sample.
Changing it rebuilds the target from native VRAM (like changing the internal resolution). Video memory: the three
targets x samples, e.g. 4x MSAA at 9x is about 2 GB, at 4x about 400 MB. If the card can't do the asked count it
tries fewer, then Off (logged). Alpha-tested cut-outs (texel 0) keep hard inner edges, as usual with MSAA; Downsample
(Anti-aliasing) and MSAA work together.

- `vsync=1`: no tearing. If the monitor's refresh is a whole multiple of `fps` (59/60 Hz counts as 60),
  `Present(n)` paces the game, e.g. 144 fps on a 144 Hz screen, 60 fps on 60/120 Hz. Otherwise frames are
  timed by the clock and the compositor shows the latest one.
- `vsync=0`: clock pacing, tearing allowed: lowest lag, and works with G-Sync / FreeSync.
- Frame latency is 1 (`SetMaximumFrameLatency`). Refresh is re-read on display change / window move.

## Internal resolution

`internal=1..9` in `[video]` (default 2; F1 menu changes it live). 4x ≈ 1080p, 6x = 1440p, 9x = 2160 lines (4K). `runtime/gpu.c`:
- Native VRAM is still drawn exactly like the console, so texture reads, VRAM copies and CPU readback
  stay correct.
- A shadow VRAM at N x is drawn again for every polygon, sprite, line and fill at full detail and is what
  you see. Uploads and copies are carried over to it.
- Shadow drawing is queued to worker threads (hardware threads − 2, max 16), each owning interleaved 8-row bands.
  The queue is drained before uploads/copies, before the frame is shown, and before a native draw that
  would overwrite a texture area that queued work still reads.
- The 15-bit shadow goes straight to a D3D11 B5G5R5A1 texture (no CPU colour conversion).
- **Perspective textures** (`perspective` in `[video]`, F1 Video page, `RUGRATS_PERSP`): 1 On (default), 0 Off
  (original). The PS1 maps textures affinely, so a big polygon whose corners are at very different depths bends its
  texture (golf wall bricks curving up the right edge while walking along it; 16:9 shows more of such near pieces).
  On: every textured, opaque 3D polygon whose corners all have a depth from the depth check (room / object points,
  split midpoints; so it needs "Hide objects behind walls") interpolates uv * w and w (w = 1/z) and divides per pixel,
  in both renderers (CPU `tri_t`, D3D11 `vs_main` / `shade`: weight 0 = 1 = the old affine result exactly). Corner
  depths more than 64x apart fall back to affine. Native VRAM stays affine (the game's own picture). Semi-transparent
  polygons and 2D stay affine. Wall pieces with a corner clamped at the GTE screen limit (+-1024) or split from such a
  corner (`np_fromclamp`) need more: that corner carries its vertex's texture coordinate but is drawn where the vertex
  does not project (it can even be behind the camera), so its depth as the weight bent the texture (the near golf wall
  cap). Every tag also carries its point's camera-space position (GTE x y z, `SXP` in gte.c; split points the 3D
  midpoint of their ends, where their averaged texture coordinate belongs). `clamp_uv` takes three corners' points as
  the wall plane and its texture layout and gives each DRAWN corner the uv and 1/z of the plane point its pixel shows
  (correction in uf / vf, u / v keep the texel clamp box): exact perspective over the piece, straight cap and brick
  lines into one vanishing point. Unclamped corners keep their own uv and depth. No points / ray misses the plane:
  affine. `RUGRATS_CLAMPUV=0` = affine (PS1 look, sawtooth cap), `RUGRATS_CLAMPAFFINE=0` = old perspective (bent).
  True geometry too (`clamp_draw`, hi-res only, `RUGRATS_CLAMPPOS=0` = off): any polygon with such a corner whose
  corners all carry their 3D point is drawn native-only as the game sent it, and in hi-res each of its triangles is
  clipped in 3D (z >= 1 and a guard band 4 px outside the drawing area) and projected exactly, with uv, colour and 1/z
  per clipped corner. So the wall's outline at the lens is where the wall is, not where the pins put it. Triangles the
  PS1 drops for size (> 1023 x 511 at the pinned corners) stay dropped (a tree trunk at the lens would otherwise appear
  as a slab), except room geometry with depth (DM_WRITE / WNT): the game culls a near wall's split pieces by their
  pinned positions, so only the whole wall's true shape covers it without holes.
  Too big without pins too (`RUGRATS_BIGTRI=0` = PS1 drop): a triangle whose corners all really project (tagged 3D
  point in front of the lens, none pinned) but which spans more than 1023 x 511 native pixels goes the same clamp_draw
  way. With the stick camera just in front of a thick door frame (Angelica's corridor door, 2026-11-11) the frame's
  front and inner faces span ~620 lines (top corner far above the screen); the PS1 drops them and the next room showed
  through. The PS1 drop stays for pinned triangles, for triangles with a corner nearer than `RUGRATS_BIGTRIZ`
  (default 1000 camera units) and for triangles over the view centre (where the player stands): a mini golf tree
  trunk at the lens (z 550-780) otherwise covered Angelica as a slab. The door frame's nearest corners were 1335+.
- **Dithering** (`dither` in `[video]`, F1 Enhancements page, `RUGRATS_DITHER`): 1 Original (default), 0 Off (no 4x4
  dither pattern; colours still truncated to 15-bit, so gradients band), 2 Off + full colour (GPU renderer: shaded and
  lit colours are kept at full precision in the hi-res target, no dither and no banding; CPU renderer = same as Off).
  Textures with dithering painted into them are not changed. Test shots read back at 15-bit, so they don't show the
  full-colour part; capture the real window to check it.
- **Renderer Fixes** (F1 Video row, `render_fixes` in `[video]`, default 1, `RUGRATS_RENDERFIXES=0/1`; since 2026-11-26 one
  row for the three parts below, which were separate rows; an older ini with any of `depthfix` / `dupfix` / `objsort` = 0
  starts with it off). The parts keep their own debug switches (`RUGRATS_DEPTHFIX`, `RUGRATS_DUPFIX`, `RUGRATS_OBJSORT`).
- **Hide objects behind walls** (part of Renderer Fixes; `opt.depthfix`). The game sorts room polygons by their
  farthest corner, so a world object behind a big near room face (a shelf top seen from above) can paint over it.
  Hi-res renderers keep a depth buffer: room geometry writes it, world objects are hidden where they are more than
  96 camera units (SZ scale, a room block is 1024) plus a slope bias behind it (`RUGRATS_DEPTHGAP=96`; room writes
  are pushed back by their own depth change over `RUGRATS_DEPTHSLOPE=2` native pixels, so floors seen at a grazing
  angle keep shadows / feet; D3D11: SlopeScaledDepthBias on room writes, testers use `ps_test`, which writes
  SV_Depth with the gap); everything else keeps the game's draw order. The game's own 2D splits of
  near room polygons (`800120fc` / `80011854`, edge midpoints) get the average depth of the two ends, so split pieces
  write depth too. The point table keeps room and object depths apart (a clash keeps the farther room / nearer object
  depth), probes 4 slots so live points are not evicted, and starts a new generation per display flip.
  Room pieces are tested the same way against nearer room depth (the room is sorted by farthest corner, so a far
  piece can be drawn after a near wall): CPU in draw order; D3D11 first draws each batch's room pieces and fills
  depth-only (room nearest wins, fills 0), then tests room pieces like objects in the normal pass (plain depth
  testing, any D3D11 GPU). `RUGRATS_ROOMTEST=0` turns that part off.
  The check runs only in frames that show the 3D world (room geometry, `gpu_world_frame`): the title screen draws no
  fill, so its depth was never cleared and the babies peeking in at the bottom corners stayed hidden.
  `RUGRATS_DEPTHWORLD=0` = old (every frame).
  **Lenses on the title** (part of "Fix model sort glitches", hi-res only, frames without the 3D world;
  `RUGRATS_LENSFIX=0` = off): Chuckie peeking in at the top right has a face triangle behind his lower glasses lens that
  the game sorts after the lens (white, semi-transparent), so it painted a skin wedge over the lens corner (the PS1
  draws the same list; at 4x it is a sharp triangle). Semi-transparent object triangles with a model id are remembered
  for the frame; a later opaque triangle of the same model that overlaps one and lies behind it there gets the lens
  blended again over just that overlap. GP0 log: `lensfix:` lines. In world frames the glass fix already does this.
  Room water surfaces (the sewer's brown water, drawer `80030ce0`) are tested like objects: the water grid runs on
  under the raised floor beside it and the game sorts it after that floor, so square bits of water showed through
  the ledge and popped in and out as the camera turned. `RUGRATS_WATERDEPTH=0` = old (water never tested).
  **Walls right at the camera** (`RUGRATS_NEARPLANE=0` = old): with the stick camera close behind Tommy, a wall
  beside the lens has a corner too near / behind the camera; the GTE clamps it (e.g. to -1024,-1024), it has no depth,
  and the game's 2D split pieces of that wall (`800120fc` / `80011854`) inherit none either. The wall then wrote no
  depth and things behind it that the game sorts later painted over it (the closet door by the house boxes). The PS1
  GPU never draws the parent quad (an edge > 1023 px wide / 511 tall), only the split pieces. Fix (gpu.c
  `exec_poly`, `np_collect` / `np_plane` / `np_iz`): the GTE stores each room vertex's camera-space position in the
  point table (`subpx_put3`; clamped pixels keep the newest 4 different ones, since several walls' corners land on
  -1024,-1024), and `subpx_mid` remembers each split midpoint's two ends. A room piece with corners lacking depth
  walks back from every corner to real wall vertices, needs 4+ points on one plane (within 4 units + 0.1%; three
  always look flat), tries each candidate of a clamped pixel, and falls back to leaving clamped pixels out / following
  midpoint links over a pixel's own point (another vertex can land on a split midpoint's pixel). Then 1/z of that
  plane at each drawn corner (`gte_proj_params`: OFX/OFY/H/widescreen) is exact over the piece; corners with a known
  depth must agree within 3% (unless they are split midpoints). Such pieces draw write-notest (hide objects behind
  them, never hidden themselves). GP0 log: `nearplane: N wall points ...` / `nearplane mode M: ...` (points + offsets).
  Positions too, experimental and OFF by default (`RUGRATS_NEARPOS=1` = on, `np_point3`; on the mini golf hedge it
  opened holes and bent the wall cap in single frames while the camera turned): a split corner that comes from a clamped corner sits at the
  2D midpoint of the clamp, not of the real corner; its 3D point (midpoints in 3D, the clamped pixel's candidate on
  the plane) is projected again and the difference goes into the hi-res sub-pixel offset (native VRAM unchanged).
  Skipped when a corner is behind the lens (z <= 1) or would move more than 2048 px. GP0 log: `nearpos: ...`.
  Two room points at different depths on one screen pixel (near wall corner over far scenery): the table also keeps
  the nearest room depth; a quad with one such corner takes the candidate that fits the plane of its other three
  corners, any other polygon with such a corner writes depth but is never hidden by the room test (it once tilted
  near walls away and let old picture show through while the camera turned). `RUGRATS_ZPICK=0` = old rule. Before
  that, a corner with its own exact depth (GTE tag) simply takes the candidate within 3% of it (`RUGRATS_ZTAGPICK=0`
  = off): a corridor wall that kept the far candidate stored depth far behind itself and glass drawn later showed
  through it (2026-11-12).
  Test helpers: `RUGRATS_SHOTFROM=<frame>` (no test shots before it; every-frame shots are ~4 MB each),
  `RUGRATS_GP0LOG=<n>` also matches the game's vblank count printed by `RUGRATS_SHOTLOG=1`.
  `RUGRATS_SHOTRAM=1` also writes guest RAM (2 MB) as `shots/rNNNNN.bin` with each test shot (for RAM diffs).
  `RUGRATS_ENTLOG=1` logs the Triangle target finder (`800631d8`) and hub level-entrance handler (`8004f78c`, db = obj+108).
  `RUGRATS_DEPTHFIX=0/1` overrides it; `RUGRATS_DEPTHVIS=1` (CPU renderer) tints polygons without depth red and
  objects drawn over no depth magenta.
- **HUD stays on top** (part of "Hide objects behind walls"). With the stick camera tilted up the eye sits near the
  floor, and the game's sort put floor pieces right in front of the lens after the HUD (the cookie counter box was
  cut by the floor; native PS1 order). Every point the room / object renderers project is marked as a world point,
  even without a usable depth (too near, clamped; `subpx_world`, also for split midpoints). A polygon with at most
  one world corner, opaque, a textured screen-aligned rectangle with the neutral tint 808080 (or raw texture;
  world sprites are tinted by distance and skewed: the pie gallery's pies are 2cebebeb..2c727272 and are not HUD,
  the clerks draw over them), drawn after 64 polygons with world corners since the drawing area was set, drawn at
  exactly the same corners and texture for the last 30 frames (`HUD_FRAMES`; frames = display flips, the game sets
  the drawing area ~6 times per frame) and whose centre is not a projected point (`hud_like`: world sprites such as
  falling petals or a spinning cookie pickup are flat quads around a projected point and move; a petal held still
  for 2 frames once drew over Tommy's head), and with fewer than 2 corners on projected points (the Reptar bars are
  untinted camera-facing squares whose corners the game projects one by one; they showed through walls) is an overlay (`DM_HUD`: CPU depth 1e30, D3D11 depth 1.0). Later
  polygons with 2+ world corners but no usable depth (`DM_HTEST`, D3D11 `ps_h` = SV_Depth 0.999 against it) and
  unsure room pieces (WNT) skip overlay pixels; room and object tests already do. Backdrops drawn before the 3D
  scene are not overlays. GP0 log: `depth hud` / `depth hud-test`, and `hud? no: ...` says why a 2D polygon was
  not taken.
- **Fix doubled-face flicker** (part of Renderer Fixes; `opt.dupfix`; `RUGRATS_DUPFIX=0/1`). Some models draw a
  face twice in one frame (a toy store stand's side face: once as a triangle, again as half of a quad), and the
  game's sort can put other polygons between the two copies (the stand's books). When the camera angle tips the sort,
  the second copy painted over the books for single frames. The hi-res picture now leaves out an exact repeat
  (same screen corners, texture coordinates, colours, CLUT, texture page and window; a triangle matches half of a
  quad) of an opaque triangle already drawn since the game last set the drawing area (GP0 E3 = a new frame).
  Native VRAM stays exact. GP0 log: `repeat: hi-res skips ...` lines. (Tried first and dropped: depth-sorting
  objects against each other; the stand has a light-blue lid the game always paints over, which true depth showed.)
- **Fix model sort glitches** (part of Renderer Fixes; `opt.objsort`; `RUGRATS_OBJSORT=0/1`; needs
  "Hide objects behind walls"). The game sorts each face of a model on its own, and faces use different rules
  (average, nearest or farthest corner), so a far face can land after a nearer one: in the toy store a shelf's purple
  back panel (average) cut a wedge into the slanted wood top of the box in front of it (farthest corner) while the
  camera turned. The GTE output matches PCSX-Redux exactly; the order is the game's own. Fix: an opaque object
  triangle that faces the camera (clockwise on screen) also stores its depth in a separate object depth buffer
  (CPU `hr_oz`, D3D11 R32_FLOAT target `oz`), and later opaque pixels of the SAME model clearly behind it are hidden.
  Model id: the GTE hashes the rotation + translation in use when it projects an object point (`subpx_cur_oid`,
  1..4095, kept per pixel in the sub-pixel table, up to four models per pixel since boxes touch the shelf and each
  other and an animated model like Tommy's head can add more; extra ones are dropped; a polygon takes the one model all its corners share, none if two or none); the stored depth
  carries it in its 13 lowest mantissa bits. Different models (a clerk running past a stand, Tommy's limbs, shadows)
  keep the game's order: hiding across models showed faces the game paints over (pie gallery). A face with a corner
  pinned at the GTE's screen limit and no model id (drawn from its true 3D points) is depth-tested and hidden behind
  any stored model pixel (`RUGRATS_CLAMPTEST=0` = off; the hub desk's near side drew as a purple wedge through Stu).
  Stu's crate is drawn the same way (hidden behind any nearer model pixel), so its top no longer paints over his back
  and seat where the game sorts it after him (`RUGRATS_BOXBEHIND=0` = off). It also gets a fixed model id (4091), and Stu's legs drawn after it are hidden where it is nearer by true depth, so his shins hanging in front of it no longer paint over its near side from behind (`RUGRATS_LEGCRATE=0` = off). **Props in front of
  props** (2026-11-20, `RUGRATS_PROPSORT=0` = off): two props that stand still (see below, `OID_STATIC`) may hide each
  other: a still prop's pixel is stored with the character bit, so a later face of another still prop clearly behind
  it (object gap; faces seen from above also the floor gap) is hidden, as behind a character. In the laundry room
  ("Let There Be Light") the top-loader's front, ~70 units behind the front-loader's front, was drawn after it and
  cut a notch out of its left border. Moving props and characters keep the game's order. **Shadows under the
  player** (`RUGRATS_SHADOWFIX=0` = old, `2` = floor gap too): a semi-transparent object face seen from above (the
  player's shadow quad, GP0 2E) counts as a still prop face, so it is hidden where it lies more than the object gap
  behind a stored player pixel. The game sorts the shadow among the slippers' faces; while the stick camera turned it
  painted over the feet in some frames and lay under them in others (2026-11-11). GP0 log: `shadowfix:` lines.
  **Glass** (`RUGRATS_GLASSFIX=0` = old): every semi-transparent object face (toy store glass cases) is held back in
  the hi-res picture and drawn later (native VRAM keeps the game's order): it only moves past room pieces and objsort
  faces, whose depth can hide it; the next piece without usable depth (near the lens, no model id, 2D, lines, sprites),
  a fill / VRAM transfer, a new drawing area, a flip or the end of the drawing list draws it first (a polygon without
  usable depth only releases the held glass it overlaps on screen, plus earlier held glass that really overlaps one of
  those, so overlapping sheets keep their order, unless the earlier sheet lies wholly in front of the released one;
  a polygon wholly behind a sheet's plane does not release it, `RUGRATS_GLASSBEHIND=0` = off; write-notest room pieces
  release the glass they lie in front of where they overlap, `RUGRATS_GLASSWNT=0` = off; `RUGRATS_GLASSFIX=2` =
  release all, the first rule; `=3` debug: never release early, a reference for checks). A case's glass wall and the room floor piece it stands on sort as a tie; while the stick camera moved, the
  floor sometimes came after the glass and painted over it, so glass sheets went missing and popped back in
  (2026-11-12). Drawn last, the glass is still tested against the room depth (walls in front hide it) and is left out
  where ANY model stored a nearer depth (polygon bit `OID_GLASS`, D3D11 flag bit 31). GP0 log: `glass:` lines. One exception,
  **the player stays in front of fixed props behind them**: the scene renderer draws each room's props (list
  room+0x48) and its moving characters, player included (list room+0x4c, draw calls return to `80033a7c`); a big
  prop face (a tall curtain whose top is near the camera) can sort after the player standing in front of it and cut
  a piece out of him. The player's model ids carry bit 12 (`OID_ACTOR`); props whose object words +0x10..0x3f never
  change carry `OID_STATIC` (hooks.c `dcls_run` / `prop_still`), and such a prop's face clearly behind a stored
  player pixel is hidden; a face seen from above (1/z grows down the screen, at least `RUGRATS_FLOORK` = 2 x
  faster than sideways; the sign alone flipped on upright faces seen from the side) only when it is also more than
  `RUGRATS_FLOORGAP` (default 96 camera units; 0 = never, the old rule) behind: the game draws shadows and floors
  (the toy store soap) over a character's feet on purpose, but an armchair's armrest top painted a spike across
  Tommy's face. Polygon bit `OID_FLOOR` (D3D11 flag bit 30). The player is never hidden by this rule;
  other characters and props that move keep the game's order. `RUGRATS_ACTORFRONT=0` off / `1` default / `2` every
  character, prop and face (first try: lost shadows, Tommy stood on top of the soap). **Room over object**
  (`RUGRATS_ROOMOBJ=0` = off): room pieces and object faces share one sorted list, so at some camera angles a floor
  piece is drawn after an object face standing on it and paints over it (an armchair's skirt lost its lower triangle
  in single frames while the stick camera turned). A room pixel is now left out where a stored object pixel is
  nearer than it (room depth with its slope bias); it still stores its room depth. Plain depth, whatever the draw
  order. This also shows faces the game's order used to paint over although they are in front: the toy store
  stands' light-blue top (drawn early in the frame, then covered by the floor and the stand's other faces). The
  user decided that this top is correct and must show (2026-11-10). `RUGRATS_ROOMOBJSPAN=1` brings back the
  stricter rule that hides it: the object pixel must also not be nearer than the whole room polygon (nearest
  corner + room gap), since only polygons whose depth ranges overlap can tie in the sort. Where a room pixel
  paints, the object depth gets a room mark (model id 0, blend MAX with the room depth; with the span rule also
  MIN with the polygon's near limit) instead of a clear; `RUGRATS_ROOMOBJGAP` = its gap in camera units
  (default: the room gap `RUGRATS_DEPTHGAP`, 96, so an object face running into a wall shows the same strip whichever
  of the two is drawn first; with 0, the old value, pieces along the wall edge of the Mirrorland shelves blinked). Back-facing object faces (props drawn without face culling; some faces are wound backwards, e.g. a
  Mirrorland wall shelf's top) take part too (`RUGRATS_BACKSTORE=0` = off): they store their depth with the reserved
  model id 4089, which hides no object face, so a back-wall tile sorted after the shelf no longer paints over its
  end (it blinked in at the right screen edge while the stick camera turned). GP0 log: `backstore`; D3D11 / SDL_GPU
  flag bit 15 (`HWF_BACK`). Unsure depths stay out of this rule (2026-11-10, a handrail by the house stairs flickered through
  the wall while the stick camera turned): room pieces with a corner that has two room depths (write-notest) store
  the far one but use their near candidates for this rule (`RUGRATS_ROOMOBJWNT=2` default, `1` = far as before,
  `0` = they paint and clear the object depth); the game's 2D split midpoints also get the near average of their
  ends, so pieces split from such a corner count as unsure too (`RUGRATS_MIDNEAR=0` = old: far only); an object face uses its own model's depth on each corner, not the nearest
  point of any model on that pixel (`RUGRATS_OIDZ=0` = old; a handrail corner under Tommy's head took the head's
  depth). A polygon whose corners all share several model ids takes the
  newest (`RUGRATS_OIDNEW=0` = none, the old rule): above 60 fps one table generation holds 2-3 game frames and a
  model's id changes with the camera, so a face that stayed on the same pixels had two ids and lost the fix for
  that frame. Back-facing
  triangles (double-sided faces seen from behind, like that stand lid seen from below) store nothing and draw as
  before. Object vs object gap: `RUGRATS_OBJGAP` (camera units, default 24; the stored value is pushed back by room
  gap - object gap). D3D11: a TW triangle is its own run (colour draw `ps_to` with the depth + oz check, then an oz
  draw `ps_ow`, blend MAX); room runs use `ps_rt` / `ps_rh` / `ps_r` (skip those object pixels; near limit in vertex
  flags bits 16-28) and an oz mark draw (`ps_om` / `ps_omh`, blend MAX; with the span rule a second one, MIN, pass 3), fill runs get an oz
  clear draw (`ps_oc`; room runs too with `RUGRATS_ROOMOBJ=0`). GP0 log: `depth test+store`.
  **Flashlight in Tommy's hand** (Let There Be Light, `RUGRATS_FLASHSORT=0` = off): the flashlight is part of his hand, a
  separate model from his body, and the game's average-depth order could draw his diaper over the barrel. While he
  holds it all his parts count as one model (`flash_sort` in hooks.c), so the nearer face stays on top.
- **Sub-pixel 3D** (`subpixel` in `[video]`: 0 Off, 1 Near only = default, 2 On; F1 row "Sub-pixel 3D").
  Near only skips vertices deeper than SZ 16000 (`RUGRATS_SUBPXZ=<SZ>` changes the limit): separate meshes that
  meet in the distance can be up to a pixel apart, which the PS1's whole-pixel snap hides but exact positions show as
  a seam (e.g. water showing under the far wall in mini golf). On = every vertex; its seams are closed by the crack
  fill: opaque scenery faces (not world objects, every corner a sub-pixel GTE point) grow outward by 3/8 native px,
  ramped in from depth 4000 to 8000. `RUGRATS_SUBPXGROW=<d 1/256 px>,<z0>,<z1>` (`0` = off). Since 2026-11-11 the
  face's OUTLINE grows (`grow_ring`, `RUGRATS_GROWPOLY=0` = old corner moves): every outer edge moves out by d along
  its whole length; a corner whose two moved edges would meet more than 2d away is cut flat (bevel) instead of a
  spike. A quad grows as one outline, cut along its diagonal so both halves share the cut points (`clip_side`); each
  half takes colour, depth and texture from its own triangle's planes (`tri_attr`). Drawn hi-res only as a fan;
  native VRAM keeps the game's polygon. The old rule moved a thin strip's sharp tip by d in x and d in y, which
  tilted the strip's long edge instead of moving it: blue cracks between far ground strips stayed open. Hi-res-only
  pieces (grown / reprojected) carry `zs` > 0 (their source triangle's depth slope): the CPU renderer skips its
  "zero area at whole native pixels" rejection for them (thin pieces were dropped there: 1-pixel slits) and uses
  `zs` for its slope bias. Debug: GP0 log `grow: tri n k corners`, `RUGRATS_TRIDBG=<hi-res x>,<y>` (CPU renderer:
  every triangle touching that pixel, its edge values and texel). The GTE also computes each
  projected vertex from the unrounded camera-space x/y/z with an exact divide and records the fraction the PS1
  drops (1/256 px), keyed by the packed screen X/Y word. When a polygon packet's vertex word matches a projection
  from this or the last frame, the shadow draws it at that sub-pixel position. Removes the wobble/jitter at 2x-4x;
  native VRAM stays exact. 78-99% of 3D vertices match (misses are 2D/HUD or words the game edits).
  **Split midpoints** (`RUGRATS_MIDSUB=0` = old): the game splits near polygons in 2D (`800120fc` / `80011854`) and
  rounds each edge midpoint to a whole pixel, so a split edge sits up to half a pixel off the same edge of the
  unsplit neighbour (a T-junction). At hi-res that opened thin cracks where the scene behind showed through (a seam
  down the pillar wall by the house boxes, a dashed line on the teal wall by the stairs). `subpx_mid` now gives the
  midpoint the exact average of its two ends as drawn (their sub-pixel positions where they have one). Side effect:
  textured split walls line up better (toy store brick mortar no longer steps at split edges). Needs Sub-pixel 3D on.

**GPU renderer** (`renderer=1` in `[video]`, default; used at every internal resolution including 1x; F1 row "Renderer"; `RUGRATS_RENDERER=0/1`;
`runtime/gpu_d3d11.c`): the hi-res VRAM is a D3D11 render target (RGBA8, 5-bit values / 31, mask bit in alpha)
instead of the threaded software shadow. Every polygon, sprite, line, fill and upload is drawn into it by a pixel
shader that does the PS1 texel / CLUT / texture window / shading / dither logic, reading textures from a copy of the
native VRAM (R16_UINT, dirty rows re-uploaded at each flush). Draws are batched; a native write into an area that
batched draws still read flushes first. Semi-transparency modes 0/1/3 use dual-source blending (opaque texels stay
opaque); mode 2 (subtract) draws twice (opaque texels, then reverse subtract). VRAM copies are GPU copies.
Not emulated on this path: the mask check bit (logged once if the game uses it). Falls back to the CPU renderer
without D3D11 or when the target can't be created. The F1 menu and test shots read the target back (slow, fine there).
Measured 2026-11-06: cost no longer depends on the internal resolution (4x and 9x the same, ~2k vertices per
frame, GPU time negligible); CPU-side frame time ~20-30% lower than the CPU renderer. Output matches the CPU
renderer except edge/texel rounding (0.1-3.7% of pixels, mostly polygon edges). `RUGRATS_GPUSYNC=1` waits for the GPU
each present and logs flushes / vertices per present.

**Native copy only where needed** (2026-11-07, GPU renderer only): the exact 1x VRAM on the CPU is no longer drawn
for every primitive. It is only needed when the game reads pixels it drew (as a texture / CLUT, a VRAM copy source or a
VRAM->CPU read); Rugrats only samples a small patch at VRAM 0,0 in a few levels. Primitives are rastered on the CPU
only inside "hot" rectangles (seeded with 0,0-15,31, plus any area caught being read at run time, max 16, then it
falls back to the full copy). Areas drawn only on the GPU are tracked in 16x16 tiles; a read of one first copies the
pixels back from the GPU target. Save states and renderer / resolution changes copy everything back first. The
emulated GPU drawing time is charged exactly as before, so game timing is identical (checked: screenshots identical
to the full copy in boot/menus/hub and the 5 levels that read the patch). `RUGRATS_NONATIVE=0` = old full copy,
`=1` = none (debug, reads see stale pixels), `RUGRATS_NATIVELOG=1` logs reads of GPU-only pixels.

Measured 2026-11-06 on a Ryzen 7 5800X3D (14 workers), house hub while walking, unpaced with `RUGRATS_NOPRESENT=1`
(CPU side, worst of the run): 4x ~8.5 ms per frame (~115 fps), 6x ~16 ms (~60 fps), 9x ~33 ms (~30 fps). Quiet
moments are much faster (4x ~1.9 ms). Above 4x the raster workers are the limit; the auto frame rate lowers fps. In a window the real limit is the display
(DWM frees a buffer once per refresh). Older numbers (4x ~11 ms, "about 90 fps") are obsolete.

**Frame overlap** (`overlap=1` in `[video]`, default off; F1 row "Frame overlap"): at 2x-4x each present shows the
frame from the previous present, so the raster workers finish it while the game runs on (only a partial wait up
to that frame's queue mark). If anything queued or written since then touches that frame's display rect (a
drawing area, fill, upload or copy overlapping it, e.g. single-buffered screens), it drains and shows the current
frame as before. Costs one frame of latency; worth it only above the display rate or on slower CPUs.

## Status

Working: boot, loading, controller, menus, cutscenes, gameplay, CD/XA streaming, memory cards,
widescreen (GTE), high frame rate, D3D11 vsync'd presentation, F1 options menu.
2D in widescreen: stretched by default; Display page "Stretch 2D" Off keeps it at 4:3 (see below), movies included.
Not done yet: pictures uploaded straight into VRAM outside movies (the white boot loading screen, .BS stills) stay
stretched with Stretch 2D Off. (MDEC is done: the THQ / Nickelodeon / n-Space logo movies and the .BS still screens play.)

Widescreen (Display page, ini `[video] widescreen`: 0 Off, 1 = 16:9, 2 = Fill screen, 3 = 21:9): the GTE squeeze, the
culling limits and the 2D squeeze all follow the shown shape (host_common.c `frame_aspect`), so a wider picture shows
more of the world. Fill screen takes the window's shape, between 4:3 and 21:9; wider than that the levels end inside
the picture. At 21:9 turn Stretch 2D Off, or the HUD is 7/4 too wide. A scene can ask for less than the chosen shape
(`hooks_max_aspect`). Tests: `RUGRATS_WINSIZE=<w>x<h>` sets the window.

Stretch 2D (Display page, ini `[video] stretch2d`, default 1 = On, `RUGRATS_STRETCH2D=0/1`; widescreen + GPU renderer
only): the PS1 picture is shown stretched to 16:9 and the GTE squeezes the 3D world by 3/4 to make up for it, so 2D
(HUD, menu text, hint screens) is 4/3 too wide. With Off, the D3D11 vertices of the game's HUD layers are pulled toward
the screen centre by the same amount, so 2D keeps its 4:3 shape while the world stays 16:9. The game draws each frame
in 6 layers, each started by its own DRAWENV packet at fixed RAM addresses (hw.c `layer_env`): 4 = backdrop (sky),
1 = world, 2 = HUD / text / full 2D screens, 3 = menu button icons. Layers 2 and 3 are squeezed; on frames without
room geometry (title, menus, loading screens: fewer than 64 GTE room points, `gte_world_n`) every layer is squeezed and
the sides are painted black (plain 4:3). The menu button icons (3D models, `8003f934`) are then projected without the
GTE squeeze instead of being moved outward. Native VRAM is never changed. Movies (logo movies, title attract demos,
credits; MDEC pictures uploaded straight into VRAM) are shown 4:3 with black bars while the movie player `8008b448`
runs (hooks.c `hooks_max_aspect`; `RUGRATS_FRAMELOG=1` logs each aspect change). `RUGRATS_LAYERLOG=<first>,<last test frame>`
logs every list packet with its layer and each frame's room point count.

## Debug

- `RUGRATS_HIDDEN=1`: no window, no sound device, below-normal priority (Windows), so test runs don't get in the way.
- `RUGRATS_TEST=<frames>,<every>` — unpaced run, writes `shots/fNNNNN.bmp` and VRAM dumps, auto-presses START.
- `RUGRATS_TRACE=1` — per-30-frame loop address + CD commands in `rugrats.log`. `=2` CD registers, `=3` pad/IRQ,
  `=4` frame rate / game speed / time-step stats every 2 s.
- `RUGRATS_FPS`, `RUGRATS_OC`, `RUGRATS_STEP` override the ini; `RUGRATS_SCRIPT=<start-until>,<walk-after>` and
  `RUGRATS_TESTBTN=<hex>` steer the test input; `RUGRATS_PADLOG=1` logs unusual pad exchanges.
- `RUGRATS_MENU=<frame>` (test mode): opens the options menu at that frame, steps through it, writes
  `shots/menuN.bmp`. Tests never write the ini unless `RUGRATS_MENU_SAVE=1`.
- `RUGRATS_XINTEST=<from>:<to>:<hex>,...` (test mode, Windows): replaces the controllers for the menu code: XInput
  buttons `<hex>` (80 = R3, 40 = L3, 400 = PS, 2000 = B) held from read `<from>` up to read `<to>`, one read per frame.
- `RUGRATS_PACED=1` (test mode): keep real-time pacing and vsync instead of running unpaced.
- `RUGRATS_SWITCH=<t60>:<internal>:<renderer>,...` (test mode): change internal resolution / renderer live, like the
  F1 rows (e.g. `7200:4:1,7300:1:0` = 4x GPU, then 1x CPU).
- `RUGRATS_GDI=1`: skip D3D11, present with GDI.
- `RUGRATS_DSLOG=1` logs Sony controller scan, connect and button changes; `RUGRATS_NODS=1` turns the
  native Sony reader off (`runtime/pad_dualsense.c`, Windows HID, rescans every 2 s).
- `RUGRATS_AUDIOLOG=1` every 2 s: audio pushes, device underruns/drops, queue, CD stream, clipping, presents;
  `RUGRATS_WAV=1` writes the SPU output to `audio.wav`. Audio gaps (device underruns / dropped buffers, each one an
  audible pop) are always logged as `audio gap: ...` (at most one line per 2 s).
- Sound debug: `RUGRATS_OUTWAV=<file>` raw stereo exactly as sent to the sound card (after rate control, before the
  volume); `RUGRATS_SPUSTEM=<file>` per-voice output (24 x int16 per 44.1 kHz frame); `RUGRATS_SPUPOP=<n>` logs
  per-voice sample jumps bigger than n; `RUGRATS_KOFFLOG=1` key-offs and key-on retriggers with level + ADSR;
  `RUGRATS_ADSRLOG=1` every ADSR register write; `RUGRATS_SPUKEYLOG=1` every key-on (voice, sample address, pitch,
  caller); `RUGRATS_SPUVOICES=<n>` every n vblanks the sounding voices (sample, pitch, volumes, envelope level).
- `RUGRATS_OVERLAP=0/1` overrides `overlap`; `RUGRATS_NOPRESENT=1` skips the final D3D Present (measure the CPU
  frame limit; nothing is shown). `RUGRATS_PROF` now also prints `late NN%` (frames shown via overlap).
- `RUGRATS_WIDECULL=0/1` overrides `widecull` (portal culling widened to 16:9, default on);
  `RUGRATS_CUTPROPS=0` turns off the cutscene-prop list (hooks.c `cutscene_prop`: while a streamed cutscene runs,
  the listed props keep the original 4:3 object cull, e.g. the prop beside the fridge that the fridge door swings
  through in Let There Be Light); `RUGRATS_OBJCULLLOG=1` logs objects whose cull differs between 16:9 and 4:3
  (object pointer in s0, world position at +0x18); `RUGRATS_OBJHIDE=<hex obj>` culls one object (debug);
  `RUGRATS_OBJCULLALL=1` logs every object sphere test, `RUGRATS_CHUNKLOG=1` every room chunk box test (debug);
- `RUGRATS_NEARSIDE=0` turns off the widescreen near-side rule (default on): the game hides any object whose centre
  is closer than the projection distance; in 16:9 big props beside the camera (kitchen counter) then vanished at the
  screen edge, so objects whose centre is outside the 4:3 view go to the normal sphere test instead. Their faces with
  a corner at the lens are skipped (`RUGRATS_NEARFACE=<SZ>`, default 48, 0 = keep), and the whole object is hidden
  while most of its faces are at the lens (camera inside it). `RUGRATS_NEARLOG=1` logs it all (debug);
- `RUGRATS_OBJLENS=0` turns off the object lens rescue (part of "Fix model sort glitches", so it also needs Sub-pixel 3D
  and Hide objects behind walls; default on, 2026-11-26): a prop right beside the camera (the
  hub's navy sideboard with the stick camera next to it) has corners behind the lens; they project mirrored or pin at
  the GTE's screen limit, so the game's 2D winding test dropped faces that really face the camera (its top and side
  vanished, the wall showed through). Such a dropped face is now tested with its corners' true 3D points (faces the
  camera, something left after clipping at the lens) and passed on; the renderer draws it from those points, clipped
  at the lens, so the model fills to the screen edge. `RUGRATS_PINNEDBIG=0` (or the row Off) = old rule for the drawing side: a
  triangle with pinned corners too big for the PS1 GPU was always dropped; now only when its true shape covers the
  view centre (the tree trunk at the lens over Angelica in mini golf stays as before). Debug: `RUGRATS_OBJLENSLOG=1`
  (2 = every dropped object face), `RUGRATS_OBJTRACE=<hex obj>` (every face setup of one object);
- `RUGRATS_PAIRCULL=0` turns off the back-to-back panel fix (default on): signs built as two flat double-sided panels
  facing opposite ways (Reptar 2010 "L&K") are drawn one-sided, so each side shows only its own panel instead of a
  mix of both (half mirrored). `RUGRATS_PAIRLOG=1` logs the panels found (debug);
- `RUGRATS_PORTALPAD=<px>` (default 64, 0 = off): the room/portal test 80033278 gets this many px of slack around its
  parent rect when that rect is the whole screen (portals seen directly; nested levels unchanged), so geometry in
  front of a doorway (door jambs) no longer pops in at the screen edge. `RUGRATS_EYEOUT=0` turns off the
  eye-outside-room rule (default on: when a scripted camera, e.g. the space station elevator, sits outside the
  camera room's box, that room's portals pass with the whole screen rect, so the rooms next to it are not cut down
  to their portal's outline). `RUGRATS_OVERWALL=0` turns off the eye-over-the-wall rule (default on: while the
  right-stick camera's eye is above a portal's top edge, e.g. tilted high over the hedge maze, that portal keeps its
  parent rect, and a failing one still passes when it is within `RUGRATS_OVERWALLDIST` units of the eye in x/z
  (default 4096) or its room's box is on screen, at most 24 per frame; the game's own camera never triggers it).
  Only in the levels with a gap colour (the hedge maze; `RUGRATS_OVERWALL=2` = every level, debug): in the house the
  eye above the stairway portal let the whole upstairs pass and the picture broke into long lines.
  Also in Reptar 2010 (looking down past a corner building, the street around the corner showed black).
  Reptar 2010 also draws room and prop back faces in every frame (the facades have no backs or roofs; seen from
  the high stick camera the buildings read as solid boxes) and its black clear colour (missing roofs, past the
  level edge) is building blue 28,28,58; the low-wall rule (`RUGRATS_LOWWALL`) runs there too (rooms whose box is on
  screen pass even when their doorway does not, with the rect of that box only, not the whole screen, which broke the
  park; checked pixel-identical to forcing every room on)
  Draw packet ring (all levels): the game builds a frame's packets and ordering table in one ring with no overflow
  check (its own: 280 KB at 0x80193E50; next-free pointer 0x800DE3B0, +4 start, +8 end). A frame past the ring
  corrupts its own list ("DMA2 list loop" in the log, then a crash; Reptar 2010 with the extras reached 272 KB).
  Guest RAM is 8 MB here (the PS1's 2 MB + an extension the game never touches; exports hold the first 2 MB only,
  save states since 2026-11-18 also the ring, field `cpu.ram_ext`, because right after a load the game re-sends the
  previous frame's lists and they link into the ring; for older states without it those first-frame sends are
  skipped, `dma2_stale` in hw.c; before this fix every load drew one frame from stale ring memory, "DMA2 list loop",
  sometimes a screen full of lines) and at every frame start the ring is moved to 0x80200000, `RUGRATS_BIGRING` KB long (default
  2048, max 5120; 0 = the game's own ring). This includes a game ring the hub allocated in the Hub World heap
  extension at 0x80700000 (before 2026-11-28 that one was never moved: 122 KB, and a wide family-room / yard view
  overflowed it). Safety limits, scaled to the ring: back faces only while the frame is under
  `RUGRATS_PKTBUDGET` KB (1280; own ring 128), the extra-room rules pause 2 s after a frame over `RUGRATS_PKTROOMS`
  KB (1536; 200), past `RUGRATS_PKTHARD` KB (1792; 250) further room/object faces are dropped (0 = off).
  `RUGRATS_PKTLOG=1` logs each frame's use, each list send and the ring move. Saves made with this build point the
  ring into the extension, so older builds must not load them. (`RUGRATS_BACKFACEALL=0` / `RUGRATS_TREEBACK=0` / `RUGRATS_GAPCOLOR=0` = off).
  In those frames, in levels with a gap colour (the hedge maze), room faces seen from behind are drawn too (the far
  sides of the hedges; `RUGRATS_BACKFACE=0` = off, `2` = every level; such a face only shows where nothing near it is
  already drawn: its depth is pushed back by four depth gaps, so it can't paint over the front of the same wall, ledge
  or prop, e.g. black bars along the Reptar 2010 balconies, a grey bar at a storefront; `RUGRATS_BACKZ=0` = off,
  `=<n>` = n gaps) and the background clear takes the level's gap
  colour (hedge tops the game never
  modelled; Grandpa's Teeth = dark hedge green; `RUGRATS_GAPCOLOR=<rrggbb>` = that colour everywhere, `0` = off; the maze's
  night-purple out-of-bounds colour is canopy green in every frame).
  `RUGRATS_LOWWALL=0` turns off the low-wall rule (default on, same levels: passing portals keep the whole screen
  rect and rooms whose box, or the box of a room up to 6 doorways past them, is on screen pass, up to 12 rooms a frame, so rooms seen over a hedge are not cut to their
  doorway's outline). In the same levels back faces are drawn with the game's camera too: `RUGRATS_BACKFACEALL=0`
  = room back faces only with the stick camera over a wall (as before), `RUGRATS_TREEBACK=0` = no prop (tree) back faces.
  Those extra rooms are mostly behind nearer walls, so in the same levels the D3D11 renderer asks the GPU which
  room geometry chunks and objects are hidden (occlusion queries of their bounding boxes against the room depth,
  answers a frame late; unknown = visible, 30 frames visible after the last visible answer) and skips the hidden
  ones: `RUGRATS_OCCL=0` = off, `RUGRATS_OCCLCHUNK=0` / `RUGRATS_OCCLOBJ=0` = only that kind off,
  `RUGRATS_OCCLSYNC=1` = wait for each answer (repeatable tests), `RUGRATS_OCCLLOG=1`.
  **Extended View Distance** (F1 Enhancements, ini `[video] view_ext`, `RUGRATS_VIEWEXT`): 3 Full (no
  limit), 2 Medium (default since 2026-11-18: Full costs ~2x the CPU in long Reptar 2010 streets for little picture), 1 Short, 0 Off. The low-wall and over-wall rules only bring in or widen a room whose box lies
  within 12000 (Medium) / 6000 (Short) units of the camera eye; Off = no extra rooms (the game's own culling).
  The game's own room passes are never changed. Fewer extra rooms = fewer polygons; the far side then can be
  missing again (sky / gap colour over far hedges, far Reptar 2010 streets). `RUGRATS_VIEWDIST=<units>` overrides
  the distance (0 = no limit), `RUGRATS_VIEWDISTLOG=1` logs rooms left out.
  `RUGRATS_PORTALLOG=1` logs each test (with the frame number);
  `RUGRATS_WSX=<num>,<den>` changes the widescreen squeeze (debug: `1,2` makes leftover 4:3 culling obvious).
  `RUGRATS_WSIR=0` = hardware x clamp in widescreen (by default, points more than 32767 units to the side are
  projected from their real x in 16:9, so far scenery in the extra side strips is not squashed).
- `RUGRATS_SUBPX=0/1/2` overrides `subpixel`; `RUGRATS_SUBPXAMB=0` turns off the same-pixel check (two different
  points stored on one screen position in a frame get no sub-pixel position); `RUGRATS_SUBPXLOG=1` logs the match rate and a fraction histogram.
  Such a shared pixel keeps each kind's own position too: a wall polygon takes the wall point's (the near or far one,
  whichever depth it uses), an object polygon the object point's, and wall pieces scale the crack fill by their own
  depth. Before, a wall corner that a character's or a far wall's corner landed on lost its position in single
  frames and the whole piece jumped up to a pixel (castle wall bricks twitching while the camera or Angelica turns).
  `RUGRATS_SUBPXCLS=0` = old behaviour. Object points also keep one position per model (head, body, arms are
  separate models).
  Exact positions: most vertices don't need the pixel match at all. The game stores each projected point (`swc2`, or
  `mfc2` + `sw`) into a vertex buffer or the scratchpad and copies it into its packets with `lw` + `sw`. The
  recompiler tags those stores (`gte_swc2_sxy`, `gte_mfc2_sxy`, `tag_ld[]` + `subpx_tag_cp`): the stored word carries
  its point's fraction, copies of the same value keep it, and the GPU DMA reports which RAM word each packet word came
  from. A packet vertex whose word is still the tagged value uses that point's own position (about 90% of corners in
  mini golf). The rest (split midpoints, other writes) use the pixel table. This stops the jitter where two points of
  one model shared a pixel (Angelica's hair and face). `RUGRATS_SUBPXTAG=0` = pixel table only.
  The RAM tag table (`subpx_at`, 128K slots) probes up to 4 slots per address and never overwrites a live tag of
  another address while a free or stale slot is there; direct-mapped, ~25k live tags per 300 frames were evicted and a
  near wall vertex lost its tag in single frames (its splits fell back to 2D midpoints: the wall flickered while
  standing still). `RUGRATS_TAGPROBE=1` = direct-mapped; `RUGRATS_SUBPXLOG=1` also logs the eviction count.
  Only the lw / sw instructions in `recomp/tools/tagsites.txt` carry the tag (on every one it cost ~8% frame time;
  listed: ~3%). To refresh the list: build with `RECOMP_TAGALL=1`, play / run saves, and collect the
  `TAGSITE <lw> <sw>` lines from `rugrats.log` (lw 0 = register from mfc2).
  Split points: the room renderer splits near polygons in 2D (hooks.c 800120fc / 80011854, `subpx_split`). With
  perspective textures each split point is placed where the edge's 3D midpoint projects, `A + (B - A) * wa / (wa + wb)`
  (w = 4096/z; the near half of an edge covers more screen), with depth `2 wa wb / (wa + wb)`, because the game gives
  it the average texture coordinate of its ends. The 2D midpoint made split pieces disagree with the unsplit wall next
  to them: bricks and cap jumped out of line when the camera turned far enough for the game to split the near wall.
  `RUGRATS_PERSPMID=0` = 2D midpoints. The hook tags the split registers (exact ends from the caller's tags), and
  0x80010e14-0x80012820 (`TAG_RANGE` in recomp.py) tracks every lw / sw and register move, so the copies keep them.
  Each tag also carries its point's exact depth (GTE `SXZ`, split points their own), so nested splits never read
  depth from the shared pixel table (two game frames per refresh share pixels there), and perspective weights use it
  (`RUGRATS_PWTAG=0` = pixel table). Tag offsets are 32-bit: near the camera nested split points move hundreds of
  pixels, and a 62 px limit dropped them in single frames (the near wall jumped as the game re-split it). Every split
  point of the frame is also kept by its packed screen value (`mid_h`), so a copy the tracking misses still finds it.
  Texture coordinates: the game rounds split points' texture coordinates down to whole texels ((a+b)>>1, 80011a28);
  the hook on 80011a28 keeps the exact fraction per split point (`subpx_split_uv`, `RUGRATS_SPLITUV=0` = off) and
  exec_poly adds it under perspective textures. Pairing (`RUGRATS_SPLITQ=0` = old: last position split only): near
  walls are split in two levels (4x4 pieces) and the game runs all five position splits (parent, then its four
  children) before the five texture splits, so "last only" gave the parent's fractions to the last child's points
  and dropped the rest (panel edges kinked at the screen edge while walking, space station, 2026-11-13). Both splits
  of one quad run with r2 = its primitive in the packet buffer (the parent and its first child share one), so a
  texture split takes the oldest waiting position split with the same r2 (else the one just before). Fractions are
  keyed by position AND the game's rounded uv word: neighbouring quads split their shared edge at the same point
  with other texture coordinates (mirrored tiles). The table has 4-way buckets (two frames of split points; single
  slots lost entries). Checked with a planarity test (uv vs 3D points per quad): no quad worse, hundreds better.
  Debug: `RUGRATS_POLYID=1` (CPU renderer) paints each polygon one flat colour, the GP0 log prints `#<n> <colour>`
  and, for perspective polygons, `persp <w per corner, t = from the tag> uv ...`;
  a `RECOMP_WATCH=1` build logs stores to `RUGRATS_WATCH=<hex address>` during GP0-logged vblanks.
- `RUGRATS_RES=<1..9>` internal resolution, `RUGRATS_THREADS=<n>` shadow raster threads,
  `RUGRATS_PROF=1` logs per-frame timing (main thread, readout, present, waits on workers) every 300 frames.
  `RUGRATS_SLOWLOG=<ms>` logs each frame over that long as game / convert / show ms; `RUGRATS_DMATIME=1` the time
  spent sending draw lists; `RUGRATS_LATENCY=<1..3>` frames DXGI may queue ahead of the display (default 1);
  `RUGRATS_SAMPLE=<s>` samples the main thread after that delay into `samples.txt` (map with an unstripped link).
- `RUGRATS_FLIPLOG=1` logs every display flip (vblank, cycles) and every present (real ms, flips so far, vblank,
  cycles): shows how long each game/movie frame stays on screen. `recomp/tools/emuref/movieflips.lua` logs the same
  in PCSX-Redux (vsyncs where the picture changes).
- `RUGRATS_MDECLOG=1` logs MDEC commands and why each movie ended; `RUGRATS_PEEK=<hexaddr>,<words>` logs up
  to 16 guest RAM words whenever they change (checked per vblank). `RUGRATS_PEEKF=<hexaddr>,<words>` logs them at
  the start of every game frame (with the frame number and ticks), for high-fps motion checks.
- `RUGRATS_MOVERSMOOTH=0` turns off platform smoothing (default on: elevators and moving platforms, which the game
  moves in fixed 1/30 s steps, glide between those steps at high fps). `RUGRATS_TIMERLOG=1` logs every 1/30 s timer
  callback the game fires (frame, object, callback).
- `RUGRATS_LIGHTFIXES=0/1` sets the "Let There Be Light" Fixes option (Enhancements); `RUGRATS_FANSTILL=0` /
  `RUGRATS_NIGHTFURN=0` / `RUGRATS_HEDGELEAVES=0` / `RUGRATS_KITCHENARCH=0` turn off only its fan / furniture / hedge leaves /
  kitchen arch part (`RUGRATS_ARCHLOG=1` logs the arch load and first draws). `RUGRATS_FANLOG=1` logs every spinning-prop update
  (level, object, model, speeds, angles); `RUGRATS_NIGHTCLUT`, `RUGRATS_NIGHTDBG`, `RUGRATS_NIGHTLOG` are the furniture
  part's debug switches, `RUGRATS_NIGHTPOWER=0` keeps it dark after the power comes back in the ending
  cutscene, `RUGRATS_NIGHTFRIDGE=0` keeps the fridge's inside dark until then (see "Let There Be Light" Fixes).
  `RUGRATS_NIGHTFIND=<hex colour, e.g. 164ab8 from a GP0 log's 20164ab8>` logs every db 12 model drawn whose colour table
  or flat faces hold that colour (object, model id, position, all its colour words): finds the model for a bright face.
- `RUGRATS_AISMOOTH=0` turns off companion smoothing (default on: characters the game updates in a 1/30 s timer, like
  Chuckie following Tommy, get their running animation, position and heading drawn in between those updates at high
  fps; only the picture changes, the game's own state stays exactly as it was). `RUGRATS_AISMOOTHLOG=1` logs each
  smoothed draw.
- `RUGRATS_EYEBLINK=0` lets the characters' eye blink run once per game frame (default: at the original 30 Hz game
  rate, so blinks keep their length and frequency at high fps).
- `RUGRATS_NCLIPFIX=0` culls faces by whole-pixel screen area like the hardware (default, with sub-pixel 3D on: a face
  seen nearly edge-on uses its exact area, so thin faces such as the floor lamp's base don't blink in and out at high
  internal resolution). `RUGRATS_MTC2TAG=0` stops screen positions moved into the GTE with `mtc2` from keeping their
  sub-pixel position (needed by that fix).
- `RUGRATS_MOVIE=<n>` plays movie n (0 THQ, 1 Nick, 2 n-Space, 3-5 attract demos, 6 credits) in place of the
  first boot movie. `RUGRATS_POKE=<vblank>,<hexaddr>,<hexval>[;...]` writes guest RAM once (debug).
- `RUGRATS_LEVEL=<db>` boots straight into database (level) 1..31: the hub (db 1) runs for 30 vblanks, then
  `0x800C4918` (the level loop's exit variable, gp+0xa98) is set to <db>, exactly what the game's door message
  (`800771d4`) does, so the hub tears itself down and the main loop loads <db> (hooks on `80018c38` / `8006ee14`,
  `hooks_level_vblank`). The log shows `level: run db N` each time a database's level loop starts.
- `RUGRATS_GP0LOG=<vblank>` (or `<first>-<last>`) logs every GPU drawing command during that vblank (or range) (with drawing area, offset, texpage), plus
  each DMA2 list start (`dma2 list from <addr> (ra ...)`, one per DrawOTag) and packet address (`pkt <addr>`).
- `RUGRATS_RCAMEXACT=0/1` (default 1): the right-stick camera's rotation is rebuilt from the exact (unrounded)
  eye-to-target direction after the game's LookAt (`800211e8`), instead of from whole-unit eye and target. With
  whole units the direction zigzagged ~0.01 degrees frame to frame while walking or while the eye settled, shifting
  the picture a pixel back and forth (thin door frame edges flickered). `RUGRATS_RCAMLOG=1` also logs `rcame` (eye,
  distance, frame time) and `rcamm` (game's matrix vs ours).
- The game's MemAlloc failure (break at `80021948`) now logs the game's own message, the caller and the file id.
- `RUGRATS_BENCH=<settle>,<measure>` (60 Hz frames): unpaced run that waits for the target level's gameplay
  loop, settles, records the real time of each presented frame for <measure> frames under a fixed walk/turn
  script, saves `shots/bench_dbNN.bmp`, appends a row to `bench.csv` (or `RUGRATS_BENCH_OUT`) and exits
  (code 0 ok, 3 = gameplay never started within `RUGRATS_BENCH_TIMEOUT`, default 30000).
- `RUGRATS_GPUSYNC=1` waits for the GPU after each present (GPU renderer) so frame times include GPU work. Every
  1000 presents it also logs draw runs per present by depth mode and the run-merge triangle tests.
- `RUGRATS_RUNMERGE=0` (GPU renderer): old draw batching (a draw joins only the run right before it; object-sort
  triangles one run each). Default 1 merges draws that cannot touch the same pixels, which removes most render
  target switches (identical picture). `RUGRATS_RUNLOG=<n>` logs the run list of the first flush with at least n runs.

## Per-level performance test

`python -I recomp/tools/bench.py run` boots the build into every database (0-31), measures each, and writes
`bench/<date-time>/` at the project root (outside `build/`, so results stay comparable across builds):
`results.csv`, `report.md`, `shots/` (one screenshot per level and config, to check the level really loaded),
`logs/`. Options: `--configs gpu:4,cpu:4,gpu:9` (renderer:internal), `--levels 0-31` or `2,5,7-9`, `--fps`,
`--settle`, `--measure`, `--exe` (e.g. the test build), `--present` (real presentation instead of skipping the
final Present), `--baseline <old results.csv>` (adds +/-% per level). Compare later:
`python -I recomp/tools/bench.py report <new results.csv> <old results.csv>`.

How it stays usable in future builds: it only uses env vars and two hooks on fixed guest addresses (the disc is
fixed, so addresses don't move); nothing depends on the host code layout. If a future change breaks a run, the
row says `timeout`, `crash(code)` or `hang` instead of the numbers, and the log/screenshot show where it stopped.
Each run takes ~30-40 s (boot, level intro, 5 s settle, 30 s measure, all unpaced); 32 levels x 3 configs ~1 h.
Run nothing else heavy meanwhile. `contact_<config>.png` = one thumbnail per level, the quickest check.

Level names in the report come from the game's own table. The default `--levels playable` runs 28 databases;
these 4 are skipped (`--levels all` runs them anyway), because the released game can't play them from the hub:
- 0 Menus: no level loop (always `timeout`). The menus' database also holds a small level of its own (LEVEL00, the
  "Animation Testing Database"), which the port restores for Level Select (see "Level Select").
- 8 Ice Cream Mountain: a cut level whose files (LEVEL08.BIN/.COL, DB08A.RAW, DB08LP) come from an older version of
  the game's tools; the released loader (`8002a208`) reads them as garbage (room table past the end of RAM, black
  screen). The port converts them from the player's disc when db 8 is requested (`icecream.c`, see "Level Select");
  the bench still skips it by default because its numbers are not a released level's.
- 19 Be Bad: a cut level. Its file-table slots (table `0x800B2C40`, 8 bytes per id: sector, size) are zeroed, e.g.
  id 453 = LEVEL19.BIN, so the loader reads stack junk as the size and MemAlloc fails. Most of its data IS on the
  disc, orphaned, in `DATA/DB19/` (LEVEL19.BIN/.COL, DB19A.RAW, DB19ANM, DB19LP, TEXPOS; no MOD/FRM/ROT/HIE, SFX or
  voice). With the slots filled and models borrowed from another level it loads and renders (see HANDOFF Session
  log 2026-11-24 "Be Bad").
- 22 Unused House: a cut house level (the living room, front room and closet) that nothing in the released game
  enters. Its FRM / ROT slots (ids 328 / 360) are zeroed, so from the hub it fails to load. The game's name table
  calls it Multiplayer Golf and its camera table gives it the multiplayer camera, but the menu's Multiplayer
  Golf plays the 9 holes (23-31), which are benchmarked as single levels. The port restores it for Level Select
  (`db22_restore`, see "Level Select").
Toy Palace (6) has a short black stretch (~4 of 37 sampled frames) when the scripted walk triggers something; it
happens at native 1x on the CPU path and with or without the widescreen cull hook, so it is not a renderer bug
(probably an in-game fade). Baseline: `bench/2026-11-06-baseline/` (see its report.md). Run-to-run noise:
mostly within +-2% per level, a few up to ~6-9%; treat per-level changes under ~5% as noise.

## Memory card (the game's own Save Game / Load Game)

Standard 128 KB card image `saves\card1.mcd` (runtime `memcard.h`, BIOS file API in `bios.c`). Save from the
pause menu ("Save Game?"), load from the title menu ("Load Game") or the pause menu; 15 games per save file.
- **Fixed 2026-11-06:** saving said "Creating save game file failed" and Load Game showed no games. The game's PsyQ
  `firstfile` (`8009ac98`) walks the BIOS kernel device table in low RAM (pointer at `0x150`, size at `0x154`,
  0x50 bytes per device) to patch the "bu" device before calling the BIOS; the HLE BIOS left it empty, so the
  game never found its own file. `bios_init` now builds a table (tty, cdrom, bu) at `0x80007000`. Cards written
  before the fix hold a save file with only its 512-byte header (no games): just save again, it is reused.
- **Test:** `python -I recomp/tools/memcard_test.py` (4 runs in `build/mctest` with a fresh card: save new file,
  load, save a 2nd slot, overwrite; checks the BIOS trace, the game's own output and the card image; screenshots
  in `shots_N`). Passed 2026-11-06.
- Debug: `RUGRATS_MCLOG=1` (every card/event BIOS call with arguments, file names, results),
  `RUGRATS_GAMELOG=1` (the game's own debug printf to stdout), `RUGRATS_INPUT=<t60>:<hex buttons>[:<frames>],...`
  (scripted pad input for tests, replaces the default script; bits: start 8, up 10, right 20, down 40, left 80,
  triangle 1000, circle 2000, cross 4000, square 8000).

## Quick save / quick load (save states)

F5 saves, F7 loads, F6 picks the slot (1-4); the F1 menu has "Save slot", "Quick save" and "Quick load" rows for
pads. A box in the top-left corner says what happened. Files: `saves\rugrats_slotN.state` (~4 MB, written to a
.tmp file first, then renamed, so a crash never leaves a half-written slot). Memory card saves are separate and
unaffected. `runtime/savestate.c`.

- **Where you can save:** in gameplay only (any level, the house, golf). The request runs at the start of the next
  game frame; in menus, cutscenes, movies or the pause screen it answers "Can't save here". Loading works
  anywhere, also right after starting the game (title screen); during boot movies it waits until they end.
- **How it works:** the guest runs as native C calls, so the host call stack can't be saved. A save is only taken
  at the start of the frame pacing call (`8001ceb4`) while the guest call chain is exactly boot `800977e8` ->
  main `800185f8` -> main loop `80017c0c` -> level loop `80018c38` -> `8001d3e8` -> `8001d00c`; this is checked
  by walking the guest stack with each function's frame layout. The state is RAM, scratchpad, CPU + GTE registers
  and every device (scheduler, IRQ, DMA, timers, GPU + VRAM, CD-ROM, SPU + sound RAM, SIO, MDEC, BIOS HLE tables,
  hook timing). A load longjmps back to `state_boot` (dropping the host stack), restores everything, rebuilds the
  hi-res picture from native VRAM, and re-enters the chain: dispatch `8001ceb4`, then each time a function returns,
  continue at the guest return address in `ra`. Those return addresses are recompiler entry points
  (`RESUME_POINTS` in `tools/recomp.py`).
- **Why it keeps working in future builds:** the file holds only guest state and guest addresses (fixed by the
  disc), no host pointers or struct dumps. Each field is stored under a name (`cdrom.c.mode`, `spu.vo3.level`,
  ...) and found by name on load: new fields keep their value (logged as "no field ... kept"), removed ones are
  skipped, size changes copy what fits. A state is refused if it was made for a different game EXE (CRC32) or by a
  newer incompatible format (`STATE_VERSION`). Rules for future changes: keep `RESUME_POINTS` and the chain table
  in savestate.c; never reuse a field name for something else; add new device state with `ST()` in that device's
  `*_state()` function; bump `STATE_VERSION` only for header changes that old builds can't read.
- **Verified 2026-11-06:** save in the house, load in a fresh process at the title screen: the frame 300 frames
  later is pixel-identical to the original run (scripted input replayed). Same after rebuilding with an extra
  state field (simulated future build). Level 2 save -> walk far -> load jumps back. Load with the CPU renderer
  (GPU-made state) works. Saving on the title screen is refused. F5/F7 + message box checked in a real window.
- Not saved (harmless): the XA resampler's 3-sample history and reverb accumulators (the game uses no reverb),
  the hi-res picture (rebuilt), host timing/audio buffers.
- Test hooks: `RUGRATS_STATE=save<slot>@<t60>,load<slot>@<t60>,...` (scripted saves/loads by test time),
  `RUGRATS_STATE_SHOT=<n>` (writes `shots/state_save.bmp` / `state_load.bmp` n frames after a save / load; in tests
  a load also restores the scripted-input clock so both show the same moment).

## Options menu

F1 (or clicking a stick on an Xbox pad) opens it. Game code is paused while it is open. Keyboard: arrows,
Enter, Esc. Mouse: hover, click (left/right half of the value = down/up), right-click or wheel to change.
Pad: d-pad/left stick, A, B. All settings are written to `rugrats.ini` on close. To add a setting, add a row to
`menu_items[]` in `runtime/host_win32.c` (label, value list, ini key, apply function, page).

Pages (tabs): Display, Video (sub-heading Fixes), Audio (sub-headings Audio, Fixes/Enhancements),
Game/Input (sub-headings Game, Input; Mods..., Control Bindings...), Enhancements, Debug. A row's `section` field draws a sub-heading above it. The launcher's Settings tab mirrors the same
pages (not Debug: its rows are live game values, not settings), sub-headings and a Control Bindings dialog (`SETTINGS` / `SECTIONS` / `BINDINGS` in launcher.py). The launcher window ("Babygames: Rugrats Recomps") has one page per game: a row in
`GAMES` (name, disc colour, page function). Its logo and lettering are drawn in code by `tools/brand.py`, which the Android icon + header (`tools/app_icon.py`)
and the Linux app (`tools/make_linux.py`) use too: no picture or font files. The actions (Quick save, Quick load, Resume, Quit game; page `T_ACTIONS`)
are pinned at the bottom of every page. Switch pages with Q / E, Tab / Shift+Tab, PgUp / PgDn, LB / RB (L1 / R1 on
Sony pads), a click on a tab, or the mouse wheel over the tab bar. The last page stays selected between openings.

Debug page (2026-11-23): "Puzzle pieces" (0..12), "Reptar bars" (0..99) and "Freecam" (below). Pieces / bars the player has, read from game RAM each time
the menu opens and written on every change; not in the ini. Before any level has run (title screen) both show "In game
only" and ignore changes. Progress RAM (hooks.c `hooks_dbg_*`): pieces earned bitmask `0x800C56BC` (s16, bit = piece
0..11), placed `0x800C56BE`; bars taken per level `0x800C56C0 + 4*db` (bit = that level's bar), spent
`0x800C5740 + 4*db`; bars held = taken - spent; 15 held + under 12 pieces = the next pickup spends 15 and earns a piece.
Fewer bars = spend held ones (spare first); more = unspend spent ones, then mark bars taken in db 8 (leftover level)
and db 19 (unused), so no real bar ever disappears from a level. Fewer pieces = unplaced pieces go first (highest
first), then placed ones; more = the lowest unearned pieces, unplaced. The memory card save keeps whatever is set.
Finished saves: bit 0x200 of `0x800C56A8` ("game beaten", set by the final level's ending `8007b748`; also sends the hub
TV straight to the final level) makes the piece pick `80091d50` accept an already-earned piece, harmless on the PS1
(only reachable with all 12). With pieces lowered here, the next earn re-picked an owned piece (no piece to place).
Hook `rt_hook_80091d50`: while fewer than 12 are earned, that bit is hidden for the pick only, so a missing piece is
always chosen (logs `puzzle: earned pieces ...`).
Freecam (Debug page, Off / On, not saved): detaches the camera; the player stands still because the game gets no pad
buttons while it is engaged (`host_pad_buttons`; only while the gameplay camera ran in the last 0.5 s, so menus,
cutscenes and the title keep their input). Up / Down fly along the view, Left / Right strafe, right stick or J L I K
look, R1 / L1 up / down, Cross held x4 speed, Square held x1/4 (pad and key bindings apply: `host_pad_raw`). The left
stick is analog (half-way = half speed, `host_lstick`); d-pad / keys give full speed. Speed and turning ease in and out
(0.12 s / 0.06 s), and forward + strafe together never go faster than full speed. How:
hooks.c "Debug Freecam" takes the gameplay LookAt call (`800211e8` from `8001e928`, same filter as the right-stick
camera), writes our eye to cam+0x14 and builds the matrix from the exact direction; `8002953c` puts the game's eye back
each frame, so turning it off returns to the normal camera at once. Starts from the current view, and again after a
level change or cutscene. No collision: the game's eye clamp is skipped (after the camera update it asks `8002b660`
which room holds the eye and, for none, pulls cam+0x14 back into the last room's box; while the freecam runs that call
answers with the last room instead, hook `rt_hook_8002b660`), so it flies through walls, floors and ceilings and is
drawn exactly where it is. Rooms render from the room the eye is in, or the last one it was in; inside walls you see
the void.
`RUGRATS_FREECAM=1` (on from the start, tests), `RUGRATS_FCLOG=1` (eye per game frame), `RUGRATS_LSTICK=<from>:<to>:<x>:<y>,...`
(test left stick, t60 clock, as `RUGRATS_RSTICK`), `RUGRATS_FCPOS=x,y,z,yaw,pitch` (start pose, degrees).
Test helper: `RUGRATS_MENU_KEYS=<keys>` with `RUGRATS_MENU=<frame>` (+ `RUGRATS_MENU_TAB=<page>`): one key per menu
step, U D L R = arrows, 0 = shot (`shots/menuN.bmp`), then the menu closes. Logs `debug: pieces ...` / `debug: bars ...`.

Music / Sound effects / Dialogue volume (Audio page, ini `[audio] music`, `sfx`, `dialogue`, 0..100, default 100;
`RUGRATS_VOLS=<music>,<sfx>,<dialogue>`): applied per SPU voice in the mixer. libsnd's sequencer only uses voices below
its reserved count (`SsSetReservedVoice(14)` at sound init, byte `0x800EAD8C`) = music; the game keys its effects and
ambient loops on voices it picks itself (15..23) = sound effects. CD/XA audio = dialogue, except while the movie
player `8008b448` runs (movie soundtracks mix music and speech: master volume only).

Chatter Frequency (Audio page, ini `[audio] chatter`: 0 Original, 1 Less often, 2 Rarely, 3 Off;
`RUGRATS_CHATTER`): the random voice lines during play come from one timer per level (`800818e0` -> e.g. `80080a20`,
timer `gp+0xe40` in 1/300 s of real time, reset to 6.0..19.6 s, some levels 0..6.8 s). Less often / Rarely stretch
each new gap x2 / x4, Off keeps the timer from running out. Cutscene and event lines are played from other code.

Gold Rush voice bank (always on; `RUGRATS_GOLDRUSHVOX=0` = original): the shipped file index table (0x800B2C40)
gives Gold Rush (db 17) the hub's voice files (DB01 SPEECHTB + ISF), so none of its own 27 lines ever played (only
2041-2046, which both tables hold) and Restored Lines picked the hub's unused Tommy lines there. A pre-hook on the
bank loader `8008d8e8` points db 17's two slots (file ids 0x249+17, 0x269+17) at `DATA/DB17/SPEECHTB.DAT` and
`DB17.ISF` (only while they hold the known hub values). Its chatter `800813a0` asks for ids 0..4 (no clips), so its
idle lines come from Restored Lines; its timer and scripted lines play from the EXE id lists.

Restored Lines (Audio page, ini `[audio] voice_restore`, default 1 = On; `RUGRATS_RESTORE`): voice lines that
are on the disc but that the game never requests. Each level's `DATA/DBxx/SPEECHTB.DAT` maps line ids to clips in
`DATA/SOUND/XA/DBxx.ISF` (every clip on the disc has an entry). 116 ids (133 entries, ~5.7 min) are requested by no
call site, no id list in the EXE and no level trigger or hint object (`restore_ids[]` in hooks.c). Lines the game
does request somewhere (golf hole ends and ball lines, Reptar 2010's chatter ranges, a few player / object lines) are
not in it, so they only play at their own moment. Hook on the voice
player `8008da4c`: only while the chatter function runs, half of its picks become a restored line that the current
level's table holds and that has not played yet this visit (played bit 0 of `gp+0x778[index]`). Once all of them
have played they repeat: the hook clears the pick's played bit (the game refuses a line whose flags are exactly 1),
never picks the same line twice in a row, and swaps less often (nc / (nc + 8) of picks for nc lines). Then the
game's player runs as usual (skips while a line plays, Dialogue volume). Where the playable baby changes inside a
level, `restore_speaker[]` (sorted by ear) keeps each line to the baby being played: `0x800C5680` = player object
`+0x15c`, 1 Tommy, 2 Chuckie, 3 Phil, 4 Lil (6 Angelica, 9 Reptar). Toy Palace (db 6): Tommy half / Chuckie half,
6/1135 left out (a copy of a line the game plays). Touchdown Tommy (db 21): its own chatter mixes all babies
whoever is playing, so its restored lines do too; only 360 is left out (misplaced). `RS_ANY` = a line for any
baby in a level that otherwise sorts by speaker. The level comes
from `0x800C5678` as 800818e0 reads it. `RUGRATS_VOXLOG=1` also logs each change of the playing character. Levels without a
chatter function have none of their own. Restored Lines adds a timed one (`hub_chatter` in hooks.c) to the hub
(db 1, its 6 Tommy lines) and Egg Hunt (db 18: 686 687 688): after a gap of game time it plays one of that
level's restored lines (unheard first, then repeats; no other line). Gap: hub 60..120 s; Egg Hunt the game's own
level chatter gap, 6.0..19.6 s (x2 / x4 with Chatter Frequency Less / Rare). Off with Restored Lines Off or Chatter
Frequency Off; the hub's also with Unused Hub Lines Off (Audio page, ini `[audio] voice_hub`, default 1 = On;
`RUGRATS_HUBLINES`); a line already playing delays it 5 s. Still unheard: Cookie Race (687 688, no chatter). 1135 is one
of Mr. Friend's own clips (1135..1146): it only stands in for one of his chase lines (1136..1146, which The
Mysterious Mr. Friend's chatter 80080e08 asks for only while he is after the player), never as ambient chatter
(`RS_CHASE`). The Return of Mr. Friend runs with the hub's voice bank, so none of his lines exist there. Incident on
Aisle 7: during the pie gallery (level word `0x800C56A8` & 8) its chatter 80080330 asks for one of the deli clerks'
8 lines (list `0x800B92DC`) every 6.7 s; the clerks' 4 restored clips (1073 1080 1083 1084) only stand in for one of
those, and Tommy's restored lines (103 215 220 221 224 230 231 233) never do (`deli_line`). Circus Angelicus: Phil's
762 plays when the trike lands on the target (the game has no line there): the hit result (`8007db6c`, event 57) is
held until the line has played (after a ride line still playing; 5 s at most), since the success cinematic takes the
CD drive at once; the miss result (`8007db90`) is not taken meanwhile. 33 97 141 (copies of No More Cookies' lines)
and 762 are not used as Circus chatter. No More Cookies has chatter (8008046c), so its 20 lines come
through the normal swap. Golf holes use
Ice Cream Mountain's bank (db 8); its 27 restored lines are not mixed into golf chatter, they play at their own
moment (Golf Reactions below). Debug: `RUGRATS_VOXLOG=1` logs every voice request and each swap.

Golf Reactions (Audio page, ini `[audio] voice_golf`, default 1 = On; `RUGRATS_GOLFVOX`). When the ball drops
(`8007a9d8`, holes db 23..31) the game asks for one reaction line and in the same frame starts the next hole (its
scorecard music takes the CD drive) or the "You were over par" screen (pauses the CD), so in the original these lines
are never heard; only hole 9's announcer at or under par starts (and is cut off). The hook picks the line (golf character = player
`+0x15c`: 1 Tommy, 2 Chuckie, 3 Angelica, 4 Lil, 5 Phil; strokes vs par): hole in one Tommy 70, Angelica 586, Phil
812; birdie Tommy 73 (restored), Chuckie 338, Angelica 589, Phil 811, Lil 939; other results at or under par the
game's own list for that baby (none for Tommy); bogey Chuckie 336, Angelica 587, Phil 809; double bogey Tommy 72,
Chuckie 337, Angelica 588, Phil 810, Lil 938; worse: the game's fail list for that baby plus the restored announcer
lines 1211 1212 1218 (and Angelica's 524 593). It starts that line (after one still playing, if any) and runs the
hole finish only when it has ended plus 0.2 s (10 s safety), with the original's own voice requests muted and the
pad ignored meanwhile. No line for the result: the game goes on at once. Hole 9 at or under par: the game's
announcer (1202 1205 1210), picking one that has not played yet (1205 and 1210 are also Tommy's hole 9 chatter and
each plays once per visit, so the game's own pick was often silent), after any line still playing; the course-end
cinematic waits for it (in the original it cut the line off after ~0.85 s).
Ball rolling (`8005fcb8`, stroke counted at launch): 1 swing in 3, 0.3 s later, the baby's rolling line (Tommy 270
82, Chuckie 347, Angelica 598, Phil 820 868, Lil 949 995; unheard first, never the same twice in a row) if nothing
else is playing. Off: original.

Level Select (Debug page, "Level Select..." row): a list of the 28 playable levels plus the cut levels "Ice Cream
Mountain" and "Be Bad" and the cut "Unused House", and at the end db 0's test level, the "Animation Testing Database" (game database
numbers, see "Per-level performance test").
Ice Cream Mountain (db 8) is converted from the disc's pre-release files the first time it is requested
(`icecream.c`, nothing of the game is shipped): level geometry, portals and texture table to the released level
format, collision to the released cell format, the texture sheet moved from VRAM (512,0) to the released level spot
(0,256), and an object list holding only Tommy's start. The results are served as extra sectors from LBA 440000
(`icm_sector`, asked by cdrom.c before the mods; mods place their files below that). About half its polygons used
texture pages that were never on the disc; they show a brick tile from the level's own sheet. Its 24 other objects
(old object ids) are left out, models and animations come from the Training Level, single-player camera (the per-db
table `0x80012820` gives db 8 the multiplayer one). A castle / library / stone-tunnel level of 44 rooms; no goal or
exit, leave with Level Select. Showcase: the level's own pre-release models (DB08MOD/DB08HIE: four jointed characters
and 15 single models, n-Space test content) are baked once each into room 38's geometry as extra sub-meshes (Duke
and the Pig Cop scaled to 1560 units, a little taller than Tommy's 1421; rest pose, static, no collision, simple baked light; sub-meshes kept within the released limits of ~110 vertices / ~128
polygons, larger ones blacked out the room). Debug: `RUGRATS_ICMDUMP=<dir>` writes the converted files (private).
Be Bad (db 19) is restored on the way there (`bebad_restore` in hooks.c: file slots, models and animations from the
Training Level, db 16, which has Tommy's stair animations; single-player camera; unfinished greybox level, see HANDOFF
Session log 2026-11-24).
Unused House (db 22) is restored the same way (`db22_restore` in hooks.c, `db22_start` in cdrom.c): its own
animation files hang the keyframe loader (`800551a8`), so it gets Touchdown Tommy's (db 21; `RUGRATS_DB22ANIM=<db>`
picks another); single-player camera; db 21's music. Tommy's start record (LP record 46, read from the disc sector)
holds him upside down in mid-air (a 180-degree quaternion, posed for a scene that was never finished); the port
rewrites it as the disc is read to stand upright on the living room floor. The player mover (`8005be24`) zeroes
stick input in db 22 and up when the golf object pointer (`gp+0x430`, set when a golf hole spawns its ball object
and never cleared) points at an object with `+0x90` set; db 22 inherits the hub's stale pointer, so the port points it
at a zeroed dummy (`0x807FFE00`, RAM extension) and Tommy walks. No goal or exit; leave with Level Select.
Animation Testing Database (db 0): the menus' database holds LEVEL00.BIN / .COL and a spawn list (DB00LP) of its own,
a developer's greybox room (two boxes, x 0..23552, z 0..19456: ramps, wedges and blocks, Tommy's start at 3676 -245
3609) named on its loading card. Nothing in the released game runs it, and the level loop's exit variable cannot ask
for it (0 there means "stay"), so the request leaves for the hub (1) and the main loop's next database is replaced
with 0 as the loop returns (`rt_hook_8006ee14`, `db0_restore` in hooks.c). Before it loads, db 0's file slots get
db 21's animations (its own set hangs the keyframe loop `800551a8` like db 22's) and a texture sheet from cdrom.c
(`db0_sector`, virtual sectors from LBA 452000): the slot holds the menus' DB00A.RAW, a 512-wide sheet that the
level loader uploads as 576 wide (sheared stripes, and the last rows with the room's palettes never loaded); it is
re-laid at 576 wide, and the room's own textures (page 6, palettes at VRAM x 384, y 503..511), which were never on
the disc (empty in DB00A.RAW and MENU.TEX, no other sheet fits), get a plain grid texture in nine soft colours. The
menus use the same slots, so they are put back as soon as db 0's loop returns (and at the start of any other level,
for a state saved inside db 0). The bright green ramps are untextured faces in the level data. No goal or exit.
Sound: db 0's music row (the menus' row 14) pairs a song that never starts (INTRO.SEP; the menus load it but never
play it either) with the menus' effects bank DB00SFX (11 programs against 16 in a level's bank). The room's own sounds
asked for programs it lacks and all landed on its first sample, a near-full-scale 1.5 s sound, at full level and
assorted pitches: a loud jumble that sounded like music on the wrong instruments, about 14 dB over the hub's music,
clipping. While db 0 runs, the row's effects bank is the Training Level's (db 16: DB16SFX; `RUGRATS_DB0SFX=<db>`
another level's), put back with the slots. The room's six objects of type 611 are egg throwers (as the Training Level's
one, above its store aisle): each throws an egg about once a second (sound 0x95) that lands with sound 0x85, which only
the Training Level replaces with its splat 0xb1. In a borrowed bank 0x85 lands far below its note (DB21SFX: about 1/8
speed, a 4 s low drone), so in db 0 the eggs play the Training Level's splat (`rt_hook_8006f644`). Measured with
`RUGRATS_WAV`: RMS 3400..4300, about the Training Level's beside its thrower (2500..7100). The eggs draw as small tan
squares (db 0's sheet has no egg picture).
Debug: `RUGRATS_NEXTDB=<db>` replaces the next database once (any level, also 0), `RUGRATS_DB0ANIM=<db>` the donor.
Going there
(Enter / A / Cross / click) closes the menu and, at the next vblank, sets the level loop's exit variable `0x800C4918`
to the level (`hooks_level_request`, same path as `RUGRATS_LEVEL` and the game's doors): the current level ends without
saving and the chosen one loads with its normal title card / intro. Only during gameplay (`hooks_gameplay()`: level
loop running gameplay frames); on the title, in cutscenes or the pause screen the panel says so. Keys: Up/Down,
Left/Right or PgUp/PgDn (page), Home/End, Esc / B / Circle back; mouse click / wheel / right-click back. Test:
`RUGRATS_MENU=<frame> RUGRATS_MENU_LVL=<db>` (opens it, selects the level, writes `shots/menu0.bmp`, presses Enter).

Fixed minigame cameras: when the game's camera is in mode 4 (`cam+0x4a`, a fixed staged camera; Incident on Aisle 7
pie gallery, Circus Angelicus diving board) the right-stick camera stays off and forgets its turn, Override Camera
included. In those scenes the player's facing / aim follows the camera, so a kept stick turn faced Tommy away from
the targets (`rcam_fixed()` in hooks.c).

Camera cuts with a direction held: on a camera cut the game keeps steering by the old camera (copied to `0x800E31C8`,
flag `player+0x188` bit 0x800, set by `80062a08` from the camera-zone code `80027304`) with left/right mirrored, as
if the view had turned around, until every direction is released. With the right-stick camera in charge the cut never
reaches the screen, so Left/Right were reversed while held (also right after loading a save state taken in that
state). The movement hook (`rt_hook_8005be24`) drops that flag while the right-stick camera owns the view.
`RUGRATS_RCAMLATCH=0` = old behaviour.

First Person Camera (Enhancements page, ini `[input] first_person`: 0 Off = default, 1 On; `RUGRATS_FIRSTPERSON=0/1`,
`RUGRATS_FPLOG=1` logs the eye and every reason it switches off; 2026-12-05): the camera sits at the player's head (eye
level, a little up and forward of the head joint) and looks where you point it: right stick / J L I K turn and tilt (down
to about -83 degrees, so looking down shows the shirt, diaper and legs), R1 turns the view to the way the player faces.
Movement stays camera relative, so forward walks where you look and the body turns toward its motion. Standing still (player state `player+0x18d` 0, also holding a toy) with no direction held, the body faces the view (`fp_face`: facing `player+0x24` = 90 degrees - view yaw), so the right stick turns the character and a throw goes where you look (2026-12-08; `RUGRATS_FPTURN=0` = view only). A carried toy is put in the hand by `8005ff88(player, 1)`, which the game calls only from the player's draw, and that draw is culled with the eye inside the head; `fp_carry` calls it every first-person frame while something is held, else the toy stays where first person began and its collision stops the player (`RUGRATS_FPCARRY=0` = off). The world joints are also only written by that draw: after a level change they hold the old level's spot, so when the root joint is far from the player's position the eye is put over the position until a draw brings them back (else the view stayed in another room after Level Select; debug `RUGRATS_LSELSEQ=<frame>:<db>,...` requests levels from a test run). A held toy is shown in the bottom-right corner (`fp_vm_draw`: its own draw called once more after the player's draw with a pose fixed to the camera, no hi-res depth and sorted to the front so walls never cover it; the hand position is not drawn). Triangle while standing turns the body to the view until the toy leaves the hand, so the throw goes straight where the camera looks; the corner pose lifts during the wind-up and the toy's draws are eased from the corner onto its real path over 0.35 s (`RUGRATS_FPHELD=0` = off, `RUGRATS_FPHELDPOS=sx,sy,pix,spin,tilt,front` tunes the pose). In Let There Be Light the corner shows the flashlight (Tommy holds it from the start; it has no draw routine of its own, so its model at obj+0x88 is drawn), and its light beam comes from the flashlight's lens (2026-12-18): the beam is the game's light effect (type 1 in the effect list at `0x800E6EF0`), a cone model drawn by `80090e70` from Tommy's hand (entry+0x14) to a point ahead of him (entry+4); in first person the hand end is moved, for that draw only, onto the line of sight through the lens of the corner flashlight, 300 units in front of the eye (the corner model itself is drawn big and far away; much closer and the cone is near-clipped). The beam's far end is turned to point at the middle of the view, 1500 units ahead (it keeps the game's length), and the corner flashlight is turned to point along the beam, so the light comes straight out of the lens while it shines (`RUGRATS_FPBEAMFWD=0` / `RUGRATS_FPBEAMAIM=0` turn those parts off). Third person keeps the game's beam (`RUGRATS_FPBEAM=0` = off). With Limbs Shown the drawn hand is Tommy's plain one (the record after the forearm in the level's model bank, put in skeleton slot 5 for that draw only) instead of the game's hand with the flashlight in it, so there is only the corner flashlight (2026-12-22; `RUGRATS_FPPLAINHAND=0` = the game's hand, no corner flashlight). The corner item (toy or flashlight) is drawn after everything else, so walls and Tommy's body never cover it: it goes into an emptied ordering table of its own, whose packets are then chained after the last one of bucket 0 (`vm_top_draw`; `RUGRATS_FPTOP=0` = the old way, a quarter of its depth, which the body covered when looking down). Held toys keep their world rotation in the game, so a long toy's front is taken from its model (the longer horizontal axis, its farther end: the train's cowcatcher) and pointed forward; a pickup eases the toy from the hand into the corner. The game's bounce stops a thrown or set-down toy wherever its last bounce ends, often partly in the floor (the Cookie Race block 84 units in on open carpet; hidden by the high third-person camera); with Minor Fixes on, every camera keeps it on the floor (see Toy Landing). Walking in first person the facing follows the stick at once (no turn rate, no stop-and-turn past 90 degrees), so circling the stick at any speed walks a circle (`RUGRATS_FPFREE=0` = off). The body is drawn without its head: the part loop of the player draw (8003205c) used to return at the first part too close to the eye (the head), leaving out the arms and legs too; with the option First Person Limbs (F1 Enhancements under First Person Camera, ini `[input] fp_limbs`, default Hidden; `RUGRATS_FPLIMBS=0/1`) on Shown a near part is skipped and the loop goes on, and the head part is always skipped; Hidden ends the draw at the head as before (hips and torso only). Only on frames drawn from the first-person eye, so cutscenes and staged cameras show the whole player (`RUGRATS_FPHEAD=1` = the old cull). Works for every
playable character (Tommy and Chuckie, Angelica, Reptar, on the trike ...): the head is the highest skeleton joint near the
body's centre line (`fp_head`, joint records at player+0x248, 0x20 bytes each). Same mechanism as the Debug Freecam (the
gameplay LookAt `800211e8` gets our eye and direction, the game's own eye is put back each frame, the game's follow
camera never sees ours). The normal camera runs, and the first-person view starts again from it, during: streamed and
in-level cutscenes (their camera calls are not the gameplay one: the Spike / fridge ending, the Angelica cut-in, level
intros), the fixed staged cameras (cam mode 4: pie gallery, diving board), shots where the game's camera target is more than
2500 units from the player, and in the golf holes while lining up / swinging (states 14 / 15) or while the camera follows the
rolling ball. Off = the usual camera and right-stick camera. The Freecam overrides it.

Override Camera (Enhancements page, ini `[input] rcam_override`: 0 Off = default, 1 On; `RUGRATS_RCAMOVR`): the
right-stick camera is off in the levels listed in `rcam_excluded[]` (hooks.c; level = database number at
`0x800C5678`; now only 21 = Touchdown Tommy), and the game's own camera runs there. On = the right-stick camera works in
those levels too. Both camera hooks (`8002953c`, `800211e8`) ask `rcam_on()`. To exclude another level, add its number
to the list.

Wall Bonk (Enhancements page, ini `[game] wall_bonk`: 1 On = original, 0 Off; `RUGRATS_WALLBONK`): player state byte
`obj+396` = requested state, `+397` = current, `+0x658` = per-frame handler; `8005b2d8` switches states through the
jump table at `0x80013FAC`. Walking (state 2, body `8005e1f4`) into a wall with the stick held requests state 9 = bonk
(anim 6, sound 8 for Tommy, handler `8005d030`, ~0.4 s without control). Off: a wrapper hook on `8005e1f4` changes
that request to 0 (idle), so the player just stops; holding into the wall stays idle, no repeat.

Walk After Shooting (Enhancements page, ini `[game] shot_walk`: 1 Fixed = default, 0 Original; `RUGRATS_SHOTWALK`,
debug `RUGRATS_ANIMSPEEDLOG=1`): the animation speed `obj+0xe4` (4096 = 1x, set by `80057214`) drives both animation
layers. Firing while walking (Angelica's laser) sets anim 0x27 at 0x2000; when the shot animation (0x32) ends the walk
anims resume at that speed, so the walk plays at 2x until the player stops (same in PCSX-Redux). Fixed: a hook on
`80057214` notes the shot's speed write, and the walk body hook (`8005e1f4`) puts 0x1000 (0x800 for model 8) back on the
first walking frame where neither layer (`obj+0xa8`, `obj+0xb4`) plays 0x27/0x32.

Minor Fixes (Enhancements page, ini `[game] minor_fixes`: 1 Fixed = default, 0 Original; `RUGRATS_MINORFIXES`; an ini
from before has `npc_turn` / `chair_cushion`, read once as the default) is nine small fixes in one row: Character
Turning, Armchair Cushion, Banister, Bathroom Ceiling, Drawer Top, Flower Height, Family Portrait, Garage Door
Opener and Toy Landing (all below).

Golf Jumping (part of Minigolf Fixes, `[game] golf_fixes`; `RUGRATS_GOLFJUMP=0/1` alone,
`RUGRATS_GOLFJUMPLOG=1` logs each granted jump; 2026-12-05): Cross jumps in the golf holes (db 23..31) like in every other
level. The disc blocks it there: the player's idle handler (`8005d11c`) and walk body (`8005e1f4`) skip the Cross -> jump
request when the database number is 23..31. Two load hooks (`rt_load_8005d4fc` / `rt_load_8005e770`, hooks.c
`golf_jump_gate`) hand that compare 22 (the Unused House, which always allowed it) when the jump may happen: the player is
only standing or walking (those two handlers), no state change was already requested this frame (so a Triangle that
starts lining up the shot wins over a simultaneous Cross), neither action button (Triangle / the other one) is down, and the
camera is on the player (while the ball rolls it follows the ball, word `0x800C4A64`, and walking is dead too).
Lining up, the power meter and the swing are other states whose handlers never read Cross, so you cannot jump while
hitting the ball; the jump, air and landing states are the game's own. Verified: Tommy / Chuckie / Angelica jump from
standing and walking (state 5 -> 10 -> 0); Cross during aim, power meter and swing does nothing; Off = no jump.

Minigolf Fixes (Enhancements page, ini `[game] golf_fixes`: 1 Fixed = default, 0 Original; `RUGRATS_GOLFFIXES`) holds the
mini golf fixes; for now one. Golf mouths (`runtime/hooks.c` `rt_hook_80074ec0`,
`rt_hook_80073f08`; `RUGRATS_MOUTHFIX=0/1`, `RUGRATS_MOUTHLOG=1`, `RUGRATS_MOUTHDISC=1` = disc even where loaded): `80074ec0(frame, character id)` copies a mouth frame
(8x32 16-bit pixels, 512 bytes each after a 0x40 header) from the character's mouth strip to the face's VRAM spot, but
only if the level loaded that strip (bit in the per-level mask gp+3568, loader `80074b9c`). The golf holes (db 23..31)
load few mouth strips (most none: mask 0x1015 = eyes only), so the babies' mouths stay shut while they talk, and in the
group cheers Chuckie's records carry no mouth frames at all (same on a PS1). With the option on, in golf a frame whose
strip is not loaded is read from the player's disc (TOMMOUTH, CHUMOUTH, ANGMOUTH, and file 0x220 for the twins, who share
VRAM 704,384) and written to VRAM directly (no game memory used), and when two or more of the other babies got the same
mouth frame in the last 4 vblanks and Chuckie's own record has none, Chuckie gets that frame too.

Character Turning (part of Minor Fixes; debug `RUGRATS_NPCTURN=0/1` alone,
debug `RUGRATS_TURNLOG=1`): AI characters (`obj+0` flag 0x4000, set up by `80081bac`: Spike, babies following the
player, Angelica, clerks and other NPCs) turn toward their goal in `800820e0`; while idle with heading left to turn it
sets `obj+0x688` bit 0x10000, and the idle handler `8005d11c` (via `80059204`, which for AI always says "turn left")
plays anim 0x3f. The turn ids 0x3f / 0x40 are not turn animations: every character's anim row (`obj+0xEC` -> 4 ANM
slots via `obj+0xE8`) points them at anims 2 / 1, the two halves of its walk cycle. When the goal keeps moving (a
follower's goal is the player; Spike's leash in the hub yard keeps him home while his goal tracks Tommy), the
character walks in place as long as it turns (original game; reported for Spike in the hub yard, Tommy / Phil / Lil
in Chuckie's Glasses, Angelica in Circus Angelicus, Chuckie in Toy Palace). Fixed: a hook on `80059204` answers "not
turning" for AI characters; they still turn (same headings), in their idle pose. The player keeps the step-turn.
No character has a real turn animation; Spike's one unreferenced hub ANM group (slots 860-863) is a lie-down.
Repro `saves_kept/spike_walk_in_place_1836.state`.

Circus Jump Carryover (Enhancements page, ini `[game] circus_jump`: 1 Fixed = default, 0 Original;
`RUGRATS_CIRCUSJUMP`, debug `RUGRATS_CJLOG=1`): gp+0xd50 (byte `0x800C4BD0`) is Circus Angelicus' (db 11) ride state,
stepped by the player update `8005a068` only in db 11 (`8005878c` sets 8 at the ride start; the trike ramp goes
2 -> 3 -> 1 -> 9; the diving-board launch sets 7). Nothing clears it when the level ends, but the jump/fall launch
`80060f1c` (anim 0x26 with state 7: vertical speed x2 plus a push from `0x800E31E8`) and the air movement `80061330`
(state 7: horizontal air step << 3) read it in every level. So after a Circus run that ended in state 7, the player's
jumps keep accelerating in the air and go much further everywhere until the game is restarted (original game). Fixed:
hooks on both routines put it back to 0 (a fresh boot's value) outside db 11. Repro saves `saves_kept/tj_s3_1938.state`
(hub stairs after Circus, state 7) vs `tj_s4_1936.state` (same spot, vanilla).

"Let There Be Light" Fixes (Enhancements page, ini `[game] light_fixes`: 1 Fixed = default, 0 Original; an older ini's
`fan_still` key is used when `light_fixes` is missing; `RUGRATS_LIGHTFIXES`). Four parts, all only in db 12:

Kitchen arch part (2026-11-24, debug `RUGRATS_KITCHENARCH=0` = this part off): the hub has an arch piece over the
kitchen -> hall doorway (a world object, hub model bank id 0x17a, in room 27); db 12 uses the same house but never
places it, so the top of that doorway is open and the clear colour shows through (same on a PS1). Fixed: the model is
read once from the user's disc (DB01MOD.BIN through the game's file table), copied to 0x807FF500 in the port's RAM
extension with a small object at 0x807FF400, and drawn through the game's own object draw right after db 12 draws
room 27 (hook on the room draw `80033818`). Its three one-colour palettes get db 12's night versions, the ones db 12's
own room polygons use in place of the hub's (55dd -> 4cdd, 559d -> 4c9d, 561d -> 4d1d). Not drawn once the power is back
on in the ending cutscene.
Since 2026-12-22 the same for the passage kitchen -> laundry room (room 34): object 416 = bank id 0x17d at
33291,-3591,17404, turned 90 degrees (model at 0x807FF700, object at 0x807FFD00). db 12 does list that object at the
same place, but its model bank has no copy, so it has a dummy mesh and draws nothing; the top of both side openings showed
the clear colour. Both arches are rows of `arch_tab[]` in hooks.c.

Oven front part (2026-12-22, debug `RUGRATS_OVENFRONT=0` = this part off, `RUGRATS_OVENLOG=1` logs; `runtime/ltbl_oven.c`):
the oven next to the fridge is an open box in the dark kitchen (object 1061, the night copy of the house's object 221,
lacks the two door triangles; same on a PS1). The level also loads model 221, for the lit kitchen of its ending cutscene,
with its own night picture and palette of the door, so the two triangles are taken from there: the object is drawn with a
copy of its model (at 0x807FE000 in the RAM extension) that has them added. Nothing is kept between frames.

Missing toys part (2026-12-22, debug `RUGRATS_LTBLTOYS=0` = this part off; `runtime/crbath.c`, in build_stairs, so it needs
the stair banister part): DB12LP places three more of the house's objects than DB12MOD has models for: the clown punching
bag in the nursery (842, bank id 0x4a4), the square lamp on the front room ceiling (568, 0x37d) and the stacking blocks on
the patio wall (613, 0x3ac). Their models are added from DB01MOD. The level's sheet still holds their pictures and night
palettes nothing else uses (53 rows above the house's for the clown, 36 for the others); the untextured faces get the same
tone. The nursery's toy train (956), which stands in the clown's place, goes where the house has it. Read when the level loads: a save state made in the level keeps it without them until the level is entered again.

Stair banister part (2026-12-03, debug `RUGRATS_LTBLSTAIRS=0` = this part off; `runtime/crbath.c` build_stairs,
`RUGRATS_CRLOG=1` logs, `RUGRATS_CRDUMP=<dir>` writes the served files): every other house level (the house, Chuckie's
Glasses, Cookie Race, Egg Hunt, db 22) builds the banister down the stairs from four models made for it (objects 129,
573, 574, 865; banks 425, 897, 898, 1220). Let There Be Light's object list has only the bottom one (as object 1271,
a night-coloured copy of 129) and empty records at the other three places, and the game's spawner (`80047198`) fills
the gap with four more copies of 1271 at fixed places. One straight piece repeated cannot follow the steps (1024 long,
512 high): its posts float 30..75 above the steps, the upper ones stand a step too low, and three cross a step edge and
poke out of the step (same on a PS1). With the part on, when the level loads it gets its object list with the house's
four objects (no copies are spawned then) and its model file with banks 425 / 897 / 898 added from DB01MOD and its own
1220 changed: night colours made the way the level made 1271 from 129 (flat faces; a face turned along the run of the
stairs 201f2c, any other 2c2b3e; checked face for face). The posts of the upper three pieces float 1..55 above the
steps in every house level: Minor Fixes (Banister, below) lengthens them, here too. The rail is unchanged (the pieces meet
within 1 unit). A save state made in the level keeps whatever banister was loaded until the level is entered again.

Hedge leaves part (debug `RUGRATS_HEDGELEAVES=0` = this part off): walking into a backyard hedge spawns leaves (the
walk's puff `80050b5c` looks up model 0x3f0 with `80044b74`). db 12's model bank has no 0x3f0, and the lookup's
not-found path returns the bank's first model, small red / green / blue axis markers (game data: PCSX-Redux shows
the same fragments). Fixed: while the hub runs, its leaf model (a textured 4-vertex quad) and its 16 colours are copied
(kept in save states); in db 12 the leaf lookup gets that copy at 0x807FF000 (the last 4 KB of the port's 8 MB RAM),
pointed at db 12's identical leaf palette (0x65dc) with the night tone on its face colours. db 12's VRAM holds the same
leaf texels. If the hub was not seen yet this run (a state loaded straight into db 12 from an older build) the leaves
are dropped instead of drawn as markers.
Separately (all levels, not part of the option): the port spawned one leaf per drawn frame while walking, ~8x the
PS1's rate at 120 fps; now one per 2 PS1 game frames (`RUGRATS_LEAFRATE=0` = old).

Ceiling fan part (debug `RUGRATS_FANSTILL=0` = this part off, `RUGRATS_FANLOG=1`): Let There Be Light (db 12) is set during a power cut, but the original keeps the kitchen ceiling
fan turning. The fan is a generic spinning prop: its 1/30 s timer callback `8004e2ac` adds the s16 speeds
`obj+0x2c/+0x2e/+0x30` x vblanks to the angles `obj+0x24/+0x26/+0x28`. Fixed: a hook zeroes those speeds for model 94
(`obj+0x96`) in db 12 only, so the blades keep their spawn angle; other spinning props and other levels are untouched.
Switching back to Original in the level gives the fan its speed again. Idea by flamespeedy.

Furniture part (debug `RUGRATS_NIGHTFURN=0` = this part off,
`RUGRATS_NIGHTCLUT=<hex CLUT>[:<hex source CLUT>],...` replaces the list, `RUGRATS_NIGHTDBG=1` paints the listed
palettes red, `RUGRATS_NIGHTLOG=1`): Let There Be Light (db 12) is dark because its palettes (CLUTs) are dark; room and
prop polygons are drawn at the neutral colour 0x808080. A few kitchen furniture textures kept daytime palettes on the
disc, so they glow next to the room; the PS1 shows the same (VRAM equals the disc bytes, nothing is darkened at run
time). Fixed, while db 12 runs: the centre drawer front and the orange cabinet doors get the palettes of their own
night versions elsewhere in the kitchen (the other drawers, the counter doors: same texture layout, so they look exactly
like those), copied in VRAM; the stove front and the fridge doors / side edges are scaled (red and green x 0.30, blue
x 0.45); so is the light teal door panel (6edd, a room texture). Untextured props are darkened in their model data in
RAM, found through the object draw hooks: the bathroom trash can (model 81, colour table at model header +0x18), the
potted plants (models 949 / 950 / 951, flat-face colours of pot, soil and flat leaves; stems are already dark), the
door knob (model 527), the coffee tables (model 132), the garage cardboard boxes (models 961 / 962), the stair
handrail posts (model 1271), Tommy's bed sheets (model 1092), the purple toy on his toy chest (model 383, flat faces)
and the Reptar doll on his nightstand (model 1130, plus its texture CLUTs 551d / 6d5d / 6d9d / 6ddd; the nightstand
itself is CLUT 6d1d), the small green lamp on the dresser (model 388) and the underside of the kitchen ceiling fan
(model 94: orange light cover and grey), the golf clubs and bag (model 964) with the trash can in front (model 263),
in the laundry the washer and dryer (models 958 / 959), the sink (963) and the bench (960), the kitchen hood (239), the
living room floor lamp stand (138), the inside of the fireplace (953), the ball (954) and the frame of a side table
(134; its drawer fronts are a dark texture already), and the upstairs bathroom's shower curtain rod and rings
(model 61: colour table, and since 2026-12-22 the rings' flat sides as a row of their own; the curtain itself is
textured), and the inside of the fridge (2026-12-03: door inner panels and shelves
5cdd / 521d / 515d / 511d / 719c, bottles 54dd, milk 71dc, scaled; from outside it showed as a white strip at the
left door's edge), and the inside of the kitchen cabinet doors (models 213 / 214, flat faces: orange inside, brown
edges; the fronts are the 575c texture above), and in the bathroom the underside of the toilet's tank (model 65) and the
bottom edge of the mirror (model 1081), flat faces the level left in their daytime greys: these two get the tone of the
mirror's own night frame (red and green x 0.18, blue x 0.46). A model with more than
128 colour words takes several rows (the golf clubs: two). Original puts
the saved colours back. Save states keep the model rows by model id (`hooks.nm3_*` = rows 0..31 and, since the cabinet
doors, `hooks.nm4_*` = rows 32..63; fixed 32 x 128 layout each, older states load with rows past 31 collected afresh); states
from the two earlier test layouts are converted. Uploads over a listed CLUT re-arm it, other levels are never touched,
save states keep the state (older states are handled). Stale rows (2026-12-03, user: a long dark sliver across the
stairs): a row holds the colour word addresses of the model as it was loaded; when the models land elsewhere (the
banister pieces add 3 bank entries = 12 bytes to DB12MOD, so an older save or the option toggled moves every model
by 12 bytes) a row could keep darkening its old addresses, which are then the last 12 bytes before the colour table
= the last vertex words (seen: models 81, 94, 134, 239, 61, 263; 263's far vertex drew a long dark triangle over the
stairs). Now a row is dropped when DB12MOD.BIN is read and whenever its addresses no longer match what its model
yields (re-collected on the next draw; logged with `RUGRATS_NIGHTLOG=1`). Damage already in a save state stays until
the level's models are loaded again. (The range hood "not covered" note of the first version is out of
date: it is model 239 above.)
Power back on: the level's last cutscene (Triangle on Spike: the fridge opens, then the power comes back) cuts to a lit
copy of the kitchen, camera room 44 (first byte of the room queue `0x800E00C0`; the dark kitchen is room 19, gameplay
never uses 44). While the camera room is 44 every darkened palette and model colour is put back to its vanilla value,
so the lit room looks exactly like Original (checked pixel for pixel to the end of the level). The check also runs from
the object draw hooks, because the timer pass that normally drives this part does not run in cutscenes. Debug:
`RUGRATS_NIGHTPOWER=0` keeps the furniture dark there. The ceiling fan part also stands down in room 44 (fan counts as
powered), but the fan is never drawn or ticked after the cut, so nothing changes on screen.
Fridge light: in that cutscene the fridge's inside (the palettes above plus the left compartment's 531d / 729c) goes
back to vanilla on the first frame the doors move, before the power comes back, as if the fridge light came on. The
doors are tagged object 0x259 (tag list `*(gp+0x2bc)`, count `gp+0x2c4`, objects `*(gp+0x2c0)`), angle `obj+0x24` =
0xfc00 while closed. Debug: `RUGRATS_NIGHTFRIDGE=0` keeps the inside dark until the power comes back.

Garage sky (2026-12-03): the garage door's window panes are transparent texels in every house level, but the game only
draws the sky (80088c80 / 80088e0c from the level loop) when the camera's room has flag 0x10 (room records at
`*(0x800C4A8C)`, 0x70 bytes each, flags word +0xc). Chuckie's Glasses sets it on the garage (room 18), Let There Be
Light does not, so its panes showed the black clear colour. With the option on, db 12's room 18 (recognised by its box
words) gets the flag, and the panes show the level's own night sky. Debug: `RUGRATS_GARAGESKY=0/1` overrides this part;
`RUGRATS_SKYLOG=1` logs every room's flags once per level and each new caller of the camera-space drawer 800243c4.

Dog house (2026-12-03): Let There Be Light places the backyard dog house (prop 1070 = 0x42e at obj+150) at
52043,-54,25662, 1262 / 1012 units further into the corner than the house level (50781,-54,26674), so the back fence
runs through its body. With the option on it is moved to the house level's spot (same model and rotation); off moves
it back. Its collision follows it. This uncovers a Reptar pickup in the corner that it used to hide. A first try that
drew it over the fence without hi-res depth (as a PS1 paints it) still let the fence show from some angles.
Debug: `RUGRATS_DOGHOUSE=0/1` overrides this part; `RUGRATS_OBJLOG=1` logs each drawn object once per level.

Couch (2026-12-03): Let There Be Light's family-room couch (model id 1080, 35 dark blue shades) has the same mesh as the
daytime couch (id 112), but its gouraud faces' colour indices are scrambled, so a corner gets a different shade from
each face around it and the side looks split into pieces. With the option on, each face gets the daytime couch's
indices for the same corners, mapped to the nearest LTBL shade (daytime blue x 0.54), and the 8 flat seat faces the
matching shade; off writes the vanilla words back. Debug: `RUGRATS_COUCH=0/1` overrides this part.

Seasonal Decorations (Enhancements page, ini `[game] seasonal`: 1 On = default, 0 Off; `RUGRATS_SEASONAL`,
2026-12-18): a Christmas tree (tree skirt, trunk, four tiers of branches, ornaments, a star on top) with six wrapped
presents underneath on the living room floor, against the wall (twice its first size: about six times Tommy's height, the star just under the ceiling; the house's toy guitar, which starts on that spot, is moved aside). The models are the port's own (`runtime/seasonal.c` builds them in
code: untextured flat-shaded polygons in the game's model record format, shading baked in; no game data), added to
the house's model bank as objects 24 / 25 (static-prop records the house never uses) with one spawn record each, by
`runtime/hubrooms.c` when the house loads: on top of the merged house with Hub World Enhancements on, else on top of
the disc's own spawn list and model bank. The game gives the two objects its usual round blocker (about 1130 units),
so Tommy walks around the tree and presents. Applies the next time the house loads (a quick save made in the house
before keeps its house as it was until you enter and leave a level). Debug: `RUGRATS_SEASPOS=x,y,z,yaw` (place /
turn them), `RUGRATS_SEASONLY=0` tree only / `1` presents only.

Hub World Enhancements (Enhancements page, ini `[game] hub_world`: 1 On = default, 0 Off = original;
`RUGRATS_HUBWORLD`). On: the house's hall door and kitchen door lead into the family room and the garage. The game
has these rooms only in Chuckie's Glasses (db 10), built in the same house coordinates; when the house loads, the
port builds a merged house from the player's own disc (`runtime/hubrooms.c`): db 10's two rooms and their doorways
(geometry, portals, collision cells, 17 static objects, 3 models), the hub's two door knobs removed, every borrowed
picture found again in the hub's own texture sheet (6 missing palettes put into unused palette slots). The hub had
almost no memory left, so it gets a 12 KB bigger object pool and a 512 KB heap extension in the port's extra RAM
(kept in save states). Applies the next time the house loads; Off gives the original files. Debug:
`RUGRATS_HUBLOG=1`, `RUGRATS_HUBDUMP=<dir>` (writes the merged files: game data, never share them). Also new:
the game's debug pause box (`8001d480`, e.g. "MemAlloc() failed") now writes its text to `rugrats.log`.
Front door closet (same option, 2026-12-06): the teal door in the front room, next to the family portrait, is
closed with nothing behind it in every level but Touchdown Tommy (db 21), where a small closet is behind it. The
merged house adds db 21's closet and its doorway as rooms 48 / 49 (geometry, portals, collision cells, textures
found in the hub sheet), takes the hub's closed door faces and knob out and puts db 21's door object there, swung
60 degrees out into the front room. db 21's door is hinged on the other jamb, so it is hinged on the far jamb here
and its model (bank 498) is mirrored front to back: the knob is on the same side as the hub's own. The closet can
be walked into. The house parks seven Reptar bar spawn records (object 835) inside that closet spot, where no room
used to be, so the game filed the bar under room 0 and never drew it in the world; inside the new closet room it
was drawn wherever the game had moved it, through the walls. Hub spawn points in no hub room that the closet rooms
would take are moved 1500 units east into the wall behind the closet (checked against every room box: in no room
again). Golf bag and bedside table (same option, 2026-12-07): the golf bag in the front room's corner by the
closet (object 399, the Ice Cream Mountain entrance: its spawn record carries the level, so the label and
Triangle go with it) stands in the middle of the closet, against its back wall facing the door, turned 90 degrees to fit. Its corner gets the small
bedside table from the parents' room upstairs (bank 407) without its lamp: the lamp faces are dropped and the
hole in the table top filled, and the copy goes in as bank 385 under object 66 (never spawned in the house),
drawers toward the closet door. Both only with the closet; coming back from golf, Tommy now starts by the closet
door instead of the old corner (return spot table 0x800B8718, 16 bytes per db, holes 23..31). Ice Cream
Mountain's entry cutscene was staged at the old corner, so while it runs (streamed cutscene in the house, db 25
next) the bag stands on the bedside table there, turned as the disc places it, its node moved into the front room's object list so it is drawn
(hubrooms.c `hubrooms_golf_cut`); the house reloads with the bag in the closet. Its opening close shot looked at the bag's body (the bag sits 1104 higher), so `hubrooms_golf_cam` turns the camera of each packet (header quaternion, before the game or Smooth Cutscenes read it) about its own right axis to aim 1104 higher than the disc's shot: fully over frames 1..19, easing to nothing at frame 63, where the pull-back reaches the disc's wide shot (`RUGRATS_GOLFCAM=0` = disc camera).
Let There Be Light (db 12) has its own golf bag (object 964) in that corner, and there the closet door stays shut,
so with this option on the bag is left out of that level too: its spawn record (DB12LP.BIN record 186) is read as
kind 5, which the spawner skips (cdrom.c `ltbl_golf_fix`, also on crbath.c's copy of the file for the stair
banister). Applies when the level loads. `RUGRATS_LTBLGOLF=0/1` overrides.
Garage door opener (same option, 2026-12-07): the merged garage also gets Let There Be Light's garage door opener
(object 169, the ceiling box and the door tracks; see Garage Door Opener), which db 10 never places.
Toy chest (same option, 2026-12-07): the toy chest in Tommy's room (object 383) is an entrance to the Training
Level (db 16): its spawn record gets +46 6 and +66 16 like the house's level entrances (label "Easy / Training
Level", sparkles, Triangle). The game only starts db 16 from the title menu, so (only when it was entered from the
chest, remembered in save states): the pause menu's Quit Level is not turned into Quit Game (load hook 80039cc8),
and back in the house (Quit Level, or the level's own exit door to db 1) Tommy starts in front of the chest
instead of the default start (db 16's return spot set; load hooks 80078f28 / 80078f4c get past the game's 'after
db 16: default start' check). Started from the title menu, the Training Level behaves as on the disc.
If db 21's
data is not as expected the closet is left out (log line) and the rest is built as before. Debug:
`RUGRATS_CLOSETDOOR=0` leaves the door object out.
Bathroom ceiling (Minor Fixes since 2026-12-03; hubrooms.c `bath_ceiling_fix`): the bathroom's green ceiling had a two-tile beige
patch just inside the door. The game's level data gives those two ceiling quads the hall ceiling's texture entries
(palette 0x771c instead of the bathroom's 0x765c). The merged house gives them the bathroom's own entry (corners
reordered like the neighbouring quads). Chuckie's Glasses (db 10), Let There Be Light (db 12) and Egg Hunt (db 18)
have the same mistake: cdrom.c `bath_ceiling` rewrites those two 8-byte face entries as the level file's sectors are
read (only if they still hold the disc's bytes), and the house's own file when Hub World is off. All follow Minor
Fixes. `RUGRATS_BATHCEIL=0/1` overrides. A save state keeps the level it was saved with until that level loads
again.
Alphabet block (same option; hooks.c `hooks_hubblock_frame`): the house loads five alphabet blocks (391..395) on the
living room floor, but the set-up after the "Reptar Puzzle" cutscene, which also runs on every later visit, hides
them. Block 392, the one Egg Hunt has, is put back at the same spot as there (10295,765,9197) once per house load,
after that cutscene has been seen; it can be picked up. The other four stay hidden. Debug: `RUGRATS_HUBBLOCKLOG=1`.
Grandpa asleep (same option, `RUGRATS_GRANDPA=0/1` overrides it; hooks.c `hooks_grandpa_frame`): the opening
cinematic shows Grandpa asleep in the living room's green armchair. He is in the house as character id 0xd too, but
parked out of sight. In house gameplay he is put in the chair at the cinematic's spot each game frame and plays its
sleeping animation: the 169 poses (16 bone quaternions each) are read once from `OPEN.BIN` on the player's disc and
played at the cinematic's 30 poses/s forwards then backwards, blended between poses. Placement is what the cutscene
player does (position, `8004a218` into the room list, bones into the skeleton, `8002b240`); not while a streamed
cutscene runs. His eyes are shut too: character eye strips are TIMs on the disc (`DATA/MENU/TIMS/xxEYES.TIM`, frames
open / shut / half) and a per-level mask (table `0x800B91A0`, loader `80074b9c`) says which ones a level loads; the
house leaves out Grandpa's (`GREYES.TIM`, bit 0x40), so its VRAM only has the open eyes. With the option on, the
house's mask gets that bit (the game loads and frees the 1.6 KB strip itself) and the shut frame is uploaded through
the game's `80075304(13, 1)` once per visit; a streamed cutscene puts the open frame back. When no strip is loaded (a save state
made in the house by an older build) the shut frame is read from the disc's `GREYES.TIM` and written to VRAM directly. Debug: `RUGRATS_GRANDPALOG=1`; `RUGRATS_OBJLIST=<vblank>[,...]` (one value < 100 = every n*100
vblanks) logs every object in the room lists and the id table cutscenes use.

Kitchen chairs (same option, `hubrooms.c`): Egg Hunt places two chairs the house lacks, the third dining chair (object 210 at
15001,-2,14451) and the high chair (object 220 at 15542,-186,6623). Both are added to the house's spawn list at the same spots; the
high chair's model (bank 376) is not in the house's model file and comes from Chuckie's Glasses. They are solid. Applies when the house loads.

Laundry room shelf (same place in the code): Chuckie's Glasses, Egg Hunt and others have a second shelf in the laundry room, on the
wall by the washer (object 246 at 39452,-1166,19498; the first hangs over the sink). The house lacks it; it is added at the same spot
with the house's own model.

DiDi at the sink, Stu at the computer (same option; hub_actors.h "Posed parents", `hooks_didi_frame`): DiDi (character
id 0x10) and Stu (0xf) are parked out of sight by the front door like Grandpa. In house gameplay DiDi stands at the
kitchen sink washing up and Stu sits on a basement crate typing at the computer: both use their standing idle (111
poses) read once from `CINEPAK4.BIN` on the player's disc (streamed cutscene files interleave 4 streams; each data
sector is a u32 stream id plus one packet in the `OPEN.BIN` layout), played forwards then backwards, with a pose added
on top per bone (DiDi: leaned in, both hands in the basin, the right one circling; Stu: seated, hands on the keyboard,
elbows tapping). The crate (prop 0x2d spawned at 16616,7521,-10291) is moved in front of the desk and 200 units down
into the floor (Stu's seat reached below its top, so the top hid his seat at some camera angles); its collision is the
object's, so it moves too (Tommy can still climb it). `RUGRATS_STUBOXY=<y>` (default 7721) sets the crate height.
Stu's legs are drawn longer while he sits there (shins x1.8 so his shoes reach the floor, thighs x1.35 so his knees
sit further out, hips x1.3 front to back so his seat shows past the jacket hem from above): only during his draw, by scaling the leg bones' length offsets and the GTE matrix of the leg meshes,
so game data, states and cutscenes never see it. `RUGRATS_STUSHIN=<x>` / `RUGRATS_STUTHIGH=<x>` (1 = off), `RUGRATS_STUHIPS=<axis>,<x>`. No collision of their own. The computer on the desk is lifted 70 units so the desk
top no longer paints over the keyboard's front rows from close by (the original does that too). Drawing: each bone of
a character gets its own model id, so the model sort fix never sorted a posed parent's limbs against each other and
Stu's bent legs flickered as the camera turned; all points of Grandpa, DiDi and Stu now share one id
(`gte_oid_fixed`, set in `dcls_run`; `RUGRATS_POSEDSORT=0` = off), while other models keep the game's order. Their
own faces use a 2-unit gap instead of 24 (`RUGRATS_POSEDGAP`), and Stu's legs (bones 1 2 3 5 6 7, id 4092, switched
per part in the model draw hook `80010000`) are hidden behind his body (id 4093) even up to 100 units in front of it
(`POSED_LOW_GAP`, `RUGRATS_POSEDLOW=0` = off), so his shorts show over the bent knees. Debug: `RUGRATS_STUHIDE=<bone>,...`
skips drawing those parts. Debug per character (prefix `DIDI` /
`STU`): `RUGRATS_<p>=0/1`, `<p>LOG`, `<p>POS=x,y,z[,yaw]`, `<p>ROT=bone:ax,ay,az[:amx,amy,amz[:phase]];...` (replaces
the pose), `<p>HZ`, `<p>CLIP`, `<p>ID`; `RUGRATS_OBJMOVE=<hex obj>,x,y,z` (header comment in hooks.c).

Angelica under the backyard tree (same option; hub_actors.h `pa_angel`, hubrooms.c `tree_box`): Angelica (0x258) is parked
by the front door in the house too. In house gameplay she sits on the lawn with her back against the big tree, in
the notch of its foot that faces the yard, legs out and apart, the green COOKIES box she carries in Cookie Race
just past her feet (object 442, lying on its back with its open end toward her, far enough out that only her hands
go into it: one more spawn record, so it appears when the house loads; its
pick-up bit is kept clear). Her arms and head play the cookie-eating shot of a Cookie Race cutscene, read from
`CINEPAKE.BIN` on the player's disc (stream 0, packets 63..91, at the cutscene's own 18.75 per second), twice
forwards and back, then she leans in and dips both hands into the box (1.6 s) and starts again. Cutscenes only move
upper bodies, so the seat (thighs forward and apart) is added per bone, as for Stu. She shares DiDi's draw id.
Debug: prefix `ANGEL` as above, plus `RUGRATS_ANGELREACH=<ROT syntax>` (the reach pose), `RUGRATS_ANGELCYC=<munch
passes>,<reach s>,<poses/s>` (1000 = hold the reach), `RUGRATS_TREEBOX=x,y,z,qx,qy,qz,qw` (the box's spawn record).

Phil and Lil in the sandbox (same option; hub_actors.h `pa_phil` / `pa_lil` / `twin_bucket`): the twins (0x261 / 0x260,
parked by the front door too) sit in the backyard sandbox facing each other, Phil on the +x side, Lil on the -x side,
with the yard's yellow toy bucket (object 1152, moved from the lawn beside the sandbox; its pick-up bit is kept
clear) between their feet. The seat is the Circus Angelicus cutscene's (`CINEPAKA.BIN`, stream 1, packets 70..180,
where both sit on the floor); their arms play a key track on top: one hand down into the sand at that side, up over
the rim, a dip into the bucket, back, then the other hand. They keep out of step: own cycle lengths (7.0 / 7.9 s),
every pass its own speed, pause and reach, and a slow head sway. The bucket moves at once, also in old states.
Debug: prefixes `PHIL` / `LIL` as above, plus `RUGRATS_<p>KEYS=cycle,phase|t:<ROT syntax>|t:...` (replaces the key
track; `|` between keys), `RUGRATS_<p>KVAR=<variation>` (0 = every pass the same), `RUGRATS_TWINBUCKET=x,y,z`.

Chuckie and Susie kick a ball (same option; hub_actors.h `pa_chuckie` / `pa_susie` / `kb_*`): on the backyard lawn
Chuckie (0x6f0, parked in the hub) stands 1150 in front of where Tommy stood in the user's save, Susie 5000 (~10
feet) further on, facing each other, and they kick the yard's purple ball (prop 0x48c, moved from the lawn; not
pickable while the option is on) back and forth: every 3 s one kicks (wind-up, swing, follow-through: a
Catmull-Rom key track on the hip, knee, ankle and waist), the ball rolls to the other's feet in 1.4..2.1 s with a
first hop, turning as it rolls. Susie is otherwise only in Mini Golf: her skeleton and models are read from Mini
Golf hole 1's `DB23HIE.BIN` / `DB23MOD.BIN` on the player's disc and built into RAM at 0x80780000 (the way the game
loads Chuckie's), and she is drawn as a second draw of Chuckie's object with her skeleton swapped in; her textures
are on the shared character page every level loads. Both stand on Chuckie's quiet standing stretch of the House
cutscene (`CINEPAK3.BIN`, stream 0, packets 151..250). Debug: prefixes `CHUCKIE` / `SUSIE` as above
(`RUGRATS_CHUCKIELOG=1` also logs each kick).

Baby gate (same option, 2026-12-20; hooks.c `gate_*`, `rt_hook_8004f4a0`): the playpen gate in the living room is one of
the game's hinged doors that was never finished. The house places it already open, so Triangle swung it a second time,
at 1/16 of a door's speed, through its own fence, and it never counted as done. Now it starts open as before, Triangle
shuts it and opens it again at door speed with the doors' sounds, away from the player (outward from inside the pen,
inward from outside), from anywhere along the gate. Shut it blocks the way. A cutscene gets it back open. Works with
older save states. `RUGRATS_GATELOG=1` logs it.

Bonus stage replay (same option; hubrooms.c `bonus[]` + hooks.c `bonus_frame`): the game sends you to a bonus stage instead of
the house after a count of first-time level clears (2nd -> No More Cookies, 3rd -> Mirrorland, 5th -> Touchdown Tommy,
7th -> Gold Rush) and never again. Touchdown Tommy's chocolate milk bottle (object 259; its model is the stage's
chocolate version, bank 1245 from `DB21MOD.BIN`, put into the house's bank as 521) stands on the family room rug as
a level entrance to db 21. Once Touchdown Tommy has been finished (bit 21 of `0x800C56B0`) it shows the usual
sparkles and label ("Bonus" / "Touchdown Tommy") and Triangle starts the stage; before that it is a plain bottle
(no label, Triangle and Circle do nothing). Gold Rush the same way: the silver coin pile from its ending cutscene
(object 798, bank 1109 from `DB17MOD.BIN`; textured, so its 32 x 32 coin picture is copied into an unused, all-zero
block of the house's texture sheet and its palette into a free palette slot) lies on the backyard grass, open once
Gold Rush has been finished (bit 17). No More Cookies: the blue and white bowl of cookies from the kitchen table in Cookie Race and No More Cookies
(object 67, bank 386 from `DB13MOD.BIN`; its two 64 x 64 pictures, the stripes and the cookie tops, are copied into the
empty part of the house sheet's palette column and its two palettes into free palette slots) stands on the garage
floor, open once No More Cookies has been finished (bit 20). Spawn records carry a rotation
quaternion at +24..+39 (x, y, z, w in 4.12). Only the house's merged files have them: Chuckie's Glasses and the bonus
stages themselves are unchanged. Debug: `RUGRATS_BONUSFORCE=1` opens them without the clear.

Cookie Race Fixes (Enhancements page, ini `[game] cookie_fixes`: 1 Fixed = default, 0 Original; `runtime/crbath.c`): on the disc, Cookie Race's (db 13) toilet was never given its
texture (every face keeps the placeholder palette 0xffff / page 0x0020, so it draws solid green), the faucet piece
over the sink has 6 such faces, the sink cabinet is missing (the sink sits on the floor), the trash can is on the
other side of the toilet, the rug is on other tiles and two small objects are missing. When Cookie Race loads the
port serves merged copies of its level, collision, object, model and texture files built from the player's disc:
the bathroom's mesh and its two cabinet-top collision cells from the house, objects 64 / 81 moved and the two 1244
added as in the house, the toilet and faucet models from the house, and the 6 pictures plus 6 palettes Cookie Race's
texture sheet lacks copied into empty, unused space of it. The house's Grandpa's Teeth entrance is left out.
The backyard cookie by Spike's doghouse (DB13LP record 224, kind 7, at 50088 208 29801 by the fence, far off the race
path near the end of the race) is moved onto the path, 1200 in front of where the user's save had Tommy (45295 208
32479; `crbath.c`, same option). Applies when Cookie Race loads (a save made inside the race keeps the old spot).
The kitchen's cookie bowl (object 67) and the grey tray beside it (object 66) are spawned 162 and 90 units above the table
top (on a real PS1 too); the merged DB13LP.BIN puts them at y -910 and -635 so they sit on the table.
`RUGRATS_CRBATH=0/1` overrides the option (Hub World Enhancements does not affect it); `RUGRATS_CRLOG=1`, `RUGRATS_CRDUMP=<dir>` (merged files: game data, never
share them). A save state keeps the level it was saved with until Cookie Race loads again.

Armchair Cushion (part of Minor Fixes; `runtime/hooks.c`
`rt_hook_80031834`): Let There Be Light, Cookie Race, Mirrorland, Egg Hunt and No More Cookies (db 12 13 15 18 20) place
a separate seat-cushion object (object id 0x83, model 412, an 8-corner box) inside the living-room armchair (0x82,
model 413), whose model already has its own cushion. The two cushion fronts lie a few units apart, and the PS1 sorts
each face on its own, so they flicker through each other as the camera turns (on a real console too). The house, Chuckie's
Glasses and the Unused House (db 22) only have the chair. With the option on the extra cushion is not drawn (it has no handler).
Takes effect at once. Debug `RUGRATS_CUSHION=0/1` alone.

Banister Gap (part of Minor Fixes; `runtime/hooks.c` `hooks_banister_obj`, from the object draw hooks; debug
`RUGRATS_BANISTER=0/1` alone): the stair banister model (a slanted rail on three balusters; Let There Be Light model
1271 with flat faces, the house model 129 with gouraud faces, and the same mesh in many levels' files) has no face on
the outer side of the top post where the rail ends, so the wall shows through a small rectangle there (on a real console
too: the disc's face list is the same; it repeats one face instead). On: the two faces that close that side below the
rail are replaced by two that cover the whole side, rail end included. The model is recognised by its vertex positions
and face indices; Original puts the disc's faces back. Takes effect at once.
Same part, floating posts (2026-12-03, `banister_posts`): in every house level with the stairs (db 1, 10, 12, 13, 18,
22: the same stairs, the same pieces at the same x / y) eight posts of pieces 865 / 573 / 574 stop 1..55 units above
the step under them (865 at the landing worst; 129, the bottom piece, reaches its steps). Their bottom vertices go down
to 8 units into the step (step top = -4608 + 512 * floor((x - 14336) / 1024), -5120 left of 14336). Recognised by the
piece's position and each post's exact original / fixed bottom, so Original puts them back. Mirrorland (db 15, the
house upside down, the same pieces placed elsewhere) needs nothing: its posts end 60..125 inside the steps. db 22
(the Unused House) has the same pieces at the same places.

Flower Height (part of Minor Fixes, 2026-12-05; `runtime/hooks.c` `hooks_flowers`; debug `RUGRATS_FLOWERS=0/1` alone): the
backyard flowers are prop id 29. The hub places them at y 1074, Egg Hunt at 1074, Cookie Race at 1080 / 1138, but Let There
Be Light (and the unused db 19) at y 670 / 728, 404 too high (negative y is up), so the stems end in mid-air (also on a
console). Fixed flowers below y 1000 are lowered by 404 (stateless-safe: the changed objects are remembered and put back
when the option is turned off). Takes effect at once.

Family Portrait (part of Minor Fixes, 2026-12-06; `runtime/hooks.c` `port_*`; debug `RUGRATS_PORTRAIT=0/1` alone,
`RUGRATS_PORTRAITLOG=1`): the long family portrait on the front room's east wall, left of the front door, is object 569
(DB21MOD.BIN model 0x37c: a brown frame and a picture of three 32 x 32 panels with three palettes). Only Touchdown Tommy
and No More Cookies spawn it; the hub, Chuckie's Glasses, Let There Be Light, Cookie Race, db 18 and the Unused House (db 22) have
the same room and a bare wall. In those levels the model is read once from the player's disc (and the picture and
palettes from DB21A.RAW) and drawn right after the front room (room draw `80033818`, room found by its box), like the
kitchen arch. Its panels and palettes are written to VRAM spots per level (`port_lv[]`) that are zero in that level's
sheet and in live VRAM and that no room texture entry or model face of the level uses (checked offline from the disc's
LEVEL / MOD / RAW files and save states); the faces' texture page, CLUT and uv are moved there, and the spots are checked
every time the portrait is drawn and written again if needed (level load, state load). In Let There Be Light the colours
get that level's own night tone (`port_dark`: red / 10, green gone, blue from the brightness, fitted to its night wall
palettes). Mirrorland (the house upside down) and Be Bad are left out. The Unused House (db 22) uses the
same code with its own spots.

Garage Door Opener (part of Minor Fixes, 2026-12-07; `runtime/garage.c`; debug `RUGRATS_GARAGE=0/1` alone): Let There
Be Light's garage (db 12, also Be Bad, db 19) has a garage door opener, object 169 (model bank 479): the motor box on
the ceiling and the two metal tracks that run from it down both sides of the garage door, spawn record at
46617,-2108,10115 with no rotation. Chuckie's Glasses (db 10), Egg Hunt (db 18) and No More Cookies (db 20) have the
same garage but never place it, although each level's model file carries bank 479 (placed for that level's own
texture sheet and colours: Let There Be Light's copy is dark only through its own night colours, so the others come
out lit like their garage). With the option on, those levels' spawn lists (`DBxxLP.BIN`) are served from virtual
sectors with that one record added, built once from the player's disc; a list that already places 169 is left
alone; Off gives the file table's own entry. Applies the next time the level loads. The hub's garage is added with
Hub World Enhancements (below).

Toy Landing (part of Minor Fixes, 2026-12-08; `hooks.c` `land_tick` / `vm_land_fix`; debug `RUGRATS_TOYLAND=0/1` alone): a toy
that leaves Tommy's hands (throw, set down) is kept with its lowest vertex on the collision floor under it (8002b240)
while it flies and for 1 s after it stops, also right before each of its draws (the game's bounce 8008821c rewrites
its height every frame). The bounce stops wherever the last bounce ends, often partly in the floor: the Cookie Race
block thrown across open carpet should rest at y 768 and stops at 802 in PCSX-Redux (the original game), 835 in the
port at 30 fps, 852 at 60; the train set down 96 units in. Only when the toy is below that floor by less than 400.

Drawer Top (part of Minor Fixes, 2026-12-03; `runtime/hooks.c` `drawer_top`, from the object draw hooks; debug
`RUGRATS_DRAWERTOP=0/1` alone): the pulled-out kitchen drawer (a box: corners +-544, +-131, +-579, front at z +579;
bank 359 in db 10 12 13 15 18 20 21 22, Let There Be Light's dark copy bank 1484) has a front, two sides, a bottom and
a back but no top, so from above the floor shows through it (the bottom faces away and is culled). The back sits
inside the cabinet, so its faces are turned into the top (y -131, facing up, same colour word): bank 359 quad 3
(4,6,1,0) -> (6,7,0,3), bank 1484 tris 6 / 7 (1,4,6) (1,6,0) -> (0,6,7) (0,7,3). Recognised by the corners and the
face indices; Original puts the back back. Takes effect at once.

Bathroom Ceiling (part of Minor Fixes since 2026-12-03, Hub World / "Let There Be Light" Fixes before; `RUGRATS_BATHCEIL=0/1`
alone): see Hub World Enhancements, "Bathroom ceiling". The table in cdrom.c now also has the house without Hub World
(LEVEL01.BIN, LBA 116258 +0x744 / +0x74c, entries 652 / 357 -> 257); the merged house serves the disc's bytes back while
the part is off (hubrooms.c keeps the changed bytes). Cookie Race's bathroom copied from the house (Cookie Race Fixes)
keeps the fixed ceiling either way.

Disable Stage Timers (Enhancements page, ini `[game] no_timers`: 0 Off = default = original, 1 On;
`RUGRATS_NOTIMERS`). The game has one stage clock (gp+0x5b0, 1/300 s ticks, counted down by `8007f5a8`); when it
runs out, each level runs its own timeout handler. In Grandpa's Teeth, 7 Voyages of Cynthia and Mirrorland that kills
the player; in Gold Rush and Egg Hunt it fails you unless you collected enough. On: in those five levels the clock
stands still (it is still shown). The game's own "end now" (timer set to 1 tick when everything is collected) still
ends the round. Aisle 7's pie gallery, Circus Angelicus and the Training Level use the clock to trigger level events,
not to fail you, so they are left alone.

Egg Hunt Fixes (Enhancements page, ini `[game] egg_fixes`: 1 Fixed = default, 0 Original; `RUGRATS_EGGFIX`; `runtime/crbath.c`): on the disc, the mirror over Egg Hunt's (db 18) bathroom sink (object 571, model bank 895) has six placeholder faces (palette 0xffff, page 0x0020; its three bulbs), so they draw from the frame buffer as green squares, on a real PS1 too. With the option on, Egg Hunt is served a DB18MOD.BIN with the hub's bank 895 (same size) and a DB18A.RAW with the bulb picture and palette the sheet lacks copied into empty cells, the same way as Cookie Race Fixes. Applies when Egg Hunt loads. It also makes Egg Hunt's toys pickable (next paragraph) and hangs the lamp over the kitchen table (prop 219) at the house's height: the disc places it at y -2459 in Egg Hunt and -3473 in the house, 1014 lower, with the same model and x / z and raises the two wall cupboards beside the kitchen sink (props 222 / 223, 535 / 534 lower on the disc) the same way (`runtime/hooks.c` `egg_lamp_frame`; takes effect at once, also in save states; debug `RUGRATS_EGGLAMP=0/1` alone).

Egg Hunt toys (part of Egg Hunt Fixes; the old ini key `[game] egg_toys` is no longer read; `RUGRATS_EGGTOYS=0/1` overrides this part).
Egg Hunt has the house's living-room toys in the same places, but the spawner takes the "can be picked up" bit off
every object there (`80045e40`, levels 18 and 21; object flag word bit 0x10000, tested by the idle handler `8005d3b4` before it lifts the
faced object). On: the first gameplay frame of each Egg Hunt visit adds the bit to the objects with the same ids as
the house's pickable living-room toys (396 398 403 581 896: ball, guitar and the others; the red car 401 is not in
Egg Hunt), to the alphabet block (392, which the game lets you pick up in Cookie Race) and to the backyard's ball,
stick and bone (678 679 680; Egg Hunt's glass doors stay shut, so these can't be reached in normal play). Circle picks
them up and puts them down as in the house. Nothing else about them changes. Debug:
`RUGRATS_EGGTOYSLOG=1`.

Angelica in Egg Hunt (Enhancements page, ini `[game] egg_angelica`: 1 On = default, 0 Off = original;
`RUGRATS_EGGANGELICA=0/1`; `runtime/eggrival.c`). The stage is about beating her, but on the disc she is only in its
cutscenes and the goal is to find all 35 eggs in 170 s. On: a real contest. She runs around the ground floor, bends down
and takes the eggs. Two counters count up from 0: yours top left, hers top right. The round ends when every egg is taken
or the time is up; you win with more eggs than she has (a tie is lost). Six of the 66 possible egg places are on high
furniture and only you can get those (and the gold bonus egg). She needs about 5 s an egg (`ER_REST` = her pause after each
one). She has no collision; with the player in front of her she stops, takes another way, and after 2 seconds walks on.
Switched off in a round where she already has eggs, the contest goes on until that round ends.
How: the level keeps her cutscene object (script id 0x258) parked in room 255; each gameplay frame it is placed and posed, and
put back exactly as it was before a cutscene starts. Egg Hunt has no walking animations for her, so they are read from the
player's own disc (her level, db 5: DB05ANM / FRM / ROT.BIN; format in the file's header comment). She takes an egg through
the game's pickup routine `800514b0` with the item type blanked, so nothing is counted for the player. Her counter is built
with the game's HUD calls. The end check `800797ec` compares your count with the goal at 0x800E2744; the goal is swapped for
that one call. Route: 60 places to stand at an egg and 25 way points in `er_node[]`. Tests: `RUGRATS_EGGANGLOG=1` logs,
`RUGRATS_EGGANGSTART=<n>` starts her at egg place n.

Final Level Behavior (Enhancements page, ini `[game] final_level`: 1 Enhanced = default, 0 Default = original;
`RUGRATS_FINALLEVEL`). Enhanced = four parts, all on or all off: (1) stay in the level after the last piece, (2) a
"Final level unlocked!" screen, (3) the hub TV as the final-level entrance, (4) progress kept after the credits.
Default = the original game.

(1) Back to level: taking the Reptar bar that earns the 12th puzzle piece runs the "You earned a puzzle piece"
screen, the puzzle (`80092c68`) and the "You did it!" screen inside that frame of the level. Then the game sends
`800781f8(player, 7)` = "leave for database 7" (the final level), from the end of the puzzle (ra `80092d7c`) and from the
bar pickup (ra `8005180c`). The message's handler `800771d4` writes the database to `0x800C4918`, which ends the level
loop. A hook on `800781f8` drops those two db-7 messages only, so play goes on where the bar was taken.
Levels that end some other way (Mirrorland's last balloon etc.) earn their piece in the level-complete handler
`80076d6c` (or the main loop's level exit `80018208`), which also runs the puzzle through `80094978` ("all 12 just
earned?", which also shows "You did it!") and on 1 sends db 7 (ra `80077030` / `80018364`) in place of the level's
normal exit. A hook on `80094978` makes it return 0 to those two callers (ra `80076ea8` / `80018318`), so the level
ends as it does for pieces 1-11 (Mirrorland: "Returning to Pickles' Home", hub). `8004d414` is not touched. Note: with this on, the final level is not reached
through the puzzle (use the TV, Level Select, or set the option to Default).
Puzzle facts: piece positions (x, y halfwords, 8 bytes each) at `0x800E7260`, homes at `0x800BB38C`, start spots at
`0x800BB32C`; d-pad moves the held piece 7 (x) / 3 (y) per game frame; X places it if
((home x - x) * 320 / 512)^2 + (home y - y)^2 < 101, else it goes back to its start spot.

(3) TV to the final level: once all
12 puzzle pieces are in place (`80094b8c()` == 12), the TV in the house hub works like the game's own level entrances:
walk up to it for a red "Final / Reptar 2010" label with sparkles, press Triangle to play Reptar 2010 (db 7). The TV keeps
its own hint. Its label only shows while no other entrance label does (the Egg Hunt basket is next to it). How: hooks.c
`tv_frame()` (once per game frame from the timer-pass hook) gives the TV object the game's entrance handler `8004f78c`,
db 7 at obj+108 and the label callback `80049eec`, and starts / stops its label timer by distance (2500, same room); the
label hook points the level-7 difficulty case at the red "Hard" case and shows "Final" in that string's slot, for the
TV's calls only. Debug: `RUGRATS_TVFORCE=1` (unlocked without the pieces), `RUGRATS_ENTLOG=1`.

(4) Keep progress after the credits: the final level's ending sets the credits byte `0x800C3E80` and leaves the level
loop with next db -1. For db -1 the main loop wipes the progress block inline (`80018264..800182ac`: flags incl. 0x200
"game beaten", puzzle pieces earned / placed, Reptar bars taken / spent), plays the credits, and goes through the title
front end `80030158(-1)` (which, without a memory-card load, also runs the new-game reset `80094cfc` -> `80091a44`).
Enhanced copies the block (+0x34..+0x147 and the flag word +0x30 except 0x400) at the level exit (hook `8006ee14`, only when the credits
byte is set), puts it back right after the wipe (hook `8008a7ec` from ra `800182b8`) and skips the title's new-game reset
once. Quitting to the title and a later New Game still reset as before. Flag 0x10 opens the hub entrances to db 3, 4
and 6 (`8004f78c`, else hint 0x2c8 "you'll need more puzzle pieces"); the level-complete handler `80076d6c` sets it
when db 15 is finished. Saves from the first version of this part (it kept only 0x200) lost it: with Enhanced, a beaten
game (0x200) with all 12 pieces earned gets 0x10 back at each level start and on Triangle at an entrance.

(2) Final level unlocked: the "You did it!" screen is followed by a second
screen, "Final level unlocked!" (yellow) / "Go see what's on TV!" (pink); X returns to the level. How: hook on the
puzzle message screen `80093048` (fade in, wait for X, fade out), only from `80094978` (ra `800949d0`). After the
first run it points the line objects (`0x800E7300`, 3 x 0x2c bytes; drop shadows at `0x800E7390`; +0x14 string,
+8 x, +0xa y) at its own strings, hides line 3, re-centres with `8002e144(obj, 1)` and runs the screen again. The
strings borrow 64 bytes at `0x80015EBC` (the "You did it!" / memory-card texts), restored afterwards.
Line text: `0x800BB4E8 + 4 * id` (228 "You did it!", 230/231 the two pink lines; set up by `80094178`).

Turn step (always on; `RUGRATS_TURNFIX=0` = original): in the player movement `8005be24` the turn step is
rate x ticks >> 6 (tick read at `8005c7ec`). If the wanted heading is reached within gp+0x44c after that step,
the turn target `obj+0x2c` snaps to it; otherwise `obj+0x2c += step`, built on its own last value, so it keeps
spinning and the facing `obj+0x24` (which eases toward it) wobbles. At the PS1's 10 ticks a full-stick turn always
snaps in its first frame; above 30 fps it did not (turning Spike around toward the camera: ~0.75 s of shaking in
place). That load goes through `rt_load_8005c7ec` (recomp.py `LOAD_HOOKS`, new: a listed load instruction's value
passes through a native function) and sees max(ticks, 10).

Collision probe look-ahead (always on; `RUGRATS_PROBEFIX=0` = original, `RUGRATS_PROBELOG=1`): the movement
collision probe `80064a34(obj, mode)` looks ahead by bbox extent + speed `obj+0x184` x ticks (gp+156), and in mode 2
its step-up check `800645d8` also scales by ticks. The PS1 never steps less than 10 ticks (30 fps); above 30 fps the
look-ahead shrinks. Found on a low ledge in the sewer: after the ledge hop (state 6, handler `8005f310`, anim 5)
Spike stands ~150 units short of the ledge face; the 10-tick probe point lands past that thin face (walks on), a
shorter one inside it (hit), so the walk body's low-speed branch (`80058da4`, `80062cf4`) restarted the hop from the
old start point `obj+0x104/0x10c` at the bottom: endless hop while the stick was held. The hook gives the player's
probe max(ticks, 10) for the duration of the call (real value restored after).

Object wall test look-ahead (always on; `RUGRATS_THROWFIX=0` = original): the object mover's wall test
`80087594(obj, vel, newpos)` (thrown items, particles) probes from the position to newpos + direction x radius and
tests wall faces room by room, entering a room only once the segment reaches its portal. Cookie Race's fence gates
belong to the room behind them but stand in front of that portal: at 30 fps the segment that reaches the portal still
starts in front of the gate (the block bounces), at 60 fps it starts past it (the block flew through). Below 10 ticks
the hook stretches newpos to a 10-tick step for the call and puts the real one back if the routine left it alone.

Ledge hop start point (always on; `RUGRATS_HOPSTART=0` = original, `RUGRATS_HOPSTARTLOG=1`): the probe casts three rays
along the move direction `obj+0x178` (centre and the two bbox corners); the hop snap `80062cf4` puts the player at the
hit point `obj+0x104` + extent back along the face normal `obj+0x114`. Walking slightly off-axis, a corner ray reaches
a few units further than the centre ray; at 30 fps both cross a step edge on the same frame (centre wins), at higher
fps the corner ray often crosses a frame earlier and its corner hit (half a body width to the side) became the hop
start: the player drifted ~230 units sideways per stair (Chuckie's Glasses). The hook moves a contact that is more
than 64 units off the centre ray's hit on the same face plane to that hit, before the snap (player only) Only when the centre
ray fell just short of that plane (distance along the move direction > its reach = bbox extent + speed x
max(ticks, 10), by at most one 30 fps step): if the plane is within reach, the centre ray passed it and found no
face (corner of a ledge caught off-centre), and the corner hit is the real one.

Step-down hop (2026-11-21, always on; `RUGRATS_HOPFIX=0` = original, `RUGRATS_HOPLOG=1`): walking down stairs (hub),
the movement step `800645d8` sets state 4 (hop, handler `8005f1b4`) when its floor probe sees the drop, ~150 units
before the edge. At 30 fps that frame also moves the player 170 units, past the edge. At 144 fps only 34: the hop's
collision (`8005ee78`, `80066014` result 2) finds ground at once, so a full landing (state 10) played on the upper step
and the real hop a few frames later: two hop + land animations per step (28 instead of 12 on the hub stairs; 60 fps:
some steps). The hook lets the walk -> hop change through only once the consecutive frames it fired add up to 10 real
ticks (tick ring `0x800CE0B8[gp+154]`, since gp+156 reads 10 inside the probe, see above); until then the object keeps
its state and walks on. 30 fps: passes on the first frame (unchanged).

Spinning props seen from another room (2026-11-21, always on; `RUGRATS_SPINFAR=0` = original, `RUGRATS_FANLOG=1` also
logs these as "spinfar"): the room system deactivates the objects of rooms the player has left (`80049e5c`: removes the
object's timer, clears obj+0 bit 0), and the spinner callback `8004e2ac` runs on that timer, so the hub kitchen ceiling
fan stopped while still in view through the doorway (walking away from the kitchen). Now, whenever an inactive object
with the spinner callback is drawn, its angles get what the callback would add (speeds x vblanks since obj+0x64) and
obj+0x64 is updated, so nothing jumps when the room comes back. The Let There Be Light still-fan rule still applies.

Damage cooldown (always on; `RUGRATS_DMGCOOL=<ms>`, default 400, 0 = original; `RUGRATS_DMGLOG=1` logs every
damage event): `80077864(msg)` is the damage event (msg+4 = object, msg+0x10 = other object, damaged when set,
msg+0x14 = amount, negative heals). It subtracts from health `obj+0x1a4` (s16, 0..255, 0 = `8007fd0c` death) and runs
the hurt reaction `8008c124`. The game has no invincibility time, so repeated contact with a hazard (sewer pipe in
7 Voyages of Cynthia: 15 per hit, Spike starts at 195) could stack hits. The hook drops a damage event for the player
(`0x800E2B48`) that comes less than 0.4 s of game time after the last accepted one (no damage, no knockback);
heals and other objects are untouched. Not saved in save states (a load clears the cooldown).

Backyard tree in Let There Be Light (always on; `RUGRATS_TREEDMG=1` = original): the big backyard tree (object type
565) has 20 touch damage in the game's object type table (`*0x800C4300 + type * 56`, byte +0x32 -> obj+0x6d). The
player update `8005e1f4` sends the bumped object's (player+0xf4) obj+0x6d through `800780ac(player, 0, amount)`, which
itself drops damage in db 1, 11, 17 and 23..31, so the same tree hurts in db 12, 13, 15, 18, 20 and 21 but not in
the hub. Walking into it in the dark backyard of Let There Be Light cost 20 health per bump; the hook on `800780ac`
drops that send (ra `8005e624`, bumped object obj+0x96 = 565) in db 12 only. The tree still blocks the way.

Note Fade-out (Audio page, ini `[audio] note_fade`: 1 On = default, 0 Off = original; `RUGRATS_NOTEFADE`):
the game's music engine releases notes with ADSR2 = 0000 (linear release rate 0 = -16384 per sample), so every note
end drops from full level to 0 in 2 samples, a click (PCSX-Redux does the same, so it is in the game). On caps one
release step at 256 (full scale to 0 in ~2.9 ms) for every voice; slower releases are untouched. Off is
bit-identical to the original behaviour.

Cutscene Music (Audio page, ini `[audio] cine_music`: 1 Fixed = default, 0 Original; `RUGRATS_CINEMUSIC`, debug
`RUGRATS_CINEMUSICLOG=1`): a game bug. At the end of Chuckie's Glasses, cutscene 76 (Phil Loses HideSeek) pauses the
level music and resumes it when it ends, and cutscene 78 (Chuckie Wins HideSeek) starts in the same frame and calls
the game's music stop `8006ee14`. That stop only runs libsnd SsSepStop when the sequence's "playing" byte (+0x14) is
set, but libsnd only sets it on its next tick after a play/resume request (+0x98 bit 0). So the stop is skipped and
the level music plays under the cutscene's own XA music for the whole cutscene. Fixed: for the cutscene player's stop
(ra `80074318`) a sequence with a pending play/resume counts as playing, so the game's own stop runs. Original is
unchanged behaviour.

The same option covers two faults in the level music's 5 s crossfade (`8006efcc`, started by zones with flag 0x80),
reported in issue 45. (1) A hint text restarts the music when it closes (`8006ede8`), but takes the last track whose
fade had finished. At the sewer exit in 7 Voyages of Cynthia one zone starts the garden music and shows a hint, so
closing the text stopped the garden music and left silence until a zone with other music was entered. Fixed: during a
crossfade the new track plays on. (2) Going back within the 5 s asked for the track still fading out, which was
ignored, so the wrong track stayed. Fixed: the old fade is ended first, then the game crossfades as always.

Reptar Bar Sound (Audio page, ini `[audio] bar_roar`: 1 Chime + roar = original, 0 Chime only, 2 Off;
`RUGRATS_BARROAR`): picking up a Reptar bar plays sound id 0x1c through `8006f26c`, called only from `800517a8`
(bar collected, then the HUD counter update): program 15, one sample (at SPU 0x61b40 in one level, 0x512c0 in the toy store: each level loads its bank elsewhere) that holds both the chime
(rising tones, first ~0.42 s) and the roar (~1.2 s of noise). Chime only lets it start and has the SPU fade that
voice out from 0.42 s to 0.43 s after key-on (user-picked; `RUGRATS_BARCUT=<ms>,<ms>`; `spu_cut_next(voice, ...)`: the voice is taken from the `SsUtKeyOnV` call that sound makes in the same vblank, caller `800517b0`); Off
skips the call. `8007013c` from `8005ea28` (program 0, notes 0x1b / 0x19, SPU 0x2c950) plays around the same time
but is a different sound (it is the footstep). Debug: `RUGRATS_SFXLOG=1` logs every call of the effect wrappers (`8006f26c`, `8006f2fc`, `8006f3a4`,
`8006f438`, `8006f644`, `80070064`, `8007013c`) and of libsnd `SsUtKeyOnV` (`800a99a8`) with args and caller.
Cookie pickup (note for a possible "replace the roar with the cookie chime" option): pickup handler `800514b0` jumps
on item byte +0xa9 via table `0x8001389c`; types 4 and 14 go to `8005199c`, which plays sound 0x1d through `8006f26c`
(ra `800519a4`): program 15 tone 1, SPU 0x53ae0, a ~1.07 s rising chime. Swapping means changing a0 0x1c -> 0x1d in
`rt_hook_8006f26c` for the bar call (ra `800517b0`). Clip: `build/cookie_sound.wav`.

Pie gallery aim (Incident on Aisle 7, no option): left/right while aiming adds the same fixed +-25 nudge per game
frame in `8005be24` (level 3 with flag 0x8 at 0x800C56A8). The PS1 runs that scene at ~17 game fps (PCSX-Redux),
so the reticle turned ~440 units/s there but up to ~3600 at 144 fps here. The `8005be24` wrapper rescales it to
25 per 17 ticks (never more than the game's own step). Measured: a 40/60 s hold turns 294 units at 30/60/144/240 fps.

Aim lock turn speed (always on; `RUGRATS_LOCKAIM=0` = original, `RUGRATS_LOCKAIMLOG=1` logs each step): while the
player's aim is locked (`player+0x188` bit 0, e.g. Tommy aiming on the shuffleboard, database 2), `8005be24` turns
the target heading `+0x2c` by 1/8 of what is left (1/16 in fine mode) every game frame, capped by rate x tick >> 6.
Both are per game frame, so the aim settled 2x faster at 60 fps, 4x at 120 and 5x at 150 than at 30. The
`8005be24` wrapper rescales the step by the real time step against the PS1's own game frame (an eased step by
k(1 - ((k-1)/k)^(ticks/ref)), a capped step by ticks/ref). ref = 14 ticks on the shuffleboard (PCSX-Redux runs that
scene at ~20 game fps: frames of 15 and 10 ticks), 10 elsewhere. Measured holding Left: 30, 60, 120 and 150 fps
follow the PS1 curve (centre to the left edge in ~1.4 s; within ~5 units of 4096 after the first 0.3 s).

Goose feathers on the shuffleboard (always on; `RUGRATS_FEATHERS=0` = 30/s, `RUGRATS_PARTLOG=1` logs every particle
spawn): the goose's emitter (`8005389c` -> `80052b60` -> particle spawn `8008864c`) spawns one feather each time its
1/30 s timer fires, and the timer fires at most once per game frame. The PS1 runs that scene at ~20.7 game fps, so it
showed 20.7 feathers/s; the port showed 30/s at every frame rate. The `8008864c` hook (database 2, that call only)
lets a feather through only once 14.5 ticks (1/20.7 s) of game time have built up. Measured: 20.7 feathers/s at
30, 60, 120 and 150 fps.

Reptar's fire breath (Reptar 2010, always on; `RUGRATS_FIRERATE=0` = old): the breath (call at `8005ce64`) spawns one
fire particle per game frame through `8008864c`; each gets an animated sprite (`80086114` type 3 -> `8008a22c`,
sprite 0x1017) from a pool of 32 slots. The PS1 runs that scene at ~9.8 game fps (PCSX-Redux replay of a user save:
8 spawns per breath, one per game frame); the port spawned one per drawn frame (64 per breath at 120 fps). Past 32
the sprite allocation fails, and those particles drew with empty texture fields: texture page 0 / palette 0 / uv 0 =
the top-left screen pixels, additive, 100+ times = a white blob over the fire, and the game's 150-packet cap left
gaps where buildings and trees vanished. The same game-time gate as the feathers now lets one fire particle through
per 300/9.8 ticks (first one of a breath at once). Measured: 7-9 particles per breath at 30, 60, 120 and 144 fps, at
most ~50 fire packets (Redux: 42-45), no empty ones.

Golf aim speed (Game/Input page, ini `[game] golf_aim`, default 100): in the golf holes the game turns the aim a fixed
step every game frame, so at 120 fps it turned 4x as fast as on a PS1 (30 game fps). The fix scales that step by the
real time step; the value is a percent of the PS1 speed (25 / 50 / 75 / 100 / 150 / 200), 0 = "Uncorrected" (old
frame-rate-bound behaviour). Debug: `RUGRATS_GOLFAIM=<percent>`, `RUGRATS_GOLFLOG=1`.

Skip intro (Game/Input page, ini `[game] skip_intro`, default 0): boots straight to the title screen. The boot function
`800185f8` shows the legal screen (`80030010(0xea, 5)`, a still for 5 s) and plays the THQ / Nickelodeon / n-Space
logos through their movie wrappers `8008b230` / `8008b27c` / `8008b0b4`; hooks skip exactly those calls (checked by
return address). Attract demos and the credits still play. Takes effect at the next start. Debug: `RUGRATS_SKIPINTRO=0/1`.

Skip scenes with (Game/Input page, ini `[game] skip_scenes`, default 1): the scene player `8007424c` ends on a new press
of Triangle (input slot 13). With this on, a new press of Start or X while a scene runs reaches the game's pad decoder as
Triangle too (hook `8001acc0`). 0 = only the buttons of the disc's own program.

European discs, music tempo: their music player (`SsSetTickMode`, `800a8fa4`) reckons with 50 ticks a second and gets our
60, which made every song a fifth too fast. `pal_music()` in `hooks.c` gives it the real rate.

## Discord Rich Presence

Your Discord profile shows **Rugrats: Search for Reptar**, the level you are in (e.g. "Toy Palace", "Golf: hole 3",
"In the menus") and the time spent in it. `runtime/discord.c` talks to the Discord desktop app over its local pipe
(`\\.\pipe\discord-ipc-N`) from a background thread: no SDK, no DLL, no network, and the game never waits on it. If
Discord isn't running it retries every 15 s. The level is the game's current database (`0x800C5678`).

It works out of the box: the game has the project's own Discord application ID (`1570819608427110562`, named
`Rugrats: Search for Reptar`, which Discord shows as "Playing ..."). Just have the Discord desktop app running.

To use your own application instead (e.g. for your own art), create one at https://discord.com/developers/applications
and put its **Application ID** in `rugrats.ini` (ini only; the launcher has no field for it):
```ini
[discord]
client_id=123456789012345678
enabled=1
; optional: art uploaded under Rich Presence -> Art Assets, by its key
image=logo
```
Empty / absent `client_id` = the built-in ID.

F1 -> Game -> **Discord status** turns it on/off (Off clears the status at once; `enabled=0` in the ini).
Debug: `RUGRATS_DISCORD_ID=<id>` overrides the ini; the log shows `discord: ...` lines (connected, status, errors such
as "Invalid Client ID").

## RetroAchievements (casual mode)

The game can earn the existing [RetroAchievements](https://retroachievements.org/game/826) set for Rugrats: Search for
Reptar. RetroAchievements allows recompilations in **casual (softcore) mode only**, so that is all this port does:
hardcore can't be turned on, and `runtime/ra.c` refuses to send any request that asks for hardcore (or a leaderboard
entry, which RA ranks in hardcore only). Windows, Android and Linux; off unless you turn it on. It works however the
game is started: from our launcher, from RecompLauncher (its page shows "Works with RetroAchievements (casual)"), or
`Rugrats.exe` on its own.

Build: nothing to install. `runtime/ra.c` goes through the RetroAchievements part of the Recomp Achievements library
(`recomp/vendor/rl_achievements`, built with `RL_ACH_WITH_RA`), which runs rcheevos (RetroAchievements' own C library,
MIT licence) in `recomp/vendor/rcheevos`: both unmodified, a pinned rcheevos commit after v12.5.0 (versions and update
steps in `recomp/vendor/README.md`). `build.py` compiles them in (it prints `retroachievements: rcheevos found` and
`recomp achievements: library found`; the Android installer packs them too and compiles them on the phone). The
network goes through what each system has: WinHTTP on Windows (the exe still needs only Windows' own DLLs), Java's
HTTP client on Android (the app asks for the Internet permission), the system's libcurl on Linux, loaded only when
achievements are on (`libcurl.so.4`, installed on nearly every desktop distro; without it the F1 row says
`On - needs libcurl` and the game runs as usual).

Log in from the game: **Settings (F1) > Game/Input > RetroAchievements login...** On Windows a small window opens
over the game: type your RetroAchievements user name and password (Tab moves on) and press **Log in** (or Enter). On
Android and Linux it is a menu page: tap **User name** and **Password** to type (the system keyboard on a phone; Enter
moves on), then **Log in**. The password goes only to RetroAchievements (HTTPS) and is never saved: the game keeps
your user name and a login token in `retroachievements.json` next to `rugrats.ini` and turns achievements on. **Log
out** forgets the token and turns them off.

Our launcher can do it too: **Settings > Game/Input > RetroAchievements...**, the same fields plus **Earn achievements
while playing** (on / off, you stay logged in); it writes the same file. Without the window:
`python -I recomp/launcher.py --ra-login <user>` (asks for the password), `--ra-logout`, `--ra-status`.

In game: **F1 > Game/Input > RetroAchievements** shows the state (`Off`, `On - logging in...`, `On - <name>, 3/24`
= unlocked / total, `On - not logged in`, `On - login failed`, `On - offline`, `On - disc not known`) and turns it
on or off right away (Off: achievements are not checked; the login stays).

The ini keys, if you prefer to edit them:
```ini
[retroachievements]
enabled=1
user=YourRAName  ; for display; the login itself is in retroachievements.json
; password=...   ; also accepted once: the game logs in, keeps a token and erases the password
sound=1          ; 0 = unlock toasts without the chime
```
A `token=` left here by an older build is moved to `retroachievements.json` when the game starts.

How it works:
- The game is identified by RA's own hash of your disc (`00b93b848effbecf9c519ffec3bdf0e3` for the USA disc this
  port builds from = RA game 826).
- RA reads the PS1's main RAM (0x000000-0x1FFFFF) and scratchpad (0x200000-0x2003FF), the same bytes the game uses.
- Achievements are checked once per 60 Hz vblank, whatever the frame rate, so timed conditions keep PS1 timing.
- Network calls run on a background thread; the game never waits on them. Offline unlocks are retried while the game
  runs (not after you quit). A failed login or game lookup is tried again after a minute.
- Mods with RAM writes or GameShark codes pause the checks while they are on (the set expects the original game).
- Save states keep achievement progress; a state made without it resets the progress.
- An unlock shows a toast at the bottom centre: the achievement's badge, "Achievement unlocked - N points", its
  title and description. It slides up, stays about 4.5 s and slides away (several queue up; hidden while F1 is
  open), with the chime from the Reptar bar pickup (taken from your disc: the part "Chime only" keeps). Badges come
  from RA's image server when the game loads and stay in memory only. Earning the whole set shows "Set complete".
  With the GDI fallback (no Direct3D 11) the unlock is a plain message at the top instead. On Android and Linux the
  toast uses the menu's pixel font; its badge needs SDL 3.4 (older SDL3 shows a purple tile).
- Other messages (login, offline, errors) show at the top like quick-save messages; the log has `ra:` and
  `rcheevos:` lines.

**F1 > Game/Input > Achievements...** lists the whole set: the ones you earned first (colour badge), then the rest
(grey badge, dimmer), each with its points, and progress for the ones that count something (`3/10`). The selected
one's description shows below (the library's list has no unlock dates, so none are shown). Badges for the list are downloaded the first time it opens
and kept in memory only. On Android and Linux the menu font has no accents, so titles show them plain (`Deja vu`).

Note: some enhancements change what the game does (Angelica in Egg Hunt, backyard friends, cut levels, mods with RAM
codes). Achievements were made for the original game, so with those on some may unlock differently or not at all.

Debug: `RUGRATS_RA=0/1` overrides `enabled`; `RUGRATS_RA_HOST=http://127.0.0.1:8765` sends every request (game and
launcher) to a local test server instead of RetroAchievements; launcher tests: `RUGRATS_LAUNCHER_RA_TEST=<user>:<pw>`
opens the dialog and logs in, `RUGRATS_RA_PASSWORD` answers `--ra-login`. Windows test mode: `RUGRATS_MENU=<frame>`
`RUGRATS_MENU_ACH=1` opens the achievement list and saves two shots (`shots/menu0.bmp`, `menu1.bmp`);
`RUGRATS_RA_DLGTEST=<user>:<password>` fills in the login window when it opens (`RUGRATS_MENU_KEYS` with `E` = Enter
opens it), saves `shots/radlg.bmp` and presses Log in. SDL builds in test mode:
`RUGRATS_KEYIN=<frame>:k<key>;<frame>:t<text>;...` presses keys (SDL names: `F1`, `Down`, `Return`) and types text
into the login page, like `RUGRATS_TOUCHIN` for fingers.

## Recomp Achievements (RecompLauncher)

[Recomp Achievements](https://recomplauncher.com/achievements) are RecompLauncher's own achievements, separate from
RetroAchievements: their own list (made for RecompLauncher, not copied from RetroAchievements), their own account (the
player's RecompLauncher one) and their own leaderboards. `runtime/rla.c` reports to them through the authors' library,
included unmodified in `recomp/vendor/rl_achievements` (with cJSON in `recomp/vendor/cjson`; licences and versions in
`recomp/vendor/README.md`). It is compiled in whenever rcheevos is, on every target (`build.py` prints
`recomp achievements: library found`; the Android installer packs it and compiles it on the phone).

It does nothing unless RecompLauncher started the game: the launcher passes `RL_SESSION` (the environment on Windows and
Linux; on Android an extra of the intent, which the app's front activity hands on to the game). The library then
connects to the launcher on the same machine (a named pipe on Windows, a local socket on Linux, a localhost port + key
on Android), says which game this is (`rugrats-search-for-reptar-recomp`, version `1.0`), receives the list and checks
its rules on PS1 memory once per vblank (`rl_ach_frame` next to `ra_vblank` in hw.c; same addresses as RetroAchievements:
RAM at 0, scratchpad at 0x200000). The launcher shows the unlocks and keeps them; the game never talks to the internet for
this. RetroAchievements (`ra.c`) uses the same library and the same frame call but stays separate: its unlocks go to
retroachievements.org only, never to RecompLauncher, and it works however the game is started; both can run at once.

Ranked or Casual: the launcher ranks an unlock only when the session was fair, so the game tells it about a quick load
(`save_state`), the Debug page (Level Select, Freecam, Puzzle pieces, Reptar bars: `debug`), mods with RAM writes or
GameShark codes (`cheats`), and memory card reads (`save_loaded`, at most once a second). Settings that make the game
easier belong in the list's `voids` (ini keys), not in code.

The list does not exist yet: it is written on recomplauncher.com (List Builder, or the developer hub once the recomp is
claimed) and checked by their team. Until then the launcher sends no list and nothing unlocks.

Debug: `RL_ACH_TEST=<list.json>` (started without RecompLauncher) loads a list from a file and writes every unlock to
the console and `rl_achievements_test.log`; `RL_ACH_TEST=1` logs the messages without a list. Log lines:
`recomp achievements: connected to RecompLauncher`, `... casual from now on (<reason>)`.

## Mods

Cheats, RAM patches (GameShark codes too), replaced game files (whole files or BPS patches) and texture packs
(hi-res PNGs, GPU renderer; F1 Game > Dump textures writes the originals with their pack names) as mods: a folder
with a `mod.ini` in `mods\` next to `Rugrats.exe`. Modder's kit: `recomp/tools/modkit.py` (list / extract / TIM<->PNG /
BPS / pack).
HD textures: launcher Mods tab > **HD textures** makes a 4x pack of every level texture from the player's disc, quick
(`tools/quickpack.py` + `tools/upscale.c`, xBR-style, built with the game's clang) or with an AI model the player picks
(`tools/hdpack.py`; PyTorch + spandrel + NumPy + Pillow go to `<game>\hdtools\site`, pip run from its own wheel, CUDA
build chosen from nvidia-smi's CUDA version, else the CPU build; uninstall deletes `hdtools`). Mods `hd_quick` /
`hd_ai`; making one switches it on and the other off. CLI: `launcher.py --hd-quick | --hd-ai-setup | --hd-ai <model>`.
Add and order them in the launcher's **Mods** tab, switch them in game with F1 > Game/Input > **Mods...** (takes effect at
once; mods with files or textures at the next start). Enabled list: `rugrats.ini [mods] enabled=a,b` (later wins). Applied once per vblank; with no mod on nothing
runs. Save states store the mod list and say so when loaded under other mods. Format, code types and examples:
[MODDING.md](MODDING.md). Example mods: `recomp/mods/` (copied into the install, off). Debug: `RUGRATS_MODS=<id,id>`,
`RUGRATS_MODDIR=<dir>`, `RUGRATS_MODLOG=1` (replaced-file reads), `RUGRATS_TEXDUMP=1`, `RUGRATS_MENU_MODS=1` (menu test: Mods page shots).

## Backup / restore

- Backup: `backup/` holds a copy of the `.bin`/`.cue` and `SHA1.txt`.
- Restore: delete `recomp/` and `build/`. If the original fails its hash check, copy it back from `backup/`.
