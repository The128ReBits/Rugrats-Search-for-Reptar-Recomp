/* Seasonal Decorations (2026-12-18, user: "a Christmas tree in the space in front of Tommy, with a few presents
   underneath"; F1 Enhancements, ini [game] seasonal, default 1 On; RUGRATS_SEASONAL=0/1 overrides it).

   The models are our own, built here from code (no game data): untextured flat-shaded polygons in the game's model
   record format, so the game draws them like any other prop. hubrooms.c puts them into the house's model bank and adds
   one spawn record for each when the house (db 1) loads.

   Model record (a DBxxMOD.BIN bank entry, offsets from the record start):
     +0x00 0                 +0x04 0x441800 + 4 * colours (the authoring tool's value; kept the same)
     +0x08 boxes << 16 | radius            +0x0c 0x24 = offset of the boxes
     +0x10 colours << 16 | vertices        +0x14 vertices offset (8 bytes each: x, y, z, 0)
     +0x18 colour table offset (4 bytes each: r, g, b, 0)     +0x1c face groups offset      +0x20 0
     +0x24 boxes, 16 bytes each: min x, y, z, 0, max x, y, z, radius
   Face groups: u16 type, u16 count, then count faces; 0x00ff ends the list. Flat triangle 0x20 / flat quad 0x28,
   12 bytes: +0 flags (bit 0 = double sided), +4 corner indices (u8; quads are a strip: 0,1,2 and 1,2,3), +8 r, g, b,
   GP0 code. y is down (negative = up). A face is front-facing when cross(v1 - v0, v2 - v0) points into the model
   (checked on the hub's milk bottle, bank 521). Lighting is not applied by the game to these colours (they are drawn
   as they are, as the bottle's), so the shading is baked in per face from one light direction.

   Objects: the game's global object table (56-byte records, +0 = bank id) has many static-prop records the hub never
   spawns whose bank ids are not in the hub's bank; laid out exactly as the bedside table's (object 66). The tree is
   object 24 (bank 631), the presents object 25 (bank 607).

   Placement: the living room floor (room 23, floor y 1024), against the wall (x 0) ahead of where the user's save (Test Build
   slot 1, 2026-12-18 18:41, Tommy at 2848,779,13902, camera looking along x -0.46, z +0.89) has Tommy, to the right of
   the toy guitar (1874,958,16583). */
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <stdint.h>
#include "hw.h"
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define MAXV 256
#define MAXF 512
typedef struct {
    int16_t v[MAXV][3]; int nv;
    struct { uint8_t n, ds, i[4], c[3]; } f[MAXF]; int nf;
} Mdl;

static const double LX = 0.35, LY = -0.85, LZ = 0.40;   /* toward the light: from above, front, a bit right */

#define TREE_SCALE    2.0    /* 2026-12-18 user: "make the tree bigger", then "bigger than that" (1.0 = 2455 tall with
                                the star; 2.0 = 4910, the room is 5120 floor to ceiling) */
#define PRESENT_SCALE 1.5    /* the presents with it (sizes and distances from the trunk) */
static double vscale = 1;     /* every vertex is scaled by this (the tree's parts are laid out at size 1.0) */
static int vtx(Mdl *m, double x, double y, double z) {
    if (m->nv >= MAXV) return 0;
    x *= vscale; y *= vscale; z *= vscale;
    m->v[m->nv][0] = (int16_t)lround(x); m->v[m->nv][1] = (int16_t)lround(y); m->v[m->nv][2] = (int16_t)lround(z);
    return m->nv++;
}
static void sub3(const int16_t *a, const int16_t *b, double *o) { for (int k = 0; k < 3; k++) o[k] = (double)a[k] - b[k]; }
static void cross3(const double *a, const double *b, double *o) {
    o[0] = a[1] * b[2] - a[2] * b[1]; o[1] = a[2] * b[0] - a[0] * b[2]; o[2] = a[0] * b[1] - a[1] * b[0];
}
/* shade: base colour * (ambient + diffuse) from the outward normal; emissive = as given */
static void shade(const double n[3], const uint8_t rgb[3], int emissive, uint8_t out[3]) {
    double l = sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]), d = 0;
    const double ll = sqrt(LX * LX + LY * LY + LZ * LZ);
    if (l > 0) d = (n[0] * LX + n[1] * LY + n[2] * LZ) / (l * ll);
    double k = emissive ? 0.85 + 0.15 * fabs(d) : 0.55 + 0.45 * (d > 0 ? d : 0) + 0.1 * (d < 0 ? -d : 0) * 0.5;
    for (int c = 0; c < 3; c++) { double v = rgb[c] * k; out[c] = (uint8_t)(v > 255 ? 255 : v < 0 ? 0 : v); }
}
/* face with corners a..(d) in perimeter order; out = a point inside the piece (orients the face outward) */
static void face(Mdl *m, int n, const int *p, const double out[3], const uint8_t rgb[3], int ds, int emissive) {
    if (m->nf >= MAXF) return;
    double e1[3], e2[3], nr[3], cen[3] = { 0, 0, 0 };
    sub3(m->v[p[1]], m->v[p[0]], e1); sub3(m->v[p[2]], m->v[p[0]], e2); cross3(e1, e2, nr);
    for (int k = 0; k < n; k++) for (int c = 0; c < 3; c++) cen[c] += m->v[p[k]][c] / (double)n;
    const double dir[3] = { cen[0] - out[0], cen[1] - out[1], cen[2] - out[2] };
    double s = nr[0] * dir[0] + nr[1] * dir[1] + nr[2] * dir[2];   /* > 0: this perimeter's normal points outward */
    int q[4];
    for (int k = 0; k < n; k++) q[k] = p[k];
    if (s > 0) {                       /* front faces need the normal of the first three pointing inward: reverse */
        for (int k = 0; k < n; k++) q[k] = p[(n - k) % n];
        for (int c = 0; c < 3; c++) nr[c] = -nr[c];
    }
    const double outn[3] = { -nr[0], -nr[1], -nr[2] };
    m->f[m->nf].n = (uint8_t)n; m->f[m->nf].ds = (uint8_t)ds;
    if (n == 4) { m->f[m->nf].i[0] = (uint8_t)q[0]; m->f[m->nf].i[1] = (uint8_t)q[1]; m->f[m->nf].i[2] = (uint8_t)q[3]; m->f[m->nf].i[3] = (uint8_t)q[2]; }
    else for (int k = 0; k < 3; k++) m->f[m->nf].i[k] = (uint8_t)q[k];
    shade(outn, rgb, emissive, m->f[m->nf].c);
    m->nf++;
}
static void tri(Mdl *m, int a, int b, int c, const double o[3], const uint8_t rgb[3], int ds, int em) { const int p[3] = { a, b, c }; face(m, 3, p, o, rgb, ds, em); }
static void quad(Mdl *m, int a, int b, int c, int d, const double o[3], const uint8_t rgb[3], int ds, int em) { const int p[4] = { a, b, c, d }; face(m, 4, p, o, rgb, ds, em); }

/* box turned by yaw about its centre (cx, cz), bottom at y0, height h (up = -y); bottom face left out */
static void box(Mdl *m, double cx, double y0, double cz, double w, double d, double h, double yaw, const uint8_t rgb[3]) {
    const double c = cos(yaw), s = sin(yaw);
    int v[8];
    for (int k = 0; k < 8; k++) {
        const double lx = (k & 1 ? 0.5 : -0.5) * w, lz = (k & 2 ? 0.5 : -0.5) * d, y = k & 4 ? y0 - h : y0;
        v[k] = vtx(m, cx + lx * c - lz * s, y, cz + lx * s + lz * c);
    }
    const double o[3] = { cx, y0 - h / 2, cz };
    quad(m, v[4], v[5], v[7], v[6], o, rgb, 0, 0);   /* top */
    quad(m, v[0], v[1], v[5], v[4], o, rgb, 0, 0);
    quad(m, v[2], v[3], v[7], v[6], o, rgb, 0, 0);
    quad(m, v[0], v[2], v[6], v[4], o, rgb, 0, 0);
    quad(m, v[1], v[3], v[7], v[5], o, rgb, 0, 0);
}
static void octa(Mdl *m, double x, double y, double z, double r, const uint8_t rgb[3]) {   /* ornament */
    const int t = vtx(m, x, y - r, z), b = vtx(m, x, y + r, z);
    int e[4];
    for (int k = 0; k < 4; k++) e[k] = vtx(m, x + r * cos(k * M_PI / 2 + 0.4), y, z + r * sin(k * M_PI / 2 + 0.4));
    const double o[3] = { x, y, z };
    for (int k = 0; k < 4; k++) { tri(m, t, e[k], e[(k + 1) % 4], o, rgb, 0, 1); tri(m, b, e[k], e[(k + 1) % 4], o, rgb, 0, 1); }
}
/* five-pointed star in the plane through the y axis at angle a (a = 0: the x-y plane) */
static void star(Mdl *m, double cy, double ro, double ri, double th, double a) {
    static const uint8_t gold[3] = { 255, 214, 40 };
    const double nx = -sin(a), nz = cos(a), ux = cos(a), uz = sin(a);   /* plane normal, in-plane horizontal */
    const int f = vtx(m, nx * th, cy, nz * th), b = vtx(m, -nx * th, cy, -nz * th);
    int r[10];
    for (int k = 0; k < 10; k++) {
        const double ang = -M_PI / 2 + k * M_PI / 5, rr = k & 1 ? ri : ro;
        r[k] = vtx(m, ux * rr * cos(ang), cy + rr * sin(ang), uz * rr * cos(ang));
    }
    const double o[3] = { 0, cy, 0 };
    for (int k = 0; k < 10; k++) { tri(m, f, r[k], r[(k + 1) % 10], o, gold, 0, 1); tri(m, b, r[k], r[(k + 1) % 10], o, gold, 0, 1); }
}

static void build_tree(Mdl *m) {
    static const uint8_t skirt_r[3] = { 200, 30, 36 }, skirt_w[3] = { 235, 235, 235 }, bark[3] = { 104, 62, 30 };
    static const uint8_t green[3][3] = { { 30, 112, 46 }, { 36, 128, 52 }, { 24, 96, 40 } };
    static const uint8_t orn[5][3] = { { 225, 30, 30 }, { 245, 190, 40 }, { 50, 90, 235 }, { 210, 210, 225 }, { 170, 60, 200 } };
    /* tree skirt: 12 slices, red and white, just above the floor */
    {
        const int c = vtx(m, 0, -10, 0);
        int r[12];
        for (int k = 0; k < 12; k++) r[k] = vtx(m, 760 * cos(k * M_PI / 6), -10, 760 * sin(k * M_PI / 6));
        const double o[3] = { 0, 100, 0 };
        for (int k = 0; k < 12; k++) tri(m, c, r[k], r[(k + 1) % 12], o, k & 1 ? skirt_w : skirt_r, 0, 0);
    }
    /* trunk: hexagonal, floor to the lowest branches */
    {
        int lo[6], hi[6];
        for (int k = 0; k < 6; k++) {
            lo[k] = vtx(m, 85 * cos(k * M_PI / 3), -10, 85 * sin(k * M_PI / 3));
            hi[k] = vtx(m, 85 * cos(k * M_PI / 3), -340, 85 * sin(k * M_PI / 3));
        }
        const double o[3] = { 0, -170, 0 };
        for (int k = 0; k < 6; k++) quad(m, lo[k], lo[(k + 1) % 6], hi[(k + 1) % 6], hi[k], o, bark, 0, 0);
    }
    /* four tiers of branches: cones whose rim zigzags in and out and droops at the tips */
    static const double tier[4][3] = { { 680, -300, -1150 }, { 545, -760, -1520 }, { 410, -1160, -1860 }, { 270, -1520, -2160 } };
    int on = 0;
    for (int t = 0; t < 4; t++) {
        const double R = tier[t][0], yb = tier[t][1], yt = tier[t][2], tw = t * 0.26;
        const int ap = vtx(m, 0, yt, 0), un = vtx(m, 0, yb - 140, 0);
        int r[12];
        for (int k = 0; k < 12; k++) {
            const double a = k * M_PI / 6 + tw, rr = k & 1 ? R * 0.80 : R;
            r[k] = vtx(m, rr * cos(a), k & 1 ? yb - 50 : yb + 25, rr * sin(a));
        }
        const double oc[3] = { 0, yb + 60, 0 }, ou[3] = { 0, yb - 500, 0 };
        for (int k = 0; k < 12; k++) {
            tri(m, ap, r[k], r[(k + 1) % 12], oc, green[(k + t) % 3], 0, 0);
            tri(m, un, r[k], r[(k + 1) % 12], ou, green[2], 0, 0);
        }
        /* ornaments on the cone, 62% of the way down from the tip, a little out from its surface */
        const int no = t == 3 ? 2 : 4;
        for (int k = 0; k < no; k++) {
            const double a = k * 2 * M_PI / no + (t & 1) * M_PI / no + tw + 0.3, f = 0.66;
            const double rr = R * f + 38, y = yt + (yb - yt) * f + 10;
            octa(m, rr * cos(a), y, rr * sin(a), t == 0 ? 62 : 52, orn[on++ % 5]);
        }
    }
    star(m, -2280, 175, 72, 34, 0);
    star(m, -2280, 175, 72, 34, M_PI / 2);
}

static void build_presents(Mdl *m) {
    /* box colour, ribbon colour; placed around the tree's front (local +z) at its skirt's edge */
    static const struct { double a, r, w, d, h, yaw; uint8_t box[3], rib[3]; } p[] = {
        {  0.05, 640, 360, 300, 260,  0.20, { 200,  28,  36 }, { 245, 200,  60 } },
        {  0.75, 700, 280, 280, 330, -0.35, {  40, 140,  70 }, { 220,  30,  40 } },
        { -0.70, 690, 400, 260, 200,  0.55, {  50,  90, 220 }, { 240, 240, 240 } },
        {  1.45, 640, 240, 240, 200,  0.10, { 240, 190,  50 }, { 200,  30,  40 } },
        { -1.40, 620, 300, 220, 270, -0.20, { 150,  60, 190 }, { 225, 225, 235 } },
        { -0.35, 980, 220, 200, 170,  0.80, { 235, 235, 235 }, {  40, 140,  70 } },
    };
    for (size_t i = 0; i < sizeof p / sizeof p[0]; i++) {
        const double cx = p[i].r * sin(p[i].a), cz = p[i].r * cos(p[i].a), e = 7, rw = p[i].w * 0.16;
        box(m, cx, 0, cz, p[i].w, p[i].d, p[i].h, p[i].yaw, p[i].box);
        box(m, cx, 0, cz, p[i].w + 2 * e, rw, p[i].h + e, p[i].yaw, p[i].rib);   /* ribbons, over the top and down */
        box(m, cx, 0, cz, rw, p[i].d + 2 * e, p[i].h + e, p[i].yaw, p[i].rib);
        {   /* bow: two loops leaning out from the top centre, double sided */
            const double c = cos(p[i].yaw), s = sin(p[i].yaw), top = -(p[i].h + e), L = p[i].w * 0.24;
            const int k0 = vtx(m, cx, top - 4, cz);
            int lp[4];
            for (int k = 0; k < 4; k++) {
                const double lx = (k < 2 ? -L : L), lz = (k & 1 ? 0.35 : -0.35) * L;
                lp[k] = vtx(m, cx + lx * c - lz * s, top - L * 0.55, cz + lx * s + lz * c);
            }
            const double o[3] = { cx, top + 50, cz };
            tri(m, k0, lp[0], lp[1], o, p[i].rib, 1, 0);
            tri(m, k0, lp[2], lp[3], o, p[i].rib, 1, 0);
        }
    }
}

static void w16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }
static void w32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
/* which: 0 = tree, 1 = presents. Returns a malloc'd model record, NULL on failure. */
uint8_t *seasonal_model(int which, uint32_t *len) {
    Mdl *m = calloc(1, sizeof *m);
    if (!m) return NULL;
    vscale = which == 0 ? TREE_SCALE : PRESENT_SCALE;
    if (which == 0) build_tree(m); else build_presents(m);
    vscale = 1;
    if (m->nv >= MAXV || m->nf >= MAXF) { rt_logf("seasonal: model %d too big (%d vertices, %d faces)\n", which, m->nv, m->nf); free(m); return NULL; }
    int mn[3] = { 32767, 32767, 32767 }, mx[3] = { -32768, -32768, -32768 };
    double rad = 0;
    for (int i = 0; i < m->nv; i++) {
        double d = 0;
        for (int k = 0; k < 3; k++) {
            if (m->v[i][k] < mn[k]) mn[k] = m->v[i][k];
            if (m->v[i][k] > mx[k]) mx[k] = m->v[i][k];
            d += (double)m->v[i][k] * m->v[i][k];
        }
        if (sqrt(d) > rad) rad = sqrt(d);
    }
    int nt = 0, nq = 0;
    for (int i = 0; i < m->nf; i++) { if (m->f[i].n == 3) nt++; else nq++; }
    const uint32_t nc = 1, vo = 0x24 + 16, co = vo + 8u * m->nv, fo = co + 4 * nc;
    const uint32_t n = fo + (nt ? 4 : 0) + 12u * nt + (nq ? 4 : 0) + 12u * nq + 4;
    uint8_t *r = calloc(1, n);
    if (!r) { free(m); return NULL; }
    const uint32_t R = (uint32_t)ceil(rad) + 1;
    w32(r + 4, 0x441800u + 4 * nc);
    w32(r + 8, 1u << 16 | R);
    w32(r + 0xc, 0x24);
    w32(r + 0x10, nc << 16 | (uint32_t)m->nv);
    w32(r + 0x14, vo); w32(r + 0x18, co); w32(r + 0x1c, fo);
    for (int k = 0; k < 3; k++) { w16(r + 0x24 + 2 * k, (uint16_t)(int16_t)mn[k]); w16(r + 0x2c + 2 * k, (uint16_t)(int16_t)mx[k]); }
    w16(r + 0x32, (uint16_t)R);
    for (int i = 0; i < m->nv; i++) for (int k = 0; k < 3; k++) w16(r + vo + 8 * i + 2 * k, (uint16_t)m->v[i][k]);
    w32(r + co, 0x00808080u);
    uint8_t *a = r + fo;
    for (int g = 0; g < 2; g++) {
        const int want = g ? 4 : 3, cnt = g ? nq : nt;
        if (!cnt) continue;
        w16(a, g ? 0x28 : 0x20); w16(a + 2, (uint16_t)cnt); a += 4;
        for (int i = 0; i < m->nf; i++) {
            if (m->f[i].n != want) continue;
            w32(a, m->f[i].ds);
            for (int k = 0; k < want; k++) a[4 + k] = m->f[i].i[k];
            a[8] = m->f[i].c[0]; a[9] = m->f[i].c[1]; a[10] = m->f[i].c[2]; a[11] = (uint8_t)(g ? 0x28 : 0x20);
            a += 12;
        }
    }
    w16(a, 0xff); w16(a + 2, 1);
    *len = n;
    rt_logf("seasonal: %s model %d vertices, %d triangles, %d quads, radius %u, %u bytes\n", which ? "presents" : "tree",
            m->nv, nt, nq, R, n);
    free(m);
    return r;
}

int seasonal_on(void) {
    static int env = -2;
    if (env == -2) { const char *e = getenv("RUGRATS_SEASONAL"); env = e ? atoi(e) != 0 : -1; }
    return env >= 0 ? env : opt.seasonal;
}
