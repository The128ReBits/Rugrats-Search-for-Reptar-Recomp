/* Cookie Race bathroom (2026-12-02, user); also the Egg Hunt mirror (see "Egg Hunt" below): the house's bathroom in Cookie Race (db 13) laid out like the hub's (db 1).

   On the disc Cookie Race's bathroom (room 21 in both levels, same box and portals) differs from the hub's:
   - the toilet (object 65 -> model bank 384) was never given its texture: every face of DB13MOD's copy still has the
     placeholder palette 0xffff / page 0x0020 with raw UVs, so it draws from the frame buffer with a stray palette
     (solid green). The faucet piece over the sink (object 571 -> bank 895) has 6 such faces of 15. Their pictures
     are not in Cookie Race's sheet at all.
   - the sink cabinet is missing: in the hub it is room geometry (a box at room-local x 2048..3072, y 896..2560,
     z -2048..0, two teal door pictures) plus two collision cells for its top; Cookie Race has floor there.
   - the rug is painted on other floor tiles (8 floor quads textured differently).
   - the sink (object 64) sits at floor height where the cabinet would be, the trash can (81) is on the other side of
     the toilet, and the two small objects 1244 on the cabinet / toilet tank are missing.
   With the option on, when Cookie Race loads we serve it merged files, built once from the player's disc:
   - LEVEL13.BIN: room 21's mesh is the hub's (with hubrooms.c's bathroom ceiling fix), its texture entries mapped
     into Cookie Race's table (appended).
   - LEVEL13.COL: room 21's cells take the hub's bytes (same cells; grid z origin 5 cells apart, heights +48).
   - DB13LP.BIN: objects 64 and 81 moved to the hub's spots, the two 1244 records added. The hub's Grandpa's Teeth
     entrance (572 / 1225 on the floor) is a hub level entrance and is left out.
   - DB13MOD.BIN: banks 384 and 895 replaced by the hub's (same sizes), their faces mapped into Cookie Race's sheet.
   - DB13A.RAW (576 x 256 at VRAM 0,256): pictures the sheet lacks are copied from the hub's sheet into empty
     32 x 32 cells (all zero and used by no texture entry or model face of Cookie Race; halfword x < 512), their
     palettes into empty 16-colour slots of the palette strip (x 512..575, rows 36..213, as hubrooms.c uses).
   Texture entries / model faces: 12 bytes {uv0, clut, uv1, tpage, uv2, uv3}.
   Applied when the game reads one of Cookie Race's files through its file table (hooks.c file readers); option off
   = the table's own entries again. Option: Cookie Race Fixes (opt.cookie_fixes); RUGRATS_CRBATH=0/1 overrides it;
   RUGRATS_CRLOG=1 logs; RUGRATS_CRDUMP=<dir> writes the merged files (private checks only, never share them).
   LBAs and file ids are the USA disc's (the installer checks its SHA1). */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "hw.h"

int bath_ceiling_fix(uint8_t *o, uint32_t len, const uint8_t *tx, uint32_t nt);   /* hubrooms.c */
extern const unsigned char game_exe[];

#define CR_LBA    446000u         /* virtual sectors (icecream.c 440000.., hubrooms.c 442000..444047) */
#define CR_NSECT  1024u           /* per level: Cookie Race 446000.., Egg Hunt 447024.. */
#define FILE_TAB  0x800B2C40u
#define W         576             /* sheet width in halfwords */
#define NW        (W * 4)         /* in 4-bit texels */
#define ROOM      21
#define PALX      512             /* palette strip; texel cells stay left of it */

enum { F_LEVEL, F_COL, F_LP, F_MOD, F_RAW, F_N };
static const uint16_t hub_id[F_N] = { 435, 467, 403, 243, 500 };   /* LEVEL01.BIN .COL DB01LP DB01MOD DB01A.RAW; db n = +n-1 */
static const char *const fext[F_N] = { "LEVEL%02d.BIN", "LEVEL%02d.COL", "DB%02dLP.BIN", "DB%02dMOD.BIN", "DB%02dA.RAW" };

/* Egg Hunt (2026-12-02, user: green squares above the bathroom mirror, on a real PS1 too): the mirror (object 571 ->
   bank 895) has the same 6 placeholder faces as Cookie Race's (its three bulbs, 0xffff / 0x0020), and Egg Hunt's
   sheet lacks the bulb picture and palette. Only the model and the sheet are served (the hub's bank 895, same size,
   pictures copied as above); its bathroom room, collision and objects are left as on the disc.
   Option: Egg Hunt Fixes (opt.egg_fixes); RUGRATS_EGGFIX=0/1 overrides it. */
typedef struct { uint32_t lba, n, nsect; uint8_t *d; uint8_t sub[4]; } VFile;
static int want_cr(void), want_egg(void), want_stairs(void);
typedef struct {
    int db, full;                 /* full: room 21 + collision + objects too (Cookie Race); else model + sheet only;
                                     2: Let There Be Light stair banister (objects + models only, build_stairs) */
    const uint32_t *banks; int nbanks;
    uint32_t lba;                 /* first virtual sector, CR_NSECT each */
    int (*want)(void);
    const char *what;
    VFile vf[F_N];
    int state;                    /* 0 not built, 1 ready, -1 failed */
    uint32_t orig[F_N][2];
    int orig_ok[F_N], last;
} Set;
static const uint32_t cr_banks[] = { 384, 895 };                    /* toilet, faucet piece / mirror */
static const uint32_t egg_banks[] = { 895 };                        /* mirror */
static Set sets[] = {
    { 13, 1, cr_banks, 2, CR_LBA, want_cr, "Cookie Race bathroom as in the house", { { 0 } }, 0, { { 0 } }, { 0 }, -1 },
    { 18, 0, egg_banks, 1, CR_LBA + CR_NSECT, want_egg, "Egg Hunt bathroom mirror bulbs", { { 0 } }, 0, { { 0 } }, { 0 }, -1 },
    { 12, 2, NULL, 0, CR_LBA + 2 * CR_NSECT, want_stairs, "Let There Be Light stair banister as in the house", { { 0 } }, 0, { { 0 } }, { 0 }, -1 },
};
#define NSETS ((int)(sizeof sets / sizeof sets[0]))
static int set_id(const Set *s, int i) {
    if (s->full == 2) return i == F_LP || i == F_MOD ? hub_id[i] + s->db - 1 : -1;
    return s->full || i == F_MOD || i == F_RAW ? hub_id[i] + s->db - 1 : -1;
}

typedef struct { uint8_t *d; size_t n, cap; } Buf;
static void put(Buf *b, const void *p, size_t n) {
    if (b->n + n > b->cap) {
        size_t c = b->cap ? b->cap * 2 : 65536;
        while (c < b->n + n) c *= 2;
        b->d = realloc(b->d, c); b->cap = c;
    }
    memcpy(b->d + b->n, p, n); b->n += n;
}
static void put32(Buf *b, uint32_t v) { put(b, &v, 4); }
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint16_t rd16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static void wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void wr16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }

static int lg = -1;

static void exe_entry(uint32_t id, uint32_t *lba, uint32_t *size) {
    const unsigned char *p = game_exe + 0x800 + (FILE_TAB - 0x80010000u) + FID(id) * 8;
    *lba = rd32(p); *size = rd32(p + 4);
}
static uint8_t *disc_file(uint32_t id, uint32_t *size, uint8_t sub[4]) {
    uint32_t lba;
    exe_entry(id, &lba, size);
    if (!lba || !*size || *size > 4u << 20) return NULL;
    uint8_t *b = malloc(*size), sec[2352];
    if (!b) return NULL;
    for (uint32_t s = 0; s * 2048 < *size; s++) {
        if (!cd_table_read(lba + s, sec)) { free(b); return NULL; }
        if (s == 0 && sub) memcpy(sub, sec + 16, 4);
        uint32_t k = *size - s * 2048 < 2048 ? *size - s * 2048 : 2048;
        memcpy(b + s * 2048, sec + 24, k);
    }
    return b;
}

/* ---- level file (layout as in hubrooms.c lvl_parse) ---- */
#define MAXR 64
typedef struct {
    const uint8_t *d; uint32_t n, nr, nt, lentab;
    const uint8_t *rooms, *tex;
    const uint8_t *blob[MAXR]; uint32_t blen[MAXR];
} Lvl;
static int lvl_parse(Lvl *L, const uint8_t *d, uint32_t n) {
    memset(L, 0, sizeof *L);
    L->d = d; L->n = n;
    uint32_t o = 0, np;
#define NEED(c) do { if (!(c)) return 0; } while (0)
    NEED(o + 4 <= n); o += 4 + 56 * rd32(d + o);
    NEED(o + 4 <= n); np = rd32(d + o); o += 4 + 48 * np;
    NEED(o + 4 <= n); o += 4 + 24 * rd32(d + o);
    NEED(o + 4 <= n); L->nr = rd32(d + o); o += 4; NEED(L->nr > ROOM && L->nr <= MAXR);
    L->rooms = d + o; o += 112 * L->nr;
    NEED(o + L->nr <= n);
    uint32_t extra = 0;
    for (uint32_t i = 0; i < L->nr; i++) extra += d[o + i];
    o += L->nr + extra;
    o += 4 - (o % 4);
    NEED(o + 4 * L->nr <= n);
    L->lentab = o;
    uint32_t b = o + 4 * L->nr;
    for (uint32_t i = 0; i < L->nr; i++) {
        L->blen[i] = rd32(d + o + 4 * i);
        L->blob[i] = d + b; b += L->blen[i];
        NEED(b <= n);
    }
    NEED(b + 4 <= n);
    L->nt = rd32(d + b); L->tex = d + b + 4;
    NEED(b + 4 + 12 * L->nt == n);
    return 1;
#undef NEED
}

/* ---- sheets ---- */
static uint16_t *TA;              /* Cookie Race's sheet: gets the copied pictures and palettes */
static const uint16_t *TB;        /* the hub's sheet */
static uint8_t *NA, *NB;          /* 4-bit texel indices, 256 rows x NW */
static uint8_t *U;                /* halfwords of TA in use (texture entries, model faces, palettes, copies) */
static int n_same, n_found, n_copied, n_pal;
static struct { uint8_t key[13], out[12]; int ok; } cache[256];
static int ncache;

static void nib_row(uint8_t *N, const uint16_t *S, int y) {
    for (int x = 0; x < NW; x++) N[y * NW + x] = (uint8_t)((S[y * W + x / 4] >> (4 * (x % 4))) & 15);
}
static const int uo[4] = { 0, 4, 8, 10 };
/* marks what a texture entry of Cookie Race uses (its texels and palette) */
static void mark(const uint8_t e[12], int quad) {
    const uint16_t clut = rd16(e + 2), tp = rd16(e + 6);
    if (clut == 0xffff || !(tp & 0x10)) return;
    const int dep = (tp >> 7) & 3, n = quad ? 4 : 3;
    if ((clut >> 6) >= 256 && dep < 2) {
        const int y = (clut >> 6) - 256, x = (clut & 63) * 16, len = dep ? 256 : 16;
        for (int k = 0; k < len && x + k < W; k++) U[y * W + x + k] = 1;
    }
    int u0 = 255, u1 = 0, v0 = 255, v1 = 0;
    for (int k = 0; k < n; k++) {
        const int u = e[uo[k]], v = e[uo[k] + 1];
        if (u < u0) u0 = u;
        if (u > u1) u1 = u;
        if (v < v0) v0 = v;
        if (v > v1) v1 = v;
    }
    const int hx = (tp & 15) * 64, sh = dep == 0 ? 2 : dep == 1 ? 1 : 0;   /* texels per halfword: 4 / 2 / 1 */
    for (int v = v0; v <= v1; v++)
        for (int x = hx + (u0 >> sh); x <= hx + (u1 >> sh) && x < W; x++) U[v * W + x] = 1;
}
static int find_block(int sx, int v0, int w, int h, int *fx, int *fy) {
    for (int Y = 0; Y + h <= 256; Y++)
        for (int X = 0; X + w <= NW; X++) {
            if ((X % 256) + w > 256 || NA[Y * NW + X] != NB[v0 * NW + sx]) continue;
            int k = 0;
            while (k < h && !memcmp(NA + (Y + k) * NW + X, NB + (v0 + k) * NW + sx, (size_t)w)) k++;
            if (k == h) { *fx = X; *fy = Y; return 1; }
        }
    return 0;
}
static int cell_free(int X, int Y) {   /* X, Y in texels, 32-aligned */
    for (int y = Y; y < Y + 32; y++)
        for (int x = X / 4; x < X / 4 + 8; x++) if (U[y * W + x] || TA[y * W + x]) return 0;
    return 1;
}
/* hub texture entry -> the same picture in Cookie Race's sheet (copied there when missing); 0 = no room */
static int remap(const uint8_t e[12], int quad, uint8_t out[12]) {
    uint8_t key[13];
    memcpy(key, e, 12); key[12] = (uint8_t)quad;
    for (int i = 0; i < ncache; i++) if (!memcmp(cache[i].key, key, 13)) { memcpy(out, cache[i].out, 12); return cache[i].ok; }
    const uint16_t clut = rd16(e + 2), tp = rd16(e + 6);
    memcpy(out, e, 12);
    int ok = 0;
    if (!(((tp >> 7) & 3) == 0 && (tp & 0x10) && (clut >> 6) >= 256 && (clut & 63) * 16 + 16 <= W)) {
        ok = 1;                                     /* not a sheet picture (e.g. a 0xffff entry): as it is */
        goto done;
    }
    const int n = quad ? 4 : 3;
    int u0 = 255, u1 = 0, v0 = 255, v1 = 0;
    for (int k = 0; k < n; k++) {
        const int u = e[uo[k]], v = e[uo[k] + 1];
        if (u < u0) u0 = u;
        if (u > u1) u1 = u;
        if (v < v0) v0 = v;
        if (v > v1) v1 = v;
    }
    const int bx = (tp & 15) * 256, sx = bx + u0, w = u1 - u0 + 1, h = v1 - v0 + 1;
    if (bx + u1 >= NW) goto done;
    int fx = -1, fy = -1, same = 1;
    for (int v = v0; v <= v1 && same; v++) same = !memcmp(NA + v * NW + sx, NB + v * NW + sx, (size_t)w);
    if (same) { fx = sx; fy = v0; n_same++; }
    else if (find_block(sx, v0, w, h, &fx, &fy)) n_found++;
    else {                                          /* copy the 32-aligned cells around it into empty cells */
        const int ax = sx & ~31, ay = v0 & ~31, cw = ((bx + u1) | 31) + 1 - ax, ch = (v1 | 31) + 1 - ay;
        for (int Y = 0; fx < 0 && Y + ch <= 256; Y += 32)
            for (int X = 0; X + cw <= PALX * 4; X += 32) {
                if ((X % 256) + cw > 256) continue;
                int fr = 1;
                for (int cy = 0; cy < ch && fr; cy += 32)
                    for (int cx = 0; cx < cw && fr; cx += 32) fr = cell_free(X + cx, Y + cy);
                if (!fr) continue;
                for (int y = 0; y < ch; y++) {
                    memcpy(TA + (Y + y) * W + X / 4, TB + (ay + y) * W + ax / 4, (size_t)cw / 4 * 2);
                    nib_row(NA, TA, Y + y);
                    memset(U + (Y + y) * W + X / 4, 1, (size_t)cw / 4);
                }
                if (lg) rt_logf("crbath: picture %d,%d %dx%d (texels) copied to %d,%d\n", ax, ay, cw, ch, X, Y);
                fx = X + (sx - ax); fy = Y + (v0 - ay); n_copied++;
                break;
            }
        if (fx < 0) goto done;
    }
    for (int v = fy; v < fy + h; v++) memset(U + v * W + fx / 4, 1, (size_t)((fx + w - 1) / 4 - fx / 4 + 1));
    /* palette: the same 16 colours anywhere in the sheet, else an empty slot of the palette strip */
    const uint16_t *row = TB + ((clut >> 6) - 256) * W + (clut & 63) * 16;
    int px = -1, py = -1;
    for (int y = 0; y < 256 && px < 0; y++)
        for (int x = 0; x + 16 <= W; x += 16)
            if (!memcmp(TA + y * W + x, row, 32)) { px = x; py = y; break; }
    for (int y = 36; y < 214 && px < 0; y++)
        for (int x = PALX; x + 16 <= W; x += 16) {
            int fr = 1;
            for (int k = 0; k < 16 && fr; k++) fr = !U[y * W + x + k] && !TA[y * W + x + k];
            if (!fr) continue;
            memcpy(TA + y * W + x, row, 32);
            memset(U + y * W + x, 1, 16);
            px = x; py = y; n_pal++;
            if (lg) rt_logf("crbath: palette %04x -> %d,%d\n", clut, x, y + 256);
            break;
        }
    if (px < 0) goto done;
    for (int k = 0; k < 16; k++) U[py * W + px + k] = 1;
    {
        const int du = fx % 256 - u0, dv = fy - v0;
        for (int k = 0; k < n; k++) { out[uo[k]] = (uint8_t)(e[uo[k]] + du); out[uo[k] + 1] = (uint8_t)(e[uo[k] + 1] + dv); }
        wr16(out + 2, (uint16_t)(((py + 256) << 6) | (px >> 4)));
        wr16(out + 6, (uint16_t)((tp & ~0x1F) | 0x10 | (fx / 256)));
        ok = 1;
    }
done:
    if (ncache < 256) { memcpy(cache[ncache].key, key, 13); memcpy(cache[ncache].out, out, 12); cache[ncache++].ok = ok; }
    if (!ok) rt_logf("crbath: no place for picture %02x%02x clut %04x tpage %04x\n", e[0], e[1], clut, tp);
    return ok;
}

/* ---- models: face groups {u16 type, u16 count}; textured faces (24 bytes) hold their texture info at +0xc ---- */
static int model_faces(uint8_t *m, uint32_t len, int fix) {   /* fix 0: mark what they use, 1: remap from the hub */
    uint32_t a = rd32(m + 0x1c);
    for (int g = 0; g < 64 && a + 4 <= len; g++) {
        const uint32_t hd = rd32(m + a), t = hd & 0xffff, c = hd >> 16;
        a += 4;
        if (t == 0xff || !c) return 1;
        const uint32_t st = (t == 0x34 || t == 0x24 || t == 0x3c || t == 0x2c) ? 0x18 :
                            (t == 0x30 || t == 0x20 || t == 0x28 || t == 0x38) ? 0xc : 0;
        if (!st || a + c * st > len) return 0;
        for (uint32_t k = 0; k < c; k++, a += st) {
            if (st != 0x18) continue;
            const int quad = t == 0x3c || t == 0x2c;
            if (!fix) { mark(m + a + 0xc, quad); continue; }
            uint8_t ne[12];
            if (!remap(m + a + 0xc, quad, ne)) return 0;
            memcpy(m + a + 0xc, ne, 12);
        }
    }
    return 1;
}
/* bank: +0 c0de0001, +4 n, n x (id << 21 | offset), records from 8 + 4n; a record ends at the next offset */
static int bank_rec(const uint8_t *b, uint32_t n, uint32_t id, uint32_t *off, uint32_t *len) {
    if (n < 8 || rd32(b) != 0xc0de0001u) return 0;
    const uint32_t cnt = rd32(b + 4), base = 8 + 4 * cnt;
    if (base > n) return 0;
    uint32_t o = 0xffffffffu, next = n - base;
    for (uint32_t i = 0; i < cnt; i++) if ((rd32(b + 8 + 4 * i) >> 21) == id) o = rd32(b + 8 + 4 * i) & 0x1fffff;
    if (o == 0xffffffffu) return 0;
    for (uint32_t i = 0; i < cnt; i++) { const uint32_t x = rd32(b + 8 + 4 * i) & 0x1fffff; if (x > o && x < next) next = x; }
    *off = base + o; *len = next - o;
    return *off + *len <= n;
}

static Buf tex;
static uint32_t ntex;
static uint32_t tex_add(const uint8_t e[12]) {
    for (uint32_t i = 0; i < ntex; i++) if (!memcmp(tex.d + 12 * i, e, 12)) return i;
    put(&tex, e, 12);
    return ntex++;
}
/* spawn record (96 bytes: u32 type, u32 object, s32 x, y, z, ...) inside the bathroom's box */
static int in_bath(const uint8_t *r) {
    const int32_t x = (int32_t)rd32(r + 8), y = (int32_t)rd32(r + 12), z = (int32_t)rd32(r + 16);
    return rd32(r) == 1 && x >= 33792 && x <= 39936 && y >= -4096 && y <= 1024 && z >= 5120 && z <= 13312;
}

/* ---- Let There Be Light stair banister (2026-12-03, user: the banister floats above the stairs and a post pokes
   into a step; on a real PS1 too) ----
   Every house level (db 1, 10, 13, 18, 22) builds the banister down the stairs from four models made for it: objects
   129 (bottom, bank 425), 573 (bank 897), 574 (898) and 865 (1220, the newel post at the top), placed at
   24130,-1312 / 21119,-2875 / 18308,-4423 / 15189,-5954 (z 161; 336 in db 13 / 18). The stairs (rooms 8 / 27, the same
   in every level) are 1024-long steps, 512 high. DB12LP has object 1271 (bank 1692: bank 425 with flat night colours)
   at the bottom spot and object 0 at the other three spots, and the game's spawner (80047198) clones 1271 four more
   times at fixed spots (21900,-2380 / 19650,-3440 / 17400,-4500 / 15200,-5550): one model repeated cannot follow the
   steps (posts 30..75 above the steps, the upper ones a step too low, three across a step edge).
   With the option on, Let There Be Light gets:
   - DB12LP.BIN: the bottom record's object 1271 -> 129 (no clones: the spawner only clones 1271), the three object 0
     records -> 573 / 574 / 865 (the same records as the house's but for the object id; checked).
   - DB12MOD.BIN: banks 425, 897, 898 from DB01MOD added, bank 1220 (DB12MOD's own, same as the house's but its
     textured faces already on this level's sheet) recoloured in place. Night colours as the level made bank 1692 from
     425 (checked face for face): gouraud faces (0x30) become flat (0x20), a face whose normal is mostly along x (the
     run of the stairs) gets 201f2c, any other 2c2b3e. The textured faces (invisible boxes around each piece: a 4x4
     texel block of palette index 1, transparent) of 898 get this level's palette 0x539d for the house's 0x5c9d, as
     the level's own 1220 and 1692 have.
   The house's pieces themselves float a little over the steps in every house level: that is Minor Fixes (hooks.c
   banister_posts, at run time, here too).
   Option: "Let There Be Light" Fixes, part opt.ltbl_stairs (debug RUGRATS_LTBLSTAIRS=0/1); applies when the level
   loads. */
static int want_stairs(void) { return opt.light_fixes && opt.ltbl_stairs; }
static const uint32_t DARK = 0x202c1f20u, LIGHT = 0x203e2b2cu;   /* bytes R G B code: 20 1f 2c / 2c 2b 3e, flat 0x20 */
/* gouraud -> flat night faces; textured: palette 0x5c9d -> 0x539d (only that one expected). 0 = unexpected data */
static int stairs_recolour(uint8_t *m, uint32_t len) {
    if (len < 0x20) return 0;
    const uint32_t nv = rd32(m + 0x10) & 0xffff, vo = rd32(m + 0x14);
    if (vo + 8 * nv > len) return 0;
    uint32_t a = rd32(m + 0x1c), faces = 0;
    for (int g = 0; g < 64 && a + 4 <= len; g++) {
        const uint32_t hd = rd32(m + a), t = hd & 0xffff, c = hd >> 16;
        if (t == 0xff || !c) break;
        const uint32_t st = (t == 0x34 || t == 0x24 || t == 0x3c || t == 0x2c) ? 0x18 :
                            (t == 0x30 || t == 0x20 || t == 0x28 || t == 0x38) ? 0xc : 0;
        if (!st || a + 4 + c * st > len) return 0;
        if (t == 0x30) wr32(m + a, 0x20 | c << 16);
        for (uint32_t k = 0; k < c; k++) {
            uint8_t *f = m + a + 4 + k * st;
            if (t == 0x30) {
                int p[3][3];
                for (int i = 0; i < 3; i++) {
                    if (f[4 + i] >= nv) return 0;
                    for (int j = 0; j < 3; j++) p[i][j] = (int16_t)rd16(m + vo + 8 * f[4 + i] + 2 * j);
                }
                const int64_t u0 = p[1][0] - p[0][0], u1 = p[1][1] - p[0][1], u2 = p[1][2] - p[0][2];
                const int64_t v0 = p[2][0] - p[0][0], v1 = p[2][1] - p[0][1], v2 = p[2][2] - p[0][2];
                int64_t nx = u1 * v2 - u2 * v1, ny = u2 * v0 - u0 * v2, nz = u0 * v1 - u1 * v0;
                nx = nx < 0 ? -nx : nx; ny = ny < 0 ? -ny : ny; nz = nz < 0 ? -nz : nz;
                wr32(f + 8, nx >= ny && nx >= nz ? DARK : LIGHT);
                faces++;
            } else if (st == 0x18) {
                const uint16_t clut = rd16(f + 0xc + 2);
                if (clut == 0x5c9d) wr16(f + 0xc + 2, 0x539d);
                else if (clut != 0x539d) return 0;
            }
        }
        a += 4 + c * st;
    }
    return faces > 0;
}
/* ---- Let There Be Light's missing toys and lamp (2026-12-22, user) ----
   DB12LP places three more of the house's objects than DB12MOD has models for, so they are never drawn: the clown
   punching bag in the nursery (842, bank 0x4a4), the square lamp on the front room ceiling (568, bank 0x37d) and the
   stacking blocks on the patio wall (613, bank 0x3ac; placed 400 higher than in the house, as is the wall). Their
   models are added from DB01MOD the same way. Their pictures are still in this level's sheet, texel for texel, and so
   are night palettes that nothing uses: the house's palettes 53 rows (clown) / 36 rows (lamp, blocks) further up.
   Untextured faces get the tone of those palettes against the house's (white 7fff -> 4803, grey 4210 -> 2401, yellow
   03bd -> 0003, blue 4041 -> 2400): red / 10, no green, blue * 0.58.
   The nursery's toy train (956) stands where the clown goes: moved to the house's place for it (object 403 there).
   616, the blocks' invisible trigger, is left as it is. Debug: RUGRATS_LTBLTOYS=0 leaves this part out. */
static const struct { uint32_t bank, rows; } toy[3] = { { 0x4a4, 53 }, { 0x37d, 36 }, { 0x3ac, 36 } };
static void toy_col(uint8_t *c) {   /* bytes R G B code */
    c[0] = (uint8_t)((c[0] * 10 + 50) / 100); c[1] = 0; c[2] = (uint8_t)((c[2] * 58 + 50) / 100);
}
static int toy_night(uint8_t *m, uint32_t len, uint32_t rows) {   /* palettes + colours -> night; 0 = unexpected data */
    if (len < 0x20) return 0;
    uint32_t a = rd32(m + 0x1c), n = 0;
    const uint32_t tab = rd32(m + 0x18), nc = rd32(m + 0x10) >> 16;   /* colour table */
    if (tab + 4 * nc > len) return 0;
    for (uint32_t i = 0; i < nc; i++) toy_col(m + tab + 4 * i);
    for (int g = 0; g < 64 && a + 4 <= len; g++) {
        const uint32_t hd = rd32(m + a), t = hd & 0xffff, c = hd >> 16;
        if (t == 0xff || !c) return n > 0;
        const uint32_t st = (t == 0x34 || t == 0x24 || t == 0x3c || t == 0x2c) ? 0x18 :
                            (t == 0x30 || t == 0x20 || t == 0x28 || t == 0x38) ? 0xc : 0;
        if (!st || a + 4 + c * st > len) return 0;
        for (uint32_t k = 0; k < c && (t == 0x20 || t == 0x28); k++) toy_col(m + a + 4 + k * st + 8);
        for (uint32_t k = 0; k < c && st == 0x18; k++) {
            uint8_t *cl = m + a + 4 + k * st + 0xc + 2;
            if ((rd16(cl) >> 6) < 256 + rows) return 0;
            wr16(cl, (uint16_t)(rd16(cl) - rows * 64)); n++;
        }
        a += 4 + c * st;
    }
    return 0;
}
static int build_stairs(Set *S) {
    const char *te = getenv("RUGRATS_LTBLTOYS");
    const int toys = !(te && *te == '0');
    VFile *vf = S->vf;
    uint32_t cn[F_N] = { 0 }, hn = 0;
    uint8_t *lp = disc_file(hub_id[F_LP] + 11, &cn[F_LP], vf[F_LP].sub);
    uint8_t *cm = disc_file(hub_id[F_MOD] + 11, &cn[F_MOD], vf[F_MOD].sub);
    uint8_t *hm = disc_file(hub_id[F_MOD], &hn, NULL);
    uint8_t *recs = NULL, *out = NULL;
    uint32_t *ents = NULL;
    int ok = 0;
#define NEED(x) do { if (!(x)) { rt_logf("crbath: stairs: unexpected data (%s:%d)\n", __FILE__, __LINE__); goto out; } } while (0)
    NEED(lp && cm && hm);
    {   /* objects */
        static const struct { int32_t x, y; uint32_t from, to; } spot[4] = {
            { 24130, -1312, 1271, 129 }, { 21119, -2875, 0, 573 }, { 18308, -4423, 0, 574 }, { 15189, -5954, 0, 865 } };
        const uint32_t n = rd32(lp);
        NEED(4 + 96 * n == cn[F_LP]);
        int done = 0;
        for (uint32_t i = 0; i < n; i++) {
            uint8_t *r = lp + 4 + 96 * i;
            if (toys && rd32(r) == 1 && rd32(r + 4) == 956 && rd32(r + 8) == 31386 && rd32(r + 16) == 17309) {
                wr32(r + 8, 29831); wr32(r + 16, 16930);   /* toy train: stands in the clown's place here */
            }
            if (rd32(r) != 1 || (int32_t)rd32(r + 16) != 161) continue;
            for (int k = 0; k < 4; k++)
                if ((int32_t)rd32(r + 8) == spot[k].x && (int32_t)rd32(r + 12) == spot[k].y && rd32(r + 4) == spot[k].from) {
                    wr32(r + 4, spot[k].to); done |= 1 << k;
                }
        }
        NEED(done == 15);
    }
    {   /* models */
        static const uint32_t add[3] = { 425, 897, 898 };
        NEED(rd32(cm) == 0xc0de0001u);
        const uint32_t n = rd32(cm + 4), base = 8 + 4 * n;
        NEED(base <= cn[F_MOD]);
        uint32_t rl = cn[F_MOD] - base, ne = 0;
        recs = malloc(rl + 6 * 65536); ents = malloc(4 * (n + 6));
        NEED(recs && ents);
        memcpy(recs, cm + base, rl);
        uint32_t o, l;
        NEED(bank_rec(cm, cn[F_MOD], 1220, &o, &l));
        NEED(stairs_recolour(recs + (o - base), l));   /* its floating posts: hooks.c banister_posts (Minor Fixes) */
        for (uint32_t i = 0; i < n; i++) {
            const uint32_t e = rd32(cm + 8 + 4 * i);
            for (int k = 0; k < 3; k++) NEED((e >> 21) != add[k] && (e >> 21) != toy[k].bank);
            ents[ne++] = e;
        }
        while (rl & 3) recs[rl++] = 0;
        for (int k = 0; k < 3; k++) {
            NEED(bank_rec(hm, hn, add[k], &o, &l) && l <= 65536);
            memcpy(recs + rl, hm + o, l);
            NEED(stairs_recolour(recs + rl, l));
            ents[ne++] = add[k] << 21 | rl;
            rl += l;
            while (rl & 3) recs[rl++] = 0;
        }
        for (int k = 0; k < 3 && toys; k++) {
            NEED(bank_rec(hm, hn, toy[k].bank, &o, &l) && l <= 65536);
            memcpy(recs + rl, hm + o, l);
            NEED(toy_night(recs + rl, l, toy[k].rows));
            ents[ne++] = toy[k].bank << 21 | rl;
            rl += l;
            while (rl & 3) recs[rl++] = 0;
        }
        for (uint32_t a = 1; a < ne; a++)          /* the game looks models up by binary search on the id */
            for (uint32_t b = a; b > 0 && (ents[b - 1] >> 21) > (ents[b] >> 21); b--) { const uint32_t t = ents[b]; ents[b] = ents[b - 1]; ents[b - 1] = t; }
        out = malloc(8 + 4 * ne + rl);
        NEED(out);
        wr32(out, 0xc0de0001u); wr32(out + 4, ne);
        memcpy(out + 8, ents, 4 * ne);
        memcpy(out + 8 + 4 * ne, recs, rl);
        cn[F_MOD] = 8 + 4 * ne + rl;
    }
#undef NEED
    vf[F_LP].d = lp; vf[F_LP].n = cn[F_LP]; lp = NULL;
    vf[F_MOD].d = out; vf[F_MOD].n = cn[F_MOD]; out = NULL;
    {
        uint32_t at = S->lba;
        for (int i = 0; i < F_N; i++) { vf[i].lba = at; vf[i].nsect = (vf[i].n + 2047) / 2048; at += (vf[i].nsect + 15) & ~15u; }
        if (at > S->lba + CR_NSECT) { rt_logf("crbath: files too big\n"); goto out; }
    }
    {   /* debug: RUGRATS_CRDUMP=<dir> writes the merged files (game data: never share them) */
        const char *e = getenv("RUGRATS_CRDUMP");
        for (int i = 0; e && *e && i < F_N; i++) {
            char path[600], fname[16];
            if (!vf[i].d) continue;
            snprintf(fname, sizeof fname, fext[i], S->db);
            snprintf(path, sizeof path, "%s/%s", e, fname);
            FILE *f = fopen(path, "wb");
            if (f) { fwrite(vf[i].d, 1, vf[i].n, f); fclose(f); }
        }
    }
    rt_logf("crbath: %s: objects %u bytes, models %u bytes\n", S->what, vf[F_LP].n, vf[F_MOD].n);
    ok = 1;
out:
    free(lp); free(cm); free(hm); free(recs); free(ents); free(out);
    if (!ok) for (int i = 0; i < F_N; i++) { free(vf[i].d); vf[i].d = NULL; }
    return ok;
}

static int build(Set *S) {
    if (S->full == 2) return build_stairs(S);
    VFile *vf = S->vf;
    char fname[16];
    uint8_t *c[F_N] = { 0 }, *h[F_N] = { 0 };
    uint32_t cn[F_N], hn[F_N];
    Buf lv = { 0 }, lp = { 0 };
    uint8_t *col = NULL, *mod = NULL, *hblob = NULL;
    int ok = 0;
    Lvl C, H;
    ncache = 0; n_same = n_found = n_copied = n_pal = 0; tex.n = 0; ntex = 0;
    for (int i = 0; i < F_N; i++) {
        c[i] = disc_file(hub_id[i] + S->db - 1u, &cn[i], vf[i].sub);
        h[i] = disc_file(hub_id[i], &hn[i], NULL);
        snprintf(fname, sizeof fname, fext[i], S->db);
        if (!c[i] || !h[i]) { rt_logf("crbath: can't read %s or the hub's version\n", fname); goto out; }
    }
#define NEED(x) do { if (!(x)) { rt_logf("crbath: unexpected data (%s:%d)\n", __FILE__, __LINE__); goto out; } } while (0)
    NEED(cn[F_RAW] == W * 256 * 2 && hn[F_RAW] == W * 256 * 2);
    NEED(lvl_parse(&C, c[F_LEVEL], cn[F_LEVEL]) && lvl_parse(&H, h[F_LEVEL], hn[F_LEVEL]));
    NEED(!S->full || !memcmp(C.rooms + 112 * ROOM + 16, H.rooms + 112 * ROOM + 16, 32));   /* the same bathroom box */
    put(&tex, C.tex, 12 * C.nt); ntex = C.nt;
    TA = (uint16_t *)c[F_RAW]; TB = (const uint16_t *)h[F_RAW];
    NA = malloc(256 * NW); NB = malloc(256 * NW); U = calloc(256, W);
    NEED(NA && NB && U);
    for (int y = 0; y < 256; y++) { nib_row(NA, TA, y); nib_row(NB, TB, y); }

    /* what Cookie Race already uses: its texture entries and every model face of its bank */
    for (uint32_t i = 0; i < C.nt; i++) mark(C.tex + 12 * i, 1);
    {
        const uint8_t *M = c[F_MOD];
        NEED(rd32(M) == 0xc0de0001u);
        const uint32_t cnt = rd32(M + 4);
        for (uint32_t i = 0; i < cnt; i++) {
            uint32_t off, len;
            if (!bank_rec(M, cn[F_MOD], rd32(M + 8 + 4 * i) >> 21, &off, &len)) continue;
            model_faces((uint8_t *)M + off, len, 0);
        }
    }

    if (S->full) {
    /* ---- level: room 21's mesh from the hub ---- */
    hblob = malloc(H.blen[ROOM]);
    NEED(hblob);
    memcpy(hblob, H.blob[ROOM], H.blen[ROOM]);
    {
        const int nb = bath_ceiling_fix(hblob, H.blen[ROOM], H.tex, H.nt);
        if (lg || nb != 2) rt_logf("crbath: hub bathroom ceiling %d faces retextured (expected 2)\n", nb);
        const uint32_t len = H.blen[ROOM];
        NEED(len >= 4);
        const uint32_t ns = rd32(hblob);
        uint32_t p = 4 + 4 * ns;
        for (uint32_t k = 0; k < ns; k++) {
            NEED(4 + 4 * k + 4 <= len && p + 28 <= len);
            uint32_t q = p + rd32(hblob + p + 24);
            for (;;) {
                NEED(q + 4 <= len);
                const uint16_t t = rd16(hblob + q), cnt = rd16(hblob + q + 2);
                if (t == 0xFF) break;
                NEED((t == 96 || t == 97) && q + 4 + 8u * cnt <= len);
                for (uint32_t j = 0; j < cnt; j++) {
                    const uint32_t ti = rd32(hblob + q + 8 + 8 * j);
                    uint8_t ne[12];
                    NEED(ti < H.nt);
                    if (!remap(H.tex + 12 * ti, t == 97, ne)) goto out;
                    wr32(hblob + q + 8 + 8 * j, tex_add(ne));
                }
                q += 4 + 8u * cnt;
            }
            p += rd32(hblob + 4 + 4 * k);
        }
        put(&lv, C.d, C.lentab);
        for (uint32_t i = 0; i < C.nr; i++) put32(&lv, i == ROOM ? len : C.blen[i]);
        for (uint32_t i = 0; i < C.nr; i++) put(&lv, i == ROOM ? hblob : C.blob[i], i == ROOM ? len : C.blen[i]);
        put32(&lv, ntex); put(&lv, tex.d, tex.n);
    }

    /* ---- collision: room 21's cells take the hub's bytes ---- */
    {
        const uint8_t *CH = h[F_COL];
        col = malloc(cn[F_COL]);
        NEED(col && cn[F_COL] > 44 + 4096 && hn[F_COL] > 44 + 4096);
        memcpy(col, c[F_COL], cn[F_COL]);
        NEED(rd32(col) == rd32(CH) && rd32(col + 16) == rd32(CH + 16));   /* same x origin and extent */
        const int dz = ((int32_t)rd32(col + 8) - (int32_t)rd32(CH + 8)) / 1024;
        const int dy = ((int32_t)rd32(CH + 20) - (int32_t)rd32(col + 20)) / 128;
        NEED(dz >= 0 && dz < 64 && dy >= 0 && dy < 128);
        uint32_t pc = 44 + 4096, ph = 44 + 4096, changed = 0, same = 0;
        for (int x = 0; x < 512; x++) {
            const int16_t ca = (int16_t)rd16(col + 44 + 8 * x + 4), cb = (int16_t)rd16(col + 44 + 8 * x + 6);
            const int16_t ha = (int16_t)rd16(CH + 44 + 8 * x + 4), hb = (int16_t)rd16(CH + 44 + 8 * x + 6);
            NEED(ca >= 0 && cb >= 0 && ha >= 0 && hb >= 0);
            NEED(pc + 2 * ca + 8 * cb <= cn[F_COL] && ph + 2 * ha + 8 * hb <= hn[F_COL]);
            uint8_t *ci = col + pc, *cc = ci + 2 * ca;
            const uint8_t *hi = CH + ph, *hc = hi + 2 * ha;
            for (int k = 0; k < ca; k++) {
                const int z = ci[2 * k], st = ci[2 * k + 1], en = k + 1 < ca ? ci[2 * k + 3] : cb;
                int hk = -1;
                for (int j = 0; j < ha; j++) if (hi[2 * j] == z + dz) hk = j;
                int hs = 0, he = 0;
                if (hk >= 0) { hs = hi[2 * hk + 1]; he = hk + 1 < ha ? hi[2 * hk + 3] : hb; }
                int m = hs;
                for (int j = st; j < en; j++) {
                    uint8_t *cell = cc + 8 * j;
                    if (cell[7] != ROOM) continue;
                    while (m < he && hc[8 * m + 7] != ROOM) m++;
                    NEED(m < he);                     /* the hub has the same room 21 cells */
                    const uint8_t *hcell = hc + 8 * m++;
                    uint8_t nc[8];
                    memcpy(nc, hcell, 8);
                    NEED(nc[0] >= dy && (nc[2] == 255 || nc[2] >= dy));
                    nc[0] = (uint8_t)(nc[0] - dy);
                    if (nc[2] != 255) nc[2] = (uint8_t)(nc[2] - dy);
                    nc[6] = (uint8_t)((nc[6] & ~1) | (cell[6] & 1));   /* keep this column's "last cell" flag */
                    if (memcmp(cell, nc, 8)) { memcpy(cell, nc, 8); changed++; } else same++;
                }
            }
            pc += 2 * ca + 8 * cb; ph += 2 * ha + 8 * hb;
        }
        if (lg || changed != 2) rt_logf("crbath: collision %u room %d cells changed, %u same (expected 2 changed)\n", changed, ROOM, same);
    }

    /* ---- objects ---- */
    {
        const uint32_t nc = rd32(c[F_LP]), nh = rd32(h[F_LP]);
        NEED(4 + 96 * nc == cn[F_LP] && 4 + 96 * nh == hn[F_LP]);
        put(&lp, c[F_LP], cn[F_LP]);
        uint8_t hit_c[1024] = { 0 }, hit_h[1024] = { 0 };
        NEED(nc <= 1024 && nh <= 1024);
        for (uint32_t j = 0; j < nh; j++) {           /* the same object in the same place: keep */
            const uint8_t *hr = h[F_LP] + 4 + 96 * j;
            if (!in_bath(hr) || rd16(hr + 66) || rd16(hr + 46)) { hit_h[j] = 1; continue; }   /* entrances: no */
            for (uint32_t i = 0; i < nc; i++) {
                const uint8_t *cr = c[F_LP] + 4 + 96 * i;
                if (!hit_c[i] && in_bath(cr) && !memcmp(cr, hr, 20)) { hit_c[i] = hit_h[j] = 1; break; }
            }
        }
        uint32_t moved = 0, added = 0, cnt = nc;
        for (uint32_t j = 0; j < nh; j++) {
            if (hit_h[j]) continue;
            const uint8_t *hr = h[F_LP] + 4 + 96 * j;
            uint32_t i;
            for (i = 0; i < nc; i++) {                /* the same object elsewhere in the room: move it */
                const uint8_t *cr = c[F_LP] + 4 + 96 * i;
                if (!hit_c[i] && in_bath(cr) && rd32(cr + 4) == rd32(hr + 4)) break;
            }
            if (i < nc) { memcpy(lp.d + 4 + 96 * i, hr, 96); hit_c[i] = 1; moved++; }
            else { put(&lp, hr, 96); cnt++; added++; }
            if (lg) rt_logf("crbath: object %u %s at %d,%d,%d\n", rd32(hr + 4), i < nc ? "moved" : "added",
                            (int32_t)rd32(hr + 8), (int32_t)rd32(hr + 12), (int32_t)rd32(hr + 16));
        }
        wr32(lp.d, cnt);
        /* the kitchen's cookie bowl (object 67 -> bank 386, y -315..315 around its origin) is spawned at y -1072, so its
           bottom (-757) floats 162 above the table top (object 238 -> bank 370 at y 202, top face -797 -> -595; on a
           real PS1 too). 2026-12-02 user: sit it on the table. The grey tray beside it (object 66 -> bank 385, a flat
           slab y -40..40, turned about y only: record +28 / +36 = -2140 / 3492 = -31.5 deg) is at y -725, its bottom
           (-685) 90 above the top: -635. */
        static const struct { uint32_t obj; int32_t x, y, z, ny; } onto_table[] = {
            { 67, 18378, -1072, 14897, -910 },   /* cookie bowl */
            { 66, 17069, -725, 13958, -635 },    /* tray */
        };
        int moved_t = 0;
        for (uint32_t i = 0; i < cnt; i++) {
            uint8_t *r = lp.d + 4 + 96 * i;
            for (unsigned k = 0; k < sizeof onto_table / sizeof onto_table[0]; k++)
                if (rd32(r + 4) == onto_table[k].obj && (int32_t)rd32(r + 8) == onto_table[k].x &&
                    (int32_t)rd32(r + 12) == onto_table[k].y && (int32_t)rd32(r + 16) == onto_table[k].z) {
                    wr32(r + 12, (uint32_t)onto_table[k].ny); moved_t++;
                }
        }
        if (lg || moved_t != 2) rt_logf("crbath: %d kitchen objects moved onto the table (expected 2)\n", moved_t);
        /* the backyard cookie by Spike's doghouse (record 224: u32 kind 7 = race cookie, s32 x, y, z; records 223..225
           are of this kind) sits at the fence, far off the race path near the end of the race. 2026-12-07
           user: put it in front of where Tommy stands on the path (user's save: Tommy at 44358 1163 33229, facing
           obj+0x24 = 1464 = 128.7 deg); 1200 ahead along that heading, same height as the other cookies (y 208). */
        int moved_c = 0;
        for (uint32_t i = 0; i < cnt; i++) {
            uint8_t *r = lp.d + 4 + 96 * i;
            if (rd32(r) == 7 && (int32_t)rd32(r + 4) == 50088 && (int32_t)rd32(r + 8) == 208 && (int32_t)rd32(r + 12) == 29801) {
                wr32(r + 4, (uint32_t)45295); wr32(r + 12, (uint32_t)32479); moved_c++;
            }
        }
        if (lg || moved_c != 1) rt_logf("crbath: %d doghouse cookie moved onto the race path (expected 1)\n", moved_c);
        if (lg || moved != 2 || added != 2) rt_logf("crbath: objects %u moved, %u added (expected 2 / 2)\n", moved, added);
    }

    }   /* S->full */

    /* ---- models ---- */
    {
        mod = malloc(cn[F_MOD]);
        NEED(mod);
        memcpy(mod, c[F_MOD], cn[F_MOD]);
        for (int t = 0; t < S->nbanks; t++) {
            uint32_t co, cl, ho, hl;
            NEED(bank_rec(mod, cn[F_MOD], S->banks[t], &co, &cl) && bank_rec(h[F_MOD], hn[F_MOD], S->banks[t], &ho, &hl));
            NEED(cl == hl);
            uint8_t *m = malloc(hl);
            NEED(m);
            memcpy(m, h[F_MOD] + ho, hl);
            if (!model_faces(m, hl, 1)) { free(m); rt_logf("crbath: model %u textures\n", S->banks[t]); goto out; }
            memcpy(mod + co, m, hl);
            free(m);
        }
    }
#undef NEED
    if (S->full) {
        vf[F_LEVEL].d = lv.d; vf[F_LEVEL].n = (uint32_t)lv.n; lv.d = NULL;
        vf[F_COL].d = col; vf[F_COL].n = cn[F_COL]; col = NULL;
        vf[F_LP].d = lp.d; vf[F_LP].n = (uint32_t)lp.n; lp.d = NULL;
    }
    vf[F_MOD].d = mod; vf[F_MOD].n = cn[F_MOD]; mod = NULL;
    vf[F_RAW].d = c[F_RAW]; vf[F_RAW].n = cn[F_RAW]; c[F_RAW] = NULL;
    {
        uint32_t at = S->lba;
        for (int i = 0; i < F_N; i++) { vf[i].lba = at; vf[i].nsect = (vf[i].n + 2047) / 2048; at += (vf[i].nsect + 15) & ~15u; }
        if (at > S->lba + CR_NSECT) { rt_logf("crbath: files too big\n"); goto out; }
    }
    {   /* debug: RUGRATS_CRDUMP=<dir> writes the merged files (game data: never share them) */
        const char *e = getenv("RUGRATS_CRDUMP");
        for (int i = 0; e && *e && i < F_N; i++) {
            char path[600];
            if (!vf[i].d) continue;
            snprintf(fname, sizeof fname, fext[i], S->db);
            snprintf(path, sizeof path, "%s/%s", e, fname);
            FILE *f = fopen(path, "wb");
            if (f) { fwrite(vf[i].d, 1, vf[i].n, f); fclose(f); }
        }
    }
    rt_logf("crbath: %s: level %u bytes (%u textures), pictures %d same place, "
            "%d found, %d copied, %d new palettes\n", S->what, vf[F_LEVEL].n, ntex, n_same, n_found, n_copied, n_pal);
    ok = 1;
out:
    for (int i = 0; i < F_N; i++) { free(c[i]); free(h[i]); }
    free(lv.d); free(lp.d); free(col); free(mod); free(hblob);
    free(NA); free(NB); free(U); NA = NB = U = NULL; TA = NULL; TB = NULL;
    free(tex.d); tex.d = NULL; tex.n = tex.cap = 0;
    if (!ok) for (int i = 0; i < F_N; i++) { free(vf[i].d); vf[i].d = NULL; }
    return ok;
}

/* ---- applying ---- */
static int want_cr(void) {
    static int env = -2;
    if (env == -2) { const char *e = getenv("RUGRATS_CRBATH"); env = e ? atoi(e) != 0 : -1; }
    return env >= 0 ? env : opt.cookie_fixes;
}
static int want_egg(void) {
    static int env = -2;
    if (env == -2) { const char *e = getenv("RUGRATS_EGGFIX"); env = e ? atoi(e) != 0 : -1; }
    return env >= 0 ? env : opt.egg_fixes;
}
static void apply(Set *S) {
    if (lg < 0) lg = getenv("RUGRATS_CRLOG") != NULL;
    int on = S->want();
    if (on && S->state == 0) S->state = build(S) ? 1 : -1;
    if (S->state < 0) on = 0;
    for (int i = 0; i < F_N; i++) {
        const int id = set_id(S, i);
        if (id < 0) continue;
        const uint32_t a = FILE_TAB + (uint32_t)FID(id) * 8u, l = mem_r32(a), n = mem_r32(a + 4);
        if (l < S->lba || l >= S->lba + CR_NSECT) { S->orig[i][0] = l; S->orig[i][1] = n; S->orig_ok[i] = 1; }   /* the table's own (or a mod's) */
        if (!S->orig_ok[i]) { exe_entry((uint32_t)id, &S->orig[i][0], &S->orig[i][1]); S->orig_ok[i] = 1; }
        mem_w32(a, on ? S->vf[i].lba : S->orig[i][0]);
        mem_w32(a + 4, on ? S->vf[i].n : S->orig[i][1]);
    }
    if (on != S->last) { rt_logf("crbath: db %d %s\n", S->db, on ? S->what : "off (as on the disc)"); S->last = on; }
}
/* the game's file readers (hooks.c, a0 = file id) */
void crbath_file(uint32_t id) {
    for (int k = 0; k < NSETS; k++)
        for (int i = 0; i < F_N; i++) if ((int)id == set_id(&sets[k], i)) { apply(&sets[k]); return; }
}
static int bcd(int v) { return ((v / 10) << 4) | (v % 10); }
/* cdrom.c asks here: 1 = this sector is one of ours */
int crbath_sector(uint32_t lba, uint8_t *out) {
    if (lba < CR_LBA || lba >= CR_LBA + NSETS * CR_NSECT) return 0;
    Set *S = &sets[(lba - CR_LBA) / CR_NSECT];
    if (lg < 0) lg = getenv("RUGRATS_CRLOG") != NULL;
    if (S->state == 0) S->state = build(S) ? 1 : -1;   /* a quick load straight into the level */
    if (S->state < 0) return 0;
    for (int i = 0; i < F_N; i++) {
        const VFile *f = &S->vf[i];
        if (!f->d) continue;
        if (lba < f->lba || lba >= f->lba + f->nsect) continue;
        uint32_t k = lba - f->lba, a = lba + 150;
        memset(out, 0, 2352);
        memset(out + 1, 0xFF, 10);
        out[12] = (uint8_t)bcd((int)(a / 4500)); out[13] = (uint8_t)bcd((int)(a / 75 % 60)); out[14] = (uint8_t)bcd((int)(a % 75));
        out[15] = 2;
        memcpy(out + 16, f->sub, 4);
        out[18] = (uint8_t)((out[18] & ~0x81) | (k + 1 == f->nsect ? 0x81 : 0));
        memcpy(out + 20, out + 16, 4);
        uint32_t off = k * 2048, m = f->n - off < 2048 ? f->n - off : 2048;
        memcpy(out + 24, f->d + off, m);
        if (S->db == 12 && i == F_LP) { void ltbl_golf_fix(uint8_t *, uint32_t, uint32_t); ltbl_golf_fix(out + 24, off, m); }   /* cdrom.c: golf bag (Hub World) */
        return 1;
    }
    return 0;
}

/* a whole disc file by file-table id, as the exe's table has it (malloc'd; NULL = not read). hooks.c: golf mouths. */
uint8_t *crbath_disc_file(uint32_t id, uint32_t *size) { return disc_file(id, size, NULL); }
