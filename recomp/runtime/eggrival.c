/* Angelica in Egg Hunt (2026-12-15, a player's idea: the stage is a contest against her, yet she is only in the
   cutscenes). Option opt.egg_angelica (F1 Enhancements, ini [game] egg_angelica, RUGRATS_EGGANGELICA=0/1).

   Egg Hunt (db 18) already has Angelica loaded for its cutscenes (script id 0x258, parked in room 255). During the round
   she runs around the ground floor here, goes to the eggs, bends down and takes them: a real contest (2026-12-15, user).
   - Each round has 35 eggs (model id 0x1f0) on 35 of 66 places. Six of those are on high furniture (y about -430): she
     can't reach them, they are the player's. The gold bonus egg (id 1219) is the player's too.
   - Taking one = the game's own pickup 800514b0 with the item's type (+169) blanked: sparkles and removal, but no count,
     sound or end-of-round check for the player (er_take).
   - Both counters count up: the player's (text object player+544) at the left, hers at the right, built like the game's
     (8008f8f4 = picture, 80090004 = text + picture). Off / original: the player's counts down from 35.
   - The round ends when no egg is left (stage clock 0x800C4430 = 1, the game's own "end now") or when the time is up.
     Then 800797ec compares player+425 with the goal 0x800E2744: the goal is swapped for that call so that more eggs
     than Angelica = won, the same or fewer = lost (rt_hook_800797ec).
   - Switched off in a round in which she has eggs already: the contest goes on until that round ends.
   She has no collision.

   Animations: Egg Hunt holds none for her, so they are read from the player's own disc, from her level (db 5,
   DB05ANM / FRM / ROT.BIN). Animation id -> the game's static tables in the EXE: row s16 0x800B9E40[id] -> four s16
   slots 0x800BAB6C[row * 4], one per track (legs, right arm, left arm, upper body). ANM[slot] = {u16 first frame, u16 count};
   FRM 8 bytes = {u16, u16 duration (x 5 ticks), u16 first rotation, u16 count}; ROT 8 bytes = x:14, y:14, flags:4 |
   z:14, w:13, bone:5 (signed, 4096 = 1; flag 2 = a vertical root offset, not used: her feet are put on the floor
   instead). Used: 0 idle, 3 + 4 walk (one step each), 0xd reach down to the floor. Standing up with the egg = the idle
   with the arms of 0xd's third frame (both hands in front of her). Her object's position is the hip joint (the draw
   ignores the root part's own offset), so walking / idle keep it ER_HIP over the floor and only the bending lowers it.

   Route: er_node[] = a graph over the floor (made offline from the level's floors, walls and furniture, 384 units of
   clearance): the first ER_NSTOP nodes are where she stands to take an egg; which egg is read from the loaded
   level (er_egg: the one this stop is the nearest to); see[] = the nodes in a straight clear line. Shortest path over it, avoiding the player where possible.
   The ending's cutscene gets her back as the game left her (eggrival_release). RUGRATS_EGGANGLOG=1 logs,
   RUGRATS_EGGANGSTART=<stop> = where she starts, taking that egg at once (tests). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "hw.h"
#include "cpu.h"
#include "savestate.h"

#define ER_NSTOP 60
#define ER_NNODE 85
static const struct { int32_t x, z; uint64_t see[2]; } er_node[ER_NNODE] = {
    { 8896, 3520, { 0x20000000001d0800ull, 0x0000000000000002ull } },
    { 7488, 12608, { 0x0000000000190c80ull, 0x0000000000000818ull } },
    { 39488, 16320, { 0x000e000000000000ull, 0x0000000000000200ull } },
    { 1344, 21696, { 0x0000000000040480ull, 0x0000000000000808ull } },
    { 10944, 21696, { 0x0000000000001d00ull, 0x0000000000000000ull } },
    { 5440, 19904, { 0x0000000000102040ull, 0x0000000000000810ull } },
    { 7488, 19904, { 0x0000000000002020ull, 0x0000000000000000ull } },
    { 1216, 14016, { 0x000000000000080aull, 0x0000000000000898ull } },
    { 10560, 14656, { 0x0000002000000010ull, 0x0000000000000080ull } },
    { 39232, 12096, { 0x0000000400000000ull, 0x0000000000010000ull } },
    { 1728, 10048, { 0x000000000004001aull, 0x0000000000000810ull } },
    { 10944, 8384, { 0x0000000000000093ull, 0x0000000000000818ull } },
    { 1344, 5312, { 0x0000000000404010ull, 0x0000000000000032ull } },
    { 4928, 22720, { 0x0000000000000060ull, 0x0000000000000000ull } },
    { 1216, 704, { 0x2000000000599000ull, 0x0000000000000010ull } },
    { 5952, 1728, { 0x20000000001f4000ull, 0x0000000000000002ull } },
    { 11072, 704, { 0x200000000006c003ull, 0x0000000000000002ull } },
    { 1856, -4800, { 0x2000000001158000ull, 0x0000000000000002ull } },
    { 2752, -9408, { 0x2000000000138409ull, 0x0000000000000002ull } },
    { 10944, -8384, { 0x300000000010c003ull, 0x0000000000000100ull } },
    { 11072, -3776, { 0x20000000000ec023ull, 0x0000000000000002ull } },
    { 14656, -2240, { 0x9000000007c00000ull, 0x0000000000000100ull } },
    { 14656, -8000, { 0xb000000004205000ull, 0x0000000000000100ull } },
    { 18496, -9664, { 0x900000000e200000ull, 0x0000000000000100ull } },
    { 23872, -8896, { 0x900000000e220000ull, 0x0000000000000140ull } },
    { 26944, -6336, { 0x9000000005a00000ull, 0x0000000000000140ull } },
    { 27840, -1728, { 0x900000000be00000ull, 0x0000000000000140ull } },
    { 30016, 3904, { 0xc000c80005800000ull, 0x0000000000004200ull } },
    { 32448, -2880, { 0x08000000a0000000ull, 0x0000000000000001ull } },
    { 32576, -6848, { 0x08000000d0000000ull, 0x0000000000020001ull } },
    { 41152, -6336, { 0x08000000a0000000ull, 0x0000000000100001ull } },
    { 38720, -9536, { 0x0800000070000000ull, 0x0000000000100001ull } },
    { 38592, -192, { 0x0000000200000000ull, 0x0000000000064040ull } },
    { 34496, 2368, { 0x0800000100000000ull, 0x0000000000044040ull } },
    { 34752, 12224, { 0x0000000800000200ull, 0x0000000000010000ull } },
    { 37568, 6464, { 0x0000000400000000ull, 0x0000000000030000ull } },
    { 14656, 21696, { 0x4000ac6000000000ull, 0x0000000000000000ull } },
    { 19648, 21824, { 0x000001d000000100ull, 0x0000000000000080ull } },
    { 17216, 16576, { 0x00086db000000000ull, 0x0000000000002290ull } },
    { 15168, 12096, { 0x4001036000000000ull, 0x0000000000000000ull } },
    { 13888, 8256, { 0x0000a2e000000000ull, 0x0000000000002000ull } },
    { 19648, 9024, { 0x4000b18000000000ull, 0x0000000000002200ull } },
    { 20928, 11840, { 0x4001f85000000000ull, 0x0000000000002200ull } },
    { 23872, 17728, { 0x4001e45008000000ull, 0x0000000000002290ull } },
    { 31424, 19264, { 0x4001660000000000ull, 0x0000000000002200ull } },
    { 22208, 9024, { 0x40029f5000000000ull, 0x0000000000002200ull } },
    { 28096, 7232, { 0x40009c4008000000ull, 0x0000000000002200ull } },
    { 29888, 9920, { 0x40006f1008000000ull, 0x0000000000002280ull } },
    { 31424, 15168, { 0x40001c8000000000ull, 0x0000000000000200ull } },
    { 35008, 18752, { 0x0404200000000004ull, 0x0000000000000000ull } },
    { 35520, 16192, { 0x000a000000000004ull, 0x0000000000080000ull } },
    { 38720, 18240, { 0x0404004000000004ull, 0x0000000000001210ull } },
    { 42816, 7488, { 0x0760000000000000ull, 0x0000000000081404ull } },
    { 42688, 14656, { 0x0750000000000000ull, 0x0000000000081404ull } },
    { 45760, 18240, { 0x0730000000000000ull, 0x0000000000081404ull } },
    { 50496, 19648, { 0x0000000000000000ull, 0x0000000000080000ull } },
    { 50368, 7488, { 0x0070000000000000ull, 0x0000000000001404ull } },
    { 50496, 10432, { 0x0470000000000000ull, 0x0000000000001404ull } },
    { 50880, 14144, { 0x027a000000000000ull, 0x0000000000001404ull } },
    { 34624, -9664, { 0x00000002f0000000ull, 0x0000000000100001ull } },
    { 18880, -3008, { 0x8000000007e80000ull, 0x0000000000004100ull } },
    { 7104, -2624, { 0x00000000005fc001ull, 0x0000000000000002ull } },
    { 26176, 13760, { 0x0001fe9008000000ull, 0x0000000000006200ull } },
    { 22464, -4928, { 0x100000000fe00000ull, 0x0000000000000102ull } },
    { 36288, -5696, { 0x08000000f0000000ull, 0x0000000000000000ull } },
    { 5824, -7232, { 0xa000000000179001ull, 0x0000000000000000ull } },
    { 45632, 11328, { 0x0770000000000000ull, 0x0000000000081400ull } },
    { 960, 17856, { 0x000000000000088aull, 0x0000000000000800ull } },
    { 5184, 15552, { 0x0008084000005ca2ull, 0x0000000000000a80ull } },
    { 5440, 5824, { 0x0000000000001000ull, 0x0000000000000000ull } },
    { 26816, 1728, { 0x0000000307000000ull, 0x0000000000044000ull } },
    { 13376, 17600, { 0x0000886000000180ull, 0x0000000000002210ull } },
    { 22976, -1216, { 0x9000000007e80000ull, 0x0000000000000000ull } },
    { 27584, 17728, { 0x4009fe4008000004ull, 0x0000000000002090ull } },
    { 46656, 7360, { 0x0770000000000000ull, 0x0000000000001004ull } },
    { 5824, 9408, { 0x0000000000000caaull, 0x0000000000000018ull } },
    { 47040, 14784, { 0x0778000000000000ull, 0x0000000000080404ull } },
    { 25664, 10176, { 0x4000ff4000000000ull, 0x0000000000000280ull } },
    { 31040, 448, { 0x5000000308000000ull, 0x0000000000040040ull } },
    { 41408, -2624, { 0x0000000000000000ull, 0x0000000000100000ull } },
    { 36416, 9664, { 0x0000000c00000200ull, 0x0000000000020000ull } },
    { 36416, 2880, { 0x0000000920000000ull, 0x0000000000050000ull } },
    { 36032, 2624, { 0x0000000300000000ull, 0x0000000000024040ull } },
    { 48832, 18496, { 0x00f4000000000000ull, 0x0000000000001004ull } },
    { 41408, -4800, { 0x08000000c0000000ull, 0x0000000000008000ull } },
};

int cd_disc_read(uint32_t lba, uint8_t *out);
int hooks_cutscene_running(void);
uint32_t hooks_frame(void);
extern const unsigned char game_exe[];
void f_800461f4(void); void f_8004a218(void); void f_8002b240(void);
void f_800514b0(void); void f_8008f8f4(void); void f_80090004(void); void f_8008ff24(void);

#define ER_DB      18u
#define ER_ID      0x258u
#define ER_FLOOR   1024.0      /* floor height of the whole ground floor */
#define ER_HIP     471.0       /* hip joint over the floor, standing */
#define ER_REST    230         /* ticks she stands after an egg, at least (+ up to 200): her pace. With this about 5 s an
                                  egg on average; the original needs 4.9 s (35 in 170 s) */
#define ER_LOW     600.0       /* eggs on the floor are below this (y goes down), those on low furniture above */
#define ER_HIGH    0.0         /* eggs above this are out of her reach */
#define ER_REACH   500.0       /* farthest an egg can be from its stop */
#define ER_SPEED   17.0        /* units per tick (1/300 s): her own walking speed (obj+0x184) */
#define ER_TURN    (4096 / 150.0)  /* yaw per tick (4096 = 360 degrees): a full turn in 0.5 s */
#define ER_NBONE   24
#define PLAYER     0x800E2B48u
#define P_COUNT    (PLAYER + 425)     /* eggs the player has */
#define P_HUD      (PLAYER + 544)     /* the player's counter (text object) */
#define GOAL       0x800E2744u        /* eggs in the round */
#define CLOCK      0x800C4430u
#define EGG_ID     0x1f0u
#define HUD_X      192                /* counters: left and right of the middle */
#define PI         3.14159265358979

/* ---- animations from the disc --------------------------------------------------------------------------------- */
enum { AN_IDLE, AN_WALK1, AN_WALK2, AN_PICK, AN_N };
static const uint8_t an_id[AN_N] = { 0, 3, 4, 0xd };
typedef struct { double at, dur; uint32_t has; float q[ER_NBONE][4]; } ErFrame;   /* at = start, ticks */
typedef struct { int n; double len; ErFrame f[12]; } ErTrack;
static ErTrack er_an[AN_N][4];
static int er_ok;              /* 0 = not loaded yet, 1 loaded, -1 failed */
static int er_lg;

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static int sxn(uint32_t v, int bits) { v &= (1u << bits) - 1; return v >> (bits - 1) & 1 ? (int)v - (1 << bits) : (int)v; }
static const uint8_t *exe_at(uint32_t a) { return game_exe + 0x800 + (a - 0x80010000u); }
static uint8_t *disc_file(uint32_t id, uint32_t *size) {   /* file id -> the game's own table {lba, size} */
    const uint8_t *e = exe_at(0x800B2C40u + id * 8);
    const uint32_t lba = rd32(e), n = rd32(e + 4);
    if (!lba || !n || n > (1u << 20)) return NULL;
    uint8_t *b = malloc(n + 2352), sec[2352];
    if (!b) return NULL;
    for (uint32_t o = 0, s = 0; o < n; o += 2048, s++) {
        if (!cd_disc_read(lba + s, sec)) { free(b); return NULL; }
        memcpy(b + o, sec + 24, n - o < 2048 ? n - o : 2048);
    }
    *size = n;
    return b;
}
static int er_load(void) {
    if (er_ok) return er_ok > 0;
    er_ok = -1;
    uint32_t na = 0, nf = 0, nr = 0;
    uint8_t *A = disc_file(5 + 274, &na), *F = disc_file(5 + 306, &nf), *R = disc_file(5 + 338, &nr);
    int good = A && F && R;
    for (int a = 0; good && a < AN_N; a++) {
        const int row = (int16_t)rd16(exe_at(0x800B9E40u + 2u * an_id[a]));
        for (int t = 0; good && t < 4; t++) {
            const int slot = (int16_t)rd16(exe_at(0x800BAB6Cu + 8u * (uint32_t)row + 2u * (uint32_t)t));
            ErTrack *T = &er_an[a][t];
            if (slot < 0 || (uint32_t)slot * 4 + 4 > na) { good = 0; break; }
            const uint32_t f0 = rd16(A + slot * 4), n = rd16(A + slot * 4 + 2);
            if (f0 == 0xffff || !n || n > 12 || (f0 + n) * 8 > nf) { good = 0; break; }
            T->n = (int)n; T->len = 0;
            for (uint32_t i = 0; good && i < n; i++) {
                const uint8_t *p = F + (f0 + i) * 8;
                ErFrame *f = &T->f[i];
                const uint32_t r0 = rd16(p + 4), rn = rd16(p + 6);
                f->at = T->len; f->dur = rd16(p + 2) * 5.0; f->has = 0;
                if (f->dur < 1) f->dur = 1;
                T->len += f->dur;
                if ((r0 + rn) * 8 > nr) { good = 0; break; }
                for (uint32_t r = r0; r < r0 + rn; r++) {
                    const uint32_t w0 = rd32(R + r * 8), w1 = rd32(R + r * 8 + 4), b = w1 >> 27;
                    if (w0 >> 28 & 2 || b >= ER_NBONE) continue;
                    f->has |= 1u << b;
                    f->q[b][0] = (float)sxn(w0, 14); f->q[b][1] = (float)sxn(w0 >> 14, 14);
                    f->q[b][2] = (float)sxn(w1, 14); f->q[b][3] = (float)sxn(w1 >> 14, 13);
                }
            }
        }
    }
    free(A); free(F); free(R);
    er_ok = good ? 1 : -1;
    rt_logf("eggrival: Angelica's animations %s\n", good ? "loaded from the disc (db 5)" : "NOT found, feature off");
    return good;
}

/* ---- state (in save states) ------------------------------------------------------------------------------------- */
enum { M_OFF, M_WALK, M_TURN, M_PICK, M_SHOW, M_LOOK };
static struct {
    int32_t mode, stop, npath, ipath, pn, shown;
    int32_t path[ER_NNODE], past[12];
    uint32_t rng;
    double x, z, yaw, speed, t, anim, blend, wait, crouch;   /* t = ticks in this mode, anim = animation clock */
    float from[ER_NBONE][4], cur[ER_NBONE][4];       /* pose blended from / last pose */
    int32_t opos[3]; uint16_t orot[3]; int32_t oq[40][4];   /* as the game parked her */
    int32_t count, taken, left;      /* her eggs; the one of this stop is taken; the player's counter shows the count */
    uint32_t hud, spr[6];            /* her counter (text object); the egg in her hands: +0xac picture .. */
    double efrom[3], eggt;           /* where it was, ticks since she took it */
} er;                                /* saved as "eggrival.contest" (the first version's "er" had another layout) */
static uint32_t er_obj;             /* placed this frame (0 = none) */
static double er_hand[3];           /* between her hands, world */

static uint32_t er_rand(void) { uint32_t x = er.rng ? er.rng : 0x1234567u; x ^= x << 13; x ^= x >> 17; x ^= x << 5; return er.rng = x; }
static uint32_t er_call(void (*fn)(void), uint32_t ra, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    cpu.r[4] = a0; cpu.r[5] = a1; cpu.r[6] = a2; cpu.r[7] = a3; cpu.r[31] = ra;
    fn();
    return cpu.r[2];
}
static int er_on(void) {
    static int env = -2;
    if (env == -2) {
        const char *e = getenv("RUGRATS_EGGANGELICA"); env = e ? atoi(e) != 0 : -1;
        er_lg = getenv("RUGRATS_EGGANGLOG") != NULL;
    }
    return env >= 0 ? env : opt.egg_angelica;
}
static uint32_t er_find(void) {
    const uint32_t o = er_call(f_800461f4, 0x80073c68u, ER_ID, 0, 0, 0);
    return o && o != PLAYER && mem_r8(o + 0xa6) == 1 && mem_r32(o + 0x154) ? o : 0;
}
static int er_nparts(uint32_t skel) { const int n = (int16_t)mem_r16(skel); return n < 1 ? 0 : n > 40 ? 40 : n; }

/* ---- route ------------------------------------------------------------------------------------------------------ */
static double er_dist(double ax, double az, double bx, double bz) { return sqrt((ax - bx) * (ax - bx) + (az - bz) * (az - bz)); }
static double er_segdist(double ax, double az, double bx, double bz, double px, double pz) {
    const double dx = bx - ax, dz = bz - az, l = dx * dx + dz * dz;
    double u = l > 0 ? ((px - ax) * dx + (pz - az) * dz) / l : 0;
    u = u < 0 ? 0 : u > 1 ? 1 : u;
    return er_dist(ax + dx * u, az + dz * u, px, pz);
}
static void er_dijkstra(int src, double *d, int *prev) {
    const double px = (int32_t)mem_r32(PLAYER + 0x18), pz = (int32_t)mem_r32(PLAYER + 0x20);
    uint8_t done[ER_NNODE] = { 0 };
    for (int i = 0; i < ER_NNODE; i++) { d[i] = 1e18; prev[i] = -1; }
    d[src] = 0;
    for (;;) {
        int u = -1;
        for (int i = 0; i < ER_NNODE; i++) if (!done[i] && d[i] < 1e17 && (u < 0 || d[i] < d[u])) u = i;
        if (u < 0) return;
        done[u] = 1;
        for (int v = 0; v < ER_NNODE; v++) {
            if (!(er_node[u].see[v >> 6] >> (v & 63) & 1)) continue;
            double w = er_dist(er_node[u].x, er_node[u].z, er_node[v].x, er_node[v].z);
            if (er_segdist(er_node[u].x, er_node[u].z, er_node[v].x, er_node[v].z, px, pz) < 700) w += 20000;
            if (d[u] + w < d[v]) { d[v] = d[u] + w; prev[v] = u; }
        }
    }
}
/* ---- eggs ------------------------------------------------------------------------------------------------------- */
/* where she stands for this egg: the nearest stop (-1 = out of her reach: on high furniture, or no stop near it) */
static int er_stop_of(uint32_t egg) {
    const double x = (int32_t)mem_r32(egg + 0x18), z = (int32_t)mem_r32(egg + 0x20);
    int best = -1; double bd = ER_REACH;
    if ((int32_t)mem_r32(egg + 0x1c) < ER_HIGH) return -1;
    for (int s = 0; s < ER_NSTOP; s++) {
        const double d = er_dist(er_node[s].x, er_node[s].z, x, z);
        if (d < bd) { bd = d; best = s; }
    }
    return best;
}
/* the egg at stop s (0 = none, s < 0: any egg, *n = how many are left) */
static uint32_t er_egg(int s, int *n) {
    const uint32_t tbl = mem_r32(0x800C4A8Cu);
    const int nrooms = (int)mem_r32(0x800C4A9Cu);
    uint32_t hit = 0;
    for (int r = 0; tbl && r < nrooms && r < 128; r++) {
        int g = 0;
        for (uint32_t nd = mem_r32(tbl + (uint32_t)r * 0x70 + 0x48); nd && g < 512; nd = mem_r32(nd + 4), g++) {
            const uint32_t e = mem_r32(nd + 8);
            if (!e || mem_r16(e + 150) != EGG_ID || mem_r32(e + 0x40) != 0x800324a0u) continue;
            if (n) (*n)++;
            if (s < 0 || er_stop_of(e) == s) {
                hit = e;
                if (!n) return e;
            }
        }
    }
    return hit;
}
static void er_take(uint32_t egg) {
    if (!mem_r32(CLOCK)) return;                        /* the round is over (fading out) */
    for (int k = 0; k < 3; k++) er.efrom[k] = (int32_t)mem_r32(egg + 0x18 + k * 4);
    for (int k = 0; k < 6; k++) er.spr[k] = mem_r32(egg + 0xac + k * 4);
    const uint8_t type = mem_r8(egg + 169);
    mem_w8(egg + 169, 0);
    cpu.r[29] -= 64;                                    /* it stores its argument in the caller's frame */
    er_call(f_800514b0, 0x80048aa0u, egg, 0, 0, 0);
    cpu.r[29] += 64;
    mem_w8(egg + 169, type);
    er.taken = 1; er.eggt = 0; er.count++;
    if (er_lg) rt_logf("eggrival: took egg %d (player %d) at %.0f %.0f %.0f, hands %.0f %.0f %.0f\n", er.count, mem_r8(P_COUNT),
        er.efrom[0], er.efrom[1], er.efrom[2], er_hand[0], er_hand[1], er_hand[2]);
}

/* from node `src` (she is on it, or walks back to it first) to the next egg: a near one, with some luck. None left that
   she can reach: around the house, to a place she hasn't been to lately */
static void er_plan(int src) {
    double d[ER_NNODE]; int prev[ER_NNODE];
    er_dijkstra(src, d, prev);
    int best = -1, hunt = 0; double bs = 1e18;
    for (int s = 0; s < ER_NSTOP; s++) {
        if (d[s] > 1e17 || !er_egg(s, NULL)) continue;
        const double score = d[s] + er_rand() % 3000;
        if (score < bs) { bs = score; best = s; hunt = 1; }
    }
    for (int s = 0; s < ER_NSTOP && !hunt; s++) {
        if (s == src || d[s] > 1e17) continue;
        double score = fabs(d[s] - 9000) + er_rand() % 7000;
        for (int k = 0; k < 12; k++) if (er.past[k] == s + 1) score += 30000 - 2000 * k;
        if (score < bs) { bs = score; best = s; }
    }
    if (best < 0) best = src < ER_NSTOP ? src : 0;
    er.stop = best; er.npath = 0; er.taken = 0;
    int rev[ER_NNODE], n = 0;
    for (int v = best; v >= 0 && n < ER_NNODE; v = prev[v]) rev[n++] = v;
    while (n) er.path[er.npath++] = rev[--n];
    er.ipath = 0;
    er.pn = hunt;                                       /* 1 = there is an egg at the end */
    memmove(er.past + 1, er.past, sizeof er.past - sizeof er.past[0]);
    er.past[0] = best + 1;
    if (er_lg) rt_logf("eggrival: from node %d to stop %d (%d %d)%s, %d nodes, %.0f units\n", src, best, er_node[best].x, er_node[best].z, hunt ? "" : " no egg", er.npath, d[best]);
}
/* on her way and the egg is gone (the player took it): another one, from the nearer end of this stretch */
static void er_replan(void) {
    const int b = er.path[er.ipath], a = er.ipath > 0 ? er.path[er.ipath - 1] : b;
    er_plan(er_dist(er.x, er.z, er_node[a].x, er_node[a].z) < er_dist(er.x, er.z, er_node[b].x, er_node[b].z) ? a : b);
}
static void er_mode(int m) {
    if (er_lg && m != er.mode) rt_logf("eggrival: mode %d -> %d at %.0f %.0f\n", er.mode, m, er.x, er.z);
    memcpy(er.from, er.cur, sizeof er.from);
    er.mode = m; er.t = 0; er.blend = 0; er.wait = 0;
    if (m != M_TURN && m != M_SHOW) er.anim = 0;
}
static double er_wrap(double a) { a = fmod(a, 4096); return a > 2048 ? a - 4096 : a < -2048 ? a + 4096 : a; }
static double er_turn(double want, double ticks) {   /* returns what is left to turn */
    const double d = er_wrap(want - er.yaw), m = ER_TURN * ticks;
    er.yaw = er_wrap(er.yaw + (d > m ? m : d < -m ? -m : d));
    return fabs(er_wrap(want - er.yaw));
}

/* ---- pose --------------------------------------------------------------------------------------------------------- */
static void q_lerp(const float a[4], const float b[4], double u, float o[4]) {
    const double s = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3] < 0 ? -1 : 1;
    double q[4], l = 0;
    for (int k = 0; k < 4; k++) { q[k] = s * a[k] + (b[k] - s * a[k]) * u; l += q[k] * q[k]; }
    l = l > 0 ? 4096 / sqrt(l) : 0;
    for (int k = 0; k < 4; k++) o[k] = (float)(q[k] * l);
}
/* the pose of animation a at clock t; next = the animation that follows its last frame (itself = loop, -1 = hold) */
static void er_sample(int a, double t, int next, float out[ER_NBONE][4]) {
    for (int tr = 0; tr < 4; tr++) {
        const ErTrack *T = &er_an[a][tr];
        int i = 0;
        while (i < T->n - 1 && t >= T->f[i + 1].at) i++;
        const ErFrame *f = &T->f[i], *g = i + 1 < T->n ? f + 1 : next >= 0 ? &er_an[next][tr].f[0] : f;
        double u = (t - f->at) / f->dur;
        u = u < 0 ? 0 : u > 1 ? 1 : u;
        for (int b = 0; b < ER_NBONE; b++)
            if (f->has >> b & 1) q_lerp(f->q[b], g->has >> b & 1 ? g->q[b] : f->q[b], u, out[b]);
    }
}
/* write the pose and place her: feet on the floor (lowest vertex of both feet), hands -> er_hand */
static void er_place(uint32_t obj) {
    const uint32_t skel = mem_r32(obj + 0x154);
    const int n = er_nparts(skel);
    double W[41][9], J[41][3];       /* by depth: world matrix and joint of the last part at that depth */
    double low = -1e9, hand[2][3] = { { 0 } };
    uint8_t bone[40];
    memset(bone, 0xff, sizeof bone);
    for (int b = 0; b < ER_NBONE; b++) { const int s = mem_r8(skel + 0x14 + b); if (s < n) bone[s] = (uint8_t)b; }
    for (int s = 0; s < n; s++) {
        const uint32_t p = skel + 0x34 + (uint32_t)s * 40;
        const int b = bone[s];
        if (b != 0xff && (er_an[AN_IDLE][0].f[0].has | er_an[AN_IDLE][1].f[0].has | er_an[AN_IDLE][2].f[0].has | er_an[AN_IDLE][3].f[0].has) >> b & 1)
            for (int k = 0; k < 4; k++) mem_w32(p + 4 + k * 4, (uint32_t)(int32_t)lround(er.cur[b][k]));
        double q[4], o[3];
        for (int k = 0; k < 4; k++) q[k] = (int32_t)mem_r32(p + 4 + k * 4) / 4096.0;
        for (int k = 0; k < 3; k++) o[k] = (int32_t)mem_r32(p + 0x14 + k * 4);
        const double x = q[0], y = q[1], z = q[2], w = q[3];
        /* stored rotation = transpose of the textbook quaternion matrix (posekit.py) */
        const double R[9] = { 1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w),
                              2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w),
                              2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y) };
        int dp = (int)(mem_r32(p) >> 16);
        if (dp > 40) dp = 40;
        if (s == 0 || dp == 0) { dp = s == 0 ? dp : 1; memcpy(W[dp], R, sizeof R); memset(J[dp], 0, sizeof J[dp]); }
        else {
            const double *P = W[dp - 1], *pj = J[dp - 1];
            double m[9], j[3];
            for (int i = 0; i < 3; i++) {
                j[i] = pj[i] + P[i * 3] * o[0] + P[i * 3 + 1] * o[1] + P[i * 3 + 2] * o[2];
                for (int c = 0; c < 3; c++) m[i * 3 + c] = P[i * 3] * R[c] + P[i * 3 + 1] * R[3 + c] + P[i * 3 + 2] * R[6 + c];
            }
            memcpy(W[dp], m, sizeof m); memcpy(J[dp], j, sizeof j);
        }
        if (b == 3 || b == 7) {
            const uint32_t mesh = mem_r32(p + 0x24);
            const uint32_t nv = mesh ? mem_r32(mesh + 0x10) & 0xffff : 0, vo = mesh ? mem_r32(mesh + 0x14) : 0;
            for (uint32_t v = 0; v < nv && v < 256; v++) {
                const double yy = J[dp][1] + W[dp][3] * (int16_t)mem_r16(vo + 8 * v) + W[dp][4] * (int16_t)mem_r16(vo + 8 * v + 2) +
                                  W[dp][5] * (int16_t)mem_r16(vo + 8 * v + 4);
                if (yy > low) low = yy;
            }
        }
        if (b == 12 || b == 15) memcpy(hand[b == 15], J[dp], sizeof hand[0]);
    }
    if (low < -1e8) low = ER_HIP;
    low = low * er.crouch + ER_HIP * (1 - er.crouch);   /* bending: feet stay on the floor; else the hips' height */
    const double y = ER_FLOOR - low, a = er.yaw * 2 * PI / 4096;
    const double h[3] = { (hand[0][0] + hand[1][0]) / 2, (hand[0][1] + hand[1][1]) / 2, (hand[0][2] + hand[1][2]) / 2 };
    er_hand[0] = er.x + h[0] * cos(a) + h[2] * sin(a);
    er_hand[1] = y + h[1];
    er_hand[2] = er.z - h[0] * sin(a) + h[2] * cos(a);
    const int32_t np[3] = { (int32_t)lround(er.x), (int32_t)lround(y), (int32_t)lround(er.z) };
    mem_w16(obj + 0x24, (uint16_t)((int)lround(er.yaw) & 0xfff)); mem_w16(obj + 0x26, 0); mem_w16(obj + 0x28, 0);
    int moved = 0;
    for (int k = 0; k < 3; k++) if ((int32_t)mem_r32(obj + 0x18 + k * 4) != np[k]) { mem_w32(obj + 0x18 + k * 4, (uint32_t)np[k]); moved = 1; }
    if (moved) er_call(f_8004a218, 0x80074030u, obj, 0, 0, 0);
    er_call(f_8002b240, 0x800740fcu, obj + 0x18, obj + 0x140, obj + 0x13c, obj + 0x8c);
    mem_w32(obj + 0x148, mem_r32(obj + 0x13c));
}

static double er_face(int s) {                          /* yaw toward the egg at stop s */
    const uint32_t e = er_egg(s, NULL);
    return e ? atan2((int32_t)mem_r32(e + 0x18) - er_node[s].x, (int32_t)mem_r32(e + 0x20) - er_node[s].z) * 4096 / (2 * PI) : er.yaw;
}

/* ---- behaviour ------------------------------------------------------------------------------------------------- */
static void er_start(uint32_t obj) {
    const uint32_t skel = mem_r32(obj + 0x154);
    const int n = er_nparts(skel);
    const int32_t count = er.count, left = er.left; const uint32_t hud = er.hud;   /* same round: keep the score */
    memset(&er, 0, sizeof er);
    er.count = count; er.left = left; er.hud = hud;
    for (int k = 0; k < 3; k++) { er.opos[k] = (int32_t)mem_r32(obj + 0x18 + k * 4); er.orot[k] = mem_r16(obj + 0x24 + k * 2); }
    for (int s = 0; s < n; s++) for (int k = 0; k < 4; k++) er.oq[s][k] = (int32_t)mem_r32(skel + 0x38 + (uint32_t)s * 40 + k * 4);
    er.rng = (hooks_frame() * 2654435761u) ^ 0x9E3779B9u;
    const double px = (int32_t)mem_r32(PLAYER + 0x18), pz = (int32_t)mem_r32(PLAYER + 0x20);
    int at = 0, test; double bd = -1;        /* out of sight: one of the far stops */
    for (int s = 0; s < ER_NSTOP; s++) {
        const double d = fmin(er_dist(er_node[s].x, er_node[s].z, px, pz), 24000) + er_rand() % 4000;
        if (d > bd) { bd = d; at = s; }
    }
    { const char *e = getenv("RUGRATS_EGGANGSTART"); test = e && atoi(e) >= 0 && atoi(e) < ER_NSTOP; if (test) at = atoi(e); }
    er.x = er_node[at].x; er.z = er_node[at].z; er.yaw = er_wrap(er_face(at));
    er_sample(AN_IDLE, 0, AN_IDLE, er.cur);
    er.past[0] = at + 1;
    er_plan(at);
    if (test) er.stop = at, er.pn = 1;            /* tests: she searches right there */
    er_mode(test ? M_TURN : M_WALK);
    if (er_lg) {
        const uint32_t tbl = mem_r32(0x800C4A8Cu);
        for (int r = 0; tbl && r < (int)mem_r32(0x800C4A9Cu) && r < 128; r++)
            for (uint32_t nd = mem_r32(tbl + (uint32_t)r * 0x70 + 0x48), g = 0; nd && g < 512; nd = mem_r32(nd + 4), g++) {
                const uint32_t e = mem_r32(nd + 8);
                if (e && mem_r32(e + 0x40) == 0x800324a0u)
                    rt_logf("eggrival: egg %08x id %u type %u a6 %u room %d at %d %d %d\n", e, mem_r16(e + 150), mem_r8(e + 169), mem_r8(e + 166), r,
                        (int32_t)mem_r32(e + 0x18), (int32_t)mem_r32(e + 0x1c), (int32_t)mem_r32(e + 0x20));
            }
    }
    if (er_lg) rt_logf("eggrival: start at stop %d, obj %08x, was at %d %d %d\n", at, obj, er.opos[0], er.opos[1], er.opos[2]);
}
static void er_step(double ticks) {
    float want[ER_NBONE][4];
    memcpy(want, er.cur, sizeof want);
    er.t += ticks; er.eggt += ticks;
    switch (er.mode) {
    case M_WALK: {
        if (er.pn && !er_egg(er.stop, NULL)) { er_replan(); break; }
        const double px = (int32_t)mem_r32(PLAYER + 0x18), pz = (int32_t)mem_r32(PLAYER + 0x20);
        const double tx = er_node[er.path[er.ipath]].x, tz = er_node[er.path[er.ipath]].z, d = er_dist(er.x, er.z, tx, tz);
        const int lastn = er.ipath >= er.npath - 1;
        double v = ER_SPEED;
        const double head = d > 1 ? atan2(tx - er.x, tz - er.z) * 4096 / (2 * PI) : er.yaw;
        const double left = er_turn(head, ticks);
        if (left > 700) v = 0; else if (left > 200) v *= 1 - (left - 200) / 500 * 0.8;
        if (lastn && d < 900) v = fmin(v, 5 + 12 * d / 900);
        /* the player right in front of her: stop, then take another way */
        const double pd = er_dist(er.x, er.z, px, pz);
        const double pa = fabs(er_wrap(atan2(px - er.x, pz - er.z) * 4096 / (2 * PI) - er.yaw));
        int blocked = pd < 750 && pa < 600 && abs((int32_t)mem_r32(PLAYER + 0x1c) - 779) < 900;
        if (blocked && er.wait < 600) {
            v = 0; er.speed = 0;
            const double w0 = er.wait;
            er.wait += ticks;
            if (w0 < 200 && er.wait >= 200 && er.ipath > 0) {   /* back to the last node, from there around */
                er_plan(er.path[er.ipath - 1]);
                break;
            }
        } else if (!blocked) er.wait = 0;
        er.speed += (v > er.speed ? 1 : -1) * fmin(fabs(v - er.speed), 0.35 * ticks);
        const double go = fmin(er.speed * ticks, d);
        if (d > 0) { er.x += (tx - er.x) / d * go; er.z += (tz - er.z) / d * go; }
        if (d - go < (lastn ? 8 : 120)) {
            if (lastn) { er.speed = 0; er_mode(er.pn ? M_TURN : M_LOOK); break; }
            er.ipath++;
        }
        if (er.speed < 2) { er.anim = 0; er_sample(AN_IDLE, 0, AN_IDLE, want); break; }
        const double l1 = er_an[AN_WALK1][0].len, l2 = er_an[AN_WALK2][0].len;
        er.anim = fmod(er.anim + ticks * fmax(0.5, er.speed / ER_SPEED), l1 + l2);
        if (er.anim < l1) er_sample(AN_WALK1, er.anim, AN_WALK2, want); else er_sample(AN_WALK2, er.anim - l1, AN_WALK1, want);
        break;
    }
    case M_TURN: {
        er_sample(AN_IDLE, 0, AN_IDLE, want);
        const uint32_t egg = er_egg(er.stop, NULL);
        if (!egg) { er_plan(er.stop); er_mode(M_WALK); break; }
        if (er_turn(er_face(er.stop), ticks) < 1 && er.t > 30)
            er_mode((int32_t)mem_r32(egg + 0x1c) > ER_LOW ? M_PICK : M_SHOW);   /* on furniture: she takes it standing */
        break;
    }
    case M_PICK: {
        const double len = er_an[AN_PICK][0].len;
        er.anim = fmin(er.anim + ticks * 0.6, len);   /* a little slower than the player's own pickup */
        er_sample(AN_PICK, er.anim, -1, want);
        if (!er.taken && er.anim >= er_an[AN_PICK][0].f[6].at) {
            const uint32_t egg = er_egg(er.stop, NULL);
            if (egg) er_take(egg); else { er_mode(M_LOOK); break; }      /* the player was faster */
        }
        if (er.anim >= len) er_mode(M_SHOW);
        break;
    }
    case M_SHOW:                                        /* holds it up for a moment */
        er_sample(AN_IDLE, 0, AN_IDLE, want);
        for (int tr = 1; tr < 3; tr++) {                /* both arms: holding it in front of her */
            const ErFrame *f = &er_an[AN_PICK][tr].f[2];
            for (int b = 0; b < ER_NBONE; b++) if (f->has >> b & 1) memcpy(want[b], f->q[b], sizeof want[b]);
        }
        if (!er.taken && er.t > 90) {
            const uint32_t egg = er_egg(er.stop, NULL);
            if (egg) er_take(egg); else { er_mode(M_LOOK); break; }
        }
        if (er.t > 330) { er.shown++; er.taken = 0; er_mode(M_LOOK); }
        break;
    case M_LOOK:
        er.anim = fmod(er.anim + ticks, er_an[AN_IDLE][0].len);
        er_sample(AN_IDLE, er.anim, AN_IDLE, want);
        if (er.t > ER_REST + er.stop * 37 % 200) {         /* looks where to go next */ er_plan(er.stop); er_mode(M_WALK); }
        break;
    }
    er.blend = fmin(1, er.blend + ticks / (er.mode == M_SHOW ? 100 : 45));   /* 0.15 s between animations, 0.33 s standing up */
    if (er.mode == M_PICK) er.crouch = fmin(1, er.crouch + ticks / 45);
    else er.crouch = fmax(0, er.crouch - ticks / (er.mode == M_SHOW ? 100 : 45));
    for (int b = 0; b < ER_NBONE; b++) q_lerp(er.from[b], want[b], er.blend, er.cur[b]);
}

/* ---- counters ---------------------------------------------------------------------------------------------------- */
static void er_text(uint32_t o, int centre, int n) {    /* a counter's number, centred */
    char s[8];
    const int len = snprintf(s, sizeof s, "%d", n < 0 ? 0 : n > 99 ? 99 : n);
    int w = len - 1;                                    /* 1 pixel between; widths of font 1 as in 8002e144 */
    for (int i = 0; i < len; i++) w += mem_r8(0x800B78C8u + (uint32_t)(s[i] - 32 + 91) * 4 + 2);
    for (int i = 0; i <= len; i++) mem_w8(o + 8 + (uint32_t)i, (uint8_t)s[i]);
    mem_w16(o + 28 + 8, (uint16_t)(centre - w / 2)); mem_w16(o + 72 + 8, (uint16_t)(centre - w / 2 + 2));   /* text, its shadow */
}
static int er_row(void) { return (int16_t)mem_r16(0x800C4A06u) * 171 >> 11; }   /* as the game places its own */
static void er_hud_make(void) {                         /* 800796ac..800797ac with the x mirrored */
    const uint32_t sp = cpu.r[29] -= 128;
    const int y = er_row();
    for (uint32_t k = 16; k < 104; k += 4) mem_w32(sp + k, 0);
    mem_w16(sp + 24, 53); mem_w16(sp + 26, 64); mem_w16(sp + 28, 1024);
    mem_w16(sp + 32, HUD_X); mem_w16(sp + 34, (uint16_t)(y - 100));
    const uint32_t pic = er_call(f_8008f8f4, 0x8007979cu, 143, sp + 24, sp + 32, 0);
    mem_w16(sp + 40, 1); mem_w16(sp + 42, 1); mem_w32(sp + 44, 0xffffff);
    mem_w16(sp + 48, HUD_X - 16); mem_w16(sp + 50, (uint16_t)(y - 110));
    mem_w32(sp + 60, sp + 88); mem_w8(sp + 88, '0');
    er.hud = pic ? er_call(f_80090004, 0x800797acu, sp + 88, sp + 40, pic, 0) : 0;
    cpu.r[29] += 128;
    if (er_lg) rt_logf("eggrival: counter %08x picture %08x\n", er.hud, pic);
}
static void er_hud(int on) {
    const uint32_t left = mem_r32(P_HUD);
    if (on && left) {
        if (!er.hud) er_hud_make();
        if (er.hud) er_text(er.hud, HUD_X, er.count);
        er_text(left, -HUD_X, mem_r8(P_COUNT));
        er.left = 1;
        return;
    }
    if (er.hud) { er_call(f_8008ff24, 0x80079698u, er.hud, 0, 0, 0); er.hud = 0; }
    if (er.left && left) er_text(left, -HUD_X, (int)mem_r32(GOAL) - mem_r8(P_COUNT));
    er.left = 0;
}
/* the contest's rules apply (Egg Hunt, option on, or switched off too late) */
int eggrival_contest(void) { return mem_r32(0x800C5678u) == ER_DB && er_ok > 0 && (er_on() || er.count > 0); }
int eggrival_count(void) { return er.count; }
void eggrival_round(void) {                             /* a new round begins (rt_hook_80079670) */
    const uint32_t hud = er.hud;
    memset(&er, 0, sizeof er);
    er_obj = 0;
    if (hud) { uint32_t save[32]; memcpy(save, cpu.r, sizeof save); er_call(f_8008ff24, 0x80079698u, hud, 0, 0, 0); memcpy(cpu.r, save, sizeof save); }
}

/* give her back as the game parked her: before the ending's cutscene, or when the option is switched off */
void eggrival_release(void) {
    if (er.mode == M_OFF) return;
    er_obj = 0;
    if (mem_r32(0x800C5678u) == ER_DB) {
        uint32_t save[32], hi = cpu.hi, lo = cpu.lo;
        memcpy(save, cpu.r, sizeof save);
        er_hud(0);
        const uint32_t obj = er_find();
        if (obj) {
            const uint32_t skel = mem_r32(obj + 0x154);
            const int n = er_nparts(skel);
            for (int s = 0; s < n; s++) for (int k = 0; k < 4; k++) mem_w32(skel + 0x38 + (uint32_t)s * 40 + k * 4, (uint32_t)er.oq[s][k]);
            for (int k = 0; k < 3; k++) { mem_w32(obj + 0x18 + k * 4, (uint32_t)er.opos[k]); mem_w16(obj + 0x24 + k * 2, er.orot[k]); }
            er_call(f_8004a218, 0x80074030u, obj, 0, 0, 0);
            er_call(f_8002b240, 0x800740fcu, obj + 0x18, obj + 0x140, obj + 0x13c, obj + 0x8c);
            mem_w32(obj + 0x148, mem_r32(obj + 0x13c));
        }
        memcpy(cpu.r, save, sizeof save);
        cpu.hi = hi; cpu.lo = lo;
        if (er_lg) rt_logf("eggrival: released, %d eggs, player %d\n", er.count, mem_r8(P_COUNT));
    }
    er.mode = M_OFF;
}
/* once per game frame in gameplay (rt_hook_80072bf0) */
void eggrival_frame(void) {
    er_obj = 0;
    if (mem_r32(0x800C5678u) != ER_DB) { if (er.mode || er.count || er.hud) memset(&er, 0, sizeof er); return; }   /* left: the level's memory is gone */
    if (hooks_cutscene_running() || !(er_on() || er.count > 0)) { eggrival_release(); return; }
    if (!er_load()) return;
    uint32_t save[32], hi = cpu.hi, lo = cpu.lo;
    memcpy(save, cpu.r, sizeof save);
    const uint32_t obj = er_find();
    if (obj) {
        double ticks = mem_r32(0x800C3F1Cu);
        if (ticks > 40) ticks = 40;
        if (er.mode == M_OFF) er_start(obj);
        while (ticks > 0) { const double s = fmin(ticks, 10); er_step(s); ticks -= s; }
        er_place(obj);
        er_obj = obj;
        er_hud(1);
        int left = 0;
        er_egg(-1, &left);
        const int got = er.count + mem_r8(P_COUNT);
        if (got > 0 && (!left || got >= (int)mem_r32(GOAL)) && (int32_t)mem_r32(CLOCK) > 1) {   /* all eggs taken: end now */
            mem_w32(CLOCK, 1);
            if (er_lg) rt_logf("eggrival: all taken, Angelica %d, player %d\n", er.count, mem_r8(P_COUNT));
        }
        if (er_lg) {
            static uint32_t last;
            if (hooks_frame() - last >= 60) { last = hooks_frame(); rt_logf("eggrival: mode %d room %d at %.0f %d %.0f yaw %.0f speed %.1f\n", er.mode,
                (int8_t)mem_r8(obj + 0x3b), er.x, (int32_t)mem_r32(obj + 0x1c), er.z, er.yaw, er.speed); }
        }
    }
    memcpy(cpu.r, save, sizeof save);
    cpu.hi = hi; cpu.lo = lo;
}
/* her object is being drawn: is there an egg in her hands, where, and which picture? (hooks.c er_draw)
   spr = the egg's +0xac picture, +0xb0, +0xb4 size, +0xb8 colour */
int eggrival_egg(uint32_t obj, double pos[3], uint32_t spr[6]) {
    if (!er_obj || obj != er_obj || !er.taken || (er.mode != M_PICK && er.mode != M_SHOW) || hooks_cutscene_running()) return 0;
    const double u = fmin(1, er.eggt / 60);             /* from its place into her hands in 0.2 s */
    for (int k = 0; k < 3; k++) pos[k] = er.efrom[k] + (er_hand[k] - er.efrom[k]) * u;
    memcpy(spr, er.spr, sizeof er.spr);
    return 1;
}
void eggrival_state(StateIO *s) {
    if (st_loading(s)) memset(&er, 0, sizeof er);   /* a state without her: she starts anew, with no eggs */
    ST_N(s, "contest", &er, sizeof er);
    if (st_loading(s)) { er_obj = 0; if (er.mode) er_load(); }
}
