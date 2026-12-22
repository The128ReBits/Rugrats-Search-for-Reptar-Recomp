/* Hub World Enhancements (2026-11-26, user): the family room and the garage in the house (db 1).

   In the hub the hall door (room 28, south wall) and the kitchen door (room 22, east wall) are closed: teal door
   faces in the room geometry plus a door knob object (model 527) each, and nothing behind them. Chuckie's Glasses
   (db 10) is the same house in the same coordinates with both doors open: the family room (its room 15, behind a
   1024-deep doorway room 44) and the garage (room 18, doorway room 33). Room boxes, portals and collision cells of
   the rooms both levels share are identical; only the room numbers differ (db 10 32 = hub 28, 28 = hub 15, ...).

   With the option on, when the hub loads we serve it merged files, built once from the player's own disc:
   - LEVEL01.BIN: the hub's 44 rooms; rooms 22 / 28 take db 10's geometry (open doorways) and portals; new rooms
     44 = family room, 45 = its doorway, 46 = garage, 47 = its doorway (db 10's records, portals renumbered).
   - Textures: room polygons index the level's texture table (12-byte entries: uv0, clut, uv1, tpage, uv2, uv3) that
     point into the level sheet (DBxxA.RAW, 576 x 256 at VRAM 0,256). The two sheets are laid out differently, so
     every donor picture is looked up in the hub sheet by its texel indices (same spot first, else anywhere in a
     page) with the same 16 colours; 6 garage palettes the hub lacks go into all-zero palette slots of the hub
     sheet (x 512..575, y 292..469: nothing the hub draws uses them). New entries are appended to the hub's table.
   - LEVEL01.COL: same grid origin x, z origin 5 cells apart, heights from a different base (+48 x 128 units):
     db 10's cells of the four new rooms are added (room byte renumbered; a column's cells sorted lowest floor
     first, bit 0 of byte 6 = last). Header: 44 bytes {min xyz, max xyz, n floor/ceil slopes, slope offset},
     512 column heads {0, s16 z entries, s16 cells}, per column {u8 z, u8 first cell} + 8-byte cells, slopes.
   - DB01LP.BIN (96-byte spawn records): the two door knobs are dropped, db 10's type 1 (static model) objects
     inside the two new rooms are added (17: 14 in the garage - shelves, paint cans, boxes, bags, rake - and 3 in
     the family room). Record indices are not referenced by type 1 objects, so removing and appending is safe.
     One more record: Touchdown Tommy's bottle (object 259) on the family room rug, a hub entrance to db 21 (+66);
     hooks.c bonus_frame keeps it locked until that stage is finished.
   - DB01MOD.BIN: an object's model is looked up in a global id -> model bank id table the game builds in RAM
     (56-byte records, +0 = bank id); banks are binary-searched by id, so entries stay sorted. Most of the models already are in the hub's bank with the same pictures
     (checked: same faces, same decoded texels); bank 464 (a family room piece, id 415) differs and 482 / 483
     (garage pieces, ids 176 / 177) are missing: db 10's records, textures moved as above.
     Bank 521 (object 259's bottle, white in the hub's bank) is replaced by DB21MOD's 1245, the chocolate bottle
     Touchdown Tommy switches its football to (untextured: its colours are in the model's own colour table).
   - DB01A.RAW: the hub sheet plus the new palettes.
   Front door closet (2026-12-06, user): the teal door in the front room's east wall (room 16, next to the family
   portrait) is closed in every level and has nothing behind it, except in Touchdown Tommy (db 21): there a small
   closet is behind it, built the same way (its room 28 = 1024-deep doorway, room 30 =
   closet; same coordinates, same room 16 box). With the option on the hub takes those two as rooms 48 / 49 (their
   records with the hub's room 16 value at +88, portals renumbered, plus db 21's room 16 -> 28 portal in room 16's
   list), their textures moved from DB21A.RAW like db 10's; the hub's door faces in room 16 are emptied
   (door_faces_hide); their collision cells are added (floors 36 x 128 units apart); the hub's knob there is dropped
   and db 21's door object (122) is added 60 degrees open, swung out into the front room, hinged on the far jamb so
   its knob is on the same side as the hub's (db 21's door is hinged the other way: its model, the hub's bank 498,
   is mirrored front to back, model_mirror_z). LEVEL21.BIN does not parse
   with lvl_parse (lvl_parse_scan). If any of it is not as expected the closet is left out and the rest is built
   as before. RUGRATS_CLOSETDOOR=0 leaves the door object out (debug).
   Memory: the hub is the fullest level (17 KB of its 1.09 MB heap free, 1160 bytes of its 64388-byte object
   pool). The pool size is a per-db table in RAM (0x800B7F20 + db * 4, read by 80046340): raised by 12 KB for the
   hub. The heap (blocks with a word header: size in words, negative = used, 0 = end; start gp+0xba8, end gp+0xba4)
   gets a 512 KB extension in the port's RAM beyond the PS1's 2 MB: the end marker becomes a used block that bridges
   to HUB_EXT, followed by one free block and a new end marker (hub_heap_ext). Save states keep that region
   (hubrooms_state). Everything is applied when the game reads one of the hub's files through its file table
   (readers 80019794 / 80019a04 / 80019da4 / 8001a058, a0 = file id) and when it sets up a level's object pool
   (80046340, a0 = db); option off = the table's own entries and pool size again.
   RUGRATS_HUBWORLD=0/1 overrides the option; RUGRATS_HUBDUMP=<dir> writes the merged files (private checks only,
   never share them). LBAs and file ids are the USA disc's (the installer checks its SHA1). */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include "hw.h"
#include "cpu.h"
#include "savestate.h"

extern const unsigned char game_exe[];

#define HUB_LBA   442000u          /* first virtual sector (icecream.c uses 440000..441023) */
#define HUB_NSECT 2048u
#define SEAS_LBA  (HUB_LBA + 1536u) /* Seasonal Decorations' two files (seas_build) */
#define FILE_TAB  0x800B2C40u
#define POOL_TAB  0x800B7F20u      /* per-db object memory size, u32 */
#define POOL_MORE 12288u
#define HUB_EXT   0x80700000u      /* heap extension (packet ring 0x80200000.., leaf / arch at 0x807FF000..) */
#define HUB_EXT_SIZE 0x80000u
#define GP        0x800C3E80u
#define W         576               /* level sheet width in halfwords */
/* Bonus stage entrances (hooks.c bonus_frame / bonus_ent[] find them by object id and lock them until the stage is
   finished). Each adds one spawn record (laid out like the Egg Hunt basket's: +36 0x1000, +46 2, +66 db) and puts a
   donor model into the hub's bank under the bank id the object maps to (global object table: +0 = bank id).
   - Touchdown Tommy (db 21): object 259 -> bank 521, a white milk bottle (the hub's bank has it, nothing in the hub
     spawns 259). The stage swaps its football's model to bank 1245 at runtime (80044b74(1245) -> obj+0x88): the same
     bottle with a chocolate colour table, untextured. DB21MOD's 1245 goes in as 521. Family room rug (model y 1..576,
     floor 1024).
   - Gold Rush (db 17): object 798 -> bank 1109, the silver coin pile its ending cutscene moves in front of the babies
     (spawned out of sight at 3368,0,27126). Only DB17MOD has it; textured (one 4-bit palette on DB17A.RAW), so its
     texels / palette are moved into the hub sheet like db 10's. Its 32 x 32 coin picture (DB17A.RAW halfwords
     x 0..7, rows 192..223) is not in the hub sheet, so it is first copied to x 136, row 160: the only 8 x 32 block of
     the hub sheet that no texture entry or model face of the hub uses and that is all zero (checked offline), then
     found there. Backyard (room 38), in front of the user's save spot 7249,1163,40704 (Tommy facing -z); model y
     -39..39.
   - No More Cookies (db 20, 2026-12-06; was the green cookie box, object 442): object 67 -> bank 386, the blue and
     white bowl of cookies on the kitchen table in Cookie Race / No More Cookies (the hub's object table also maps
     67 -> 386; the hub never spawns 67). Taken from DB13MOD (file id 255) + DB13A.RAW (512). Its two 64 x 64 pictures
     (stripes, palette 68da; cookie tops, 699a) sit one above the other at DB13A halfwords x 296..311, rows 128..255
     and are not in the hub sheet; no 16 x 128 all-zero block exists below x 512, so they go to x 512, row 60 (page 8,
     the palette column: rows 52..213 there are all zero and the free palette slots stop at row 51). 2 new palettes.
     Round, so not turned. Garage (room 46, floor 1024; model y -259..315 -> y 709), about 1000 ahead of the user's
     save spot 48754,779,12497 (spawn record +24..+39 = rotation quaternion x, y, z, w in 4.12, read by 8001f684). */
static const struct {
    uint16_t obj, bank, donor_bank, donor_mod, donor_raw;   /* donor_mod 0 = already in the hub's bank; donor_raw 0 = untextured */
    uint8_t db; int32_t x, y, z;
    uint16_t sx, sy, sw, sh, dx, dy;                       /* texels to copy first (sw 0 = none), halfwords / rows */
    int16_t qy, qw;                                         /* rotation about y (quaternion, 4.12) */
} bonus[] = {
    { 259,  521, 1245, 263, 0,   21, 35600, 448, -6469,  0, 0, 0, 0, 0, 0,          0, 4096 },
    { 798, 1109, 1109, 259, 516, 17, 7216, 1369, 39404,  0, 192, 8, 32, 136, 160,  0, 4096 },
    {  67,  386,  386, 255, 512, 20, 49738, 709, 12310,  296, 128, 16, 128, 512, 60,   0, 4096 },
};
#define NBONUS (sizeof bonus / sizeof bonus[0])
/* Golf bag and bedside table (2026-12-07, user; with the closet only): the golf bag in the front room's corner by the
   closet (object 399, model 514; its spawn record makes it the Ice Cream Mountain entrance: +46 6, +66 db 25, so its
   label and Triangle go with it) is moved to the middle of the closet's back wall (facing the door) and turned 90 degrees (the model is 1341 wide
   across x with its strap, the closet 1024). Its corner gets the small bedside table from the parents' room upstairs
   (object 185, bank 407) without its lamp (model_drop_lamp), as its own model: object 66 (the hub never spawns it,
   its table record is laid out as 185's) maps to bank 385, which the hub's bank does not have. Model y 453 = bottom,
   floor 1024; drawers on local -z, turned 180 degrees like upstairs so they face the closet door (+z). */
/* Toy chest in Tommy's room (2026-12-07, user): its spawn record (object 383 at 39601,-5781,11113) becomes a hub
   entrance to the Training Level (db 16): +46 6 and +66 db as the house's own level entrances (the golf bag's record
   is laid out so), which gives it the label, the sparkles and Triangle (hooks.c names its difficulty line). */
#define CHEST_OBJ  383
#define CHEST_X    39601
#define CHEST_Z    11113
#define CHEST_DB   16
static uint32_t golfmoved, chest;   /* build(): golf bag records moved into the closet / toy chest records made an
                                       entrance (1 each expected) */
/* Where Tommy is put back in the house after a level: the game's table 0x800B8718, 16 bytes per db {x, y, z, 0}.
   db 16 has the house's default start (5775,779,19403: the game never sends it there), golf holes 23..31 the spot in
   front of the golf bag's old corner (26808,779,-8518). With the toy chest / the bag moved they get spots in front
   of them (Tommy's room floor y -5365 as db 12's; the front room by the closet door). Option off: the exe's own. */
/* Angelica's cookie box (2026-12-17, user; hooks.c pa_angel sits her under the backyard tree eating from it): the green
   COOKIES box she holds in Cookie Race, object 442 (bank 760, already in the hub's bank: the hub spawns 442 upstairs as
   the Cookie Race entrance). One more spawn record, no entrance fields (+46 / +66 0). Model 398 wide, 559 tall (y -339
   top .. 220), 207 deep (z -76 front .. 131). Standing, it came up to her shoulders, so it lies on its back between
   her legs (label up, its open top end toward her, 2026-12-17 user: first had it facing away): turned -90 degrees
   about its x, then about y so the open end faces her (she faces 40 degrees from +x toward +z). Lying, it spans
   y -76..131: origin 131 over the floor (1393). Its open end is 400 ahead of her hip (origin 739 ahead): her skirt
   reaches 385 forward at hip height and the box is taller than her hip, so any nearer and it cuts into her; her
   shoes end to either side of the open end (scratch clip.py checked every munch pose and the reach).
   hubrooms_tree_box_frame keeps its pick-up bit clear (442's object record has it: Angelica carries it in Cookie
   Race). RUGRATS_TREEBOX=x,y,z,qx,qy,qz,qw (4.12) moves / turns it (tests; applies when the house loads). */
#define TREE_BOX_OBJ 442
static int32_t tree_box[7] = { 29054, 1262, 43722, -2625, 1224, 1224, 2625 };
static void tree_box_cfg(void) {
    static int done;
    if (done) return;
    done = 1;
    const char *e = getenv("RUGRATS_TREEBOX");
    if (e) sscanf(e, "%d,%d,%d,%d,%d,%d,%d", &tree_box[0], &tree_box[1], &tree_box[2], &tree_box[3], &tree_box[4],
                  &tree_box[5], &tree_box[6]);
}
int hubrooms_on(void);
void hubrooms_tree_box_frame(void) {   /* hooks_didi_frame, house gameplay */
    if (!hubrooms_on()) return;
    tree_box_cfg();
    int g = 0;
    for (uint32_t n = mem_r32(0x800C4C24u); n && g < 512; n = mem_r32(n + 4), g++) {   /* every object */
        const uint32_t o = mem_r32(n + 8);
        if (!o || mem_r16(o + 150) != TREE_BOX_OBJ || (int32_t)mem_r32(o + 24) != tree_box[0] ||
            (int32_t)mem_r32(o + 32) != tree_box[2]) continue;
        if (mem_r32(o) & 0x10000u) mem_w32(o, mem_r32(o) & ~0x10000u);
        if (mem_r32(o + 84)) mem_w32(o + 84, 0);
        return;
    }
}
#define RET_TAB    0x800B8718u
static const int32_t ret_chest[3] = { 39700, -5365, 11900 }, ret_golf[3] = { 28200, 779, -6144 };
#define GOLF_OBJ   399
#define GOLF_X     27939
#define GOLF_Y     (-568)
#define GOLF_Z     (-9604)
#define GOLF_NX    30230
#define GOLF_NZ    (-6144)
#define TABLE_OBJ  66
#define TABLE_BANK 385
#define TABLE_SRC  407
#define TABLE_X    28140
#define TABLE_Y    571
#define TABLE_Z    (-9535)

enum { F_LEVEL, F_COL, F_LP, F_MOD, F_RAW, F_N };
static const uint16_t hub_id[F_N] = { 435, 467, 403, 243, 500 };   /* LEVEL01.BIN .COL DB01LP DB01MOD DB01A.RAW */
static const uint16_t don_id[F_N] = { 444, 476, 412, 252, 509 };   /* the same for db 10 */
#define TT_LEVEL 455u                      /* Touchdown Tommy (db 21): LEVEL21.BIN, .COL, DB21A.RAW (the closet) */
#define TT_COL   487u
#define TT_RAW   520u
static const char *const fname[F_N] = { "LEVEL01.BIN", "LEVEL01.COL", "DB01LP.BIN", "DB01MOD.BIN", "DB01A.RAW" };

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

typedef struct { uint32_t lba, n, nsect; uint8_t *d; uint8_t sub[4]; } VFile;
static VFile vf[F_N];
static int state;                  /* 0 not built, 1 ready, -1 failed */
static uint32_t bc_off[16]; static uint8_t bc_old[16]; static int bc_n;   /* the bathroom ceiling bytes the fix changed */
static int lg = -1;

/* the disc's own table entry (the program image, untouched by mods and by us) */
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

/* ---- level files -------------------------------------------------------------------------------------------- */
#define MAXR 64
typedef struct {
    const uint8_t *d; uint32_t n;
    uint32_t np, nr, nt;
    const uint8_t *portals, *rooms, *tex;
    const uint8_t *blob[MAXR]; uint32_t blen[MAXR], pfirst[MAXR];
} Lvl;
static int lvl_parse(Lvl *L, const uint8_t *d, uint32_t n) {
    memset(L, 0, sizeof *L);
    L->d = d; L->n = n;
    uint32_t o = 0;
#define NEED(c) do { if (!(c)) return 0; } while (0)
    NEED(o + 4 <= n); o += 4 + 56 * rd32(d + o);
    NEED(o + 4 <= n); L->np = rd32(d + o); o += 4; L->portals = d + o; o += 48 * L->np;
    NEED(o + 4 <= n); o += 4 + 24 * rd32(d + o);
    NEED(o + 4 <= n); L->nr = rd32(d + o); o += 4; NEED(L->nr >= 1 && L->nr <= MAXR);
    L->rooms = d + o; o += 112 * L->nr;
    NEED(o + L->nr <= n);
    uint32_t extra = 0;
    for (uint32_t i = 0; i < L->nr; i++) extra += d[o + i];
    o += L->nr + extra;
    o += 4 - (o % 4);
    NEED(o + 4 * L->nr <= n);
    uint32_t b = o + 4 * L->nr, pc = 0;
    for (uint32_t i = 0; i < L->nr; i++) {
        L->blen[i] = rd32(d + o + 4 * i);
        L->blob[i] = d + b; b += L->blen[i];
        NEED(b <= n);
        L->pfirst[i] = pc; pc += rd32(L->rooms + 112 * i + 48);
    }
    NEED(pc == L->np && b + 4 <= n);
    L->nt = rd32(d + b); L->tex = d + b + 4;
    NEED(b + 4 + 12 * L->nt == n);
    return 1;
#undef NEED
}
/* Touchdown Tommy's LEVEL21.BIN: rooms 21..26 have non-zero bytes in the per-room byte list and the room blob
   length table does not start where lvl_parse expects it. Same layout otherwise: the texture table ends the file
   ({u32 count, 12-byte entries}), so the length table is the 4-aligned spot shortly after the byte list whose
   lengths add up to exactly the start of the texture table. */
static int lvl_parse_scan(Lvl *L, const uint8_t *d, uint32_t n) {
    if (lvl_parse(L, d, n)) return 1;
    memset(L, 0, sizeof *L);
    L->d = d; L->n = n;
    uint32_t o = 0;
#define NEED(c) do { if (!(c)) return 0; } while (0)
    NEED(o + 4 <= n); o += 4 + 56 * rd32(d + o);
    NEED(o + 4 <= n); L->np = rd32(d + o); o += 4; L->portals = d + o; o += 48 * L->np;
    NEED(o + 4 <= n); o += 4 + 24 * rd32(d + o);
    NEED(o + 4 <= n); L->nr = rd32(d + o); o += 4; NEED(L->nr >= 1 && L->nr <= MAXR);
    L->rooms = d + o; o += 112 * L->nr;
    NEED(o + L->nr <= n);
    const uint32_t e0 = o + L->nr;
    for (uint32_t nt = 1; nt < 4096 && 4 + 12 * nt <= n; nt++) {
        const uint32_t ts = n - 4 - 12 * nt;
        if (rd32(d + ts) != nt) continue;
        for (uint32_t x = (e0 + 3) & ~3u; x < e0 + 256 && x + 4 * L->nr <= ts; x += 4) {
            uint32_t b = x + 4 * L->nr, pc = 0, i;
            for (i = 0; i < L->nr; i++) {
                L->blen[i] = rd32(d + x + 4 * i);
                if (L->blen[i] > ts - b) break;
                L->blob[i] = d + b; b += L->blen[i];
                L->pfirst[i] = pc; pc += rd32(L->rooms + 112 * i + 48);
            }
            if (i < L->nr || b != ts || pc != L->np) continue;
            L->nt = nt; L->tex = d + ts + 4;
            return 1;
        }
    }
    return 0;
#undef NEED
}

/* ---- textures ------------------------------------------------------------------------------------------------ */
static uint16_t *HA, *HA0;          /* hub sheet (gets the new palettes), and as on the disc */
static const uint16_t *HB;          /* donor sheet */
static uint8_t *NA, *NB;            /* 4-bit texel indices, 256 rows x 2304 */
#define NW (W * 4)
static int nfree, newpal, tex_moved, tex_same;
static uint16_t freeslot[64][2];
static uint16_t newrow[16][16], newclut[16];
static int nnew;
static struct { uint8_t key[13]; uint8_t out[12]; int ok; } tcache[512];
static int ntcache;

static int clut_find(const uint16_t row[16], uint16_t *clut) {
    for (int y = 0; y < 256; y++)
        for (int x = 0; x < W; x += 16)
            if (!memcmp(HA0 + y * W + x, row, 32)) { *clut = (uint16_t)(((y + 256) << 6) | (x >> 4)); return 1; }
    for (int i = 0; i < nnew; i++) if (!memcmp(newrow[i], row, 32)) { *clut = newclut[i]; return 1; }
    if (nnew >= 16 || newpal >= nfree) return 0;
    const int x = freeslot[newpal][0], y = freeslot[newpal][1];
    newpal++;
    memcpy(HA + y * W + x, row, 32);
    memcpy(newrow[nnew], row, 32);
    newclut[nnew] = *clut = (uint16_t)(((y + 256) << 6) | (x >> 4));
    nnew++;
    return 1;
}
/* db 10 texture info (12 bytes) -> the same picture in the hub sheet; 0 = not found */
static int tex_remap(const uint8_t e[12], int quad, uint8_t out[12]) {
    uint8_t key[13];
    memcpy(key, e, 12); key[12] = (uint8_t)quad;
    for (int i = 0; i < ntcache; i++) if (!memcmp(tcache[i].key, key, 13)) { memcpy(out, tcache[i].out, 12); return tcache[i].ok; }
    int ok = 0;
    const uint16_t clut = rd16(e + 2), tp = rd16(e + 6);
    const int n = quad ? 4 : 3;
    static const int uo[4] = { 0, 4, 8, 10 };
    int u0 = 255, u1 = 0, v0 = 255, v1 = 0;
    for (int k = 0; k < n; k++) {
        const int u = e[uo[k]], v = e[uo[k] + 1];
        if (u < u0) u0 = u;
        if (u > u1) u1 = u;
        if (v < v0) v0 = v;
        if (v > v1) v1 = v;
    }
    if (((tp >> 7) & 3) == 0 && (tp & 0x10) && (clut >> 6) >= 256 && (clut & 63) * 16 + 16 <= W) {
        const int bx = (tp & 15) * 256, w = u1 - u0 + 1, h = v1 - v0 + 1;
        int fx = -1, fy = -1;
        if (bx + u1 < NW) {
            int same = 1;
            for (int v = v0; v <= v1 && same; v++) same = !memcmp(NA + v * NW + bx + u0, NB + v * NW + bx + u0, (size_t)w);
            if (same) { fx = bx + u0; fy = v0; }
            for (int Y = 0; fx < 0 && Y + h <= 256; Y++)
                for (int X = 0; X + w <= NW; X++) {
                    if ((X % 256) + w > 256 || NA[Y * NW + X] != NB[v0 * NW + bx + u0]) continue;
                    int k = 0;
                    while (k < h && !memcmp(NA + (Y + k) * NW + X, NB + (v0 + k) * NW + bx + u0, (size_t)w)) k++;
                    if (k == h) { fx = X; fy = Y; break; }
                }
        }
        uint16_t row[16], nc;
        memcpy(row, HB + ((clut >> 6) - 256) * W + (clut & 63) * 16, 32);
        if (fx >= 0 && clut_find(row, &nc)) {
            memcpy(out, e, 12);
            const int du = fx % 256 - u0, dv = fy - v0;
            for (int k = 0; k < n; k++) { out[uo[k]] = (uint8_t)(e[uo[k]] + du); out[uo[k] + 1] = (uint8_t)(e[uo[k] + 1] + dv); }
            wr16(out + 2, nc);
            wr16(out + 6, (uint16_t)((tp & ~0x1F) | 0x10 | (fx / 256)));
            if (fx == bx + u0 && fy == v0) tex_same++; else tex_moved++;
            ok = 1;
        }
    }
    if (ntcache < 512) { memcpy(tcache[ntcache].key, key, 13); memcpy(tcache[ntcache].out, out, 12); tcache[ntcache++].ok = ok; }
    if (!ok && lg) rt_logf("hubworld: no place for texture %02x%02x clut %04x tpage %04x\n", e[0], e[1], clut, tp);
    return ok;
}

/* hub texture table + appended entries */
static Buf tex;
static uint32_t ntex;
static uint32_t tex_add(const uint8_t e[12]) {
    for (uint32_t i = 0; i < ntex; i++) if (!memcmp(tex.d + 12 * i, e, 12)) return i;
    put(&tex, e, 12);
    return ntex++;
}
/* a db 10 room blob with its texture indices pointing into the hub's table */
static int conv_blob(const Lvl *D, uint32_t r, Buf *out) {
    const uint8_t *b = D->blob[r];
    const uint32_t len = D->blen[r];
    size_t at = out->n;
    put(out, b, len);
    uint8_t *o = out->d + at;
    if (len < 4) return 0;
    const uint32_t ns = rd32(b);
    uint32_t p = 4 + 4 * ns;
    for (uint32_t k = 0; k < ns; k++) {
        if (4 + 4 * k + 4 > len) return 0;
        const uint32_t ss = rd32(b + 4 + 4 * k);
        if (p + 28 > len) return 0;
        uint32_t q = p + rd32(b + p + 24);
        for (;;) {
            if (q + 4 > len) return 0;
            const uint16_t t = rd16(b + q), c = rd16(b + q + 2);
            if (t == 0xFF) break;
            if ((t != 96 && t != 97) || q + 4 + 8u * c > len) return 0;
            for (uint32_t j = 0; j < c; j++) {
                const uint32_t ti = rd32(b + q + 8 + 8 * j);
                uint8_t ne[12];
                if (ti >= D->nt || !tex_remap(D->tex + 12 * ti, t == 97, ne)) return 0;
                wr32(o + q + 8 + 8 * j, tex_add(ne));
            }
            q += 4 + 8u * c;
        }
        p += ss;
    }
    return 1;
}

/* Bathroom ceiling (2026-12-01, user report): the bathroom (hub room 21) has a flat ceiling at room-local y -2560
   textured with the green bathroom tile (palette 0x765c). Its two quads just inside the door (x -1024..1024,
   z -4096..-3072) point at the hall ceiling's entries instead (357 / 652, beige palette 0x771c): a mistake in the
   game's data (Chuckie's Glasses, Let There Be Light and Egg Hunt have the same two faces). Such faces get the green
   entry of a neighbouring ceiling quad and their corners in that quad's order (theirs are turned by 90 degrees; the
   facing stays the same). Mesh section: 28-byte header (+20 vertex count, +24 face list offset), 12-byte vertices
   {s16 x, y, z, ...}, face groups {u16 type (97 quad, 96 tri), u16 count} + count x {4 vertex index bytes, u32
   texture index}. Returns the number of faces changed. Also used by crbath.c on the hub's bathroom it copies. */
int bath_ceiling_on(void);   /* cdrom.c */
int bath_ceiling_fix(uint8_t *o, uint32_t len, const uint8_t *tx, uint32_t nt) {
    if (len < 4) return 0;
    const uint32_t ns = rd32(o);
    uint32_t p = 4 + 4 * ns, good = 0xffffffffu;
    int fixed = 0;
    for (int pass = 0; pass < 2; pass++) {          /* 0: find a green ceiling quad in the usual order, 1: fix */
        p = 4 + 4 * ns;
        for (uint32_t k = 0; k < ns && 4 + 4 * k + 4 <= len; k++) {
            const uint32_t ss = rd32(o + 4 + 4 * k);
            if (p + 28 > len) return fixed;
            const uint32_t nv = rd32(o + p + 20);
            uint32_t q = p + rd32(o + p + 24);
            if (p + 28 + 12 * nv > len) return fixed;
            for (;;) {
                if (q + 4 > len) return fixed;
                const uint16_t t = rd16(o + q), c = rd16(o + q + 2);
                if (t == 0xFF) break;
                if ((t != 96 && t != 97) || q + 4 + 8u * c > len) return fixed;
                for (uint32_t j = 0; t == 97 && j < c; j++) {
                    uint8_t *f = o + q + 4 + 8 * j;
                    const uint32_t ti = rd32(f + 4);
                    int x[4], y[4], z[4], ok = ti < nt;
                    for (int v = 0; v < 4 && ok; v++) {
                        if (f[v] >= nv) { ok = 0; break; }
                        const uint8_t *vp = o + p + 28 + 12 * f[v];
                        x[v] = (int16_t)rd16(vp); y[v] = (int16_t)rd16(vp + 2); z[v] = (int16_t)rd16(vp + 4);
                        ok = y[v] == -2560;
                    }
                    if (!ok) continue;
                    const uint16_t clut = rd16(tx + 12 * ti + 2);
                    const int x0 = x[0] < x[3] ? x[0] : x[3], x1 = x[0] < x[3] ? x[3] : x[0];
                    const int z0 = z[0] < z[3] ? z[0] : z[3], z1 = z[0] < z[3] ? z[3] : z[0];
                    if (pass == 0) {
                        if (clut == 0x765c && good == 0xffffffffu && x[0] == x0 && z[0] == z0 && x[1] == x1 && z[1] == z0 &&
                            x[2] == x0 && z[2] == z1 && x[3] == x1 && z[3] == z1) good = ti;
                        continue;
                    }
                    if (clut != 0x771c || good == 0xffffffffu || z0 != -4096 || z1 != -3072 || x1 - x0 != 1024 ||
                        x0 < -1024 || x1 > 1024) continue;
                    uint8_t idx[4] = { 0 };   /* corners in the green quads' order: (x0,z0) (x1,z0) (x0,z1) (x1,z1) */
                    int have = 0;
                    for (int v = 0; v < 4; v++) {
                        const int s = (x[v] == x1) + 2 * (z[v] == z1);
                        if ((x[v] == x0 || x[v] == x1) && (z[v] == z0 || z[v] == z1) && !(have & (1 << s))) { idx[s] = f[v]; have |= 1 << s; }
                    }
                    if (have != 15) continue;
                    memcpy(f, idx, 4);
                    wr32(f + 4, good);
                    fixed++;
                }
                q += 4 + 8u * c;
            }
            p += ss;
        }
    }
    return fixed;
}

/* Front door closet: the hub's front room (room 16) draws the closed teal door into its east wall (room-local
   x 7680, z -1536..512, y -1536..2560: two triangles and a quad). Touchdown Tommy's room 16 has a doorway there
   instead. Those faces are made empty (all corners the first one: nothing to draw), the rest of the room is left as
   it is. Returns the number of faces emptied. */
static int door_faces_hide(uint8_t *o, uint32_t len) {
    if (len < 4) return 0;
    const uint32_t ns = rd32(o);
    uint32_t p = 4 + 4 * ns;
    int hid = 0;
    for (uint32_t k = 0; k < ns && 4 + 4 * k + 4 <= len; k++) {
        const uint32_t ss = rd32(o + 4 + 4 * k);
        if (p + 28 > len) return hid;
        const uint32_t nv = rd32(o + p + 20);
        uint32_t q = p + rd32(o + p + 24);
        if (p + 28 + 12 * nv > len) return hid;
        for (;;) {
            if (q + 4 > len) return hid;
            const uint16_t t = rd16(o + q), c = rd16(o + q + 2);
            if (t == 0xFF) break;
            if ((t != 96 && t != 97) || q + 4 + 8u * c > len) return hid;
            for (uint32_t j = 0; j < c; j++) {
                uint8_t *f = o + q + 4 + 8 * j;
                const int nc = t == 97 ? 4 : 3;
                int in = 1;
                for (int v = 0; v < nc && in; v++) {
                    if (f[v] >= nv) { in = 0; break; }
                    const uint8_t *vp = o + p + 28 + 12 * f[v];
                    const int x = (int16_t)rd16(vp), y = (int16_t)rd16(vp + 2), z = (int16_t)rd16(vp + 4);
                    in = x == 7680 && y >= -1536 && y <= 2560 && z >= -1536 && z <= 512;
                }
                if (!in) continue;
                for (int v = 1; v < nc; v++) f[v] = f[0];
                hid++;
            }
            q += 4 + 8u * c;
        }
        p += ss;
    }
    return hid;
}

/* ---- models: face groups {u16 type, u16 count}; textured faces (0x24 / 0x2c / 0x34 / 0x3c, 24 bytes) hold their
   texture info at +0xc in the same 12-byte layout as the level's entries; flat ones (12 bytes) have none ---- */
static int conv_model(uint8_t *m, uint32_t len) {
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
            uint8_t ne[12];
            if (!tex_remap(m + a + 0xc, t == 0x3c || t == 0x2c, ne)) return 0;
            memcpy(m + a + 0xc, ne, 12);
        }
    }
    return 1;
}
/* Mirror a model front to back (local z -> -z): vertices (count = low half of +0x10, 8 bytes each at +0x14) and every
   face's corner order (corners 1 / 2 swapped, with their uvs and, on gouraud faces, colour indices; quads 0,1,2,3 are
   a strip, the same swap), so faces keep facing outward. Face entry: +4 corner indices, +8 colour (gouraud 0x30 /
   0x38: one colour table index per corner; flat and textured: one RGB), +0xc texture info (uv0, clut, uv1, tpage,
   uv2, uv3) on textured faces. Used for the closet door (a right-hand door where the hub has a left-hand
   one). Returns 0 if the model is not as expected (left as it is then). */
static int model_mirror_z(uint8_t *m, uint32_t len) {
    if (len < 0x20) return 0;
    const uint32_t nv = rd32(m + 0x10) & 0xffff, vo = rd32(m + 0x14);
    uint32_t a = rd32(m + 0x1c), end = a;
    if (vo + 8 * nv > len) return 0;
    for (int g = 0; g < 64; g++) {                     /* check first, then change */
        if (end + 4 > len) return 0;
        const uint32_t hd = rd32(m + end), t = hd & 0xffff, c = hd >> 16;
        end += 4;
        if (t == 0xff || !c) break;
        const uint32_t st = (t == 0x24 || t == 0x2c) ? 0x18 : (t == 0x30 || t == 0x20 || t == 0x28 || t == 0x38) ? 0xc : 0;
        if (!st || end + c * st > len) return 0;   /* 0x34 / 0x3c (textured gouraud): colour layout unknown, refuse */
        end += c * st;
    }
    for (uint32_t i = 0; i < nv; i++) wr16(m + vo + 8 * i + 4, (uint16_t)-(int16_t)rd16(m + vo + 8 * i + 4));
    while (a < end) {
        const uint32_t hd = rd32(m + a), t = hd & 0xffff, c = hd >> 16;
        a += 4;
        if (t == 0xff || !c) break;
        const uint32_t st = (t == 0x24 || t == 0x2c) ? 0x18 : 0xc;
        for (uint32_t k = 0; k < c; k++, a += st) {
            uint8_t *f = m + a, x;
            x = f[5]; f[5] = f[6]; f[6] = x;           /* corners */
            if (t == 0x30 || t == 0x38) { x = f[9]; f[9] = f[10]; f[10] = x; }   /* per-corner colour indices (the
                                                          others hold one RGB colour there) */
            if (st == 0x18) {                          /* uv1 <-> uv2 */
                uint8_t u[2]; memcpy(u, f + 0xc + 4, 2); memcpy(f + 0xc + 4, f + 0xc + 8, 2); memcpy(f + 0xc + 8, u, 2);
            }
        }
    }
    return 1;
}
/* The bedside table without its lamp (2026-12-07, user): bank 407 (object 185, upstairs by the parents' bed) is one
   model, table + lamp. Vertices 0..23 are the table (y -637 = top, 453 = bottom); 24..43 the lamp, whose base ring
   24 / 27 / 29 / 31 / 33 lies on the top (y -637) and is part of the top's triangulation. Every face with a corner
   above the top (y < -637) goes; the pentagon left in the top is filled with three flat triangles in the top's
   colour (copied from a kept top face, corner order as the top's: clockwise seen from above). Faces are the last
   thing in the record, so it only shrinks; *len is set to the new length. Returns 0 (record untouched) if the model
   is not the one expected. */
static int model_drop_lamp(uint8_t *m, uint32_t *len) {
    static const uint8_t ring[5] = { 24, 27, 29, 31, 33 }, fill[3][3] = { { 24, 29, 27 }, { 24, 31, 29 }, { 24, 33, 31 } };
    const uint32_t n = *len;
    if (n < 0x20) return 0;
    const uint32_t nv = rd32(m + 0x10) & 0xffff, vo = rd32(m + 0x14), a0 = rd32(m + 0x1c);
    if (nv != 44 || vo + 8 * nv > n || a0 >= n) return 0;
    for (int k = 0; k < 5; k++) if ((int16_t)rd16(m + vo + 8 * ring[k] + 2) != -637) return 0;
    uint8_t *out = malloc(n);
    if (!out) return 0;
    uint32_t a = a0, o = a0, dropped = 0;
    int filled = 0, ok = 0;
    memcpy(out, m, a0);
    for (int g = 0; g < 64 && a + 4 <= n; g++) {
        const uint32_t hd = rd32(m + a), t = hd & 0xffff, c = hd >> 16;
        if (t == 0xff || !c) { memcpy(out + o, m + a, 4); o += 4; ok = 1; break; }
        a += 4;
        const uint32_t st = (t == 0x34 || t == 0x24 || t == 0x3c || t == 0x2c) ? 0x18 :
                            (t == 0x30 || t == 0x20 || t == 0x28 || t == 0x38) ? 0xc : 0;
        if (!st || a + c * st > n) break;
        const uint32_t ho = o;
        uint32_t kept = 0;
        o += 4;
        const uint8_t *top = NULL;
        for (uint32_t k = 0; k < c; k++, a += st) {
            const uint8_t *f = m + a;
            int up = 0, ontop = 1;
            for (int v = 4; v < 7; v++) {
                if (f[v] >= nv) { up = 1; break; }
                const int y = (int16_t)rd16(m + vo + 8 * f[v] + 2);
                up |= y < -637; ontop &= y == -637;
            }
            if (up) { dropped++; continue; }
            if (t == 0x20 && ontop) top = f;
            memcpy(out + o, f, st); o += st; kept++;
        }
        if (t == 0x20 && top && !filled && o + 3 * 0xc <= n) {   /* this group lost far more than three */
            for (int k = 0; k < 3; k++) {
                memcpy(out + o, top, 0xc);
                memcpy(out + o + 4, fill[k], 3);
                o += 0xc; kept++;
            }
            filled = 1;
        }
        if (kept) wr32(out + ho, t | kept << 16);
        else o = ho;                                   /* an empty group would end the list */
        if (o > n) break;
    }
    if (!ok || !filled || dropped < 3 || o > n) { free(out); return 0; }
    memcpy(m, out, o);
    *len = o;
    free(out);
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

/* first room whose box (record +16 min xyz, +32 max xyz) holds p; -1 = none (the game then files the object under
   room 0) */
static int room_at(const uint8_t *const *rec, int n, const int32_t p[3]) {
    for (int i = 0; i < n; i++) {
        int in = 1;
        for (int k = 0; k < 3 && in; k++) in = (int32_t)rd32(rec[i] + 16 + 4 * k) <= p[k] && p[k] <= (int32_t)rd32(rec[i] + 32 + 4 * k);
        if (in) return i;
    }
    return -1;
}

static int build(void) {
    uint8_t *h[F_N] = { 0 }, *d[F_N] = { 0 };
    uint32_t hn[F_N], dn[F_N];
    Buf lv = { 0 }, cl = { 0 }, lp = { 0 }, md = { 0 };
    uint8_t *raw = NULL;
    int ok = 0;
    Lvl H, D, T;
    uint8_t *tl = NULL, *tc = NULL, *tr = NULL, *NT = NULL;   /* Touchdown Tommy's level / collision / sheet */
    uint32_t tln = 0, tcn = 0, trn = 0;
    int closet = 0, tdy = 0, tmap[MAXR];
    golfmoved = 0;
    memset(tcache, 0, sizeof tcache); ntcache = 0; nnew = 0; newpal = 0; nfree = 0; tex_moved = tex_same = 0;
    tex.n = 0; ntex = 0;
    for (int i = 0; i < F_N; i++) {
        h[i] = disc_file(hub_id[i], &hn[i], vf[i].sub);
        d[i] = disc_file(don_id[i], &dn[i], NULL);
        if (!h[i] || !d[i]) { rt_logf("hubworld: can't read %s or its db 10 version\n", fname[i]); goto out; }
    }
#define NEED(c) do { if (!(c)) { rt_logf("hubworld: unexpected data (%s:%d)\n", __FILE__, __LINE__); goto out; } } while (0)
    NEED(hn[F_RAW] == W * 256 * 2 && dn[F_RAW] == W * 256 * 2);
    NEED(lvl_parse(&H, h[F_LEVEL], hn[F_LEVEL]) && lvl_parse(&D, d[F_LEVEL], dn[F_LEVEL]));
    NEED(H.nr == 44 && D.nr > 44);

    /* sheets */
    raw = malloc(hn[F_RAW]); HA0 = malloc(hn[F_RAW]); NA = malloc(256 * NW); NB = malloc(256 * NW);
    NEED(raw && HA0 && NA && NB);
    memcpy(raw, h[F_RAW], hn[F_RAW]); memcpy(HA0, h[F_RAW], hn[F_RAW]);
    HA = (uint16_t *)raw; HB = (const uint16_t *)d[F_RAW];
    for (int y = 0; y < 256; y++)
        for (int x = 0; x < NW; x++) {
            NA[y * NW + x] = (uint8_t)((HA0[y * W + x / 4] >> (4 * (x % 4))) & 15);
            NB[y * NW + x] = (uint8_t)((HB[y * W + x / 4] >> (4 * (x % 4))) & 15);
        }
    for (int y = 292 - 256; y < 470 - 256; y++)
        for (int x = 512; x < W; x += 16) {
            int z = 1;
            for (int k = 0; k < 16; k++) z &= HA0[y * W + x + k] == 0;
            if (z && nfree < 64) { freeslot[nfree][0] = (uint16_t)x; freeslot[nfree][1] = (uint16_t)y; nfree++; }
        }

    /* ---- the front door closet from Touchdown Tommy (db 21): its rooms 28 (doorway) and 30 (closet) become hub
       rooms 48 and 49, reached from room 16 like there. Anything unexpected: no closet, the rest as before. ---- */
    for (int i = 0; i < MAXR; i++) tmap[i] = -1;
    tmap[16] = 16; tmap[28] = 48; tmap[30] = 49;
    tl = disc_file(TT_LEVEL, &tln, NULL); tc = disc_file(TT_COL, &tcn, NULL); tr = disc_file(TT_RAW, &trn, NULL);
    closet = tl && tc && tr && trn == W * 256 * 2 && lvl_parse_scan(&T, tl, tln) && T.nr > 30 &&
             !memcmp(T.rooms + 112 * 16 + 16, H.rooms + 112 * 16 + 16, 32) && tcn > 44 + 4096 && hn[F_COL] > 44 &&
             rd32(tc) == rd32(h[F_COL]) && rd32(tc + 8) == rd32(h[F_COL] + 8) &&
             ((int32_t)rd32(h[F_COL] + 20) - (int32_t)rd32(tc + 20)) % 128 == 0;
    if (closet) {
        tdy = ((int32_t)rd32(h[F_COL] + 20) - (int32_t)rd32(tc + 20)) / 128;
        closet = tdy >= 0 && tdy < 128;
        int to28 = 0;
        for (uint32_t j = 0; closet && j < rd32(T.rooms + 112 * 16 + 48); j++) to28 += rd16(T.portals + 48 * (T.pfirst[16] + j) + 14) == 28;
        closet = closet && to28 == 1;
        static const int tr2[2] = { 28, 30 };
        for (int k = 0; closet && k < 2; k++)
            for (uint32_t j = 0; closet && j < rd32(T.rooms + 112 * tr2[k] + 48); j++) {
                const int16_t t = (int16_t)rd16(T.portals + 48 * (T.pfirst[tr2[k]] + j) + 14);
                closet = t >= 0 && t < MAXR && tmap[t] >= 0;
            }
    }
    if (closet) closet = (NT = malloc(256 * NW)) != NULL;
    if (closet)
        for (int y = 0; y < 256; y++)
            for (int x = 0; x < NW; x++) NT[y * NW + x] = (uint8_t)((((const uint16_t *)tr)[y * W + x / 4] >> (4 * (x % 4))) & 15);
    if (!closet) rt_logf("hubworld: front door closet not added (Touchdown Tommy's data not as expected)\n");
    const int NR = closet ? 50 : 48;

    /* ---- level ---- */
    int map[MAXR];                                   /* db 10 room -> hub room */
    for (int i = 0; i < MAXR; i++) map[i] = -1;
    static const int newr[4] = { 15, 44, 18, 33 };   /* -> hub 44 family room, 45 doorway, 46 garage, 47 doorway */
    map[15] = 44; map[44] = 45; map[18] = 46; map[33] = 47; map[22] = 22; map[32] = 28;
    for (uint32_t i = 0; i < D.nr; i++)
        for (uint32_t j = 0; j < H.nr && map[i] < 0; j++)
            if (!memcmp(D.rooms + 112 * i + 16, H.rooms + 112 * j + 16, 32)) map[i] = (int)j;
    /* the two shared rooms we take from db 10 must be the hub's kitchen / hall */
    NEED(!memcmp(D.rooms + 112 * 22 + 16, H.rooms + 112 * 22 + 16, 32) && !memcmp(D.rooms + 112 * 32 + 16, H.rooms + 112 * 28 + 16, 32));
    put(&tex, H.tex, 12 * H.nt); ntex = H.nt;
    uint32_t src[50]; const Lvl *from[50];           /* each hub room's record / portals / blob comes from */
    for (uint32_t i = 0; i < 44; i++) { src[i] = i; from[i] = &H; }
    src[22] = 22; from[22] = &D; src[28] = 32; from[28] = &D;
    for (int k = 0; k < 4; k++) { src[44 + k] = (uint32_t)newr[k]; from[44 + k] = &D; }
    src[48] = 28; from[48] = &T; src[49] = 30; from[49] = &T;
    Buf ports = { 0 }, blobs = { 0 };
    uint32_t pcount[50], blen[50], np = 0;
    for (int i = 0; i < NR; i++) {
        const Lvl *L = from[i];
        const uint32_t r = src[i], n = rd32(L->rooms + 112 * r + 48);
        for (uint32_t j = 0; j < n; j++) {
            uint8_t p[48];
            memcpy(p, L->portals + 48 * (L->pfirst[r] + j), 48);
            if (L == &D) {
                const int16_t t = (int16_t)rd16(p + 14);
                if (t < 0 || t >= MAXR || map[t] < 0) { free(ports.d); free(blobs.d); NEED(0); }
                wr16(p + 14, (uint16_t)map[t]);
            }
            if (L == &T) wr16(p + 14, (uint16_t)tmap[rd16(p + 14)]);   /* checked above */
            put(&ports, p, 48);
        }
        pcount[i] = n; np += n;
        if (i == 16 && closet)                      /* Touchdown Tommy's room 16 -> 28 (closet doorway) */
            for (uint32_t j = 0; j < rd32(T.rooms + 112 * 16 + 48); j++) {
                uint8_t p[48];
                memcpy(p, T.portals + 48 * (T.pfirst[16] + j), 48);
                if (rd16(p + 14) != 28) continue;
                wr16(p + 14, 48);
                put(&ports, p, 48);
                pcount[i]++; np++;
            }
        const size_t at = blobs.n;
        if (L == &T) {                              /* that level's sheet is the donor for these two rooms */
            const uint16_t *hb = HB; uint8_t *nb = NB;
            HB = (const uint16_t *)tr; NB = NT;
            ntcache = 0;                             /* the cache is keyed by donor entries: not shared */
            const int cv = conv_blob(&T, r, &blobs);
            ntcache = 0;
            HB = hb; NB = nb;
            if (!cv) { free(ports.d); free(blobs.d); rt_logf("hubworld: closet room %u textures\n", r); goto out; }
        }
        else if (L == &H) {
            put(&blobs, H.blob[r], H.blen[r]);
            if (i == 16 && closet) {
                const int nh = door_faces_hide(blobs.d + at, H.blen[r]);
                if (lg || nh != 3) rt_logf("hubworld: front door %d faces taken out (expected 3)\n", nh);
            }
            if (i == 21) {
                const int nb = bath_ceiling_fix(blobs.d + at, H.blen[r], H.tex, H.nt);
                if (lg || nb != 2) rt_logf("hubworld: bathroom ceiling %d faces retextured (expected 2)\n", nb);
                bc_n = 0;   /* kept so hub_sector can serve the disc's bytes while Minor Fixes is off */
                for (uint32_t k = 0; k < H.blen[r] && bc_n < 16; k++)
                    if (blobs.d[at + k] != H.blob[r][k]) { bc_off[bc_n] = (uint32_t)(at + k); bc_old[bc_n++] = H.blob[r][k]; }
            }
        }
        else if (!conv_blob(&D, r, &blobs)) { free(ports.d); free(blobs.d); rt_logf("hubworld: room %u textures\n", r); goto out; }
        blen[i] = (uint32_t)(blobs.n - at);
    }
    put32(&lv, 0);
    put32(&lv, np); put(&lv, ports.d, ports.n);
    put32(&lv, 0);
    put32(&lv, (uint32_t)NR);
    for (int i = 0; i < NR; i++) {
        uint8_t r[112];
        memcpy(r, i < 44 ? H.rooms + 112 * i : from[i]->rooms + 112 * src[i], 112);   /* 22 / 28 keep the hub's record */
        wr32(r + 48, pcount[i]);
        if (i >= 48) memcpy(r + 88, H.rooms + 112 * 16 + 88, 4);   /* the closet goes with the front room */
        put(&lv, r, 112);
    }
    { uint8_t z[56] = { 0 }; put(&lv, z, (size_t)NR); put(&lv, z, 4 - (lv.n % 4)); }
    for (int i = 0; i < NR; i++) put32(&lv, blen[i]);
    for (int k = 0; k < bc_n; k++) bc_off[k] += (uint32_t)lv.n;
    put(&lv, blobs.d, blobs.n);
    put32(&lv, ntex); put(&lv, tex.d, tex.n);
    free(ports.d); free(blobs.d);

    /* ---- collision ---- */
    {
        const uint8_t *CH = h[F_COL], *CD = d[F_COL];
        NEED(hn[F_COL] > 44 + 4096 && dn[F_COL] > 44 + 4096 && rd32(CH) == rd32(CD));
        const int dz = ((int32_t)rd32(CD + 8) - (int32_t)rd32(CH + 8)) / 1024;
        const int dy = ((int32_t)rd32(CH + 20) - (int32_t)rd32(CD + 20)) / 128;
        NEED(dz >= 0 && dz < 64 && dy >= 0 && dy < 128);
        Buf heads = { 0 }, data = { 0 };
        uint32_t ph = 44 + 4096, pd = 44 + 4096, pt = 44 + 4096, added = 0, tadd = 0;
        for (int x = 0; x < 512; x++) {
            const int16_t ha = (int16_t)rd16(CH + 44 + 8 * x + 4), hb = (int16_t)rd16(CH + 44 + 8 * x + 6);
            const int16_t da = (int16_t)rd16(CD + 44 + 8 * x + 4), db = (int16_t)rd16(CD + 44 + 8 * x + 6);
            if (ha < 0 || hb < 0 || da < 0 || db < 0 || ph + 2 * ha + 8 * hb > hn[F_COL] || pd + 2 * da + 8 * db > dn[F_COL]) {
                free(heads.d); free(data.d); NEED(0);
            }
            const uint8_t *hi = CH + ph, *hc = hi + 2 * ha, *di = CD + pd, *dc = di + 2 * da;
            /* z -> cells: hub's, then the donor's new-room cells */
            static uint8_t cells[256][64][8];
            static int ncell[256];
            memset(ncell, 0, sizeof ncell);
            uint8_t touched[256] = { 0 }, present[256] = { 0 };
            for (int k = 0; k < ha; k++) {
                const int z = hi[2 * k], st = hi[2 * k + 1], en = k + 1 < ha ? hi[2 * k + 3] : hb;
                present[z] = 1;
                if (en - st > 64) { free(heads.d); free(data.d); NEED(0); }
                for (int j = st; j < en; j++) memcpy(cells[z][ncell[z]++], hc + 8 * j, 8);
            }
            for (int k = 0; k < da; k++) {
                const int z = di[2 * k] + dz, st = di[2 * k + 1], en = k + 1 < da ? di[2 * k + 3] : db;
                for (int j = st; j < en; j++) {
                    const uint8_t *c = dc + 8 * j;
                    if (c[7] != 15 && c[7] != 44 && c[7] != 18 && c[7] != 33) continue;
                    if (z > 255 || ncell[z] >= 64 || c[0] + dy > 254 || (c[2] != 255 && c[2] + dy > 254)) { free(heads.d); free(data.d); NEED(0); }
                    uint8_t *n = cells[z][ncell[z]++];
                    memcpy(n, c, 8);
                    n[0] = (uint8_t)(c[0] + dy);
                    if (n[2] != 255) n[2] = (uint8_t)(n[2] + dy);
                    n[7] = (uint8_t)map[c[7]];
                    present[z] = touched[z] = 1; added++;
                }
            }
            if (closet) {   /* Touchdown Tommy's closet cells (same grid, floors tdy x 128 lower there) */
                const int16_t ta = (int16_t)rd16(tc + 44 + 8 * x + 4), tb = (int16_t)rd16(tc + 44 + 8 * x + 6);
                if (ta < 0 || tb < 0 || pt + 2 * ta + 8 * tb > tcn) { free(heads.d); free(data.d); NEED(0); }
                const uint8_t *ti = tc + pt, *tcc = ti + 2 * ta;
                for (int k = 0; k < ta; k++) {
                    const int z = ti[2 * k], st = ti[2 * k + 1], en = k + 1 < ta ? ti[2 * k + 3] : tb;
                    for (int j = st; j < en && j < tb; j++) {
                        const uint8_t *c = tcc + 8 * j;
                        if (c[7] != 28 && c[7] != 30) continue;
                        if (ncell[z] >= 64 || c[0] + tdy > 254 || (c[2] != 255 && c[2] + tdy > 254)) { free(heads.d); free(data.d); NEED(0); }
                        uint8_t *n = cells[z][ncell[z]++];
                        memcpy(n, c, 8);
                        n[0] = (uint8_t)(c[0] + tdy);
                        if (n[2] != 255) n[2] = (uint8_t)(n[2] + tdy);
                        n[7] = (uint8_t)tmap[c[7]];
                        present[z] = touched[z] = 1; tadd++;
                    }
                }
                pt += 2 * ta + 8 * tb;
            }
            Buf idx = { 0 }, cb = { 0 };
            int nz = 0, kc = 0;
            for (int z = 0; z < 256; z++) {
                if (!present[z]) continue;
                if (touched[z]) {   /* stable sort by floor byte (lowest floor first), last flag on the top one */
                    for (int a = 1; a < ncell[z]; a++)
                        for (int b = a; b > 0 && cells[z][b - 1][0] > cells[z][b][0]; b--) {
                            uint8_t t[8]; memcpy(t, cells[z][b], 8); memcpy(cells[z][b], cells[z][b - 1], 8); memcpy(cells[z][b - 1], t, 8);
                        }
                    for (int a = 0; a < ncell[z]; a++) cells[z][a][6] = (uint8_t)((cells[z][a][6] & ~1) | (a == ncell[z] - 1));
                }
                const uint8_t e[2] = { (uint8_t)z, (uint8_t)kc };
                put(&idx, e, 2);
                for (int a = 0; a < ncell[z]; a++) put(&cb, cells[z][a], 8);
                kc += ncell[z]; nz++;
            }
            if (kc >= 256) { free(idx.d); free(cb.d); free(heads.d); free(data.d); NEED(0); }
            put32(&heads, 0);
            { const int16_t v[2] = { (int16_t)nz, (int16_t)kc }; put(&heads, v, 4); }
            put(&data, idx.d, idx.n); put(&data, cb.d, cb.n);
            free(idx.d); free(cb.d);
            ph += 2 * ha + 8 * hb; pd += 2 * da + 8 * db;
        }
        const uint32_t so = rd32(CH + 40);
        if (so < ph || so > hn[F_COL]) { free(heads.d); free(data.d); NEED(0); }
        uint8_t hd[44];
        memcpy(hd, CH, 44);
        wr32(hd + 40, (uint32_t)(44 + heads.n + data.n));
        put(&cl, hd, 44); put(&cl, heads.d, heads.n); put(&cl, data.d, data.n);
        put(&cl, CH + so, hn[F_COL] - so);
        free(heads.d); free(data.d);
        if (lg) rt_logf("hubworld: collision +%u cells, closet +%u\n", added, tadd);
    }

    /* ---- objects ---- */
    {
        const uint32_t nh = rd32(h[F_LP]), nd = rd32(d[F_LP]);
        NEED(4 + 96 * nh == hn[F_LP] && 4 + 96 * nd == dn[F_LP]);
        /* the third one is the front door closet's (the door is an object there, see below) */
        static const int32_t knob[3][3] = { { 33986, -874, -898 }, { 39802, -874, 16501 }, { 28545, -874, -5281 } };
        const int nknob = closet ? 3 : 2;
        /* Reptar bars parked in the closet: the house's spawn list has seven Reptar bar records (object 835) at
           x 29746..29800, y 0, z -6196..-6675, inside the closet doorway, a spot no room of the hub contains. The
           game files such objects under room 0 and moves the bar elsewhere (the one bar object seen in RAM sits at
           40574,602,2439 in room 0, drawn nowhere). With the closet the spot is in room 48, so that bar was drawn
           with room 48 wherever it was, through the walls (user, 2026-12-06). Each spawn record of the hub in no
           hub room that the closet rooms (48 / 49) would take gets x + 1500: into the wall between the closet and
           the family room, in no room again. */
        const uint8_t *rrec[50];
        for (int i = 0; i < NR; i++) rrec[i] = i < 44 ? H.rooms + 112 * i : from[i]->rooms + 112 * src[i];
        uint32_t moved = 0, hubonly = 0;
        chest = 0;
        put32(&lp, 0);
        uint32_t cnt = 0, gone = 0, added = 0;
        for (uint32_t i = 0; i < nh; i++) {
            const uint8_t *r = h[F_LP] + 4 + 96 * i;
            int32_t v[5];
            memcpy(v, r, 20);
            int drop = 0;
            for (int k = 0; k < nknob; k++) drop |= v[0] == 1 && v[1] == 527 && v[2] == knob[k][0] && v[3] == knob[k][1] && v[4] == knob[k][2];
            if (drop) { gone++; continue; }
            if (v[0] == 1 && v[1] == CHEST_OBJ && v[2] == CHEST_X && v[4] == CHEST_Z) {
                uint8_t c[96];                       /* the toy chest: Training Level entrance */
                memcpy(c, r, 96);
                wr16(c + 46, 6); wr16(c + 66, CHEST_DB);
                put(&lp, c, 96); cnt++; chest++;
                continue;
            }
            if (closet && v[0] == 1 && v[1] == GOLF_OBJ && v[2] == GOLF_X && v[3] == GOLF_Y && v[4] == GOLF_Z) {
                uint8_t c[96];                       /* the golf bag (Ice Cream Mountain entrance) into the closet */
                memcpy(c, r, 96);
                wr32(c + 8, (uint32_t)GOLF_NX); wr32(c + 16, (uint32_t)GOLF_NZ);
                wr32(c + 24, 0); wr32(c + 28, 2896); wr32(c + 32, 0); wr32(c + 36, 2896);   /* 90 degrees about y */
                put(&lp, c, 96); cnt++; golfmoved++;
                continue;
            }
            if (closet && room_at(rrec, 44, v + 2) < 0 && room_at(rrec, NR, v + 2) >= 48) {
                uint8_t c[96];
                memcpy(c, r, 96);
                const int32_t p[3] = { v[2] + 1500, v[3], v[4] };
                if (room_at(rrec, NR, p) < 0) { wr32(c + 8, (uint32_t)p[0]); moved++; }
                else hubonly++;
                put(&lp, c, 96); cnt++;
                continue;
            }
            put(&lp, r, 96); cnt++;
        }
        if (lg || hubonly) rt_logf("hubworld: %u spawn points out of the new rooms, %u could not be moved\n", moved, hubonly);
        if (chest != 1) rt_logf("hubworld: toy chest found %u times (expected 1)\n", chest);
        for (uint32_t i = 0; i < nd; i++) {
            const uint8_t *r = d[F_LP] + 4 + 96 * i;
            int32_t v[5];
            memcpy(v, r, 20);
            const int fam = v[2] >= 31744 && v[2] <= 41984 && v[3] >= -4096 && v[3] <= 1024 && v[4] >= -10240 && v[4] <= -1024;
            const int gar = v[2] >= 39936 && v[2] <= 52224 && v[3] >= -4096 && v[3] <= 1024 && v[4] >= 6144 && v[4] <= 20480;
            const int hall = v[2] >= 33792 && v[2] <= 39936 && v[4] >= -1024;   /* the hub's own kitchen / hall */
            if (v[0] != 1 || !(fam || gar) || hall) continue;
            put(&lp, r, 96); cnt++; added++;
        }
        for (size_t b = 0; b < NBONUS; b++) {   /* bonus stage entrances (see bonus[]) */
            uint8_t r[96];
            memset(r, 0, sizeof r);
            const int32_t v[5] = { 1, bonus[b].obj, bonus[b].x, bonus[b].y, bonus[b].z };
            memcpy(r, v, 20);
            wr32(r + 28, (uint32_t)(int32_t)bonus[b].qy);
            wr32(r + 36, (uint32_t)(int32_t)bonus[b].qw);
            wr16(r + 46, 2);
            wr16(r + 66, bonus[b].db);
            put(&lp, r, 96); cnt++; added++;
        }
        const char *cde = getenv("RUGRATS_CLOSETDOOR");   /* debug: 0 = leave the door object out */
        if (closet && !(cde && *cde == '0')) {   /* the closet door, Touchdown Tommy's object 122 (closed there: turned
                                                    90 degrees), 60 degrees open */
            uint8_t r[96];
            memset(r, 0, sizeof r);
            /* Model: hinge = origin, panel along local +x (2049 long), knob near the far end, front (teal, knob)
               facing local -z. db 21 hinges it at the z -5120 jamb (turned 90: panel toward -z). The hub's knob
               (28545,-874,-5281) is next to that jamb, so the hinge goes to the z -7168 jamb instead (closed would
               be -90: panel toward +z, knob by -5120 as in the hub) with the model mirrored front to back (its
               front would face the closet otherwise; see the models), and the door swings 60 degrees out into the
               front room (user: 80 looked like 90): -150 degrees, q = (0, sin -75, 0, cos -75) negated. */
            const int32_t v[5] = { 1, 122, 28662, -961, -7166 };
            memcpy(r, v, 20);
            wr32(r + 28, 3956);
            wr32(r + 36, (uint32_t)-1060);
            put(&lp, r, 96); cnt++; added++;
        }
        {   /* garage door opener (2026-12-07, user): Let There Be Light's object 169 (bank 479, in the hub's bank too):
               the motor box on the garage ceiling and the two tracks down the sides of the door; db 10, whose garage
               this is, never places it (garage.c adds it there and in Egg Hunt / No More Cookies, Minor Fixes) */
            uint8_t r[96];
            memset(r, 0, sizeof r);
            const int32_t v[5] = { 1, 169, 46617, -2108, 10115 };
            memcpy(r, v, 20);
            wr32(r + 36, 4096);
            put(&lp, r, 96); cnt++; added++;
        }
        {   /* the two kitchen chairs Egg Hunt (db 18) has and the hub lacks (2026-12-22, user), at Egg Hunt's spots: the
               third dining chair (object 210, bank 371, same bytes in the hub's bank) and the chair by the
               back wall (object 220, bank 376, taken from db 10 below). Collision comes with the objects: the level's
               collision file only has the floor there.
               Third entry: the laundry room's second shelf, on the wall by the washer (object 246, the hub's own model;
               its first one hangs over the sink), as Chuckie's Glasses and Egg Hunt have it (2026-12-22, user). */
            static const int32_t chair[3][6] = { { 210, 15001, -2, 14451, 1400, 3848 }, { 220, 15542, -186, 6623, 0, 4096 },
                                                 { 246, 39452, -1166, 19498, -2896, 2896 } };
            for (int k = 0; k < 3; k++) {
                uint8_t r[96];
                memset(r, 0, sizeof r);
                const int32_t v[5] = { 1, chair[k][0], chair[k][1], chair[k][2], chair[k][3] };
                memcpy(r, v, 20);
                wr32(r + 28, (uint32_t)chair[k][4]);
                wr32(r + 36, (uint32_t)chair[k][5]);
                put(&lp, r, 96); cnt++; added++;
            }
        }
        {   /* Angelica's cookie box under the backyard tree (see tree_box) */
            tree_box_cfg();
            uint8_t r[96];
            memset(r, 0, sizeof r);
            int32_t v[5] = { 1, TREE_BOX_OBJ, tree_box[0], tree_box[1], tree_box[2] };
            memcpy(r, v, 20);
            for (int k = 0; k < 4; k++) wr32(r + 24 + 4 * k, (uint32_t)tree_box[3 + k]);
            put(&lp, r, 96); cnt++; added++;
        }
        if (closet && golfmoved == 1) {   /* the lampless bedside table where the golf bag stood (see TABLE_OBJ) */
            uint8_t r[96];
            memset(r, 0, sizeof r);
            const int32_t v[5] = { 1, TABLE_OBJ, TABLE_X, TABLE_Y, TABLE_Z };
            memcpy(r, v, 20);
            wr32(r + 28, 4096);               /* turned 180 degrees like the one upstairs: drawers toward +z, the door */
            put(&lp, r, 96); cnt++; added++;
        }
        if (closet && golfmoved != 1) rt_logf("hubworld: golf bag not found (%u), not moved\n", golfmoved);
        wr32(lp.d, cnt);
        NEED(gone == (uint32_t)nknob);
        if (lg) rt_logf("hubworld: objects -%u knobs +%u\n", gone, added);
    }

    /* ---- models ---- */
    {
        static const uint32_t take[] = { 464, 482, 483, 376 };   /* see the header comment; 376 = kitchen chair (object 220) */
        const uint8_t *M = h[F_MOD];
        const uint32_t n = rd32(M + 4), base = 8 + 4 * n;
        NEED(rd32(M) == 0xc0de0001u && base <= hn[F_MOD]);
        uint8_t *recs = malloc(hn[F_MOD] - base + 65536);
        NEED(recs);
        uint32_t rl = hn[F_MOD] - base, *ents = malloc(4 * (n + 12)), ne = 0;
        if (!ents) { free(recs); NEED(0); }
        memcpy(recs, M + base, rl);
        uint32_t addid[12], addoff[12], na = 0;
        for (unsigned t = 0; t < sizeof take / sizeof take[0]; t++) {
            uint32_t doff, dlen, hoff, hlen;
            if (!bank_rec(d[F_MOD], dn[F_MOD], take[t], &doff, &dlen) || dlen > 65536) { free(recs); free(ents); NEED(0); }
            uint8_t *m = malloc(dlen);
            if (!m) { free(recs); free(ents); NEED(0); }
            memcpy(m, d[F_MOD] + doff, dlen);
            if (!conv_model(m, dlen)) { free(m); free(recs); free(ents); rt_logf("hubworld: model %u textures\n", take[t]); goto out; }
            if (bank_rec(M, hn[F_MOD], take[t], &hoff, &hlen) && hlen == dlen) memcpy(recs + hoff - base, m, dlen);
            else {
                recs = realloc(recs, rl + dlen);
                memcpy(recs + rl, m, dlen);
                addid[na] = take[t]; addoff[na++] = rl; rl += dlen;
            }
            free(m);
        }
        if (closet) {   /* the closet door's model (object 122; the hub spawns no other 122) mirrored, see the record */
            uint32_t hoff, hlen;
            if (!bank_rec(M, hn[F_MOD], 498, &hoff, &hlen) || !model_mirror_z(recs + hoff - base, hlen))
                rt_logf("hubworld: closet door model 498 not mirrored\n");
        }
        if (closet && golfmoved == 1) {   /* the bedside table without its lamp as TABLE_BANK (see TABLE_OBJ) */
            uint32_t hoff, hlen;
            uint8_t *m = NULL;
            uint32_t xo, xl;                   /* TABLE_BANK must be free in the hub's bank */
            int tok = na < 12 && !bank_rec(M, hn[F_MOD], TABLE_BANK, &xo, &xl) &&
                      bank_rec(M, hn[F_MOD], TABLE_SRC, &hoff, &hlen) && hlen <= 65536;
            if (tok) {
                tok = (m = malloc(hlen)) != NULL;
                if (tok) { memcpy(m, M + hoff, hlen); tok = model_drop_lamp(m, &hlen); }
            }
            if (tok) {
                recs = realloc(recs, rl + hlen);
                memcpy(recs + rl, m, hlen);
                addid[na] = TABLE_BANK; addoff[na++] = rl; rl += hlen;
                if (lg) rt_logf("hubworld: bedside table %u without its lamp as %u (%u bytes)\n", TABLE_SRC, TABLE_BANK, hlen);
            } else {                           /* no model: take the table's spawn record back out */
                rt_logf("hubworld: bedside table model not added\n");
                const uint32_t nl = rd32(lp.d);
                for (uint32_t i = 0; i < nl; i++) {
                    uint8_t *r = lp.d + 4 + 96 * i;
                    if (rd32(r) != 1 || rd32(r + 4) != TABLE_OBJ || (int32_t)rd32(r + 8) != TABLE_X) continue;
                    memmove(r, r + 96, lp.n - (size_t)(r + 96 - lp.d));
                    lp.n -= 96; wr32(lp.d, nl - 1);
                    break;
                }
            }
            free(m);
        }
        for (size_t b = 0; b < NBONUS; b++) {   /* bonus entrance models (see bonus[]) */
            if (!bonus[b].donor_mod) continue;      /* the hub's own model */
            uint32_t mn = 0, rn = 0, doff, dlen;
            uint8_t *dm = disc_file(bonus[b].donor_mod, &mn, NULL);
            uint8_t *dr = bonus[b].donor_raw ? disc_file(bonus[b].donor_raw, &rn, NULL) : NULL;
            uint8_t *m = NULL, *nb2 = NULL;
            int bok = dm && bank_rec(dm, mn, bonus[b].donor_bank, &doff, &dlen) && dlen <= 65536 && na < 12 &&
                      (m = malloc(dlen)) != NULL;
            if (bok) memcpy(m, dm + doff, dlen);
            if (bok && bonus[b].donor_raw) {        /* textured: that level's sheet is the donor for this one call */
                bok = dr && rn == W * 256 * 2 && (nb2 = malloc(256 * NW)) != NULL;
                for (int y = 0; bok && y < bonus[b].sh; y++) {   /* the picture into an unused block of the hub sheet */
                    const uint16_t *src = (const uint16_t *)dr + (bonus[b].sy + y) * W + bonus[b].sx;
                    uint16_t *dst = HA + (bonus[b].dy + y) * W + bonus[b].dx;
                    for (int x = 0; x < bonus[b].sw; x++) {
                        if (dst[x] && dst[x] != src[x]) { bok = 0; break; }   /* not free after all: leave it */
                        dst[x] = src[x];
                        for (int k = 0; k < 4; k++) NA[(bonus[b].dy + y) * NW + (bonus[b].dx + x) * 4 + k] = (uint8_t)((src[x] >> (4 * k)) & 15);
                    }
                }
                if (bok) {
                    const uint16_t *hb = HB; uint8_t *nb = NB;
                    HB = (const uint16_t *)dr; NB = nb2;
                    for (int y = 0; y < 256; y++)
                        for (int x = 0; x < NW; x++) NB[y * NW + x] = (uint8_t)((HB[y * W + x / 4] >> (4 * (x % 4))) & 15);
                    ntcache = 0;                       /* the cache is keyed by donor entries: not shared */
                    bok = conv_model(m, dlen);
                    ntcache = 0;
                    HB = hb; NB = nb;
                }
            }
            if (bok) {
                recs = realloc(recs, rl + dlen);
                memcpy(recs + rl, m, dlen);
                addid[na] = bonus[b].bank; addoff[na++] = rl; rl += dlen;
                if (lg) rt_logf("hubworld: bonus model %u (db %u) as %u\n", bonus[b].donor_bank, bonus[b].db, bonus[b].bank);
            } else {                                 /* no model: take its spawn record back out (never spawn it) */
                rt_logf("hubworld: bonus model %u (db %u) not added\n", bonus[b].donor_bank, bonus[b].db);
                const uint32_t nl = rd32(lp.d);
                for (uint32_t i = 0; i < nl; i++) {
                    uint8_t *r = lp.d + 4 + 96 * i;
                    if (rd32(r) != 1 || rd32(r + 4) != bonus[b].obj || rd16(r + 66) != bonus[b].db) continue;
                    memmove(r, r + 96, lp.n - (size_t)(r + 96 - lp.d));
                    lp.n -= 96; wr32(lp.d, nl - 1);
                    break;
                }
            }
            free(dm); free(dr); free(m); free(nb2);
        }
        for (uint32_t i = 0; i < n; i++) {
            const uint32_t e = rd32(M + 8 + 4 * i);
            int skip = 0;
            for (uint32_t k = 0; k < na; k++) skip |= (e >> 21) == addid[k];
            if (!skip) ents[ne++] = e;
        }
        for (uint32_t k = 0; k < na; k++) ents[ne++] = addid[k] << 21 | addoff[k];
        for (uint32_t a = 1; a < ne; a++)            /* the game looks models up by binary search on the id */
            for (uint32_t b = a; b > 0 && (ents[b - 1] >> 21) > (ents[b] >> 21); b--) { const uint32_t t = ents[b]; ents[b] = ents[b - 1]; ents[b - 1] = t; }
        put32(&md, 0xc0de0001u); put32(&md, ne); put(&md, ents, 4 * ne); put(&md, recs, rl);
        free(recs); free(ents);
    }
#undef NEED
    vf[F_LEVEL].d = lv.d; vf[F_LEVEL].n = (uint32_t)lv.n; lv.d = NULL;
    vf[F_COL].d = cl.d; vf[F_COL].n = (uint32_t)cl.n; cl.d = NULL;
    vf[F_LP].d = lp.d; vf[F_LP].n = (uint32_t)lp.n; lp.d = NULL;
    vf[F_MOD].d = md.d; vf[F_MOD].n = (uint32_t)md.n; md.d = NULL;
    vf[F_RAW].d = raw; vf[F_RAW].n = hn[F_RAW]; raw = NULL;
    {
        uint32_t at = HUB_LBA;
        for (int i = 0; i < F_N; i++) { vf[i].lba = at; vf[i].nsect = (vf[i].n + 2047) / 2048; at += (vf[i].nsect + 15) & ~15u; }
        if (at > SEAS_LBA) { rt_logf("hubworld: files too big\n"); goto out; }
    }
    {   /* debug: RUGRATS_HUBDUMP=<dir> writes the merged files (game data: never share them) */
        const char *e = getenv("RUGRATS_HUBDUMP");
        for (int i = 0; e && *e && i < F_N; i++) {
            char path[600];
            snprintf(path, sizeof path, "%s/%s", e, fname[i]);
            FILE *f = fopen(path, "wb");
            if (f) { fwrite(vf[i].d, 1, vf[i].n, f); fclose(f); }
        }
    }
    rt_logf("hubworld: family room + garage from db 10%s: level %u bytes (%d rooms, %u textures, %d same place, %d moved, "
            "%d new palettes), collision %u, objects %u, models %u\n", closet ? " + closet from db 21" : "", vf[F_LEVEL].n,
            NR, ntex, tex_same, tex_moved, newpal, vf[F_COL].n, vf[F_LP].n, vf[F_MOD].n);
    ok = 1;
out:
    for (int i = 0; i < F_N; i++) { free(h[i]); free(d[i]); }
    free(tl); free(tc); free(tr); free(NT);
    free(lv.d); free(cl.d); free(lp.d); free(md.d); free(raw);
    free(HA0); free(NA); free(NB); HA0 = NULL; NA = NB = NULL; HA = NULL; HB = NULL;
    free(tex.d); tex.d = NULL; tex.n = tex.cap = 0;
    if (!ok) for (int i = 0; i < F_N; i++) { free(vf[i].d); vf[i].d = NULL; }
    return ok;
}

/* ---- heap extension ---------------------------------------------------------------------------------------- */
static void hub_heap_ext(void) {
    const uint32_t end = mem_r32(GP + 0xba4), last = HUB_EXT + HUB_EXT_SIZE - 4;
    if (end == last) return;                                  /* already there */
    if (end < 0x80000000u || end >= 0x80200000u || mem_r32(end) != 0) {
        rt_logf("hubworld: heap end %08x not as expected, no extension\n", end);
        return;
    }
    mem_w32(end, (uint32_t)-(int32_t)((HUB_EXT - (end + 4)) / 4));   /* used block bridging to the extension */
    mem_w32(HUB_EXT, (HUB_EXT_SIZE - 8) / 4);                         /* one free block */
    mem_w32(last, 0);                                                 /* new end marker */
    mem_w32(GP + 0xba4, last);
    rt_logf("hubworld: heap extended by %u KB at %08x (old end %08x)\n", (HUB_EXT_SIZE - 8) / 1024, HUB_EXT, end);
}
void hubrooms_state(StateIO *s) {
    st_prefix(s, "hubworld");
    uint32_t heap_ext_on = !st_loading(s) && mem_r32(GP + 0xba4) == HUB_EXT + HUB_EXT_SIZE - 4;
    ST(s, heap_ext_on);
    if (heap_ext_on) ST_N(s, "heap_ext", ram + (HUB_EXT & 0x7FFFFF), HUB_EXT_SIZE);
}

/* ---- Seasonal Decorations (seasonal.c, 2026-12-18) ------------------------------------------------------------
   With the option on, the house's spawn list and model bank are served once more from SEAS_LBA, each with the
   decorations added: on top of the merged files above when Hub World Enhancements is on (mode 1), else on top of the
   disc's own DB01LP / DB01MOD (mode 2; the level, collision and sheet stay the disc's). One spawn record per model:
   kind 1, object, x, y, z, rotation quaternion +24..+39 (x, y, z, w, 4.12). Both models share the tree's origin.
   RUGRATS_SEASPOS=x,y,z,yaw (degrees about y) moves / turns them (tests; applies when the house loads). */
uint8_t *seasonal_model(int which, uint32_t *len);
int seasonal_on(void);
static const uint16_t seas_obj[2] = { 24, 25 }, seas_bank[2] = { 631, 607 };   /* tree, presents (seasonal.c) */
static double seas_pos[4] = { 1600, 1024, 15915, 150.6 };   /* by the wall (x 0; the skirt reaches 1520); was 2595 */   /* yaw: the models' front (+z) toward the save's camera */
/* The toy guitar (object 396) spawns at 1790,952,16996, inside the tree's blocker: moved to the open floor behind the tree, to its right (seen from the doorway). */
#define GUITAR_OBJ 396
#define GUITAR_X   1790
#define GUITAR_Z   16996
#define GUITAR_NX  3000
#define GUITAR_NZ  19800
static VFile sv[2];            /* 0 = DB01LP, 1 = DB01MOD with the decorations */
static int sstate;             /* 0 not built, 1 / 2 built for that mode, -1 / -2 failed for that mode */
static int seas_build(int full) {
    const int fi[2] = { F_LP, F_MOD };
    uint8_t *base[2] = { 0 }, sub[2][4];
    uint32_t bn[2];
    uint8_t *mdl[2] = { 0 };
    uint32_t ml[2];
    int ok = 0;
    for (int i = 0; i < 2; i++) { free(sv[i].d); sv[i].d = NULL; }
    {
        const char *e = getenv("RUGRATS_SEASPOS");
        double p[4];
        if (e && sscanf(e, "%lf,%lf,%lf,%lf", &p[0], &p[1], &p[2], &p[3]) == 4) memcpy(seas_pos, p, sizeof p);
    }
    for (int i = 0; i < 2; i++) {
        if (full) {
            if (!vf[fi[i]].d) goto out;
            bn[i] = vf[fi[i]].n; base[i] = malloc(bn[i]);
            if (!base[i]) goto out;
            memcpy(base[i], vf[fi[i]].d, bn[i]); memcpy(sub[i], vf[fi[i]].sub, 4);
        } else if (!(base[i] = disc_file(hub_id[fi[i]], &bn[i], sub[i]))) goto out;
    }
    for (int k = 0; k < 2; k++) if (!(mdl[k] = seasonal_model(k, &ml[k]))) goto out;
    {   /* spawn records */
        const uint32_t n = rd32(base[0]);
        if (4 + 96 * n != bn[0]) { rt_logf("seasonal: spawn list not as expected\n"); goto out; }
        uint8_t *lp = malloc(bn[0] + 2 * 96);
        if (!lp) goto out;
        memcpy(lp, base[0], bn[0]);
        int moved = 0;
        for (uint32_t i = 0; i < n; i++) {   /* the toy guitar starts where the tree stands: to its right */
            uint8_t *r = lp + 4 + 96 * i;
            if (rd32(r) == 1 && rd32(r + 4) == GUITAR_OBJ && (int32_t)rd32(r + 8) == GUITAR_X && (int32_t)rd32(r + 16) == GUITAR_Z) {
                wr32(r + 8, (uint32_t)GUITAR_NX); wr32(r + 16, (uint32_t)GUITAR_NZ); moved++;
            }
        }
        if (moved != 1) rt_logf("seasonal: toy guitar found %d times (expected 1)\n", moved);
        const double h = seas_pos[3] / 57.29578 / 2;
        const char *only = getenv("RUGRATS_SEASONLY");   /* debug: 0 = tree only, 1 = presents only */
        int ns = 0;
        for (int k = 0; k < 2; k++) {
            if (only && atoi(only) != k) continue;
            uint8_t *r = lp + bn[0] + 96 * ns++;
            memset(r, 0, 96);
            const int32_t v[5] = { 1, seas_obj[k], (int32_t)lround(seas_pos[0]), (int32_t)lround(seas_pos[1]), (int32_t)lround(seas_pos[2]) };
            memcpy(r, v, 20);
            wr32(r + 28, (uint32_t)(int32_t)lround(sin(h) * 4096));
            wr32(r + 36, (uint32_t)(int32_t)lround(cos(h) * 4096));
        }
        wr32(lp, n + ns);
        sv[0].d = lp; sv[0].n = bn[0] + ns * 96u;
    }
    {   /* models: append the records, entries sorted by id (the game binary-searches them) */
        const uint8_t *M = base[1];
        if (bn[1] < 8 || rd32(M) != 0xc0de0001u) { rt_logf("seasonal: model bank not as expected\n"); goto out; }
        const uint32_t n = rd32(M + 4), b0 = 8 + 4 * n;
        uint32_t xo, xl;
        if (b0 > bn[1]) goto out;
        for (int k = 0; k < 2; k++) if (bank_rec(M, bn[1], seas_bank[k], &xo, &xl)) { rt_logf("seasonal: bank id %u taken\n", seas_bank[k]); goto out; }
        const uint32_t rl = bn[1] - b0, tot = 8 + 4 * (n + 2) + rl + ml[0] + ml[1];
        uint8_t *md = malloc(tot);
        uint32_t *ents = malloc(4 * (n + 2));
        if (!md || !ents) { free(md); free(ents); goto out; }
        for (uint32_t i = 0; i < n; i++) ents[i] = rd32(M + 8 + 4 * i);
        ents[n] = (uint32_t)seas_bank[0] << 21 | rl;
        ents[n + 1] = (uint32_t)seas_bank[1] << 21 | (rl + ml[0]);
        for (uint32_t a = 1; a < n + 2; a++)
            for (uint32_t b = a; b > 0 && (ents[b - 1] >> 21) > (ents[b] >> 21); b--) { const uint32_t t = ents[b]; ents[b] = ents[b - 1]; ents[b - 1] = t; }
        wr32(md, 0xc0de0001u); wr32(md + 4, n + 2);
        memcpy(md + 8, ents, 4 * (n + 2));
        memcpy(md + 8 + 4 * (n + 2), M + b0, rl);
        memcpy(md + 8 + 4 * (n + 2) + rl, mdl[0], ml[0]);
        memcpy(md + 8 + 4 * (n + 2) + rl + ml[0], mdl[1], ml[1]);
        free(ents);
        sv[1].d = md; sv[1].n = tot;
    }
    {
        uint32_t at = SEAS_LBA;
        for (int i = 0; i < 2; i++) { sv[i].lba = at; sv[i].nsect = (sv[i].n + 2047) / 2048; memcpy(sv[i].sub, sub[i], 4); at += (sv[i].nsect + 15) & ~15u; }
        if (at > HUB_LBA + HUB_NSECT) { rt_logf("seasonal: files too big\n"); goto out; }
    }
    rt_logf("seasonal: decorations on the %s house: tree + presents at %.0f,%.0f,%.0f turned %.1f\n",
            full ? "merged" : "original", seas_pos[0], seas_pos[1], seas_pos[2], seas_pos[3]);
    ok = 1;
out:
    for (int i = 0; i < 2; i++) { free(base[i]); free(mdl[i]); }
    if (!ok) { for (int i = 0; i < 2; i++) { free(sv[i].d); sv[i].d = NULL; } rt_logf("seasonal: decorations not added\n"); }
    return ok;
}
static int seas_ready(int mode) {   /* 1 = sv[] holds the files for this mode (built now if needed) */
    if (sstate == mode) return 1;
    if (sstate == -mode) return 0;
    sstate = seas_build(mode == 1) ? mode : -mode;
    return sstate == mode;
}

/* ---- applying ------------------------------------------------------------------------------------------------ */
static int want(void) {
    static int env = -2;
    if (env == -2) { const char *e = getenv("RUGRATS_HUBWORLD"); env = e ? atoi(e) != 0 : -1; }
    return env >= 0 ? env : opt.hub_world;
}
int hubrooms_on(void) { return want(); }   /* hooks.c: sleeping Grandpa is part of the same option */
/* Ice Cream Mountain's entry cutscene (2026-12-08, user): it was staged at the golf bag's old corner, so Tommy looks at
   the bedside table there. While a streamed cutscene runs in the house with db 25 next (0x800C4918), the bag (object
   399 still at its closet spot) stands on the table instead: table top y 571 - 637 = -66, bag model y -1606..1606,
   unturned as the disc places it in that corner (user; the strap reaches past the table's 996 width along x). Called from hooks.c's packet hook;
   the level loads right after, and the house comes back from the disc with the bag in the closet. The game draws a
   room's objects only with the room, so the game's room update 8004a34c moves the bag from the closet's object list
   (room 48) to the front room's (16), as the cutscene player does for the objects it moves. */
#define GOLF_TOP_Y (TABLE_Y - 637 - 1606)
static int golf_cut_on, golf_cam_last;   /* the bag was put on the table for this cutscene (cleared on the next hub build/apply) */
static uint32_t find_obj(uint32_t tbl, int nrooms, uint16_t id, int32_t x, int32_t y, int32_t z, int *room) {
    for (int r = 0; r < nrooms; r++) {
        int g = 0;
        for (uint32_t nd = mem_r32(tbl + (uint32_t)r * 0x70 + 0x48); nd && g < 512; nd = mem_r32(nd + 4), g++) {
            const uint32_t o = mem_r32(nd + 8);
            if (o && mem_r16(o + 150) == id && (int32_t)mem_r32(o + 0x18) == x && (int32_t)mem_r32(o + 0x1c) == y &&
                (int32_t)mem_r32(o + 0x20) == z) { *room = r; return nd; }
        }
    }
    return 0;
}
void hubrooms_golf_cut(void) {
    if (!want() || mem_r32(0x800C5678u) != 1 || mem_r32(0x800C4918u) != 25) return;
    const uint32_t tbl = mem_r32(0x800C4A8Cu);
    const int nrooms = (int)mem_r32(0x800C4A9Cu);
    if ((tbl >> 24) != 0x80u || nrooms <= 0 || nrooms > 128) return;
    int rb = -1, rt = -1;
    const uint32_t nb = find_obj(tbl, nrooms, GOLF_OBJ, GOLF_NX, GOLF_Y, GOLF_NZ, &rb);
    if (!nb) return;                                       /* not in the closet (moved already, or option was off) */
    const uint32_t o = mem_r32(nb + 8);
    if (!find_obj(tbl, nrooms, TABLE_OBJ, TABLE_X, TABLE_Y, TABLE_Z, &rt)) return;
    mem_w32(o + 0x18, (uint32_t)TABLE_X); mem_w32(o + 0x1c, (uint32_t)GOLF_TOP_Y); mem_w32(o + 0x20, (uint32_t)TABLE_Z);
    for (int k = 0; k < 9; k++) mem_w16(o + 4 + 2u * k, k % 4 ? 0 : 4096);   /* rotation (int16 3x3 at +4): as on the disc */
    {   /* the game's own room update for a moved object (8004a34c, as the cutscene player calls it at 80073eec) */
        extern void f_8004a34c(void);
        uint32_t save[32];
        memcpy(save, cpu.r, sizeof save);
        cpu.r[4] = o; cpu.r[31] = 0x80073eecu; f_8004a34c();
        memcpy(cpu.r, save, sizeof save);
    }
    golf_cut_on = 1; golf_cam_last = -1;
    rt_logf("hubworld: Ice Cream Mountain cutscene, golf bag %08x on the bedside table (room %d -> %d, table %d)\n", o, rb,
            mem_r8(o + 59), rt);
}
/* Its camera (2026-12-08, user): the opening shot looks at the bag's top where the disc has it (clubs' heads in view);
   with the bag 1104 higher on the table it showed the bag's body. Packet header (before the game or the Smooth
   Cutscenes copy reads it): +0 frame, +4..+0xc eye, +0x10/+0x14 quaternion (13-bit fields, record counts in the top
   6 bits). */
/* The shot: frames 1..19 hold over the bag (eye 26099,-2946,-8170), 20..62 pull back to the wide shot held from 63.
   q = (x, y, z, w) * 4096; the rows of its rotation matrix are the camera's axes in the world, row 3 = view direction
   (frame 1's points at the bag). The camera turns about its own right axis (row 1) so that it aims at the point the
   disc's shot aims at (where the view passes the bag's old upright axis) raised by the bag's lift, 1104, times a
   weight: 1 up to frame 19, easing to 0 at frame 63, so the pull-back ends on the disc's wide shot. The eye is left
   alone. RUGRATS_GOLFCAM=0 = the disc's camera, RUGRATS_GOLFCAMLOG=1 logs each packet. */
#define GOLF_LIFT  (GOLF_Y - GOLF_TOP_Y)
#define GOLF_CAM_HOLD 19
#define GOLF_CAM_END  63
void hubrooms_golf_cam(uint32_t pk) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_GOLFCAM"); on = e ? atoi(e) != 0 : 1; }
    if (!on || !golf_cut_on || !pk || mem_r32(pk) == 0xDDDDDDDDu || mem_r32(0x800C5678u) != 1) return;
    const uint32_t fr = mem_r32(pk) & 0xFFFF, w0 = mem_r32(pk + 0x10), w1 = mem_r32(pk + 0x14);
    if ((int)fr == golf_cam_last) return;   /* this packet was turned already */
    golf_cam_last = (int)fr;
    const int32_t qi[4] = { (int32_t)(w0 << 19) >> 19, (int32_t)(w0 << 6) >> 19,
                            (int32_t)(w1 << 19) >> 19, (int32_t)(w1 << 6) >> 19 };
    const double eye[3] = { (int32_t)mem_r32(pk + 4), (int32_t)mem_r32(pk + 8), (int32_t)mem_r32(pk + 12) };
    double wgt = 0;
    if (fr >= 1 && fr <= GOLF_CAM_HOLD) wgt = 1;
    else if (fr > GOLF_CAM_HOLD && fr < GOLF_CAM_END) {
        const double u = (double)(fr - GOLF_CAM_HOLD) / (GOLF_CAM_END - GOLF_CAM_HOLD);
        wgt = 1 - u * u * (3 - 2 * u);
    }
    const int lg2 = getenv("RUGRATS_GOLFCAMLOG") != NULL;
    if (wgt <= 0) {
        if (lg2) rt_logf("golfcam f %u eye %.0f %.0f %.0f q %d %d %d %d (disc)\n", fr, eye[0], eye[1], eye[2], qi[0], qi[1], qi[2], qi[3]);
        return;
    }
    double n = 0;
    for (int i = 0; i < 4; i++) n += (double)qi[i] * qi[i];
    if (n <= 0) return;
    n = sqrt(n);
    const double x = qi[0] / n, y = qi[1] / n, z = qi[2] / n, w = qi[3] / n;
    double R[3][3] = {
        { 1 - 2 * (y * y + z * z), 2 * (x * y - w * z),     2 * (x * z + w * y) },
        { 2 * (x * y + w * z),     1 - 2 * (x * x + z * z), 2 * (y * z - w * x) },
        { 2 * (x * z - w * y),     2 * (y * z + w * x),     1 - 2 * (x * x + y * y) },
    };
    const double *f = R[2];
    const double fxz = f[0] * f[0] + f[2] * f[2];
    if (fxz < 1e-6) return;
    const double d = ((GOLF_X - eye[0]) * f[0] + (GOLF_Z - eye[2]) * f[2]) / fxz;   /* nearest the old upright axis */
    if (d <= 0) return;
    double t[3];
    for (int i = 0; i < 3; i++) t[i] = d * f[i];
    t[1] -= GOLF_LIFT * wgt;                                                          /* y is down */
    const double a2 = t[0] * R[1][0] + t[1] * R[1][1] + t[2] * R[1][2];
    const double a3 = t[0] * R[2][0] + t[1] * R[2][1] + t[2] * R[2][2];
    const double al = atan2(a2, a3), c = cos(al), s = sin(al);
    for (int i = 0; i < 3; i++) {
        const double r2 = R[1][i], r3 = R[2][i];
        R[1][i] = c * r2 - s * r3;
        R[2][i] = c * r3 + s * r2;
    }
    double q[4];   /* matrix -> (x, y, z, w), the inverse of the formula above */
    const double tr = R[0][0] + R[1][1] + R[2][2];
    if (tr > 0) {
        const double S = sqrt(tr + 1) * 2;
        q[3] = S / 4; q[0] = (R[2][1] - R[1][2]) / S; q[1] = (R[0][2] - R[2][0]) / S; q[2] = (R[1][0] - R[0][1]) / S;
    } else if (R[0][0] > R[1][1] && R[0][0] > R[2][2]) {
        const double S = sqrt(1 + R[0][0] - R[1][1] - R[2][2]) * 2;
        q[3] = (R[2][1] - R[1][2]) / S; q[0] = S / 4; q[1] = (R[0][1] + R[1][0]) / S; q[2] = (R[0][2] + R[2][0]) / S;
    } else if (R[1][1] > R[2][2]) {
        const double S = sqrt(1 + R[1][1] - R[0][0] - R[2][2]) * 2;
        q[3] = (R[0][2] - R[2][0]) / S; q[0] = (R[0][1] + R[1][0]) / S; q[1] = S / 4; q[2] = (R[1][2] + R[2][1]) / S;
    } else {
        const double S = sqrt(1 + R[2][2] - R[0][0] - R[1][1]) * 2;
        q[3] = (R[1][0] - R[0][1]) / S; q[0] = (R[0][2] + R[2][0]) / S; q[1] = (R[1][2] + R[2][1]) / S; q[2] = S / 4;
    }
    const double dot = q[0] * x + q[1] * y + q[2] * z + q[3] * w;
    int32_t qo[4];
    for (int i = 0; i < 4; i++) {
        double v = (dot < 0 ? -q[i] : q[i]) * n;   /* same hemisphere and length as the packet's */
        v = v > 4095 ? 4095 : v < -4096 ? -4096 : v;
        qo[i] = (int32_t)lround(v);
    }
    mem_w32(pk + 0x10, (w0 & 0xFC000000u) | ((uint32_t)(qo[1] & 0x1FFF) << 13) | (uint32_t)(qo[0] & 0x1FFF));
    mem_w32(pk + 0x14, (w1 & 0xFC000000u) | ((uint32_t)(qo[3] & 0x1FFF) << 13) | (uint32_t)(qo[2] & 0x1FFF));
    if (lg2) rt_logf("golfcam f %u eye %.0f %.0f %.0f q %d %d %d %d -> %d %d %d %d (weight %.2f, tilt %.1f deg)\n", fr,
                     eye[0], eye[1], eye[2], qi[0], qi[1], qi[2], qi[3], qo[0], qo[1], qo[2], qo[3], wgt, al * 57.29578);
}
static uint32_t orig[F_N][2];
static int orig_ok[F_N];
static void apply(void) {
    if (lg < 0) lg = getenv("RUGRATS_HUBLOG") != NULL;
    golf_cut_on = 0;
    int on = want();
    if (on && state == 0) state = build() ? 1 : -1;
    if (state < 0) on = 0;
    int se = seasonal_on() && seas_ready(on ? 1 : 2);   /* Seasonal Decorations (see seas_build) */
    for (int i = 0; i < F_N; i++) {
        const uint32_t a = FILE_TAB + FID(hub_id[i]) * 8u, l = mem_r32(a), n = mem_r32(a + 4);
        if (l < HUB_LBA || l >= HUB_LBA + HUB_NSECT) { orig[i][0] = l; orig[i][1] = n; orig_ok[i] = 1; }   /* the table's own (or a mod's) */
        if (!orig_ok[i]) { exe_entry(hub_id[i], &orig[i][0], &orig[i][1]); orig_ok[i] = 1; }
        const VFile *s2 = se && i == F_LP ? &sv[0] : se && i == F_MOD ? &sv[1] : NULL;
        mem_w32(a, s2 ? s2->lba : on ? vf[i].lba : orig[i][0]);
        mem_w32(a + 4, s2 ? s2->n : on ? vf[i].n : orig[i][1]);
    }
    for (int db = 16; db <= 31; db++) {               /* return spots (see RET_TAB) */
        const int set = on && ((db == CHEST_DB && chest == 1) || (db >= 23 && golfmoved == 1));
        if (db != CHEST_DB && db < 23) continue;
        for (int k = 0; k < 3; k++) {
            int32_t v;
            memcpy(&v, game_exe + 0x800 + (RET_TAB + 16u * db + 4u * k - 0x80010000u), 4);
            if (set) v = db == CHEST_DB ? ret_chest[k] : ret_golf[k];
            mem_w32(RET_TAB + 16u * db + 4u * k, (uint32_t)v);
        }
    }
    uint32_t pool;
    memcpy(&pool, game_exe + 0x800 + (POOL_TAB + 4 - 0x80010000u), 4);
    mem_w32(POOL_TAB + 4, on || se ? pool + POOL_MORE : pool);
    if (on || se) hub_heap_ext();
    static int last = -1;
    if ((on | se << 1) != last) {
        rt_logf("hubworld: %s%s\n", on ? "family room + garage on" : "off (original house)", se ? ", seasonal decorations on" : "");
        last = on | se << 1;
    }
}
/* the game's file readers (a0 = file id) */
void hubrooms_file(uint32_t id) {
    for (int i = 0; i < F_N; i++) if (id == hub_id[i]) { apply(); return; }
}
/* object pool setup 80046340 (a0 = db) */
void hubrooms_pool(uint32_t db) { if (db == 1) apply(); }

static int bcd(int v) { return ((v / 10) << 4) | (v % 10); }
/* cdrom.c asks here first: 1 = this sector is one of ours */
int hub_sector(uint32_t lba, uint8_t *out) {
    if (lba < HUB_LBA || lba >= HUB_LBA + HUB_NSECT) return 0;
    if (lg < 0) lg = getenv("RUGRATS_HUBLOG") != NULL;
    if (lba >= SEAS_LBA) {   /* Seasonal Decorations' files (a quick load straight into the hub: the mode the
                                state's file table was set up for = whether its level entry is the merged one) */
        if (sstate <= 0) {
            const uint32_t l = mem_r32(FILE_TAB + FID(hub_id[F_LEVEL]) * 8u);
            const int full = l >= HUB_LBA && l < SEAS_LBA;
            if (full && state == 0) state = build() ? 1 : -1;
            if (!seas_ready(full && state > 0 ? 1 : 2)) return 0;
        }
    } else {
        if (state == 0) state = build() ? 1 : -1;   /* a quick load straight into the hub */
        if (state < 0) return 0;
    }
    for (int i = 0; i < F_N + 2; i++) {
        const VFile *f = i < F_N ? &vf[i] : &sv[i - F_N];
        if (!f->d || lba < f->lba || lba >= f->lba + f->nsect) continue;
        uint32_t k = lba - f->lba, a = lba + 150;
        memset(out, 0, 2352);
        out[0] = 0; memset(out + 1, 0xFF, 10);
        out[12] = (uint8_t)bcd((int)(a / 4500)); out[13] = (uint8_t)bcd((int)(a / 75 % 60)); out[14] = (uint8_t)bcd((int)(a % 75));
        out[15] = 2;
        memcpy(out + 16, f->sub, 4);
        out[18] = (uint8_t)((out[18] & ~0x81) | (k + 1 == f->nsect ? 0x81 : 0));
        memcpy(out + 20, out + 16, 4);
        uint32_t off = k * 2048, m = f->n - off < 2048 ? f->n - off : 2048;
        memcpy(out + 24, f->d + off, m);
        if (i == F_LEVEL && !bath_ceiling_on())   /* the bathroom ceiling fix is part of Minor Fixes */
            for (int k = 0; k < bc_n; k++) if (bc_off[k] >= off && bc_off[k] < off + m) out[24 + bc_off[k] - off] = bc_old[k];
        return 1;
    }
    return 0;
}
