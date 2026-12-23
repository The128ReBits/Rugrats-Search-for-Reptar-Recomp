/* What the HolyC loader hands to the C side (loader.HC, tab[]). Every callback takes 3 arguments. */
#pragma once
#include <stdint.h>
typedef struct { char name[40]; uint64_t blk, size; } TosFile;   /* blk = first 512-byte block on the CD */
typedef struct {
    void *read;      /* (buf, blk, cnt) */
    void *frame;     /* (640x480 bytes 0..15, 16 x CBGR48, frame number) */
    void *log;       /* (text, 0, 0) */
    void *usec;      /* -> microseconds */
    void *keys;      /* -> low half: keys held (PS1 buttons, active high; bit 16 Esc, 17 F1, 18 J, 19 L, 20 I, 21 K),
                        high half: the same bits for each key press or repeat since the last call */
    uint64_t frames; /* stop after this many frames, 0 = run until quit */
    const TosFile *files; uint64_t nfiles;
    void *sread, *swrite;   /* (buf, blk, cnt) -> 1 = done: the save disk, blk counted from its partition; 0 without a disk */
    void *entry;     /* this program (the loader's own use) */
    const uint64_t *font;   /* TempleOS's 8x8 font: lowest byte = top row, lowest bit = left pixel */
} TosTab;
extern TosTab T;
uint64_t hc3(void *fn, uint64_t a, uint64_t b, uint64_t c);
void tos_exit_asm(void) __attribute__((noreturn));
#define HC(f, a, b, c) hc3(T.f, (uint64_t)(a), (uint64_t)(b), (uint64_t)(c))
