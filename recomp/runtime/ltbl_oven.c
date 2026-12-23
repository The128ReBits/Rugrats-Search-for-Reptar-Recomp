/* Oven front in Let There Be Light (part of opt.light_fixes, 2026-12-22, user: the oven next to the fridge has no front,
   you can see inside).

   The house's oven is object 221; its door is two textured triangles over corners 12, 13, 14, 16 of the body model.
   Let There Be Light (db 12) uses the night copy, object 1061, in the dark kitchen: same 19 corners (door corners
   2 units apart), night colours, but without those two triangles, so the front is an open hole (same on a PS1).
   db 12 also has the house's model 221: the ending cutscene's lit kitchen (room 44) uses it, so the model, the door
   picture (texture page 0x35, u 20..3f, v 80..9f) and its palette 571c are all loaded.
   Fix: object 1061 is drawn with a copy of its own model whose face list starts with the two door triangles, taken from
   the loaded model 221. Corners, colours and everything else stay the night model's, so the door meets the
   frame exactly. The copy is written to the RAM extension at every draw and the object's model pointer is only changed
   during the draw: no state to keep, save states and level reloads need nothing.
   Colours: db 12's sheet holds its own night picture of the door and 571c is a night palette on the disc already (blue,
   like the microwave's), so nothing is darkened here.
   Debug: RUGRATS_OVENFRONT=0/1 overrides the option, RUGRATS_OVENLOG=1 logs the first draw. */
#include <stdlib.h>
#include "hw.h"
#include "cpu.h"

#define OVEN_MESH  0x807FE000u      /* free: mods.c text below, hedge leaf from 0x807FF000 */
#define OVEN_MAX   0x400u
#define OVEN_NIGHT 1061
#define OVEN_HOUSE 221
#define OVEN_CLUT  0x571cu

static int in_ram(uint32_t a) { return a >= 0x80010000u && a < 0x80200000u && !(a & 3); }
static uint32_t face_size(uint32_t type) {
    switch (type) {
    case 0x24: case 0x2c: case 0x34: case 0x3c: return 0x18;
    case 0x20: case 0x28: case 0x30: case 0x38: return 0x0c;
    }
    return 0;
}
/* the loaded model of an object with this id (props of all rooms), 0 = none */
static uint32_t house_oven(void) {
    const uint32_t tbl = mem_r32(0x800C4A8Cu);
    const int nrooms = (int)mem_r32(0x800C4A9Cu);
    if (!in_ram(tbl) || nrooms <= 0 || nrooms > 128) return 0;
    for (int r = 0; r < nrooms; r++) {
        int g = 0;
        for (uint32_t nd = mem_r32(tbl + (uint32_t)r * 0x70 + 0x48); in_ram(nd) && g < 512; nd = mem_r32(nd + 4), g++) {
            const uint32_t o = mem_r32(nd + 8);
            if (!in_ram(o) || mem_r16(o + 150) != OVEN_HOUSE || !mem_r32(o + 0x40)) continue;
            const uint32_t m = mem_r32(o + 0x88);
            if (in_ram(m) && mem_r32(m) == 1 && (mem_r32(m + 0x10) & 0xffff) == 19) return m;
        }
    }
    return 0;
}
/* the two door triangles of the house's oven: face addresses, 1 = both found */
static int door_faces(uint32_t m, uint32_t out[2]) {
    uint32_t a = mem_r32(m + 0x1c);
    int n = 0;
    for (int g = 0; g < 16 && in_ram(a); g++) {
        const uint32_t type = mem_r32(a) & 0xffff, cnt = mem_r32(a) >> 16, st = face_size(type);
        if (!st || !cnt || cnt > 64) break;
        a += 4;
        for (uint32_t k = 0; k < cnt; k++, a += st)
            if (type == 0x24 && mem_r16(a + 0xe) == OVEN_CLUT) { if (n == 2) return 0; out[n++] = a; }
    }
    return n == 2;
}

/* called by the object draw hook: the object's own model pointer if it was replaced (put it back after the draw), else 0 */
uint32_t hooks_oven_front(uint32_t obj) {
    static int env = -2, lg = -1;
    if (mem_r32(0x800C5678u) != 12 || !in_ram(obj) || mem_r16(obj + 150) != OVEN_NIGHT) return 0;
    if (env == -2) { const char *e = getenv("RUGRATS_OVENFRONT"); env = e ? atoi(e) != 0 : -1; }
    if (lg < 0) lg = getenv("RUGRATS_OVENLOG") != NULL;
    if (!(env >= 0 ? env : opt.light_fixes)) return 0;
    const uint32_t m = mem_r32(obj + 0x88);
    uint32_t door[2];
    if (!in_ram(m) || mem_r32(m) != 1 || (mem_r32(m + 0x10) & 0xffff) != 19) return 0;
    const uint32_t house = house_oven();
    if (!house || !door_faces(house, door)) return 0;

    /* header: the night model's (its corners and colours stay where they are), only the face list is ours */
    for (uint32_t i = 0; i < 0x1c; i += 4) mem_w32(OVEN_MESH + i, mem_r32(m + i));
    mem_w32(OVEN_MESH + 0x1c, OVEN_MESH + 0x20);
    uint32_t w = OVEN_MESH + 0x20;
    mem_w32(w, 2u << 16 | 0x24); w += 4;
    for (int f = 0; f < 2; f++)
        for (uint32_t i = 0; i < 0x18; i += 4, w += 4) mem_w32(w, mem_r32(door[f] + i));
    uint32_t a = mem_r32(m + 0x1c);
    for (int g = 0; ; g++) {
        if (g == 16 || !in_ram(a)) return 0;
        const uint32_t hd = mem_r32(a), type = hd & 0xffff, st = face_size(type), len = 4 + (hd >> 16) * st;
        if (type == 0xff || !(hd >> 16)) { mem_w32(w, hd); break; }
        if (!st || w + len + 4 > OVEN_MESH + OVEN_MAX) return 0;
        for (uint32_t i = 0; i < len; i += 4, w += 4) mem_w32(w, mem_r32(a + i));
        a += len;
    }
    mem_w32(obj + 0x88, OVEN_MESH);
    if (lg) { lg = 0; rt_logf("oven: front from model %08x added to object %08x (model %08x)\n", house, obj, m); }
    return m;
}
