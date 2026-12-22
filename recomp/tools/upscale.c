/* upscale.c: the quick HD texture maker's 4x enlarger (no AI, no downloads; tools/quickpack.py drives it).

   Two 2x passes in the manner of xBR (Hyllian's edge rule): where a hard line runs diagonally its steps are rounded
   off, where a picture is softly shaded it is interpolated, and anything else keeps its texels. No colour is made
   that wasn't next to that spot. See-through texels stay see-through (the PS1 has no partial transparency in a
   texture): their colour is first filled from the neighbours, so no dark fringe is enlarged with the edge.

   Each piece of a texture block that faces show (a tile) is enlarged on its own, so nothing bleeds in from the
   unrelated tiles beside it; a tile whose opposite edges match is enlarged as repeating, so it stays seamless.

   stdin, repeated:  u32 w, u32 h, u32 n, n x u16 {u0, v0, u1, v1} (painted in this order), w*h RGBA
                     (w = 0 ends)
   stdout per input: u32 4w, u32 4h, 4w*4h RGBA                                    all little-endian */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#define PAD 4          /* texels around a tile before enlarging: the rule looks 2 texels out */
#define EQ 14.0f       /* below this distance two colours count as the same (a 15-bit step is 8) */
#define SPECK 4.0f     /* a speck differs from its four neighbours by at least this (faint ones too) */
#define SMOOTH 44.0f   /* a 2 x 2 spot whose colours all lie this close is shaded: interpolated */

typedef struct { float c[4]; } px;   /* r g b a, 0..255 */
typedef struct { int w, h; px *p; } img;

static img mk(int w, int h) { img m = { w, h, calloc((size_t)w * h, sizeof(px)) }; if (!m.p) exit(3); return m; }
static px at(const img *m, int x, int y) {
    x = x < 0 ? 0 : x >= m->w ? m->w - 1 : x;
    y = y < 0 ? 0 : y >= m->h ? m->h - 1 : y;
    return m->p[(size_t)y * m->w + x];
}

static float dist(px a, px b) {   /* YUV-weighted, as xBR; see-through against solid counts fully */
    float dr = a.c[0] - b.c[0], dg = a.c[1] - b.c[1], db = a.c[2] - b.c[2];
    float y = 0.299f * dr + 0.587f * dg + 0.114f * db;
    return fabsf(y) + 0.146f * fabsf(db - y) + 0.125f * fabsf(dr - y) + fabsf(a.c[3] - b.c[3]);
}
static int eq(px a, px b) { return dist(a, b) < EQ; }
static px mix(px a, px b, float t) { px o; for (int k = 0; k < 4; k++) o.c[k] = a.c[k] + (b.c[k] - a.c[k]) * t; return o; }

/* speckled spots (carpet, grass, sand): many texels there differ from all four next to them. Rounding their
   corners would join the specks into worms, so there texels are only made bigger. */
static unsigned char *speckles(const img *s) {
    unsigned char *lone = calloc((size_t)s->w * s->h, 1), *busy = calloc((size_t)s->w * s->h, 1);
    if (!lone || !busy) exit(3);
    for (int y = 0; y < s->h; y++)
        for (int x = 0; x < s->w; x++) {
            const px E = at(s, x, y);
            lone[(size_t)y * s->w + x] = dist(E, at(s, x - 1, y)) > SPECK && dist(E, at(s, x + 1, y)) > SPECK &&
                                         dist(E, at(s, x, y - 1)) > SPECK && dist(E, at(s, x, y + 1)) > SPECK;
        }
    for (int y = 0; y < s->h; y++)
        for (int x = 0; x < s->w; x++) {
            int n = 0;
            for (int dy = -2; dy <= 2; dy++)
                for (int dx = -2; dx <= 2; dx++) {
                    const int xx = x + dx, yy = y + dy;
                    if (xx >= 0 && yy >= 0 && xx < s->w && yy < s->h) n += lone[(size_t)yy * s->w + xx];
                }
            busy[(size_t)y * s->w + x] = n >= 5;   /* 5 of 25 */
        }
    free(lone);
    return busy;
}

static img pass2x(const img *s) {
    img d = mk(s->w * 2, s->h * 2);
    unsigned char *busy = speckles(s);
    for (int y = 0; y < s->h; y++)
        for (int x = 0; x < s->w; x++) {
            const px E = at(s, x, y);
            if (busy[(size_t)y * s->w + x]) {
                for (int q = 0; q < 4; q++) d.p[(size_t)(2 * y + (q >> 1)) * d.w + 2 * x + (q & 1)] = E;
                continue;
            }
            for (int q = 0; q < 4; q++) {
                const int sx = q & 1 ? 1 : -1, sy = q & 2 ? 1 : -1;   /* the corner of E this output texel is in */
                const px F = at(s, x + sx, y), H = at(s, x, y + sy), I = at(s, x + sx, y + sy);
                const px D = at(s, x - sx, y), B = at(s, x, y - sy);
                const px C = at(s, x + sx, y - sy), G = at(s, x - sx, y + sy);
                const px F4 = at(s, x + 2 * sx, y), I4 = at(s, x + 2 * sx, y + sy);
                const px H5 = at(s, x, y + 2 * sy), I5 = at(s, x + sx, y + 2 * sy);
                const float e = dist(E, C) + dist(E, G) + dist(I, F4) + dist(I, H5) + 4 * dist(H, F);
                const float i = dist(H, D) + dist(H, I5) + dist(F, I4) + dist(F, B) + 4 * dist(E, I);
                px o = E;
                if (e < i && ((!eq(F, B) && !eq(H, D)) || (eq(E, I) && !eq(F, I4) && !eq(H, I5)) || eq(E, G) || eq(E, C))) {
                    o = mix(E, dist(E, F) <= dist(E, H) ? F : H, 0.5f);   /* a line across this corner: round it */
                } else {
                    float most = 0;
                    const px *n[4] = { &E, &F, &H, &I };
                    for (int a = 0; a < 4; a++)
                        for (int b = a + 1; b < 4; b++) { float t = dist(*n[a], *n[b]); if (t > most) most = t; }
                    if (most < SMOOTH)        /* soft shading: bilinear, the output texel a quarter texel off E */
                        for (int k = 0; k < 4; k++) o.c[k] = (9 * E.c[k] + 3 * F.c[k] + 3 * H.c[k] + I.c[k]) / 16;
                }
                d.p[(size_t)(2 * y + (q & 2 ? 1 : 0)) * d.w + 2 * x + (q & 1)] = o;
            }
        }
    free(busy);
    return d;
}

/* see-through texels take the mean colour of their solid neighbours, ring by ring */
static void fill_holes(img *m) {
    const int n = m->w * m->h;
    unsigned char *known = malloc((size_t)n), *next = malloc((size_t)n);
    if (!known || !next) exit(3);
    int left = 0;
    for (int k = 0; k < n; k++) { known[k] = m->p[k].c[3] >= 128; left += !known[k]; }
    while (left && left < n) {
        memcpy(next, known, (size_t)n);
        int done = 0;
        for (int y = 0; y < m->h; y++)
            for (int x = 0; x < m->w; x++) {
                const int k = y * m->w + x;
                if (known[k]) continue;
                float s[3] = { 0 }; int c = 0;
                static const int dx[4] = { 1, -1, 0, 0 }, dy[4] = { 0, 0, 1, -1 };
                for (int j = 0; j < 4; j++) {
                    const int xx = x + dx[j], yy = y + dy[j];
                    if (xx < 0 || yy < 0 || xx >= m->w || yy >= m->h || !known[yy * m->w + xx]) continue;
                    for (int ch = 0; ch < 3; ch++) s[ch] += m->p[yy * m->w + xx].c[ch];
                    c++;
                }
                if (c) { for (int ch = 0; ch < 3; ch++) m->p[k].c[ch] = s[ch] / c; next[k] = 1; done++; }
            }
        memcpy(known, next, (size_t)n);
        left -= done;
        if (!done) break;
    }
    free(known); free(next);
}

/* does the tile go on with itself across this axis (0 = rows follow rows)? Its first and last line differ no more
   than its lines do from one to the next. Same rule as hdpack.py's surround(). */
static int repeats(const img *t, int axis) {
    const int len = axis ? t->w : t->h, across = axis ? t->h : t->w;
    if (len < 2) return 1;
    double inside = 0, ends = 0;
    for (int l = 0; l < len; l++)
        for (int a = 0; a < across; a++) {
            const px p = axis ? at(t, l, a) : at(t, a, l);
            const px nx = axis ? at(t, l + 1, a) : at(t, a, l + 1);
            for (int k = 0; k < 4; k++) {
                if (l + 1 < len) inside += fabsf(p.c[k] - nx.c[k]);
                if (l == 0) {
                    const px last = axis ? at(t, len - 1, a) : at(t, a, len - 1);
                    ends += fabsf(p.c[k] - last.c[k]);
                }
            }
        }
    inside /= (double)(len - 1) * across * 4;
    ends /= (double)across * 4;
    return ends <= inside * 1.3 + 1;
}

static img enlarge_tile(const img *pic, int u0, int v0, int u1, int v1) {
    img t = mk(u1 - u0, v1 - v0);
    for (int y = 0; y < t.h; y++)
        for (int x = 0; x < t.w; x++) t.p[(size_t)y * t.w + x] = pic->p[(size_t)(v0 + y) * pic->w + u0 + x];
    const int wrapx = repeats(&t, 1), wrapy = repeats(&t, 0);
    fill_holes(&t);
    img p = mk(t.w + 2 * PAD, t.h + 2 * PAD);
    for (int y = 0; y < p.h; y++)
        for (int x = 0; x < p.w; x++) {
            int sx = x - PAD, sy = y - PAD;
            if (wrapx) sx = ((sx % t.w) + t.w) % t.w;
            if (wrapy) sy = ((sy % t.h) + t.h) % t.h;
            p.p[(size_t)y * p.w + x] = at(&t, sx, sy);
        }
    img a = pass2x(&p), b = pass2x(&a);
    img o = mk(t.w * 4, t.h * 4);
    for (int y = 0; y < o.h; y++)
        memcpy(&o.p[(size_t)y * o.w], &b.p[(size_t)(y + 4 * PAD) * b.w + 4 * PAD], (size_t)o.w * sizeof(px));
    free(t.p); free(p.p); free(a.p); free(b.p);
    return o;
}

static int rd(void *p, size_t n) { return fread(p, 1, n, stdin) == n; }

int main(void) {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    for (;;) {
        uint32_t hd[3];
        if (!rd(hd, sizeof hd) || !hd[0]) return 0;
        const int w = (int)hd[0], h = (int)hd[1], n = (int)hd[2];
        if (w > 4096 || h > 4096 || n > 65536) return 2;
        uint16_t *parts = malloc((size_t)n * 8 + 8);
        uint8_t *raw = malloc((size_t)w * h * 4);
        if (!parts || !raw || !rd(parts, (size_t)n * 8) || !rd(raw, (size_t)w * h * 4)) return 2;
        img pic = mk(w, h);
        for (int k = 0; k < w * h; k++)
            for (int c = 0; c < 4; c++) pic.p[k].c[c] = raw[k * 4 + c];
        img out = mk(w * 4, h * 4);
        for (int j = 0; j < n; j++) {
            int u0 = parts[4 * j], v0 = parts[4 * j + 1], u1 = parts[4 * j + 2], v1 = parts[4 * j + 3];
            if (u1 > w) u1 = w;
            if (v1 > h) v1 = h;
            if (u0 >= u1 || v0 >= v1) continue;
            img t = enlarge_tile(&pic, u0, v0, u1, v1);
            for (int y = 0; y < t.h; y++)
                memcpy(&out.p[(size_t)(4 * v0 + y) * out.w + 4 * u0], &t.p[(size_t)y * t.w], (size_t)t.w * sizeof(px));
            free(t.p);
        }
        uint8_t *o = malloc((size_t)out.w * out.h * 4);
        if (!o) return 3;
        for (int k = 0; k < out.w * out.h; k++) {
            for (int c = 0; c < 3; c++) {
                const float v = out.p[k].c[c] + 0.5f;
                o[k * 4 + c] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
            }
            o[k * 4 + 3] = out.p[k].c[3] >= 128 ? 255 : 0;
        }
        const uint32_t oh[2] = { (uint32_t)out.w, (uint32_t)out.h };
        fwrite(oh, 1, sizeof oh, stdout);
        fwrite(o, 1, (size_t)out.w * out.h * 4, stdout);
        fflush(stdout);
        free(o); free(out.p); free(pic.p); free(parts); free(raw);
    }
}
