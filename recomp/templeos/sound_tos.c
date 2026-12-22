/* Sound for the TempleOS build: a driver for the Ensoniq ES1371 (VMware's "es1371" sound card), which TempleOS itself
   has none for. The card plays a ring buffer in a loop by bus mastering (memory is identity mapped, so an address is a
   physical address); no interrupt, the play position is read back once per push. */
#include <stdio.h>
#include <string.h>
#include "hw.h"
#include "plat.h"
#include "tos.h"

static inline void outl(uint16_t p, uint32_t v) { __asm__ volatile("outl %0, %1" :: "a"(v), "Nd"(p)); }
static inline uint32_t inl(uint16_t p) { uint32_t v; __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(p)); return v; }
static uint32_t pci_r(uint32_t dev, int reg) { outl(0xCF8, 0x80000000u | dev | reg); return inl(0xCFC); }
static void pci_w(uint32_t dev, int reg, uint32_t v) { outl(0xCF8, 0x80000000u | dev | reg); outl(0xCFC, v); }

enum { CTRL = 0x00, PAGE = 0x0C, SRC = 0x10, CODEC = 0x14, LEGACY = 0x18, SCTRL = 0x20, DAC2_CNT = 0x28, D2_ADDR = 0x38, D2_SIZE = 0x3C };
#define DAC2_EN (1u << 5)
#define SCTRL_RUN (3u << 2 | 2u << 19)       /* DAC2: 16-bit stereo, loop */
#define DAC2_INT (1u << 9)
#define PERIOD 2048
#define SRC_BUSY (1u << 23)
#define SRC_KEEP (0xFu << 19)   /* the four "disable" bits */
#define RN 32768                /* ring, in stereo samples: 743 ms */
#define TARGET (735 * 6)        /* samples kept queued: 100 ms */
static int16_t ring[RN * 2] __attribute__((aligned(4096)));
static uint16_t io;
static uint32_t wpos, play, st_under, st_push, st_min = RN, st_max;
static uint64_t t_play, t_start, played;
static uint32_t st_mv, st_step, st_ack; static uint64_t st_qsum;
static int lost;   /* the last stall was longer than the ring: everything queued is gone */

static void us_wait(unsigned us) { for (uint64_t t = plat_ticks(); plat_ticks() - t < us;) ; }
static uint32_t src_wait(void) { uint32_t v = 0; for (int i = 0; i < 100000; i++) if (!((v = inl(io + SRC)) & SRC_BUSY)) break; return v; }
static void src_write(int reg, uint32_t v) { outl(io + SRC, (src_wait() & SRC_KEEP) | (uint32_t)reg << 25 | 1u << 24 | (v & 0xFFFF)); }
static uint32_t src_read(int reg) { outl(io + SRC, (src_wait() & SRC_KEEP) | (uint32_t)reg << 25); us_wait(2); return src_wait() & 0xFFFF; }
static void codec(int reg, uint32_t v) {
    for (int i = 0; i < 100000 && inl(io + CODEC) & 1u << 30; i++) ;
    src_wait(); outl(io + CODEC, (uint32_t)reg << 16 | v);
    us_wait(50);
}

void snd_init(void) {
    uint32_t dev = 0; int found = 0;
    for (uint32_t b = 0; b < 256 && !found; b++) for (uint32_t s = 0; s < 32 && !found; s++) {
        dev = b << 16 | s << 11;
        if (pci_r(dev, 0) == 0x13711274) found = 1;
    }
    if (!found) { rt_logf("sound: no ES1371 card, playing without sound\n"); return; }
    pci_w(dev, 4, (pci_r(dev, 4) & 0xFFFF) | 5);   /* I/O ports + bus master */
    io = (uint16_t)(pci_r(dev, 0x10) & 0xFFFC);
    if (!io) { rt_logf("sound: the ES1371 card has no ports\n"); return; }
    outl(io + CTRL, 0); outl(io + SCTRL, 0); outl(io + LEGACY, 0);
    outl(io + CTRL, 1u << 14); us_wait(20); outl(io + CTRL, 0);   /* AC97 link reset */
    outl(io + SRC, 1u << 22);                                    /* rate converter: stop, clear, defaults */
    for (int i = 0; i < 128; i++) src_write(i, 0);
    for (int r = 0x70; r <= 0x74; r += 4) { src_write(r, 16 << 4); src_write(r + 1, 16 << 10); }
    static const uint8_t vol[] = { 0x6C, 0x6D, 0x7C, 0x7D, 0x7E, 0x7F };
    for (int i = 0; i < 6; i++) src_write(vol[i], 1 << 12);
    src_wait(); outl(io + SRC, 0);
    const uint32_t f = ((44100u << 15) + 1500) / 3000;             /* DAC2 at 44100 Hz */
    outl(io + SRC, (src_wait() & SRC_KEEP) | 1u << 20);
    src_write(0x75, (src_read(0x75) & 0xFF) | ((f >> 5) & 0xFC00));
    src_write(0x77, f & 0x7FFF);
    outl(io + SRC, src_wait() & SRC_KEEP & ~(1u << 20));
    codec(0x00, 0); us_wait(700);
    codec(0x02, 0x0000); codec(0x18, 0x0808);                     /* master and PCM volume: 0 dB */
    memset(ring, 0, sizeof ring);
    outl(io + PAGE, 0xC);
    outl(io + D2_ADDR, (uint32_t)(uintptr_t)ring); outl(io + D2_SIZE, RN - 1);   /* one sample = one 32-bit word */
    outl(io + DAC2_CNT, PERIOD - 1);
    outl(io + SCTRL, SCTRL_RUN | DAC2_INT);
    outl(io + CTRL, DAC2_EN);
    t_start = t_play = plat_ticks(); play = 0; wpos = TARGET;
    rt_logf("sound: ES1371 at port %x, ring at %x\n", io, (unsigned)(uintptr_t)ring);
}
void snd_stop(void) {
    if (!io) return;
    const double s = (double)(plat_ticks() - t_start) / 1e6;
    outl(io + SCTRL, 0); outl(io + CTRL, 0);
    rt_logf("sound: %u pushes in %.1f s, card played %.0f Hz, queue %u..%u (mean %u) samples, %u gaps, position moved %u times, at most %u, %u answers\n",
            st_push, s, (double)played / s, st_min, st_max, (unsigned)(st_qsum / (st_push ? st_push : 1)), st_under, st_mv, st_step, st_ack);
    io = 0;
}
/* follow the play position and silence what was played, so the loop never repeats old sound. Called often */
void snd_poll(void) {
    if (!io) return;
    /* VMware's card stops after PERIOD samples until its interrupt is answered; TempleOS keeps the line masked, so it
       is answered here */
    if (inl(io + 4) & 2) { outl(io + SCTRL, SCTRL_RUN); outl(io + SCTRL, SCTRL_RUN | DAC2_INT); st_ack++; }
    outl(io + PAGE, 0xC);
    uint32_t p = inl(io + D2_SIZE) >> 16; uint64_t t = plat_ticks();
    if (t < t_play) t = t_play;   /* TempleOS's clock can step back a little */
    if (p >= RN) p = 0;
    uint32_t n = (p + RN - play) % RN;
    const uint32_t q = (wpos + RN - play) % RN;
    if (t - t_play > 600000) { lost = 1; memset(ring, 0, sizeof ring); played += (t - t_play) * 441 / 10000; }
    else {
        if (n >= q) lost = 1;
        played += n;
        if (n) { st_mv++; if (n > st_step) st_step = n; }
        for (; play != p; play = (play + 1) % RN) ring[play * 2] = ring[play * 2 + 1] = 0;
    }
    play = p; t_play = t;
}
/* samples still to play, for the frame pacing (0x7fffffff = no sound) */
int snd_queued(void) { if (!io) return 0x7FFFFFFF; snd_poll(); return lost ? 0 : (int)((wpos + RN - play) % RN); }
int snd_low(void) { return snd_queued() < TARGET * 3 / 4; }

void host_audio_push(const int16_t *lr, int frames) {
    static int16_t prev[2]; static double rpos;
    if (!io || frames <= 0) return;
    int q = snd_queued();
    if (lost) { lost = 0; if (st_push > 120) st_under++; wpos = (play + TARGET / 2) % RN; q = TARGET / 2; }
    st_qsum += (uint64_t)q;
    if (++st_push > 120) { if ((uint32_t)q < st_min) st_min = (uint32_t)q; if ((uint32_t)q > st_max) st_max = (uint32_t)q; }
    if (q > TARGET * 3) return;   /* far ahead: drop */
    static double qs = TARGET; qs += (q - qs) / 32;      /* the position moves in blocks: smoothed, so the pitch holds still */
    double r = (TARGET - qs) / TARGET * 0.005;   /* resample by up to 0.5% to hold the queue, as host_win32.c */
    r = r > 0.005 ? 0.005 : r < -0.005 ? -0.005 : r;
    const double step = 1.0 / (1.0 + r); double x = rpos;
    const int v = opt.volume < 0 ? 0 : opt.volume > 100 ? 100 : opt.volume;
    for (; x < frames; x += step) {
        const int i = (int)x; const double f = x - i;
        const int16_t *a = i ? &lr[(i - 1) * 2] : prev, *b = &lr[i * 2];
        for (int c = 0; c < 2; c++) ring[wpos * 2 + c] = (int16_t)((a[c] + (b[c] - a[c]) * f) * v / 100);
        wpos = (wpos + 1) % RN;
    }
    rpos = x - frames;
    prev[0] = lr[frames * 2 - 2]; prev[1] = lr[frames * 2 - 1];
}
