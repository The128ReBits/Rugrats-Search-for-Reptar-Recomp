/* The other discs of the game (region.h): places of files on them. Everything the runtime reads by place was found on
   the USA disc; the same files are on all seven, a few sectors or a few thousand further. */
#include <string.h>
#include "hw.h"

int cd_disc_read(uint32_t lba, uint8_t *out);
int cd_disc_file(const char *path, uint32_t *lba, uint32_t *size);

int cd_table_read(uint32_t lba, uint8_t *out) { return cd_disc_read(lba + REGION_LBA, out); }

#if !REGION_PAL
uint32_t disc_lba(uint32_t usa_lba) { return usa_lba; }
long region_addr(long usa_off) { return usa_off; }
uint32_t region_size(uint32_t usa_lba, uint32_t usa_size) { (void)usa_lba; return usa_size; }
void region_clip(uint32_t *lba, uint32_t *nsec, int *stream) { (void)lba; (void)nsec; (void)stream; }
#else
long region_addr(long usa_off) {
    static const struct { long first, end, shift; } map[] = {
#include "region_map.h"
    };
    const int n = sizeof map / sizeof map[0];
    if (usa_off < map[0].first || usa_off >= map[n - 1].end) return usa_off;   /* the kernel's and the stack stay */
    for (int i = 0; i < n; i++)
        if (usa_off >= map[i].first && usa_off < map[i].end) return usa_off + map[i].shift;
    return -1;
}
static struct { uint32_t usa, nsec; const char *path; uint32_t lba, size; int state; } file[] = {
    { 26, 7071, "DATA/CINEMAT/OPEN.BIN" },
    { 115467, 128, "DATA/DB00/DB00A.RAW" },     { 115595, 3, "DATA/DB00/DB00ANM.BIN" },
    { 115598, 3, "DATA/DB00/DB00FRM.BIN" },     { 115751, 12, "DATA/DB00/DB00ROT.BIN" },
    { 116191, 123, "DATA/DB01/LEVEL01.BIN" },   { 116333, 1, "DATA/DB01/SPEECHTB.DAT" },
    { 119184, 112, "DATA/DB08/DB08A.RAW" },     { 119310, 2, "DATA/DB08/DB08HIE.BIN" },
    { 119312, 1, "DATA/DB08/DB08LP.BIN" },      { 119313, 34, "DATA/DB08/DB08MOD.BIN" },
    { 119391, 154, "DATA/DB08/LEVEL08.BIN" },   { 119545, 9, "DATA/DB08/LEVEL08.COL" },
    { 120202, 117, "DATA/DB10/LEVEL10.BIN" },   { 120904, 14, "DATA/DB12/DB12LP.BIN" },
    { 121108, 127, "DATA/DB12/LEVEL12.BIN" },   { 123006, 1, "DATA/DB17/SPEECHTB.DAT" },
    { 123314, 117, "DATA/DB18/LEVEL18.BIN" },   { 123455, 144, "DATA/DB19/DB19A.RAW" },
    { 123602, 14, "DATA/DB19/DB19LP.BIN" },     { 123616, 171, "DATA/DB19/LEVEL19.BIN" },
    { 123787, 23, "DATA/DB19/LEVEL19.COL" },    { 123812, 3, "DATA/DB19/TEXPOS.DAT" },
    { 124904, 4, "DATA/DB22/DB22LP.BIN" },      { 125211, 3, "DATA/DB23/DB23HIE.BIN" },
    { 125217, 54, "DATA/DB23/DB23MOD.BIN" },    { 128219, 1, "DATA/MENU/TIMS/GREYES.TIM" },
    { 175162, 2496, "DATA/SOUND/XA/DB01.ISF" }, { 227906, 3144, "DATA/SOUND/XA/DB17.ISF" },
};
static int find(uint32_t usa_lba) {
    for (int i = 0; i < (int)(sizeof file / sizeof file[0]); i++) {
        if (usa_lba < file[i].usa || usa_lba >= file[i].usa + file[i].nsec) continue;
        if (!file[i].state) {
            file[i].state = cd_disc_file(file[i].path, &file[i].lba, &file[i].size) ? 1 : -1;
            if (file[i].state < 0) rt_logf("region: no %s on this disc\n", file[i].path);
        }
        return file[i].state > 0 ? i : -1;
    }
    rt_logf("region: nothing known at USA sector %u\n", usa_lba);
    return -1;
}
uint32_t disc_lba(uint32_t usa_lba) {
    const int i = find(usa_lba);
    return i < 0 ? 0 : file[i].lba + (usa_lba - file[i].usa);
}
uint32_t region_size(uint32_t usa_lba, uint32_t usa_size) {
    const int i = find(usa_lba);
    (void)usa_size;
    return i < 0 ? 0 : file[i].size;
}

/* The translated discs have fewer, fuller movie files: the same streams, in other files under other numbers. The UK
   disc's are the USA ones. */
void region_clip(uint32_t *lba, uint32_t *nsec, int *stream) {
    static const struct { uint32_t usa; int stream; const char *uk, *path; int to; } clip[] = {
        { 35194, 1, "CINEPAK4", "CINEPAK8", 2 }, { 84314, 0, "CINEPAKE", "CINEPAK9", 0 },
        { 58082, 1, "CINEPAKA", "CINEPAK6", 2 }, { 29578, 0, "CINEPAK3", "CINEPAK6", 1 },
    };
    for (int i = 0; i < (int)(sizeof clip / sizeof clip[0]); i++) {
        if (clip[i].usa != *lba || clip[i].stream != *stream) continue;
        char path[64];
        uint32_t at, size;
        snprintf(path, sizeof path, "DATA/CINEMAT/CINEPAK/%s.BIN", REGION_TRANSLATED ? clip[i].path : clip[i].uk);
        if (!cd_disc_file(path, &at, &size)) break;
        *lba = at;
        *nsec = (size + 2047) / 2048;
        if (REGION_TRANSLATED) *stream = clip[i].to;
        return;
    }
    rt_logf("region: no movie stream for USA sector %u, stream %d\n", *lba, *stream);
    *nsec = 0;
}
#endif
