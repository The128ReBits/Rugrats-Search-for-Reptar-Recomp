# TempleOS Edition (experimental)

The recompiled game running inside [TempleOS](https://templeos.org), Terry A. Davis's public domain operating system, in
a VMware virtual machine: 640x480 in 16 colours, about 30 frames per second, with sound and working saves.

**Nothing from the game is in this folder.** Like the normal version it is built on your PC from your own disc image.
Never share the finished `rugrats.iso`: it holds the game.

## Playing

You need Windows, [VMware Workstation Pro](https://www.vmware.com/products/desktop-hypervisor/workstation-and-fusion)
(free, 17 or newer) and about 2 GB of free disk space.

This is a download of its own, `RugratsRecomp-TempleOS-Edition.zip`: only its launcher has the TempleOS button (switched on
by `edition.txt` in this folder, which `recomp/tools/make_bundle.py --templeos` writes and which is not in the repo).

1. Install the game with that launcher as usual. A game installed with the normal launcher is found and used.
2. Press **Play in TempleOS**. The first time it builds the TempleOS version and downloads TempleOS (17 MB) from
   templeos.org.
3. A VMware window opens and everything is typed for you. Leave keyboard and mouse alone until the game shows up
   (under a minute), then click inside the window.

Keys: arrows, Z = Cross, X = Circle, A = Square, S = Triangle, Enter = Start, J L I K = camera (right stick), F1 = options
menu, Esc = quit to TempleOS. There, click the picture to play again. Ctrl+Alt gives the mouse back to Windows. To stop, shut the virtual machine down in VMware.

The button uses the same virtual machine every time, so nothing is downloaded or built twice: TempleOS.ISO is kept, and
the game is built again only when the parts it is made from (`runtime/`, the build tools, this folder) or the disc
change, not for launcher updates. If you closed the VMware window with **Suspend**, the button says **Resume in
TempleOS** and carries on where you left off (after a game update it starts fresh instead; saves are kept). If
TempleOS is still running, it says **Show its window**.

Saving works with the game's own Save Game menu; wait a second after "Game saved." before closing the window. The
memory card is separate from the Windows version's. It is in `templeos/saves-flat.vmdk` in the game folder.

The **F1 menu** pauses the game. It has the settings that do something in this version: volumes and other audio options,
dithering, golf aim speed, skipping the intro and scenes, camera, all enhancements and fixes, puzzle pieces, Reptar bars
and Level Select. Changes apply at once and are kept on the save disk (separate from the Windows version's `rugrats.ini`)
when the menu closes. Seasonal Decorations are always on here: in TempleOS it is always Christmas.

## If the automatic start fails

Start `TempleOS.vmx` in VMware, answer N to both questions, and type these lines (Enter after each):

```
CBlkDev *bd=BlkDevNextFreeSlot('U',BDT_ATAPI);
bd->unit=0;bd->base0=0x170;bd->base1=0x376;BlkDevAdd(bd,,FALSE,FALSE);
U8 *b=MAlloc(65536);BlkRead(Let2Drv('U'),b,0,64);ExePutS(b);
Rugrats;
```

## Known limits

- Only one level (Egg Hunt) has been played through; two rare picture glitches are open.
- Sound needs VMware's ES1371 card. Other virtual machine programs and real PCs are untested.
- No mods, achievements, controller or quick saves here.

## How it works

`tos_build.py` translates and compiles the game like the normal build, but to one flat program with the small C library
in this folder (`libc_tos.c`, `math_tos.c`, `include/`), and puts it on a raw CD image with your disc. `loader.HC` is
the HolyC side: it loads the program, draws the frames and passes keys, clock and disk blocks. `host_tos.c` reduces the
picture to 16 colours, `menu_tos.c` is the F1 menu (rows from `runtime/menu_items.h`), `sound_tos.c` drives the sound card, `start.S` is the entry point. `tos_play.py` makes the
virtual machine and starts the game by reading TempleOS's screen. `mkicon.py` makes `icon.txt` from a picture.

## Credits

- Terry A. Davis wrote TempleOS and put it in the public domain. Its source and documentation, read through the
  [cia-foundation archive](https://github.com/cia-foundation/TempleOS/tree/archive), were the reference for `loader.HC`,
  `start.S` and the CD layout. `tos_play.py` carries 94 characters of its 8x8 font (`Kernel/FontStd.HC`).
- Jack Whitham's [Frotz for TempleOS](https://github.com/jwhitham/frotz) and his article
  [Porting third-party programs to TempleOS](https://www.jwhitham.org/2015/07/porting-third-party-programs-to-templeos.html)
  (2015) are where the approach comes from: compile the C program elsewhere and start it with a small HolyC loader. The
  loader here was written separately; none of his code is included.
