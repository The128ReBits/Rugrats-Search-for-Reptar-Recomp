/* CD-ROM controller (register level) backed by the original MODE2/2352 .bin. XA-ADPCM decoding. */
#include <stdlib.h>
#include <ctype.h>
#include <string.h>
#include "hw.h"

static FILE *disc;
static uint32_t disc_sectors;

static struct {
    int index;
    uint8_t param[16]; int nparam;
    uint8_t resp[16]; int nresp, rpos;
    uint8_t ie, iflag;
    uint8_t stat, mode;
    uint32_t setloc, pos;          /* LBA */
    int setloc_pending;
    int reading, seeking;
    uint8_t sector[2352];
    uint8_t data[2352]; int ndata, dpos;
    int sector_ready;
    uint8_t filter_file, filter_chan;
    int muted;
    /* pending second response / interrupts */
    struct { int type; uint8_t r[16]; int n; uint32_t delay; } q[8];
    int nq;
    int busy;
    uint32_t next_read;
    uint8_t vol_ll, vol_lr, vol_rl, vol_rr;
} c;

/* the original image only (mods.c reads the ISO directory and source files through this) */
int cd_disc_read(uint32_t lba, uint8_t *out) {
    if (!disc || lba >= disc_sectors) { memset(out, 0, 2352); return 0; }
    fseek(disc, (long)lba * 2352, SEEK_SET);
    return fread(out, 1, 2352, disc) == 2352;
}
uint32_t cd_disc_sectors(void) { return disc_sectors; }

/* a file on the original disc by path ("DATA/SOUND/VAB/DB01SFX.VH", any case): its LBA and size; 1 = found */
int cd_disc_file(const char *path, uint32_t *lba, uint32_t *size) {
    uint8_t sec[2352];
    if (!cd_disc_read(16, sec) || memcmp(sec + 25, "CD001", 5)) return 0;
    uint32_t dl, ds;
    memcpy(&dl, sec + 24 + 156 + 2, 4); memcpy(&ds, sec + 24 + 156 + 10, 4);
    while (*path == '/') path++;
    while (*path) {
        const char *slash = strchr(path, '/');
        size_t nl = slash ? (size_t)(slash - path) : strlen(path);
        int found = 0;
        for (uint32_t s = 0; s < (ds + 2047) / 2048 && !found; s++) {
            if (!cd_disc_read(dl + s, sec)) return 0;
            const uint8_t *d = sec + 24;
            for (int i = 0; i < 2048;) {
                int n = d[i];
                if (!n || i + n > 2048) break;
                const uint8_t *r = d + i;
                i += n;
                size_t rl = r[32];
                const char *rn = (const char *)r + 33;
                const char *semi = memchr(rn, ';', rl);
                if (semi) rl = (size_t)(semi - rn);
                if (rl != nl) continue;
                size_t k = 0;
                while (k < nl && toupper((unsigned char)rn[k]) == toupper((unsigned char)path[k])) k++;
                if (k < nl) continue;
                memcpy(&dl, r + 2, 4); memcpy(&ds, r + 10, 4);
                found = 1;
                break;
            }
        }
        if (!found) return 0;
        path += nl;
        while (*path == '/') path++;
    }
    *lba = dl; *size = ds;
    return 1;
}

/* Bathroom ceiling (2026-12-01, user): in every level set in the house, the bathroom (room 21) has two ceiling quads
   just inside the door that use the hall ceiling's texture entry (beige palette 0x771c / 0x771e) instead of the
   bathroom's green one (0x765c / 0x765e): a mistake in the game's data. The hub's copy is fixed in hubrooms.c
   (bath_ceiling_fix, on the merged level). Here the same two 8-byte face entries {4 vertex indices, u32 texture
   index} of LEVEL01.BIN (the house without Hub World Enhancements), LEVEL10.BIN (Chuckie's Glasses), LEVEL18.BIN
   (Egg Hunt) and LEVEL12.BIN (Let There Be Light) are
   rewritten as their sectors are read: the green entry of a neighbouring ceiling quad, corners in that quad's order
   (theirs are turned 90 degrees, same facing). Only when the sector still holds the disc's bytes (USA disc, SHA1
   checked by the installer; a mod's own file is left alone). Gate: Minor Fixes (opt.bath_ceiling; Hub World /
   Let There Be Light Fixes until 2026-12-03). Table made offline from the disc files (HANDOFF 2026-12-01). RUGRATS_BATHCEIL=0/1. */
static const struct { uint32_t lba; uint16_t off; uint8_t db, old[8], neu[8]; } bath_fix[] = {
    { 116258u, 0x744,  1, { 0x26, 0x23, 0x31, 0x2e, 0x8c, 0x02, 0x00, 0x00 }, { 0x23, 0x2e, 0x26, 0x31, 0x01, 0x01, 0x00, 0x00 } }, /* entry 652 -> 257 */
    { 116258u, 0x74c,  1, { 0x1b, 0x18, 0x26, 0x23, 0x65, 0x01, 0x00, 0x00 }, { 0x18, 0x23, 0x1b, 0x26, 0x01, 0x01, 0x00, 0x00 } }, /* entry 357 -> 257 */
    { 120267u, 0x39c, 10, { 0x26, 0x23, 0x31, 0x2e, 0x98, 0x02, 0x00, 0x00 }, { 0x23, 0x2e, 0x26, 0x31, 0x07, 0x01, 0x00, 0x00 } }, /* entry 664 -> 263 */
    { 120267u, 0x3a4, 10, { 0x1b, 0x18, 0x26, 0x23, 0x74, 0x01, 0x00, 0x00 }, { 0x18, 0x23, 0x1b, 0x26, 0x07, 0x01, 0x00, 0x00 } }, /* entry 372 -> 263 */
    { 121172u, 0x7ec, 12, { 0x1b, 0x18, 0x26, 0x23, 0x69, 0x01, 0x00, 0x00 }, { 0x18, 0x23, 0x1b, 0x26, 0xfe, 0x00, 0x00, 0x00 } }, /* entry 361 -> 254 */
    { 121172u, 0x7f4, 12, { 0x26, 0x23, 0x31, 0x2e, 0x7a, 0x02, 0x00, 0x00 }, { 0x23, 0x2e, 0x26, 0x31, 0xfe, 0x00, 0x00, 0x00 } }, /* entry 634 -> 254 */
    { 123372u, 0x610, 18, { 0x1b, 0x18, 0x26, 0x23, 0x47, 0x01, 0x00, 0x00 }, { 0x18, 0x23, 0x1b, 0x26, 0xe5, 0x00, 0x00, 0x00 } }, /* entry 327 -> 229 */
    { 123372u, 0x618, 18, { 0x26, 0x23, 0x31, 0x2e, 0x32, 0x02, 0x00, 0x00 }, { 0x23, 0x2e, 0x26, 0x31, 0xe5, 0x00, 0x00, 0x00 } }, /* entry 562 -> 229 */
};
int bath_ceiling_on(void) {   /* also asked by hubrooms.c for the merged hub */
    static int env = -2;
    if (env == -2) { const char *e = getenv("RUGRATS_BATHCEIL"); env = e ? atoi(e) != 0 : -1; }
    return env >= 0 ? env : opt.bath_ceiling;
}
static void bath_ceiling(uint32_t lba, uint8_t *out) {
    if (lba < disc_lba(116258u) || lba > disc_lba(123372u) || !bath_ceiling_on()) return;
    for (unsigned i = 0; i < sizeof bath_fix / sizeof bath_fix[0]; i++) {
        if (disc_lba(bath_fix[i].lba) != lba) continue;
        uint8_t *p = out + 24 + bath_fix[i].off;
        if (!memcmp(p, bath_fix[i].old, 8)) memcpy(p, bath_fix[i].neu, 8);
    }
}

/* db 22 (the unused "Multiplayer Golf" house, hooks.c db22_restore): its spawn list DB22LP.BIN poses Tommy for a scene
   (record 46: held upside down, a 180-degree quaternion (2870, -38, 2921, -37), about 1000 units over the floor).
   While db22_restore has asked for it, that record is rewritten as the sector is read: upright, turned 90 degrees
   (the same yaw the pose had) and standing on the floor (y 1001, as Tommy's start in the other house levels). Only
   when the sector still holds the disc's bytes. Nothing else reads DB22LP.BIN. */
int db22_lp_fix;
static void db22_start(uint32_t lba, uint8_t *out) {
    static const uint8_t old[32] = { 0xb4, 0xff, 0xff, 0xff, 0x88, 0x29, 0, 0, 0, 0, 0, 0, 0x36, 0x0b, 0, 0,
                                     0xda, 0xff, 0xff, 0xff, 0x69, 0x0b, 0, 0, 0xdb, 0xff, 0xff, 0xff };
    static const uint8_t neu[32] = { 0xe9, 0x03, 0, 0, 0x88, 0x29, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                     0x69, 0x0b, 0, 0, 0, 0, 0, 0, 0x36, 0x0b, 0, 0 };
    if (!db22_lp_fix || lba != disc_lba(124906u)) return;
    uint8_t *p = out + 24 + 324 + 12;          /* record 46 +12: y, z, 4 zero bytes, quaternion x, y, z, w */
    if (!memcmp(p, old, 28)) memcpy(p, neu, 28);
}

/* Golf bag in Let There Be Light (2026-12-18, user): Hub World Enhancements moves the hub's golf bag into the front
   door closet, but db 12 keeps its own bag (object 964, the night copy) in the front room corner by the closet, and
   there the closet door is shut. With the option on, DB12LP.BIN record 186 (kind 1, object 964 at 27939,-568,-9604)
   is rewritten to kind 5 as its sector is read: the spawn loop 800454dc skips kind 5 records (-> 80045e3c), so
   the bag is not spawned. Only when the record still holds the disc's bytes. Also called by crbath.c for its own
   copy of DB12LP.BIN ("Let There Be Light" stair banister; same record layout). RUGRATS_LTBLGOLF=0/1 overrides. */
int hubrooms_on(void);   /* hubrooms.c: Hub World Enhancements */
#define LTBL_GOLF_OFF 17860u                   /* record 186: 4 + 96 * 186 */
void ltbl_golf_fix(uint8_t *d, uint32_t off, uint32_t n) {   /* d = n bytes of DB12LP.BIN from file offset off */
    static const int32_t old[5] = { 1, 964, 27939, -568, -9604 };
    static int env = -2;
    if (off > LTBL_GOLF_OFF || off + n < LTBL_GOLF_OFF + 20) return;
    if (env == -2) { const char *e = getenv("RUGRATS_LTBLGOLF"); env = e ? atoi(e) != 0 : -1; }
    if (!(env >= 0 ? env : hubrooms_on())) return;
    uint8_t *p = d + (LTBL_GOLF_OFF - off);
    if (memcmp(p, old, 20)) return;
    const int32_t kind = 5;
    memcpy(p, &kind, 4);
}
static void ltbl_golf(uint32_t lba, uint8_t *out) {
    const uint32_t lp = disc_lba(120904u);   /* DB12LP.BIN */
    if (lba >= lp && lba < lp + 14u) ltbl_golf_fix(out + 24, (lba - lp) * 2048u, 2048u);
}

/* db 0, the "Animation Testing Database" (hooks.c db0_restore, 2026-12-07, user): its texture sheet slot (file id 499)
   holds the menus' DB00A.RAW, a 512 x 256 sheet (256 KB), but the level loader uploads every sheet as 576 x 256, so
   the rows sheared into stripes and the last 28 rows (LEVEL00's palettes) were never loaded. LEVEL00.BIN's own room
   textures (texture page 6 = VRAM x 384..447, its 9 palettes at x 384, y 503..511) were never on the disc: page 6
   and those palette rows are empty in DB00A.RAW, MENU.TEX and fit no other level's sheet. While db 0 runs, the slot
   points here: DB00A.RAW re-laid at 576 wide (so the menus' strip the db 0 models use lands where it should) plus a
   plain grid "test" texture in page 6 rows 0..127 and nine soft colours as its palettes. Built from the player's disc
   on first use. Virtual sectors DB0_LBA.. (icecream.c 440000.., hubrooms.c 442000.., crbath.c 446000..449071). */
#define DB0_LBA   452000u
#define DB0_NSECT 144u            /* 576 * 256 * 2 = 294912 bytes */
static uint16_t *db0_sheet;
static uint8_t db0_sub[4];
static int db0_build(void) {
    static const uint8_t base[9][3] = {   /* palette rows 503..511 (r, g, b of 31) */
        { 8, 20, 20 }, { 24, 20, 14 }, { 26, 16, 20 }, { 18, 14, 24 }, { 28, 18, 8 },
        { 28, 26, 10 }, { 12, 22, 10 }, { 10, 16, 26 }, { 22, 22, 22 } };
    uint8_t sec[2352];
    uint16_t *s = calloc(576 * 256, 2);
    if (!s) return 0;
    for (uint32_t k = 0; k < 128; k++) {   /* DB00A.RAW: 128 sectors at 115467 (USA disc), 512 halfwords a row */
        if (!cd_disc_read(disc_lba(115467u) + k, sec)) { free(s); return 0; }
        if (k == 0) memcpy(db0_sub, sec + 16, 4);
        for (int i = 0; i < 1024; i++) {
            const uint32_t h = k * 1024u + (uint32_t)i;
            s[(h / 512) * 576 + h % 512] = (uint16_t)(sec[24 + 2 * i] | sec[25 + 2 * i] << 8);
        }
    }
    for (int v = 0; v < 128; v++)          /* page 6: 4-bit texels, 4 per halfword; grid every 16, 8 x 8 checker */
        for (int x = 0; x < 64; x++) {
            uint16_t h = 0;
            for (int j = 0; j < 4; j++) {
                const int u = x * 4 + j;
                const int idx = (u % 16 == 0 || v % 16 == 0) ? 1 : ((u / 8 + v / 8) & 1) ? 2 : 3;
                h |= (uint16_t)(idx << (4 * j));
            }
            s[v * 576 + 384 + x] = h;
        }
    for (int r = 0; r < 9; r++) {           /* palettes: 0 clear, 1 grid line, 2 / 3 checker */
        uint16_t *p = s + (247 + r) * 576 + 384;
        const int R = base[r][0], G = base[r][1], B = base[r][2];
        for (int i = 1; i < 16; i++) {
            const int f = i == 1 ? 60 : i == 3 ? 86 : 100;
            p[i] = (uint16_t)((R * f / 100) | (G * f / 100) << 5 | (B * f / 100) << 10);
        }
    }
    db0_sheet = s;
    rt_logf("db0: texture sheet built (menus sheet at 576 wide, grid textures on page 6)\n");
    return 1;
}
static int db0_sector(uint32_t lba, uint8_t *out) {
    if (lba < DB0_LBA || lba >= DB0_LBA + DB0_NSECT) return 0;
    if (!db0_sheet && !db0_build()) return 0;
    const uint32_t k = lba - DB0_LBA, a = lba + 150;
    memset(out, 0, 2352);
    memset(out + 1, 0xFF, 10);
    out[12] = (uint8_t)((a / 4500 / 10) << 4 | (a / 4500 % 10));
    out[13] = (uint8_t)((a / 75 % 60 / 10) << 4 | (a / 75 % 60 % 10));
    out[14] = (uint8_t)((a % 75 / 10) << 4 | (a % 75 % 10));
    out[15] = 2;
    memcpy(out + 16, db0_sub, 4);
    out[18] = (uint8_t)((out[18] & ~0x81) | (k + 1 == DB0_NSECT ? 0x81 : 0));
    memcpy(out + 20, out + 16, 4);
    memcpy(out + 24, (const uint8_t *)db0_sheet + k * 2048, 2048);
    return 1;
}
uint32_t cd_db0_sheet_lba(void) { return DB0_LBA; }

/* files the runtime makes itself, on sectors behind the disc */
#define VIRTUAL_LBA 440000u
static int virtual_sector(uint32_t lba, uint8_t *out) {
    int icm_sector(uint32_t lba, uint8_t *out), hub_sector(uint32_t lba, uint8_t *out);
    int crbath_sector(uint32_t lba, uint8_t *out);
    if (icm_sector(lba, out)) return 1;   /* icecream.c: Ice Cream Mountain converted from this disc */
    if (hub_sector(lba, out)) return 1;   /* hubrooms.c: the house with the family room and garage (Hub World Enhancements) */
    if (crbath_sector(lba, out)) return 1;   /* crbath.c: Cookie Race's bathroom as in the house (Cookie Race Fixes) */
    { int garage_sector(uint32_t lba, uint8_t *out); if (garage_sector(lba, out)) return 1; }   /* garage.c: garage door opener (Minor Fixes) */
    return db0_sector(lba, out);             /* db 0's texture sheet (above) */
}

/* what the game reads: a mod's replacement file (mods.c) or the image */
int cd_read_sector_raw(uint32_t lba, uint8_t *out) {
    int mods_sector(uint32_t lba, uint8_t *out);
    if (lba >= VIRTUAL_LBA + REGION_LBA && virtual_sector(lba - REGION_LBA, out)) {
        if (REGION_LBA) {   /* the game added it to the place in its table: the header must say the sector it asked for */
            const uint32_t a = lba + 150;
            out[12] = (uint8_t)((a / 4500 / 10) << 4 | (a / 4500 % 10));
            out[13] = (uint8_t)((a / 75 % 60 / 10) << 4 | (a / 75 % 60 % 10));
            out[14] = (uint8_t)((a % 75 / 10) << 4 | (a % 75 % 10));
        }
        return 1;
    }
    if (mods_sector(lba, out)) return 1;
    if (!disc || lba >= disc_sectors) { memset(out, 0, 2352); return 0; }
    fseek(disc, (long)lba * 2352, SEEK_SET);
    if (fread(out, 1, 2352, disc) != 2352) return 0;
    bath_ceiling(lba, out);
    db22_start(lba, out);
    ltbl_golf(lba, out);
    return 1;
}

#ifndef RT_OVERLAYS
/* The disc has the boot program this build was made from? Each region's program knows the places of its own disc only,
   so another region's image would load rubbish. Looks for the name in the root directory (ISO 9660). */
static int boot_file_there(void) {
    static const char boot[] = REGION_BOOT ";1";
    const uint32_t n = sizeof boot - 1;
    uint8_t s[2352];
    fseek(disc, 16L * 2352, SEEK_SET);
    if (fread(s, 1, sizeof s, disc) != sizeof s || memcmp(s + 24 + 1, "CD001", 5)) return 0;
    const uint8_t *root = s + 24 + 156;
    const uint32_t lba = root[2] | root[3] << 8 | root[4] << 16, size = root[10] | root[11] << 8 | root[12] << 16;
    for (uint32_t k = 0; k < size / 2048 && k < 16; k++) {
        fseek(disc, (long)(lba + k) * 2352, SEEK_SET);
        if (fread(s, 1, sizeof s, disc) != sizeof s) return 0;
        for (uint32_t i = 24; i + n <= 24 + 2048; i++)
            if (!memcmp(s + i, boot, n)) return 1;
    }
    return 0;
}
#endif

void cd_init(const char *path) {
    memset(&c, 0, sizeof c);
    c.stat = 0x02;
    c.vol_ll = c.vol_rr = 0x80;
    c.ie = 0x1F; /* the BIOS leaves all CD interrupts enabled after boot */
    disc = fopen(path, "rb");
    if (!disc) rt_fatal_code(RT_EXIT_DISC_OPEN, "cannot open disc image %s", path);
    fseek(disc, 0, SEEK_END);
    disc_sectors = (uint32_t)(ftell(disc) / 2352);
    rt_logf("disc: %s, %u sectors\n", path, disc_sectors);
#ifndef RT_OVERLAYS
    if (!boot_file_there())
        rt_fatal_code(RT_EXIT_DISC_OPEN, "this game was built from the %s disc, and %s is another one: build it again "
                      "from this disc, or set disc= in rugrats.ini to the right one", REGION_BOOT, path);
#endif
}

static int bcd(int v) { return (v >> 4) * 10 + (v & 15); }
static int tobcd(int v) { return ((v / 10) << 4) | (v % 10); }

static void queue_irq(int type, const uint8_t *r, int n, uint32_t delay) {
    if (c.nq >= 8) { rt_logf("cd irq queue overflow\n"); return; }
    c.q[c.nq].type = type;
    memcpy(c.q[c.nq].r, r, n);
    c.q[c.nq].n = n;
    c.q[c.nq].delay = delay;
    c.nq++;
    if (c.nq == 1 && !(c.iflag & 7)) sched(EV_CDROM, delay);
}

static void ack1(uint32_t delay) { uint8_t r = c.stat; queue_irq(3, &r, 1, delay); }

static uint32_t sector_cycles(void) {
    return (c.mode & 0x80) ? CPU_HZ / 150 : CPU_HZ / 75;
}

/* ---- XA ADPCM ------------------------------------------------------- */
static const int xa_k0[4] = { 0, 60, 115, 98 }, xa_k1[4] = { 0, 0, -52, -55 };
static int32_t xa_prev[2][2];

static void xa_decode(const uint8_t *sec) {
    uint8_t coding = sec[16 + 3];
    int stereo = coding & 1, rate = (coding & 4) ? 18900 : 37800, bits8 = coding & 0x10;
    {   /* RUGRATS_XALOG=1: one line per decoded XA sector (debug) */
        static int xl = -1;
        if (xl < 0) xl = getenv("RUGRATS_XALOG") != NULL;
        if (xl) rt_logf("xa lba %u file %u chan %u coding %02x mode %02x filter %u/%u vol %02x %02x %02x %02x cyc %u\n",
                        c.pos - 1, sec[16], sec[17], coding, c.mode, c.filter_file, c.filter_chan, c.vol_ll, c.vol_lr,
                        c.vol_rl, c.vol_rr, cpu.cycles);
    }
    if (bits8) return;
    static int16_t out[18 * 8 * 28 * 2];
    int16_t mono[18 * 8 * 28];
    int nl = 0, nm = 0;
    int16_t left[18 * 4 * 28], right[18 * 4 * 28];
    int nr = 0;
    const uint8_t *data = sec + 24;
    for (int grp = 0; grp < 18; grp++) {
        const uint8_t *gp = data + grp * 128;
        for (int blk = 0; blk < 8; blk++) {
            uint8_t hdr = gp[4 + blk];
            int shift = hdr & 15, filt = (hdr >> 4) & 3;
            if (shift > 12) shift = 9;
            int ch = stereo ? (blk & 1) : 0;
            int32_t *pv = xa_prev[ch];
            for (int s = 0; s < 28; s++) {
                uint8_t b = gp[16 + blk / 2 + s * 4];
                int nib = (blk & 1) ? (b >> 4) : (b & 15);
                int32_t smp = (int16_t)(nib << 12) >> shift;
                smp += (pv[0] * xa_k0[filt] + pv[1] * xa_k1[filt] + 32) >> 6;
                if (smp > 32767) smp = 32767;
                if (smp < -32768) smp = -32768;
                pv[1] = pv[0];
                pv[0] = smp;
                if (!stereo) mono[nm++] = (int16_t)smp;
                else if (ch == 0) left[nl++] = (int16_t)smp;
                else right[nr++] = (int16_t)smp;
            }
        }
    }
    int frames;
    if (stereo) {
        frames = nl < nr ? nl : nr;
        for (int i = 0; i < frames; i++) { out[i * 2] = left[i]; out[i * 2 + 1] = right[i]; }
    } else {
        frames = nm;
        for (int i = 0; i < frames; i++) out[i * 2] = out[i * 2 + 1] = mono[i];
    }
    if (!c.muted) spu_cd_audio(out, frames, rate);
}

/* Over-fed XA streams. The house intro (DATA/CINEMAT/OPEN.BIN) is read at 2x in one go, and 4 of every 5 sectors
   are XA audio for the same channel: each audio sector is stored 6-7 times in a row, byte for byte (880 unique
   sectors = 46.9 s = the intro), so the stream arrives ~6.4x faster than it plays. Queueing every copy kept the
   CD audio ring full and stitched pieces of repeated sectors together (distorted sound). A sector is skipped when
   it is identical to the previous XA sector of the same file/channel AND arrived in less than half of that
   sector's playing time: a normal real-time stream (one sector per playing time) is never touched, even when
   it has identical silent sectors. RUGRATS_XADUP=0 turns this off (debug). */
static uint8_t xa_last[2304];
static uint8_t xa_last_fc[2] = { 0xFF, 0xFF };
static uint32_t xa_last_cyc;
static uint32_t xa_skipped;
static int xa_duplicate(const uint8_t *sec) {
    static int env = -1;
    if (env < 0) { const char *e = getenv("RUGRATS_XADUP"); env = e ? atoi(e) != 0 : 1; }
    uint8_t coding = sec[16 + 3];
    int stereo = coding & 1, rate = (coding & 4) ? 18900 : 37800;
    uint32_t frames = stereo ? 2016 : 4032;
    uint32_t play = (uint32_t)((uint64_t)CPU_HZ * frames / rate);
    uint32_t dt = cpu.cycles - xa_last_cyc;
    int same = xa_last_fc[0] == sec[16] && xa_last_fc[1] == sec[17] && !memcmp(xa_last, sec + 24, sizeof xa_last);
    xa_last_cyc = cpu.cycles;
    if (env && same && dt < play / 2) {
        if (getenv("RUGRATS_XALOG")) rt_logf("xa skip duplicate lba %u (%u skipped)\n", c.pos - 1, ++xa_skipped);
        return 1;
    }
    memcpy(xa_last, sec + 24, sizeof xa_last);
    xa_last_fc[0] = sec[16]; xa_last_fc[1] = sec[17];
    return 0;
}

/* ---- sector reading ------------------------------------------------- */
static void read_next_sector(void) {
    cd_read_sector_raw(c.pos, c.sector);
    uint32_t lba = c.pos++;
    static int trace = -1;
    if (trace < 0) trace = getenv("RUGRATS_TRACE") && getenv("RUGRATS_TRACE")[0] == '2';
    if (trace) rt_logf("cd sector %u sub %02x mode %02x iflag %02x nq %d cyc %u\n", lba, c.sector[18], c.mode, c.iflag, c.nq, cpu.cycles);
    uint8_t sub = c.sector[18];
    if ((c.mode & 0x40) && (sub & 0x04) && c.sector[15] == 2) {
        /* XA audio sector */
        if (!(c.mode & 0x08) || (c.sector[16] == c.filter_file && c.sector[17] == c.filter_chan)) {
            if (!xa_duplicate(c.sector)) xa_decode(c.sector);
        }
        return; /* audio sectors never reach the CPU when XA playback is on */
    }
    if ((c.mode & 0x08) && (sub & 0x40) && !(c.sector[16] == c.filter_file && c.sector[17] == c.filter_chan))
        return; /* real-time sector of another channel */
    c.sector_ready = 1;
    uint8_t r = c.stat;
    queue_irq(1, &r, 1, 100);
}

void cd_event(void) {
    if (c.nq && !(c.iflag & 7)) {
        int t = c.q[0].type;
        memcpy(c.resp, c.q[0].r, c.q[0].n);
        c.nresp = c.q[0].n;
        c.rpos = 0;
        c.iflag = (c.iflag & ~7) | t;
        memmove(&c.q[0], &c.q[1], sizeof c.q[0] * (c.nq - 1));
        c.nq--;
        if (c.ie & c.iflag & 7) irq_raise(IRQ_CDROM);
    }
    /* reading: schedule next sector */
    if (c.reading && (int32_t)(cpu.cycles - c.next_read) >= 0) {
        /* next sector one sector time after this one was DUE, not after this late event ran: the lateness used to
           add up (~4% slower than the drive), so XA voice lines played faster than they arrived and gapped out */
        uint32_t sc = sector_cycles();
        c.next_read += sc;
        if ((int32_t)(cpu.cycles - c.next_read) >= (int32_t)sc) c.next_read = cpu.cycles + sc; /* far behind: resync */
        if (!(c.iflag & 7) || c.nq == 0) read_next_sector();
    }
    if (c.nq && !(c.iflag & 7)) sched(EV_CDROM, c.q[0].delay);
    else if (c.reading) sched(EV_CDROM, (int32_t)(c.next_read - cpu.cycles) > 0 ? c.next_read - cpu.cycles : 1000);
}

/* Seek time before the first sector of a ReadN/ReadS that moved the head (Setloc to another position). A real drive
   needs ~0.1 s or more for that; without it the first sectors arrive at once. The streamed in-engine cutscenes need it:
   80019da4 starts ReadS, waits VSync(3), then takes the first data sector it gets as the stream header (no stream id
   check). With no seek the 4 interleaved stream headers had already passed and it took stream 3's (e.g. 844 frames
   instead of 1491: Grandpa's Teeth intro cut at 45 s; PCSX-Redux plays all 1491). Model: forward hops under 32 sectors
   = 20 ms + reading through them; longer = 100 ms + up to 300 ms by distance. RUGRATS_CDSEEK=0 = old (no seek). */
static uint32_t seek_cycles(uint32_t from, uint32_t to) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_CDSEEK"); on = e ? atoi(e) != 0 : 1; }
    if (!on || from == to) return 0;
    uint32_t diff = to > from ? to - from : from - to;
    uint64_t hz = CPU_HZ;
    if (to > from && diff < 32) return (uint32_t)(hz / 50 + (uint64_t)sector_cycles() * diff);
    uint64_t span = disc_sectors ? disc_sectors : 330000;
    if (diff > span) diff = (uint32_t)span;
    return (uint32_t)(hz / 10 + hz * 3 / 10 * diff / span);
}

static void start_read(void) {
    uint32_t seek = 0;
    if (c.setloc_pending) { seek = seek_cycles(c.pos, c.setloc); c.pos = c.setloc; c.setloc_pending = 0; }
    c.reading = 1;
    c.next_read = cpu.cycles + sector_cycles() + seek;
    c.stat = 0x22;
    ack1(1000);
    sched(EV_CDROM, 1000);
}

static void command(uint8_t cmd) {
    uint8_t r[8];
    static int trace = -1;
    if (trace < 0) trace = getenv("RUGRATS_TRACE") != 0;
    if (trace) rt_logf("cd cmd %02x params %d [%02x %02x %02x] pos %u\n", cmd, c.nparam, c.param[0], c.param[1], c.param[2], c.pos);
    {   /* RUGRATS_XALOG=1: also the commands that start / stop streams, with the vblank and the caller */
        static int xl = -1;
        if (xl < 0) xl = getenv("RUGRATS_XALOG") != NULL;
        if (xl && (cmd == 0x02 || cmd == 0x0D || cmd == 0x1B || cmd == 0x06 || cmd == 0x09 || cmd == 0x0E)) {
            uint32_t hooks_frame(void);
            rt_logf("cdcmd %02x [%02x %02x %02x] vbl %u ra %08x last_loop %08x\n", cmd, c.param[0], c.param[1],
                    c.param[2], hooks_frame(), cpu.r[31], cpu.last_loop);
            if (cmd == 0x0D || cmd == 0x09) { /* likely return addresses on the stack */
                char b[512]; int n = 0;
                for (uint32_t a = cpu.r[29]; a < cpu.r[29] + 0x300 && n < 480; a += 4) {
                    uint32_t v = mem_r32(a);
                    if (v >= 0x80010000u && v < 0x800B6000u && (v & 3) == 0) n += snprintf(b + n, sizeof b - n, " %08x", v);
                }
                rt_logf("  stack%s\n", b);
            }
        }
    }
    c.busy = 0;
    switch (cmd) {
    case 0x01: ack1(1000); break; /* Getstat */
    case 0x02: /* Setloc */
        c.setloc = (uint32_t)(bcd(c.param[0]) * 60 * 75 + bcd(c.param[1]) * 75 + bcd(c.param[2])) - 150;
        c.setloc_pending = 1;
        ack1(1000);
        break;
    case 0x03: /* Play (CD-DA): no audio tracks on this disc */
        c.stat = 0x82; ack1(1000); break;
    case 0x06: case 0x1B: start_read(); break; /* ReadN / ReadS */
    case 0x07: c.stat = 0x02; ack1(1000); r[0] = c.stat; queue_irq(2, r, 1, 20000); break;
    case 0x08: c.reading = 0; ack1(1000); c.stat = 0x00; r[0] = c.stat; queue_irq(2, r, 1, 20000); break;
    case 0x09: /* Pause */
        ack1(1000);
        c.reading = 0;
        c.stat = 0x02;
        r[0] = c.stat;
        queue_irq(2, r, 1, 20000);
        break;
    case 0x0A: /* Init */
        c.mode = 0; c.reading = 0; c.stat = 0x02;
        ack1(1000);
        r[0] = c.stat;
        queue_irq(2, r, 1, 30000);
        break;
    case 0x0B: c.muted = 1; ack1(1000); break;
    case 0x0C: c.muted = 0; ack1(1000); break;
    case 0x0D: c.filter_file = c.param[0]; c.filter_chan = c.param[1]; ack1(1000); break;
    case 0x0E: c.mode = c.param[0]; ack1(1000); break;
    case 0x0F: r[0] = c.stat; r[1] = c.mode; r[2] = 0; r[3] = c.filter_file; r[4] = c.filter_chan; queue_irq(3, r, 5, 1000); break;
    case 0x10: memcpy(r, c.sector + 12, 8); queue_irq(3, r, 8, 1000); break; /* GetlocL */
    case 0x11: { /* GetlocP */
        uint32_t l = c.pos + 150;
        uint32_t rel = c.pos;
        r[0] = 1; r[1] = 1;
        r[2] = (uint8_t)tobcd(rel / 4500); r[3] = (uint8_t)tobcd((rel / 75) % 60); r[4] = (uint8_t)tobcd(rel % 75);
        r[5] = (uint8_t)tobcd(l / 4500); r[6] = (uint8_t)tobcd((l / 75) % 60); r[7] = (uint8_t)tobcd(l % 75);
        queue_irq(3, r, 8, 1000);
        break;
    }
    case 0x13: r[0] = c.stat; r[1] = 1; r[2] = 1; queue_irq(3, r, 3, 1000); break; /* GetTN */
    case 0x14: { /* GetTD */
        uint32_t l = (c.param[0] == 0) ? disc_sectors + 150 : 150;
        r[0] = c.stat; r[1] = (uint8_t)tobcd(l / 4500); r[2] = (uint8_t)tobcd((l / 75) % 60);
        queue_irq(3, r, 3, 1000);
        break;
    }
    case 0x15: case 0x16: /* SeekL / SeekP */
        if (c.setloc_pending) { c.pos = c.setloc; c.setloc_pending = 0; }
        c.reading = 0;
        c.stat = 0x02;
        ack1(1000);
        r[0] = c.stat;
        queue_irq(2, r, 1, 30000);
        break;
    case 0x19: /* Test */
        if (c.param[0] == 0x20) { r[0] = 0x94; r[1] = 0x09; r[2] = 0x19; r[3] = 0xC0; queue_irq(3, r, 4, 1000); }
        else ack1(1000);
        break;
    case 0x1A: /* GetID: licensed NTSC-U */
        ack1(1000);
        r[0] = 0x02; r[1] = 0x00; r[2] = 0x20; r[3] = 0x00; r[4] = 'S'; r[5] = 'C'; r[6] = 'E'; r[7] = 'A';
        queue_irq(2, r, 8, 30000);
        break;
    case 0x1E: ack1(1000); r[0] = c.stat; queue_irq(2, r, 1, 40000); break; /* ReadTOC */
    default:
        rt_logf("cd: unknown command %02x\n", cmd);
        r[0] = c.stat | 1; r[1] = 0x40;
        queue_irq(5, r, 2, 1000);
        break;
    }
    c.nparam = 0;
}

uint8_t cd_read(int reg) {
    switch (reg) {
    case 0: {
        uint8_t s = (uint8_t)c.index;
        if (c.nparam == 0) s |= 0x08;
        if (c.nparam < 16) s |= 0x10;
        if (c.rpos < c.nresp) s |= 0x20;
        if (c.dpos < c.ndata) s |= 0x40;
        if (c.busy) s |= 0x80;
        return s;
    }
    case 1: return c.rpos < c.nresp ? c.resp[c.rpos++] : 0;
    case 2: return c.dpos < c.ndata ? c.data[c.dpos++] : 0;
    case 3: return (c.index & 1) ? (c.iflag | 0xE0) : (c.ie | 0xE0);
    }
    return 0;
}

void cd_write(int reg, uint8_t v) {
    static int trace = -1;
    if (trace < 0) trace = getenv("RUGRATS_TRACE") && getenv("RUGRATS_TRACE")[0] == '2';
    if (trace) rt_logf("cd w idx%d reg%d = %02x (iflag %02x ie %02x nq %d)\n", c.index, reg, v, c.iflag, c.ie, c.nq);
    if (reg == 0) { c.index = v & 3; return; }
    switch ((c.index << 2) | reg) {
    case 0x01: c.busy = 1; command(v); break;
    case 0x02: if (c.nparam < 16) c.param[c.nparam++] = v; break;
    case 0x03: /* request */
        if (v & 0x80) {
            if (c.sector_ready || c.ndata == 0) {
                if (c.mode & 0x20) { memcpy(c.data, c.sector + 12, 0x924); c.ndata = 0x924; }
                else { memcpy(c.data, c.sector + 24, 0x800); c.ndata = 0x800; }
                c.dpos = 0;
                c.sector_ready = 0;
            }
        } else {
            c.ndata = c.dpos = 0;
        }
        break;
    case 0x05: break; /* sound map data out */
    case 0x06: /* interrupt enable: the IRQ line is level-triggered */
        c.ie = v & 0x1F;
        if (c.ie & c.iflag & 7) irq_raise(IRQ_CDROM);
        break;
    case 0x07: /* ack */
        c.iflag &= ~(v & 0x1F);
        if (v & 0x40) c.nparam = 0;
        if (!(c.iflag & 7)) {
            c.nresp = c.rpos = 0;
            if (c.nq) sched(EV_CDROM, c.q[0].delay);
        }
        break;
    case 0x09: break; /* sound map coding info */
    case 0x0A: c.vol_ll = v; break;
    case 0x0B: c.vol_lr = v; break;
    case 0x0D: c.vol_rr = v; break;
    case 0x0E: c.vol_rl = v; break;
    case 0x0F: break; /* apply volume */
    }
}

uint32_t cd_dma_read(void) {
    uint32_t w = 0;
    for (int i = 0; i < 4; i++) w |= (uint32_t)(c.dpos < c.ndata ? c.data[c.dpos++] : 0) << (i * 8);
    return w;
}

/* ---- save state (savestate.c) ---------------------------------------- */
#include "savestate.h"
void cd_state(StateIO *s) {
    st_prefix(s, "cdrom");
    ST(s, c.index); ST(s, c.param); ST(s, c.nparam); ST(s, c.resp); ST(s, c.nresp); ST(s, c.rpos);
    ST(s, c.ie); ST(s, c.iflag); ST(s, c.stat); ST(s, c.mode); ST(s, c.setloc); ST(s, c.pos); ST(s, c.setloc_pending);
    ST(s, c.reading); ST(s, c.seeking); ST(s, c.sector); ST(s, c.data); ST(s, c.ndata); ST(s, c.dpos);
    ST(s, c.sector_ready); ST(s, c.filter_file); ST(s, c.filter_chan); ST(s, c.muted); ST(s, c.q); ST(s, c.nq);
    ST(s, c.busy); ST(s, c.next_read); ST(s, c.vol_ll); ST(s, c.vol_lr); ST(s, c.vol_rl); ST(s, c.vol_rr);
    ST(s, xa_prev);
}
