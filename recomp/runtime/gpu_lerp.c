/* Smooth motion: pictures between two frames of the game, for a game that draws 20 or 30 a second.

   The game keeps two buffers. When it shows the one it has just finished (the flip), it hands over the drawing list of
   the next frame straight away, so for the whole time a frame stays on the screen the host already has the next one
   too. This file keeps both lists as the triangles the renderer got (gpu_d3d11.c hw_add). At every present in between
   it draws the newer list again into its own, still hidden, buffer with each corner part of the way from where it was
   in the older list, and shows that. Nothing is delayed: the picture starts as the frame the game is showing and
   ends as the next one when the game flips. The game itself knows nothing of it: same logic, same speed, same VRAM.

   Which corner is which: each screen position the GTE makes carries an id of the model vertex it comes from (the same
   side channel as its depth, gpu.c TagP). The same vertex in the older list gives the start position; equal ids (two
   copies of a model) go by the nearest to where the things around moved. Corners are looked up one by one and not per
   triangle, so neighbours stay joined. What has no id (2D parts, sprites) is matched by texture and place.

   While that works, the game's own draws are only noted down (hold) and not drawn at once: each present draws the scene
   one time, the same as a game that runs at the full rate. The hidden buffer is put back as the game drew it before
   anything else can see it (lerp_exact and friends). A list
   whose textures were overwritten, or that is not a whole picture, is not drawn again: that frame is shown as always. */
#include "plat.h"
#ifdef PLAT_D3D11
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "hw.h"
#include "gpu_lerp.h"

#define KIND(fl) ((fl) & (HWF_FILL | HWF_BLIT))

typedef struct { int first, n, sub, dm, x0, y0, x1, y1, held; } Item;
enum { COPIES = 32 };
typedef struct {
    HwVert *v; uint32_t *id; int nv, capv;
    Item *it; int ni, capi;
    uint64_t rd[512];              /* native VRAM it reads, 16 pixels per bit */
    uint64_t wr[512];              /* the part of it that was written again since */
    int rx0, ry0, rx1, ry1;        /* the same as one rect */
    int seen;                      /* items when look() last ran */
    int ok;                        /* a whole picture that can be drawn again */
    int ax0, ay0, ax1, ay1;        /* its drawing area */
    int tris3d;
    int ncp, cp[COPIES][4];        /* where VRAM copies went to while it was made */
    int stale;                     /* what it reads has changed since */
    int dirty;                     /* the buffer is not (yet) as the game drew it */
    int hold;                      /* its draws are only noted down */
    int was;                       /* it was shown in between */
    int matched;                   /* from[] is filled: 1 usable, -1 a cut */
} List;
typedef struct { float x, y, z, pw; } From;

static List lists[3];              /* [cur], the one before (shown), the one before that (its buffer is drawn next) */
static int cur, no_hold;           /* flips to go until draws may be held again */
#define CUR  (&lists[cur])
#define PREV (&lists[(cur + 2) % 3])
static From *from; static int cap_from;
static uint64_t flip_at, flip_len;
static uint32_t next_id[3];
static int scale, emitting;

static int logging(void) { static int z = -1; if (z < 0) z = getenv("RUGRATS_LERPLOG") != NULL; return z; }
static unsigned st_present, st_mid, st_wait, st_stale, st_bad, st_cut, st_redraw;

int lerp_on(void) { return opt.motion; }

static void clear(List *l) {
    l->ncp = l->nv = l->ni = l->seen = l->ok = l->tris3d = l->was = l->stale = l->dirty = l->hold = l->matched = 0;
    memset(l->rd, 0, sizeof l->rd); memset(l->wr, 0, sizeof l->wr);
    l->rx0 = l->ry0 = 1 << 20; l->rx1 = l->ry1 = -1;
}
void lerp_reset(void) {
    for (int i = 0; i < 3; i++) clear(&lists[i]);
    flip_at = flip_len = 0;
    memset(next_id, 0, sizeof next_id);
}

/* ---- drawing a list again ------------------------------------------- */
static int inside(const List *l, const Item *q) {
    const HwVert *v = &l->v[q->first];
    if (KIND(v->flags)) {   /* fills have no drawing area of their own */
        const float s = (float)scale;
        return v[0].x < (l->ax1 + 1) * s && v[4].x > l->ax0 * s && v[0].y < (l->ay1 + 1) * s && v[4].y > l->ay0 * s;
    }
    return q->x0 >= l->ax0 && q->x1 <= l->ax1 && q->y0 >= l->ay0 && q->y1 <= l->ay1;
}
static void redraw(List *l, float a) {
    HwVert o[6];
    st_redraw++;
    emitting = 1;
    for (int i = 0; i < l->ni; i++) {
        const Item *q = &l->it[i];
        if (!inside(l, q) && !(a >= 1 && q->held)) continue;
        const HwVert *v = &l->v[q->first];
        if (a < 1 && !KIND(v->flags)) {
            const From *f = &from[q->first];
            for (int k = 0; k < q->n; k++) {
                o[k] = v[k];
                o[k].x = f[k].x + (v[k].x - f[k].x) * a;
                o[k].y = f[k].y + (v[k].y - f[k].y) * a;
                o[k].z = f[k].z + (v[k].z - f[k].z) * a;
                o[k].pw = f[k].pw + (v[k].pw - f[k].pw) * a;
            }
            v = o;
        }
        hw_queue(v, q->n, q->sub, q->dm, q->x0, q->y0, q->x1, q->y1);
    }
    if (l->rx1 >= 0) hw_queue_read(l->rx0, l->ry0, l->rx1, l->ry1);
    emitting = 0;
    l->dirty = a < 1;
    if (!l->dirty) l->hold = 0;
}
void lerp_exact(void) {
    for (int i = 0; i < 3; i++) if (lists[i].dirty) redraw(&lists[i], 1);
}

/* ---- what the game does --------------------------------------------- */
void lerp_ids(uint32_t a, uint32_t b, uint32_t c) { next_id[0] = a; next_id[1] = b; next_id[2] = c; }

static int overlap(const List *l, int x0, int y0, int x1, int y1) {
    return l->ok && x0 <= l->ax1 && x1 >= l->ax0 && y0 <= l->ay1 && y1 >= l->ay0;
}
int lerp_note(const HwVert *v, int n, int sub, int dm, int cx0, int cy0, int cx1, int cy1) {
    if (emitting) return 0;
    if (!lerp_on() || n > 6) {
        memset(next_id, 0, sizeof next_id);
        return 0;
    }
    if (!CUR->ni && !no_hold) {   /* the frame before last, in the same buffer, was played in between: this one too */
        const List *o = &lists[(cur + 1) % 3];
        if (o->was == 1 && PREV->was == 1) {
            CUR->hold = CUR->ok = 1;
            CUR->ax0 = o->ax0; CUR->ay0 = o->ay0; CUR->ax1 = o->ax1; CUR->ay1 = o->ay1;
        }
    }
    /* drawing on a buffer that holds an in-between picture: a fill over all of it starts afresh, else put it back */
    const uint32_t kind = KIND(v->flags);
    int x0 = cx0, y0 = cy0, x1 = cx1, y1 = cy1;
    if (kind && scale) { x0 = (int)v[0].x / scale; y0 = (int)v[0].y / scale; x1 = (int)v[4].x / scale - 1; y1 = (int)v[4].y / scale - 1; }
    for (int i = 0; i < 3; i++) {
        List *l = &lists[i];
        if (!overlap(l, x0, y0, x1, y1)) continue;
        const int all = kind && x0 <= l->ax0 && y0 <= l->ay0 && x1 >= l->ax1 && y1 >= l->ay1;
        if (l == CUR && l->hold && !all) continue;
        if (l->dirty) { if (all) l->dirty = 0; else redraw(l, 1); }
        if (l != CUR && (all || !kind)) l->ok = 0;   /* its buffer belongs to the next picture now */
        if (l == CUR && all) { const int hold = l->hold; clear(l); l->ok = l->hold = hold; }
    }
    List *l = CUR;
    if (l->nv + n > l->capv) {
        const int cap = l->capv ? l->capv * 2 : 1 << 15;
        HwVert *nv = realloc(l->v, (size_t)cap * sizeof *nv); if (!nv) return 0; l->v = nv;
        uint32_t *ni = realloc(l->id, (size_t)cap * sizeof *ni); if (!ni) return 0; l->id = ni;
        l->capv = cap;
    }
    if (l->ni >= l->capi) {
        const int cap = l->capi ? l->capi * 2 : 1 << 13;
        Item *it = realloc(l->it, (size_t)cap * sizeof *it); if (!it) return 0;
        l->it = it; l->capi = cap;
    }
    const int held = l->hold && overlap(l, x0, y0, x1, y1);
    if (held) l->dirty = 1;
    l->it[l->ni++] = (Item){ l->nv, n, sub, dm, cx0, cy0, cx1, cy1, held };
    memcpy(l->v + l->nv, v, (size_t)n * sizeof *v);
    int ids = 0;
    for (int k = 0; k < n; k++) {
        const uint32_t d = n == 3 ? next_id[k] : 0;
        l->id[l->nv + k] = d ? d * 31u + (v->tpage & 0xFF) : 0;   /* with the texture page: fewer equal ones */
        ids += d != 0;
    }
    l->tris3d += ids == 3;
    l->nv += n;
    memset(next_id, 0, sizeof next_id);
    return held;
}

static uint64_t span(int x0, int x1) {
    const int a = x0 >> 4, b = x1 >> 4;
    return (b - a >= 63 ? ~0ull : ((1ull << (b - a + 1)) - 1)) << a;
}
void lerp_read(int x0, int y0, int x1, int y1) {
    if (!lerp_on() || emitting) return;
    List *l = CUR;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > 1023) x1 = 1023;
    if (y1 > 511) y1 = 511;
    if (x0 > x1 || y0 > y1) return;
    for (int i = 0; i < 3; i++)   /* a texture made of the picture itself */
        if (lists[i].dirty && overlap(&lists[i], x0, y0, x1, y1)) redraw(&lists[i], 1);
    const uint64_t m = span(x0, x1);
    for (int y = y0; y <= y1; y++) {
        l->rd[y] |= m;
        if (l->wr[y] & m) { l->stale = 1; no_hold = 60; }   /* two different pictures in the same place: the first is gone */
    }
    if (x0 < l->rx0) l->rx0 = x0;
    if (x1 > l->rx1) l->rx1 = x1;
    if (y0 < l->ry0) l->ry0 = y0;
    if (y1 > l->ry1) l->ry1 = y1;
}
void lerp_write(int x0, int y0, int x1, int y1) {
    if (!lerp_on() || emitting) return;
    if (x0 < 0 || y0 < 0 || x1 > 1023 || y1 > 511) { x0 = y0 = 0; x1 = 1023; y1 = 511; }
    const uint64_t m = span(x0, x1);
    for (int i = 0; i < 3; i++) {
        List *l = &lists[i];
        if (!l->ni || l->stale) continue;
        int hit = 0;
        for (int y = y0; y <= y1 && !hit; y++) hit = (l->rd[y] & m) != 0;
        if (!hit) continue;
        if (l->dirty) redraw(l, 1);
        /* an animated texture (its next step a moment early does no harm); more than that is another place being loaded */
        if ((x1 - x0 + 1) * (y1 - y0 + 1) > 64 * 128) l->stale = 1;
        else for (int y = y0; y <= y1; y++) l->wr[y] |= l->rd[y] & m;
        if (logging() && l == CUR) rt_logf("lerp: written %d,%d %dx%d\n", x0, y0, x1 - x0 + 1, y1 - y0 + 1);
    }
}
void lerp_copy(int sx, int sy, int dx, int dy, int w, int h) {
    if (!lerp_on() || (sx == dx && sy == dy)) return;   /* onto itself: how games wait for the GPU */
    lerp_exact();
    if (logging()) rt_logf("lerp: copy %d,%d -> %d,%d %dx%d\n", sx, sy, dx, dy, w, h);
    lerp_write(dx, dy, dx + w - 1, dy + h - 1);
    for (int i = 0; i < 3; i++) {
        List *l = &lists[i];
        if (!l->ni) continue;
        l->seen = 0;
        if (l->ncp >= COPIES) l->stale = 1; else { int *c = l->cp[l->ncp++]; c[0] = dx; c[1] = dy; c[2] = dx + w - 1; c[3] = dy + h - 1; }
    }
}
void lerp_flip(uint64_t now) {
    if (!lerp_on()) return;
    flip_len = flip_at ? now - flip_at : 0;
    flip_at = now;
    cur = (cur + 1) % 3;
    if (CUR->dirty) redraw(CUR, 1);   /* two flips without a picture for that buffer */
    if (no_hold) no_hold--;
    clear(CUR);
}

/* ---- the picture as a whole ------------------------------------------ */
static void look(List *l) {
    if (l->seen == l->ni) return;
    l->seen = l->ni; l->ok = 0; l->matched = 0;
    long best = 0;
    for (int i = 0; i < l->ni; i++) {
        const Item *q = &l->it[i];
        if (KIND(l->v[q->first].flags)) continue;
        const long a = (long)(q->x1 - q->x0 + 1) * (q->y1 - q->y0 + 1);
        if (q->x1 >= q->x0 && q->y1 >= q->y0 && a > best) { best = a; l->ax0 = q->x0; l->ay0 = q->y0; l->ax1 = q->x1; l->ay1 = q->y1; }
    }
    if (best < 200L * 100) return;
    for (int i = 0; i < l->ncp; i++)   /* a copy that lands in the picture is not in the list */
        if (l->cp[i][0] <= l->ax1 && l->cp[i][2] >= l->ax0 && l->cp[i][1] <= l->ay1 && l->cp[i][3] >= l->ay0) return;
    const float s = (float)scale;
    int start = 0, zuse = 0;
    for (int i = 0; i < l->ni; i++) {
        const Item *q = &l->it[i];
        const HwVert *v = &l->v[q->first];
        const uint32_t kind = KIND(v->flags);
        if (kind == HWF_FILL) {
            if (v[0].x <= l->ax0 * s && v[4].x >= (l->ax1 + 1) * s && v[0].y <= l->ay0 * s && v[4].y >= (l->ay1 + 1) * s) start = 1;
            continue;
        }
        if (!inside(l, q)) {
            if (!kind && q->x0 <= l->ax1 && q->x1 >= l->ax0 && q->y0 <= l->ay1 && q->y1 >= l->ay0) return;   /* half in */
            continue;
        }
        if (kind == HWF_BLIT) return;   /* a picture from the CPU (movies) */
        if (!start && q->dm != HW_DM_NONE && q->dm != HW_DM_HUD && q->dm != HW_DM_NOTE && q->dm != HW_DM_TW) zuse = 1;
    }
    /* a game that does not clear paints over everything itself; only a depth test would need the clear */
    l->ok = start || !zuse;
}

/* ---- which corner is which ------------------------------------------ */
#define GX 16
#define GY 12
typedef struct { float dx, dy, dz; int n; } Move;
static Move grid[GY][GX], whole;
static int *link_, cap_link, head[1 << 15];
static Move *cell(const List *c, float x, float y) {
    int gx = (int)((x - c->ax0 * scale) * GX / ((c->ax1 - c->ax0 + 1) * scale)), gy = (int)((y - c->ay0 * scale) * GY / ((c->ay1 - c->ay0 + 1) * scale));
    gx = gx < 0 ? 0 : gx >= GX ? GX - 1 : gx; gy = gy < 0 ? 0 : gy >= GY ? GY - 1 : gy;
    return &grid[gy][gx];
}
/* how the things around a place moved (in the newer picture's pixels, older minus newer) */
static Move around(const List *c, float x, float y) {
    const Move *m = cell(c, x, y);
    if (!m->n) m = &whole;
    Move r = { 0 };
    if (m->n) { r.dx = m->dx / m->n; r.dy = m->dy / m->n; r.dz = m->dz / m->n; r.n = m->n; }
    return r;
}
static uint32_t slot(uint32_t id) { return (id * 0x9E3779B1u) >> 17; }

/* corners that touch in the newer picture have to move together, or a crack opens between them */
static int *next_at, cap_at, at[1 << 15];
static uint32_t place(const HwVert *v) { return ((uint32_t)(int)lrintf(v->x * 8) * 0x9E3779B1u ^ (uint32_t)(int)lrintf(v->y * 8) * 0x85EBCA6Bu) >> 17; }
static void put(int i, const HwVert *v) { const uint32_t h = place(v); next_at[i] = at[h]; at[h] = i; }
static int touch(const List *c, int i) {   /* gives corner i the move of one already known in the same place */
    const HwVert *v = &c->v[i];
    for (int j = at[place(v)]; j >= 0; j = next_at[j]) {
        const HwVert *o = &c->v[j];
        if (fabsf(o->x - v->x) > 0.07f || fabsf(o->y - v->y) > 0.07f || fabsf(o->z - v->z) > 0.004f * fabsf(v->z)) continue;
        from[i].x = v->x + from[j].x - o->x; from[i].y = v->y + from[j].y - o->y;
        if (from[j].z > 0) from[i].z = v->z + from[j].z - o->z;
        return 1;
    }
    return 0;
}

static int fcmp(const void *a, const void *b) { const float x = *(const float *)a, y = *(const float *)b; return x < y ? -1 : x > y; }

/* 2D draws: the same kind of draw nearest to the same place in the older list */
static uint32_t key2d(const HwVert *v, int n) { return (v->flags ^ (uint32_t)n << 28) * 31u ^ (v->tpage & 0xFF) * 2654435761u ^ v->clut * 40503u; }

static void match(List *c, List *p) {
    const float ox = (float)((c->ax0 - p->ax0) * scale), oy = (float)((c->ay0 - p->ay0) * scale), far_ = 160.0f * scale;
    c->matched = -1;
    if (c->nv > cap_from) { free(from); cap_from = 0; from = malloc((size_t)c->capv * sizeof *from); if (!from) return; cap_from = c->capv; }
    if (p->nv > cap_link) { free(link_); cap_link = 0; link_ = malloc((size_t)p->capv * sizeof *link_); if (!link_) return; cap_link = p->capv; }
    static uint8_t *done; static int cap_done;
    if (c->nv > cap_done) { free(done); cap_done = 0; done = malloc((size_t)c->capv); if (!done) return; cap_done = c->capv; }
    static float *mv; static int cap_mv;
    if (c->nv > cap_mv) { free(mv); cap_mv = 0; mv = malloc((size_t)c->capv * sizeof *mv); if (!mv) return; cap_mv = c->capv; }
    if (c->nv > cap_at) { free(next_at); cap_at = 0; next_at = malloc((size_t)c->capv * sizeof *next_at); if (!next_at) return; cap_at = c->capv; }
    memset(at, 0xFF, sizeof at);
    memset(done, 0, (size_t)c->nv);
    memset(grid, 0, sizeof grid); memset(&whole, 0, sizeof whole);
    memset(head, 0xFF, sizeof head);
    for (int i = 0; i < p->nv; i++) {   /* each id and place once */
        if (!p->id[i]) continue;
        const uint32_t h = slot(p->id[i]);
        int j = head[h];
        for (; j >= 0; j = link_[j]) if (p->id[j] == p->id[i] && fabsf(p->v[j].x - p->v[i].x) < 0.05f && fabsf(p->v[j].y - p->v[i].y) < 0.05f) break;
        if (j < 0) { link_[i] = head[h]; head[h] = i; }
    }
    /* first those with only one candidate; they also tell how each part of the picture moves */
    int tagged = 0, one = 0, nmv = 0;
    for (int i = 0; i < c->nv; i++) {
        const HwVert *v = &c->v[i];
        from[i] = (From){ v->x, v->y, v->z, v->pw };
        if (!c->id[i]) continue;
        tagged++;
        int k = -1, n = 0;
        for (int j = head[slot(c->id[i])]; j >= 0; j = link_[j]) if (p->id[j] == c->id[i]) { k = j; n++; }
        if (n != 1) continue;
        const HwVert *o = &p->v[k];
        const float dx = o->x + ox - v->x, dy = o->y + oy - v->y;
        if (fabsf(dx) > far_ || fabsf(dy) > far_) continue;
        from[i] = (From){ o->x + ox, o->y + oy, o->z, o->pw };
        done[i] = 1; one++; put(i, v);
        mv[nmv++] = fabsf(dx) + fabsf(dy);
        Move *m = cell(c, v->x, v->y);
        m->dx += dx; m->dy += dy; m->dz += o->z - v->z; m->n++;
        whole.dx += dx; whole.dy += dy; whole.dz += o->z - v->z; whole.n++;
    }
    /* then the rest: the candidate nearest to where the things around it were */
    int many = 0;
    for (int i = 0; i < c->nv; i++) {
        if (!c->id[i] || done[i]) continue;
        const HwVert *v = &c->v[i];
        if (touch(c, i)) { done[i] = 1; many++; continue; }
        const Move m = around(c, v->x, v->y);
        const float wx = v->x + m.dx - ox, wy = v->y + m.dy - oy;
        int k = -1; float best = 48.0f * scale;
        for (int j = head[slot(c->id[i])]; j >= 0; j = link_[j]) {
            if (p->id[j] != c->id[i]) continue;
            const float d = fabsf(p->v[j].x - wx) + fabsf(p->v[j].y - wy);
            if (d < best) { best = d; k = j; }
        }
        if (k < 0) continue;
        from[i] = (From){ p->v[k].x + ox, p->v[k].y + oy, p->v[k].z, p->v[k].pw };
        done[i] = 1; many++; put(i, v);
    }
    /* another place, or a cut of the camera: nothing to join */
    float mid = 0;
    if (nmv) { qsort(mv, (size_t)nmv, sizeof *mv, fcmp); mid = mv[nmv / 2] / scale; }
    if (logging()) rt_logf("lerp: verts %d tagged %d one %d many %d move %.1f px\n", c->nv, tagged, one, many, mid);
    if (tagged < 60 || (one + many) * 2 < tagged || mid > 70) return;
    /* corners that were not there before (at the edges, behind something): as the rest of their triangle moves */
    memset(head, 0xFF, sizeof head);
    for (int i = p->ni - 1; i >= 0; i--) {   /* 2D draws of the older list by kind, link_ by item */
        const Item *q = &p->it[i];
        if (p->id[q->first] || KIND(p->v[q->first].flags)) continue;
        const uint32_t h = slot(key2d(&p->v[q->first], q->n));
        link_[i] = head[h]; head[h] = i;
    }
    for (int i = 0; i < c->ni; i++) {
        const Item *q = &c->it[i];
        const int f = q->first;
        const HwVert *v = &c->v[f];
        if (KIND(v->flags)) continue;
        int nd = 0, nid = 0; float dx = 0, dy = 0, dz = 0;
        for (int k = 0; k < q->n; k++) {
            nid += c->id[f + k] != 0;
            if (done[f + k]) { nd++; dx += from[f + k].x - v[k].x; dy += from[f + k].y - v[k].y; dz += from[f + k].z - v[k].z; }
        }
        if (nd == q->n) continue;
        if (nid) {
            for (int k = 0; k < q->n; k++) {
                if (done[f + k] || touch(c, f + k)) continue;
                Move m = { 0 };
                if (nd) { m.dx = dx / nd; m.dy = dy / nd; m.dz = dz / nd; }
                else m = around(c, v[k].x, v[k].y);
                from[f + k].x += m.dx; from[f + k].y += m.dy;
                if (q->dm == HW_DM_NOTE && from[f + k].z + m.dz > 0) from[f + k].z += m.dz;
                put(f + k, &v[k]);
            }
            continue;
        }
        const uint32_t key = key2d(v, q->n);
        int b = -1; float best = 32.0f * scale;
        for (int j = head[slot(key)]; j >= 0; j = link_[j]) {
            const Item *r = &p->it[j];
            const HwVert *o = &p->v[r->first];
            if (r->n != q->n || key2d(o, r->n) != key) continue;
            float d = o->uvlim == v->uvlim && o->u == v->u && o->v == v->v ? 0 : 6.0f * scale;
            for (int k = 0; k < q->n && d < best; k++) {
                const float e = fabsf(o[k].x + ox - v[k].x) + fabsf(o[k].y + oy - v[k].y);
                if (e > d) d = e;
            }
            if (d < best) { best = d; b = j; }
        }
        if (b < 0) continue;
        const HwVert *o = &p->v[p->it[b].first];
        for (int k = 0; k < q->n; k++) from[f + k] = (From){ o[k].x + ox, o[k].y + oy, v[k].z, v[k].pw };
    }
    c->matched = 1;
}

/* the picture for this present. Returns 0 when it is the one the game shows (put back as it was if needed) */
int lerp_present(int s, int *sx, int *sy, int w, int h) {
    const uint64_t now = cpu.cycles;
    scale = s;
    if (!lerp_on()) return 0;
    st_present++;
    if (logging() && st_present % 300 == 0) {
        rt_logf("lerp: of 300 presents %u between, %u next not there, %u stale, %u not whole, %u cut, %u redraws\n",
                st_mid, st_wait, st_stale, st_bad, st_cut, st_redraw);
        st_mid = st_wait = st_stale = st_bad = st_cut = st_redraw = 0;
    }
    List *c = CUR, *p = PREV;
    const double frame = CYCLES_PER_FRAME;
    int go = 0;
    look(p);
    if (!flip_len || flip_len > 8 * frame || flip_len < 1.4 * frame) st_bad++;
    else if (c->ni < 8 || c->nv * 2 < p->nv) st_wait++;
    else {
        look(c);
        if (c->stale || p->ni == 0) st_stale++;
        else if (!c->ok || !p->ni || p->ax1 - p->ax0 != c->ax1 - c->ax0 || p->ay1 - p->ay0 != c->ay1 - c->ay0) st_bad++;
        else if (*sx + w / 2 < p->ax0 || *sx + w / 2 > p->ax1 || *sy + h / 2 < p->ay0 || *sy + h / 2 > p->ay1) st_bad++;
        else {
            if (!c->matched) match(c, p);
            if (c->matched < 0) st_cut++; else go = 1;
        }
    }
    if (!go) {   /* only what is shown has to be right */
        for (int i = 0; i < 3; i++) if (lists[i].dirty && overlap(&lists[i], *sx, *sy, *sx + w - 1, *sy + h - 1)) redraw(&lists[i], 1);
        return 0;
    }
    c->was = 1;
    double a = (double)(now - flip_at) / (double)flip_len;
    if (a > 0.97) a = 1;
    if (a < 0.03) { if (p->dirty) redraw(p, 1); return 0; }
    st_mid++;
    if (a < 1 || c->dirty) redraw(c, (float)a);
    *sx += c->ax0 - p->ax0; *sy += c->ay0 - p->ay0;
    return 1;
}
#endif
