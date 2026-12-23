/* Sound output buffer (audio_out.h).

   The game's clock and the sound card's never agree, and a slow picture holds the sound back with it. This used to be a
   queue that inserted 33 ms of silence whenever it ran dry: a pop, and a burst of them while the pace settled after a
   level loaded. Now:
   - near the target the read speed follows the queue by up to 0.5 % (cubic interpolation), which nobody hears;
   - when it runs low, the last 5-20 ms are played again, and when it runs over a piece is skipped. The splice is made
     where the waveform matches itself best and crossfaded, so the pitch stays and there is no click (WSOLA);
   - only when nothing comes for ~1/6 s (loading, a dragged window) does it fade out, and it fades back in after. */
#include <math.h>
#include <string.h>
#include "audio_out.h"

enum {
    RING = 32768,
    TARGET = 2000,        /* frames waiting that we aim for (45 ms), measured before each pull */
    LOW = 660,            /* below this, repeat */
    HIGH = 4400,          /* above this, skip */
    FADE = 256,           /* crossfade of a splice */
    LAG_MIN = 220, LAG_MAX = 900,
    HISTORY = 2048,       /* already played frames kept for the splices */
    MAX_REPEAT = 6615,    /* repeated in a row without anything new (150 ms) */
    GAIN_STEP = 65536 / 441
};

AoStats ao_stats;
static int16_t ring[RING * 2];
static uint32_t wr;              /* frames written, ever */
static uint32_t rd;              /* frame being read ... */
static double rd_frac;           /* ... and how far into it */
static double level = TARGET;    /* smoothed queue */
static int repeated, playing;
static int32_t gain;             /* 16.16: fades around a stall */
static struct { int left; uint32_t from; } fade;   /* crossfade in progress, from the old position */

#define AT(i, c) ring[((i) & (RING - 1)) * 2 + (uint32_t)(c)]

int ao_queued(void) { return (int32_t)(wr - rd) > 0 ? (int)(wr - rd) : 0; }

void ao_push(const int16_t *lr, int frames) {
    if (frames <= 0) return;
    if (ao_queued() + frames > RING - HISTORY) {   /* fast-forward with nobody listening */
        rd = wr - TARGET; fade.left = 0;
        ao_stats.cut++;
    }
    for (int i = 0; i < frames; i++, wr++) { AT(wr, 0) = lr[i * 2]; AT(wr, 1) = lr[i * 2 + 1]; }
    repeated = 0;
}

/* How well the sound at b continues the sound at a (-1..1) */
static double likeness(uint32_t a, uint32_t b, int step) {
    double ab = 0, aa = 1, bb = 1;
    for (int i = 0; i < FADE; i += step) {
        double x = AT(a + (uint32_t)i, 0) + AT(a + (uint32_t)i, 1), y = AT(b + (uint32_t)i, 0) + AT(b + (uint32_t)i, 1);
        ab += x * y; aa += x * x; bb += y * y;
    }
    return ab / sqrt(aa * bb);
}

static int splice(int dir) {   /* -1 = go back and repeat, 1 = skip ahead; returns by how much */
    int best = LAG_MIN; double top = -2;
    for (int lag = LAG_MIN; lag <= LAG_MAX; lag += 4) {
        double l = likeness(rd, rd + (uint32_t)(dir * lag), 4);
        if (l > top) { top = l; best = lag; }
    }
    const int mid = best; top = -2;
    for (int lag = mid - 3; lag <= mid + 3; lag++) {
        double l = likeness(rd, rd + (uint32_t)(dir * lag), 1);
        if (l > top) { top = l; best = lag; }
    }
    fade.from = rd;
    fade.left = FADE;
    rd += (uint32_t)(dir * best);
    return best;
}

static double cubic(uint32_t i, int c, double t) {   /* between frames i and i + 1 */
    const double a = AT(i - 1, c), b = AT(i, c), d = AT(i + 1, c), e = AT(i + 2, c);
    return b + 0.5 * t * (d - a + t * (2 * a - 5 * b + 4 * d - e + t * (3 * (b - d) + e - a)));
}

void ao_pull(int16_t *lr, int frames) {
    if (!playing) {   /* start, or start again after a stall, with the queue at its target */
        if (ao_queued() < TARGET) { memset(lr, 0, (size_t)frames * 4); return; }
        playing = 1; gain = 0; repeated = 0; level = TARGET; fade.left = 0;
    }
    level += (ao_queued() - level) * 0.05;
    double speed = 1.0 + (level - TARGET) / TARGET * 0.005;
    if (speed > 1.005) speed = 1.005;
    if (speed < 0.995) speed = 0.995;
    for (int i = 0; i < frames; i++) {
        const int q = (int)(int32_t)(wr - rd);
        int fading_out = 0;
        if (!fade.left) {
            if (q < LOW) {
                if (repeated < MAX_REPEAT) { repeated += splice(-1); ao_stats.stretched++; }
                else fading_out = 1;
            } else if (q > HIGH) { splice(1); ao_stats.cut++; }
        }
        if (fading_out) {
            gain -= GAIN_STEP;
            if (gain <= 0 || q < 4) {   /* a stall: silence until the queue is full again */
                gain = 0; playing = 0; ao_stats.stalls++;
                memset(lr + i * 2, 0, (size_t)(frames - i) * 4);
                return;
            }
        } else if (gain < 65536) { gain += GAIN_STEP; if (gain > 65536) gain = 65536; }
        for (int c = 0; c < 2; c++) {
            double s = cubic(rd, c, rd_frac);
            if (fade.left) {
                const double w = (double)fade.left / FADE;
                s = s * (1 - w) + cubic(fade.from, c, rd_frac) * w;
            }
            s = s * gain / 65536.0;
            lr[i * 2 + c] = (int16_t)lrint(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
        }
        rd_frac += speed;
        const uint32_t n = (uint32_t)rd_frac;
        rd_frac -= n; rd += n;
        if (fade.left) { fade.from += n; fade.left = fade.left > (int)n ? fade.left - (int)n : 0; }
    }
}
