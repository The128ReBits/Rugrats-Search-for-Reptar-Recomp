/* Garage Door Opener (part of Minor Fixes, 2026-12-07, user): Let There Be Light's garage (db 12, also the cut Be Bad,
   db 19) has the garage door opener: object 169 (model bank 479), the motor box on the ceiling with the two metal
   tracks that run from it down both sides of the garage door, at 46617,-2108,10115 (no rotation; spawn record 57).
   The other levels with the house's garage (same coordinates) never place it, although each of their model files
   carries bank 479 (same faces, colours and texture placement for that level's sheet; Let There Be Light's looks dark
   only because of its own night colours): Chuckie's Glasses (db 10), Egg Hunt (18) and No More Cookies (20). The hub's
   garage comes from Chuckie's Glasses (hubrooms.c adds the same record there, with Hub World Enhancements).
   With the option on, when one of those levels reads its spawn list (DBxxLP.BIN: u32 n + n x 96-byte records) we
   serve it with one more record {1, 169, 46617, -2108, 10115, quaternion 0,0,0,4096}, built once from the player's
   disc, from virtual sectors GR_LBA..; option off = the file table's own entry again. A record already placing 169
   in the garage leaves the file as it is. RUGRATS_GARAGE=0/1 overrides the option. LBAs / file ids are the USA
   disc's (the installer checks its SHA1). */
#include <stdlib.h>
#include <string.h>
#include "hw.h"

extern const unsigned char game_exe[];

#define GR_LBA   453000u      /* virtual sectors (icecream 440000.., hubrooms 442000.., crbath 446000.., db 0 452000..) */
#define GR_NSECT 64u          /* per level */
#define FILE_TAB 0x800B2C40u
#define LP_ID(db) (402u + (uint32_t)(db))   /* DB01LP.BIN = 403 */

static const int gr_db[] = { 10, 18, 20 };
#define NG ((int)(sizeof gr_db / sizeof gr_db[0]))
static const int32_t opener[5] = { 1, 169, 46617, -2108, 10115 };
static struct { uint8_t *d; uint32_t n, nsect; uint8_t sub[4]; int state, last; uint32_t orig[2]; int orig_ok; } G[NG];

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static void exe_entry(uint32_t id, uint32_t *lba, uint32_t *size) {
    const unsigned char *p = game_exe + 0x800 + (FILE_TAB - 0x80010000u) + FID(id) * 8;
    *lba = rd32(p); *size = rd32(p + 4);
}
static int build(int k) {
    uint32_t lba, size;
    exe_entry(LP_ID(gr_db[k]), &lba, &size);
    if (!lba || size < 4 || size > (GR_NSECT - 1) * 2048u) return 0;
    uint8_t *b = calloc(1, size + 96), sec[2352];
    if (!b) return 0;
    for (uint32_t s = 0; s * 2048 < size; s++) {
        if (!cd_table_read(lba + s, sec)) { free(b); return 0; }
        if (s == 0) memcpy(G[k].sub, sec + 16, 4);
        const uint32_t m = size - s * 2048 < 2048 ? size - s * 2048 : 2048;
        memcpy(b + s * 2048, sec + 24, m);
    }
    const uint32_t n = rd32(b);
    if (4 + 96 * n != size) { free(b); rt_logf("garage: db %d spawn list not as expected\n", gr_db[k]); return 0; }
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *r = b + 4 + 96 * i;
        if (rd32(r) == 1 && rd32(r + 4) == 169) { free(b); rt_logf("garage: db %d already has the opener\n", gr_db[k]); return 0; }
    }
    uint8_t *r = b + size;                 /* calloc'd: everything else 0 */
    memcpy(r, opener, sizeof opener);
    const uint32_t w = 4096;
    memcpy(r + 36, &w, 4);
    const uint32_t n1 = n + 1;
    memcpy(b, &n1, 4);
    G[k].d = b; G[k].n = size + 96; G[k].nsect = (G[k].n + 2047) / 2048;
    return 1;
}
static int want(void) {
    static int env = -2;
    if (env == -2) { const char *e = getenv("RUGRATS_GARAGE"); env = e ? atoi(e) != 0 : -1; }
    return env >= 0 ? env : opt.garage_opener;
}
static void apply(int k) {
    int on = want();
    if (on && G[k].state == 0) G[k].state = build(k) ? 1 : -1;
    if (G[k].state < 0) on = 0;
    const uint32_t id = LP_ID(gr_db[k]), a = FILE_TAB + FID(id) * 8u, l = mem_r32(a), n = mem_r32(a + 4);
    const uint32_t my = GR_LBA + (uint32_t)k * GR_NSECT;
    if (l < my || l >= my + GR_NSECT) { G[k].orig[0] = l; G[k].orig[1] = n; G[k].orig_ok = 1; }   /* the table's own (or a mod's) */
    if (!G[k].orig_ok) { exe_entry(id, &G[k].orig[0], &G[k].orig[1]); G[k].orig_ok = 1; }
    mem_w32(a, on ? my : G[k].orig[0]);
    mem_w32(a + 4, on ? G[k].n : G[k].orig[1]);
    if (on != G[k].last) { rt_logf("garage: db %d %s\n", gr_db[k], on ? "garage door opener added" : "as on the disc"); G[k].last = on; }
}
/* the game's file readers (hooks.c, a0 = file id) */
void garage_file(uint32_t id) {
    for (int k = 0; k < NG; k++) if (id == LP_ID(gr_db[k])) { apply(k); return; }
}
static int bcd(int v) { return ((v / 10) << 4) | (v % 10); }
/* cdrom.c asks here: 1 = this sector is one of ours */
int garage_sector(uint32_t lba, uint8_t *out) {
    if (lba < GR_LBA || lba >= GR_LBA + NG * GR_NSECT) return 0;
    const int k = (int)((lba - GR_LBA) / GR_NSECT);
    if (G[k].state == 0) G[k].state = build(k) ? 1 : -1;   /* a quick load straight into the level */
    if (G[k].state < 0) return 0;
    const uint32_t s = lba - GR_LBA - (uint32_t)k * GR_NSECT, a = lba + 150;
    if (s >= G[k].nsect) return 0;
    memset(out, 0, 2352);
    memset(out + 1, 0xFF, 10);
    out[12] = (uint8_t)bcd((int)(a / 4500)); out[13] = (uint8_t)bcd((int)(a / 75 % 60)); out[14] = (uint8_t)bcd((int)(a % 75));
    out[15] = 2;
    memcpy(out + 16, G[k].sub, 4);
    out[18] = (uint8_t)((out[18] & ~0x81) | (s + 1 == G[k].nsect ? 0x81 : 0));
    memcpy(out + 20, out + 16, 4);
    const uint32_t off = s * 2048, m = G[k].n - off < 2048 ? G[k].n - off : 2048;
    memcpy(out + 24, G[k].d + off, m);
    return 1;
}
