/* Which of the seven discs this build is for. build.py passes these for the European ones (tools/regions.py); the
   defaults are the USA game. All native code is written with the USA game's addresses and file ids: build.py moves the
   addresses, the helpers below translate everything else. */
#pragma once
#include <stdint.h>

#ifndef REGION_PAL
#define REGION_PAL 0                /* 1 = a European game (50 Hz program, one more file in its table) */
#endif
#ifndef REGION_LBA
#define REGION_LBA 0u               /* sectors the game adds to every place in its file and movie tables */
#endif
#ifndef REGION_GLYPHS
#define REGION_GLYPHS 91            /* letters per font: 119 in the five translated games */
#endif
#ifndef REGION_BOOT
#define REGION_BOOT "SLUS_006.50"
#endif
#ifndef REGION_LANG
#define REGION_LANG GAME_ENGLISH
#endif
enum { GAME_ENGLISH, GAME_FRENCH, GAME_GERMAN, GAME_ITALIAN, GAME_DUTCH, GAME_SPANISH };
#define REGION_TRANSLATED (REGION_GLYPHS != 91)

/* File ids: the European table has the health warning picture inserted as id 234. */
#define FID(usa_id) ((usa_id) + (REGION_PAL && (usa_id) >= 234 ? 1 : 0))
static inline int usa_file(int id) {   /* the game's file id -> the USA one; -1 = the warning picture */
    if (!REGION_PAL || id < 234) return id;
    return id == 234 ? -1 : id - 1;
}

/* Texts: the translated games have one more at 82, no "Try Again" (231), and their tips start two later. Index in the
   game's text table of a USA text, -1 = not there. */
static inline int text_id(int usa_id) {
    if (!REGION_TRANSLATED || usa_id < 82) return usa_id;
    if (usa_id < 231) return usa_id + 1;
    return usa_id < 236 ? -1 : usa_id + 2;
}

/* Main RAM offset of a USA game address on this disc's game, -1 = nothing there matches (mods name USA addresses). */
long region_addr(long usa_off);

/* Where a file (or a sector of one) of the USA disc is on this disc; 0 = this disc doesn't have it. Files whose
   contents differ between the discs are found too: ask region_size for their size here. */
uint32_t disc_lba(uint32_t usa_lba);
uint32_t region_size(uint32_t usa_lba, uint32_t usa_size);
int cd_disc_read(uint32_t lba, uint8_t *out);   /* a sector of the disc */
/* a sector at a place of the game's own file table */
int cd_table_read(uint32_t lba, uint8_t *out);
/* the characters' movie poses: where a USA stream (first sector, sectors, stream number) is on this disc */
void region_clip(uint32_t *lba, uint32_t *nsec, int *stream);
