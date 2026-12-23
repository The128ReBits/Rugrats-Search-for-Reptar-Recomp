/* Native hooks on specific guest functions (see HOOKS in tools/recomp.py). */
#include <stdlib.h>
#include <time.h>
#include <math.h>
#include "hw.h"

/* stats for frame-timing research */
static uint32_t vs_calls[8], vs_frames;
static int trace_fps = -1;

static uint32_t frame_counter;
uint32_t hooks_frame(void) { return frame_counter; }

/* The European games' music player (libsnd SsSetTickMode) counts on 50 refreshes a second and runs at our 60, so every
   song was a fifth too fast. 800c3390 = 5: it ticks once a refresh; 800e9cfc = the refreshes a second it reckons with. */
static void pal_music(void) {
    if (REGION_PAL && mem_r32(0x800C3390u) == 5 && mem_r32(0x800E9CFCu) == 50) mem_w32(0x800E9CFCu, 60);
}
void hooks_vblank(void) {
    pal_music();
    frame_counter++;
    void hooks_level_vblank(void);
    hooks_level_vblank();
    mods_vblank();
    if (trace_fps < 0) trace_fps = getenv("RUGRATS_TRACE") && getenv("RUGRATS_TRACE")[0] == '4';
    if (!trace_fps) return;
    if (++vs_frames % 120 == 0) {
        extern uint32_t gpu_flips;
        rt_logf("2s @%u: game fps %.1f | vsync -1:%u 0:%u 1:%u 2:%u 3:%u >3:%u\n", vs_frames, gpu_flips / 2.0,
                vs_calls[0], vs_calls[1], vs_calls[2], vs_calls[3], vs_calls[4], vs_calls[5]);
        memset(vs_calls, 0, sizeof vs_calls);
        gpu_flips = 0;
        void hooks_report(void);
        hooks_report();
    }
}

static uint32_t n_drawsync[2], n_cb, n_trans;

int rt_hook_8009c264(void) { n_drawsync[cpu.r[4] ? 1 : 0]++; return 0; }
/* The vblank callback 8001d0d8 is a two-step pipeline (gp+132): bit 1 = a finished frame waits to be DRAWN
   (8001c408 sends its lists; then bit 1 -> bit 0), bit 0 = the drawn buffer waits to be SHOWN (8001c088 ->
   8001c020 PutDispEnv). On the PS1 one call per vblank does "show N-1, draw N". Above 60 fps this ran partly from
   the early-flip poll (8001d3c4, at the END of the next frame) and partly from the real 60 Hz interrupt, so every
   other present got two flips and the next none: only half the frames were ever shown, and one present drew two
   frames (user 2026-11-18: circus drops to 80 fps; 0/2 flips per present in every level since at least 11-07).
   Now, in high-fps gameplay (cb_hifps), the pacing hook calls the callback once at the end of every game frame
   (before the present), and the interrupt's own calls are skipped. */
static int cb_inside;
static uint32_t pace_present;
static int cb_hifps(void);
int rt_hook_8001d0d8(void) {
    n_cb++;
    if (!cb_inside && cb_hifps()) return 1;   /* the pacing hook runs it once per frame instead */
    return 0;
}
static void run_frame_cb(void) {
    Cpu save = cpu;
    cpu.sr &= ~0x401u;
    cpu.r[31] = 0;
    cb_inside = 1;
    rt_dispatch(0x8001d0d8);
    cb_inside = 0;
    uint32_t c = cpu.cycles;
    cpu = save;
    cpu.cycles = c;
}
int rt_hook_8001c408(void) { n_trans++; return 0; }

static uint32_t n_step, step_hist[10], n_pace, pace_min[4];
static uint32_t game_ticks; /* 1/300 s units of game time this window */

/* ---- real-time game step ------------------------------------------------
   Original: 8001ceb4 waits for >= 2 vblanks (it assumes VSync(0) always waits a full vblank,
   which is not true when the frame finished early -> double speed), then 8001ce48(delta) sets
     gp+156 = delta*5          (ticks of 1/300 s)
     gp+160 = delta*5*4096/300 (seconds, 4.12 fixed point)
     gp+154 = ring index (0..31), ring[0x800CE0B8 + idx*4] = ticks
   Replacement: one game frame per presented frame, step = virtual time that really passed. */
static uint32_t step_last_cycles, step_init;
static uint64_t acc_ticks, acc_secs;
static uint32_t frame_present;

/* 8001d3c4 returns 1 when bit1 of gp+132 ("flip pending") is clear. The flip itself is done by the
   vblank callback 8001d0d8, which caps the game at 60 fps. Above 60 fps, run that callback now
   (interrupts masked, like the real IRQ context) so the flip happens at the presentation rate. */
/* Only in gameplay: the pacing hook 8001ceb4 must have run in a gameplay frame for this or the previous present.
   The intro / title loop steps its animations per frame and ran at the PS1's 60 Hz (one frame per vblank); above
   60 fps it ran at the presentation rate: the title's bounce-in and colour cycling 2x fast at 120 fps, and the house
   intro was cut short. There the original pacing runs instead (see rt_hook_8001ceb4) and the flip stays on the
   vblank; the screen still presents at the chosen rate. (Not told apart by database: it stays 1 there.)
   menu_loop() is called at the pacing hook entry. Gameplay = 8001d00c called from 8001d3e8 (return 0x8001d400)
   called from the level loop 80018c38 (return 0x80019038), the chain savestate.c chain[] checks. The intro and title
   also come through 8001d3e8, but from another loop. */
static int cutsm_active(void);
static int menu_loop(void) {
    static int last = -1;
    uint32_t sp = cpu.r[29];                                     /* 8001d00c's frame (0x18, ra at +0x14) */
    const uint32_t up = mem_r32(sp + 0x18 + 0x14);
    int m = mem_r32(sp + 0x14) != 0x8001d400u ||                 /* not called from 8001d3e8 */
            (up != 0x80019038u &&                                /* 8001d3e8 not called from the level loop */
             !(up == 0x800745dcu && cutsm_active()));            /* nor from the streamed cutscene player (smoothed) */
    {   /* debug: RUGRATS_PACELOG=1 logs the caller chain when it changes */
        static uint32_t prev;
        uint32_t r2 = mem_r32(sp + 0x18 + 0x14);
        if (getenv("RUGRATS_PACELOG") && r2 != prev) { rt_logf("pacing chain %08x %08x\n", mem_r32(sp + 0x14), r2); prev = r2; }
    }
    if (m != last) {
        rt_logf("pacing: %s at vblank %u\n", m ? "menu/intro loop, original 60 Hz" : "gameplay, real-time step", hooks_frame());
        last = m;
    }
    return m;
}
static uint32_t pace_present = 0xFFFFFFF0u;
/* high-fps gameplay: real-time step, presenting above 60, and the gameplay pacing ran for this or the last present */
static int cb_hifps(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_FRAMECB"); on = e ? atoi(e) != 0 : 1; }   /* 0 = old behaviour */
    return on && opt.fixed_timestep && PRESENT_FPS > 60 && present_count - pace_present <= 1;
}
int rt_hook_8001d3c4(void) {
    if (!opt.fixed_timestep || PRESENT_FPS <= 60) return 0;
    if (present_count - pace_present > 1) return 0;
    uint32_t gp = cpu.r[28];
    if (!(mem_r8(gp + 132) & 2)) return 0;
    run_frame_cb();
    return 0; /* now run the original poll, which sees the updated flag */
}

void state_safe_point(void);
/* Draw packet ring (2026-11-14, user: Reptar 2010 crashed after standing a while). The game builds each frame's draw
   packets AND its ordering table in one ring (control block 0x800DE3B0: +0 next free, +4 start, +8 end; set up by
   80021e40 as 0x80193E50..0x801D8410 = 280 KB). The allocators (800220a8, 80022390) wrap at the end without any
   check, and each frame's lists are sent at its end, so one frame must stay under the ring size or its packets wrap
   onto its own ordering table: "DMA2 list loop" (corrupt list) in the log, then a crash. Reptar 2010 used ~84 KB a
   frame; with the extra rooms (over-wall, low-wall box mode) ~127 KB, with the building back faces ~170 KB, and in
   a real-time run at the user's settings (9x, 150 fps, a step forward) it jumped to 271 KB about 80 s in and broke.
   Bigger ring: guest RAM is 8 MB here (cpu.h; the PS1's 2 MB + an extension the game never uses), and at every
   pacing call (frame start, after any state load) the ring is pointed at 0x80200000.. +RUGRATS_BIGRING KB (default
   2048, 0 = the game's own 280 KB ring). Save states also hold the ring (cpu.ram_ext, hw.c): the frame after a load re-sends the previous frame's lists.
   Safety limits per frame, scaled to the ring (frame start = the pacing call):
   - back faces (gte.c NCLIP flips) only while the frame has used < RUGRATS_PKTBUDGET KB (big ring 1280, own 128);
   - the extra-room rules (over-wall, low walls) pause for 2 s (120 vblanks) after a frame that used
     > RUGRATS_PKTROOMS KB (big ring 1536, own 200);
   - hard stop: past RUGRATS_PKTHARD KB (big ring 1792, own 250) further room / object faces are dropped (gte.c).
   0 = that limit off. RUGRATS_PKTLOG=1 logs every frame's use (and each list send, hw.c). */
#define PKT_EXT_BASE 0x80200000u
static uint32_t pkt_start, pkt_last, pkt_rooms_off_until;
static int pkt_env(const char *name, int def) { const char *e = getenv(name); return e ? atoi(e) : def; }
static uint32_t pkt_ring_kb(void) {
    static int kb = -1;
    if (kb < 0) { kb = pkt_env("RUGRATS_BIGRING", 2048); if (kb < 0) kb = 0; if (kb > 5120) kb = 5120; }   /* up to the hub heap extension (hubrooms.c HUB_EXT 0x80700000) */
    return (uint32_t)kb;
}
static void pkt_ring_place(void) {
    const uint32_t kb = pkt_ring_kb();
    if (!kb && mem_r32(0x800DE3B4u) == PKT_EXT_BASE) {   /* RUGRATS_BIGRING=0 on a state made with the big ring: back
                                                             to the game's own ring (emuref exports need lists < 2 MB) */
        /* the level's own ring as 80021e40 sets it up: start gp+0xbc, size gp+0xc0 (per level: Reptar 2010 80193e50 +
           280 KB; other levels differ, a fixed address broke db 12 states, 2026-11-23) */
        const uint32_t lo = mem_r32(0x800C3E80u + 0xbcu), hi = lo + mem_r32(0x800C3E80u + 0xc0u);
        mem_w32(0x800DE3B0u, lo); mem_w32(0x800DE3B4u, lo); mem_w32(0x800DE3B8u, hi);
        rt_logf("pkt ring moved back to the game's own %08x..%08x\n", lo, hi);
        return;
    }
    if (!kb || mem_r32(0x800DE3B4u) == PKT_EXT_BASE) return;
    const uint32_t lo = mem_r32(0x800DE3B4u), hi = mem_r32(0x800DE3B8u);
    /* not set up yet. The game's ring is a heap block, so in the hub with Hub World Enhancements it can sit in the
       heap extension (hubrooms.c, 0x80700000..0x80780000; 2026-11-28: a 122 KB ring there was never moved, and
       turning the camera left in the family room took a frame past it -> list loops, lines, crash). */
    if (hi <= lo || lo < 0x80000000u || hi > 0x80800000u || (lo < PKT_EXT_BASE + kb * 1024u && hi > PKT_EXT_BASE))
        return;
    mem_w32(0x800DE3B0u, PKT_EXT_BASE);
    mem_w32(0x800DE3B4u, PKT_EXT_BASE);
    mem_w32(0x800DE3B8u, PKT_EXT_BASE + kb * 1024u);
    static int lg = -1;
    if (lg < 0) lg = getenv("RUGRATS_PKTLOG") != NULL;
    if (lg) rt_logf("pkt ring moved from %08x..%08x to %08x..%08x\n", lo, hi, PKT_EXT_BASE, PKT_EXT_BASE + kb * 1024u);
}
static uint32_t pkt_used(void) {
    const uint32_t cur = mem_r32(0x800DE3B0u), lo = mem_r32(0x800DE3B4u), hi = mem_r32(0x800DE3B8u);
    if (hi <= lo || hi - lo > 0x600000u || pkt_start < lo || pkt_start >= hi || cur < lo || cur > hi) return 0;
    return cur >= pkt_start ? cur - pkt_start : (hi - pkt_start) + (cur - lo);
}
static int pkt_big(void) { return mem_r32(0x800DE3B4u) == PKT_EXT_BASE; }
int hooks_pkt_room(void) {
    static int b1 = -2, b0;
    if (b1 == -2) { b1 = pkt_env("RUGRATS_PKTBUDGET", -1); b0 = b1 >= 0 ? b1 : 128; if (b1 < 0) b1 = 1280; }
    const int budget = pkt_big() ? b1 : b0;
    return !budget || pkt_used() < (uint32_t)budget * 1024u;
}
int hooks_pkt_full(void) {
    static int h1 = -2, h0;
    if (h1 == -2) { h1 = pkt_env("RUGRATS_PKTHARD", -1); h0 = h1 >= 0 ? h1 : 250; if (h1 < 0) h1 = 1792; }
    const int hard = pkt_big() ? h1 : h0;
    return hard && pkt_used() >= (uint32_t)hard * 1024u;
}
uint32_t hooks_frame(void);
static int pkt_rooms_ok(void) { return (int32_t)(hooks_frame() - pkt_rooms_off_until) >= 0; }
static void pkt_frame_start(void) {
    static int lg = -1, r1 = -2, r0;
    if (lg < 0) lg = getenv("RUGRATS_PKTLOG") != NULL;
    if (r1 == -2) { r1 = pkt_env("RUGRATS_PKTROOMS", -1); r0 = r1 >= 0 ? r1 : 200; if (r1 < 0) r1 = 1536; }
    if (pkt_start) {
        const int rooms = pkt_big() ? r1 : r0;
        pkt_last = pkt_used();
        if (rooms && pkt_last > (uint32_t)rooms * 1024u) {
            if (lg && pkt_rooms_ok()) rt_logf("pkt f%u: %u KB, extra rooms paused\n", present_count, pkt_last / 1024);
            pkt_rooms_off_until = hooks_frame() + 120;
        }
        if (lg) rt_logf("pkt f%u used %u KB\n", present_count, pkt_last / 1024);
    }
    pkt_ring_place();
    pkt_start = mem_r32(0x800DE3B0u);
}
uint32_t hooks_pkt_ring_bytes(void) { return pkt_ring_kb() * 1024u; }   /* saved as cpu.ram_ext (hw.c) */
unsigned fp_pace;   /* RUGRATS_FRAMEPROF: game frames (pacing calls) this present (host_win32.c) */
int rt_hook_8001ceb4(void) {
    fp_pace++;
    {   /* old-build state loaded: the resume call takes 2 -> 1 (that frame's stale list sends are skipped, hw.c),
           the next frame 1 -> 0 */
        extern int dma2_stale;
        if (dma2_stale) dma2_stale--;
    }
    pkt_frame_start();
    state_safe_point(); /* quick save / load requests run here: start of a frame, known guest call chain */
    pkt_ring_place(); pkt_start = mem_r32(0x800DE3B0u);   /* a state just loaded may hold the game's own ring */
    { void state_export_frame(void); state_export_frame(); } /* debug: RUGRATS_EXPORT_N */
    {   /* debug: RUGRATS_PEEKF=<hex addr>,<words> logs those guest words at the start of every game frame, with the
           presented-frame count and game ticks gp+156 (RUGRATS_PEEK samples only at 60 Hz vblanks) */
        static int init; static uint32_t pa, pn;
        if (!init) { init = 1; const char *e = getenv("RUGRATS_PEEKF"); if (e) { sscanf(e, "%x,%u", &pa, &pn); if (pn > 16) pn = 16; } }
        if (pn) {
            char b[256]; int n = 0;
            for (uint32_t i = 0; i < pn; i++) n += snprintf(b + n, sizeof b - n, " %08x", mem_r32(pa + i * 4));
            rt_logf("peekf f%u t%d:%s\n", present_count, (int)(int16_t)mem_r16(0x800C3E80u + 156), b);
        }
    }
    n_pace++;
    pace_min[cpu.r[5] < 3 ? cpu.r[5] : 3]++;
    if (!opt.fixed_timestep) return 0;
    if (menu_loop() && !getenv("RUGRATS_MENU_FAST")) return 0; /* menus/intro/title: original vblank pacing (60 Hz) */
    pace_present = present_count;
    /* the frame just finished (8001d00c set its "draw" bit): show the previous one and draw this one now, before
       this present (see rt_hook_8001d0d8) */
    if (cb_hifps() && (mem_r8(cpu.r[28] + 132) & 3)) run_frame_cb();
    /* wait for the next presented frame (fast-forward idle virtual time) */
    int guard = 0;
    while (present_count == frame_present && guard++ < 100000) {
        if ((int32_t)(cpu.next_event - cpu.cycles) > 0) cpu.cycles = cpu.next_event;
        rt_event();
    }
    frame_present = present_count;
    cpu.r[2] = 1; /* caller passes this to 8001ce48, which we also replace */
    return 1;
}

/* The European games count 6 ticks of 1/300 s per screen refresh: right at their 50 Hz, but we show 60 as in the USA
   game, where they would run a fifth too fast. So: 5 a refresh, as the USA one's own function does. */
static void step_store(uint32_t ticks, uint32_t secs) {
    const uint32_t gp = cpu.r[28];
    uint32_t idx = (mem_r16(gp + 154) + 1) & 0xFFFF;
    if ((int16_t)idx >= 32) idx = 0;
    mem_w32(gp + 156, ticks);
    mem_w32(gp + 160, secs);
    mem_w16(gp + 154, idx);
    mem_w32(0x800CE0B8u + idx * 4, ticks);
}
static int pal_step(uint32_t d) {
    if (d > 8) d = 8;
    step_store(d * 5, d * 4096 / 60);
    return 1;
}
int rt_hook_8001ce48(void) {
    uint32_t d = cpu.r[4];
    n_step++;
    if (!opt.fixed_timestep) {
        step_hist[d < 9 ? d : 9]++; game_ticks += d * 5;
        { void hooks_dmg_tick(uint32_t t); hooks_dmg_tick(d * 5); }
        if (REGION_PAL) return pal_step(d);
        return 0;
    }
    if (!step_init) { step_init = 1; step_last_cycles = cpu.cycles - CYCLES_PER_FRAME; }
    uint32_t elapsed = cpu.cycles - step_last_cycles;
    step_last_cycles = cpu.cycles;
    /* original clamps to 8 vblanks */
    if (elapsed > CYCLES_PER_FRAME * 8) elapsed = CYCLES_PER_FRAME * 8;
    uint64_t frame60 = CYCLES_PER_FRAME; /* cycles per 1/60 s */
    acc_ticks += (uint64_t)elapsed * 5;           /* 5 ticks per vblank */
    acc_secs += (uint64_t)elapsed * 4096;         /* 4096/60 per vblank */
    uint32_t ticks = (uint32_t)(acc_ticks / frame60);
    acc_ticks -= (uint64_t)ticks * frame60;
    uint32_t secs = (uint32_t)(acc_secs / (frame60 * 60));
    acc_secs -= (uint64_t)secs * frame60 * 60;
    {   /* debug: RUGRATS_TICKS=<n> forces n ticks per game frame with the original truncated seconds
           (n*4096/300), e.g. 10 = the PS1's 30 fps steps, to compare against a reference emulator */
        static int force = -1;
        if (force < 0) { const char *e = getenv("RUGRATS_TICKS"); force = e ? atoi(e) : 0; }
        if (force > 0) { ticks = (uint32_t)force; secs = (uint32_t)force * 4096 / 300; }
    }
    step_hist[ticks < 9 ? ticks : 9]++;
    game_ticks += ticks;
    { void hooks_dmg_tick(uint32_t t); hooks_dmg_tick(ticks); }

    step_store(ticks, secs);
    return 1;
}

static uint32_t guest_vsync_count(void) {
    Cpu save = cpu;
    cpu.r[4] = 0xFFFFFFFF;
    cpu.r[31] = 0;
    rt_dispatch(0x8009af48);
    uint32_t v = cpu.r[2], c = cpu.cycles;
    cpu = save;
    cpu.cycles = c;
    return v;
}

void hooks_report(void) {
    static uint32_t last_vc;
    uint32_t vc = guest_vsync_count();
    rt_logf("   guest vblank counter advanced %u (real vblanks 120)\n", vc - last_vc);
    last_vc = vc;
    rt_logf("   drawsync(0):%u drawsync(1):%u frame-cb:%u transition:%u\n", n_drawsync[0], n_drawsync[1], n_cb, n_trans);
    rt_logf("   timestep calls:%u delta hist 0:%u 1:%u 2:%u 3:%u 4:%u 5+:%u | pacing calls:%u (min1:%u min2:%u)\n",
            n_step, step_hist[0], step_hist[1], step_hist[2], step_hist[3], step_hist[4],
            step_hist[5] + step_hist[6] + step_hist[7] + step_hist[8] + step_hist[9], n_pace, pace_min[1], pace_min[2]);
    if (n_step) rt_logf("   game speed %.0f%% (game time / real time)\n", game_ticks * 100.0 / 600.0);
    game_ticks = 0;
    n_drawsync[0] = n_drawsync[1] = n_cb = n_trans = 0;
    n_step = n_pace = 0;
    memset(step_hist, 0, sizeof step_hist);
    memset(pace_min, 0, sizeof pace_min);
}

/* PsyQ VSync(mode): -1 = vblank count, 0 = wait 1, n = wait until n vblanks since last call */
int rt_hook_8009af48(void) {
    int32_t m = (int32_t)cpu.r[4];
    int k = m < 0 ? 0 : m > 3 ? 5 : m + 1;
    vs_calls[k]++;
    return 0;
}

/* libetc v_wait(target, timeout) 8009b0c0: VSync's inner wait, spins until the vblank counter (0x800BCB60) reaches
   target, giving up after timeout << 15 loop passes (prints "VSync: timeout" and resets the pad/counters). On a PS1
   that loop takes longer than a vblank; our virtual CPU (overclock x4, cheap instructions) ran it in a fraction
   of one, so VSync(0) gave up before the vblank (2000+ timeouts per boot). In the movie player that skipped its
   two VSync(0) waits, so it decoded the next frame into the buffer still on screen a vblank before the display
   switch: every movie frame flashed for one vblank, then the previous one showed for three (checked against
   PCSX-Redux, 2026-11-07). Here the wait advances virtual time to the next events until the counter is reached,
   with a budget of ~40 PS1 cycles per loop pass (real-hardware-like timeout). Not in the gameplay loop: there our
   pacing hook (8001ceb4) owns the frame timing at high fps. RUGRATS_VWAIT=0 = old behaviour. */
int rt_hook_8009b0c0(void) {
    static int env = -1;
    if (env < 0) { const char *e = getenv("RUGRATS_VWAIT"); env = e ? atoi(e) != 0 : 1; }
    if (!env) return 0;
    if (present_count - pace_present <= 2) return 0;        /* gameplay frames: leave as is */
    int32_t target = (int32_t)cpu.r[4];
    uint32_t passes = cpu.r[5] << 15;
    if (!passes) return 0;                                   /* timeout 0: the original gives up at once */
    uint64_t budget = (uint64_t)passes * 40 * clk_mul, spent = 0;
    while ((int32_t)mem_r32(0x800BCB60u) < target && spent < budget) {
        uint32_t c0 = cpu.cycles;
        if ((int32_t)(cpu.next_event - cpu.cycles) > 0) cpu.cycles = cpu.next_event;
        else cpu.cycles += 64;
        rt_event();
        spent += (uint32_t)(cpu.cycles - c0);
    }
    if ((int32_t)mem_r32(0x800BCB60u) < target) return 0;    /* still not there: original timeout path */
    return 1;
}

/* movie player (8008b448) cleanup: log why playback ended (RUGRATS_MDECLOG) */
int rt_hook_8008b398(void) {
    static int on = -1;
    if (on < 0) on = getenv("RUGRATS_MDECLOG") != 0;
    if (on && cpu.r[31] == 0x8008b6d0u) rt_logf("movie %u (skippable %u) ", cpu.r[22], cpu.r[23]);
    if (on) rt_logf("movie end: ra=%08x frames=%u done=%u err=%d buf=%u cyc %u\n", cpu.r[31], cpu.r[21], cpu.r[18], (int)cpu.r[19], cpu.r[20], cpu.cycles);
    return 0;
}


/* movie player entry 8008b448(index, skippable): RUGRATS_MOVIE=<n> plays movie n (table at 0x800BAE4C:
   0 THQ, 1 Nick, 2 n-Space, 3-5 demos, 6 credits) instead of the first movie the game asks for (debug) */
/* also marks the movie playing (hooks_movie_active: its CD audio follows only the master volume, not Dialogue) */
void f_8008b448(void);
static int movie_active;
int hooks_movie_active(void) { return movie_active; }
/* The widest picture that suits what is on screen. Movie frames are MDEC pictures uploaded straight into VRAM, which
   the layer squeeze (gpu.c sq_*) can't reach; the picture fills the display area, so 4:3 (black bars) is exact. */
double hooks_max_aspect(void) { return movie_active && !opt.stretch2d ? 4.0 / 3.0 : 21.0 / 9.0; }
int rt_hook_8008b448(void) {
    static int done, inside;
    if (inside) return 0;
    if (!done) {
        done = 1;
        const char *e = getenv("RUGRATS_MOVIE");
        if (e) { cpu.r[4] = (uint32_t)atoi(e); rt_logf("movie override: playing %u\n", cpu.r[4]); }
    }
    inside = 1; movie_active = 1;
    f_8008b448();                           /* the original */
    inside = 0; movie_active = 0;
    return 1;
}

/* Skip intro (ini [game] skip_intro, F1 Game page): the boot function 800185f8 shows the legal screen with
   80030010(0xea, 5) (a still for 5 s), then plays the logo movies through their wrappers 8008b230 (THQ),
   8008b27c (Nickelodeon), 8008b0b4 (n-Space), then loads the title. Only those boot calls (checked by return
   address) are skipped; the wrappers' return value (skipped by a button) is not used there. Attract demos and
   the credits are not touched. */
static int skip_boot(uint32_t ra) {
    if (!opt.skip_intro || cpu.r[31] != ra) return 0;
    static int logged;
    if (!logged++) rt_logf("skip intro: legal screen and logo movies skipped\n");
    cpu.r[2] = 0;
    return 1;
}
int rt_hook_80030010(void) { return skip_boot(0x800186d8u); }
int rt_hook_8008b230(void) { return skip_boot(0x800186f4u); }
int rt_hook_8008b27c(void) { return skip_boot(0x800186fcu); }
int rt_hook_8008b0b4(void) { return skip_boot(0x80018704u); }

/* ReadGeomScreen (returns H). Called from 80033278, the room/portal visibility test: it clips a portal quad's
   camera-space corners (array at scratchpad 0x1F8000C0, 16 bytes each, count in s2) and projects them on the
   CPU as x*H/z, bypassing the GTE's widescreen squeeze, then culls against the 4:3 rect. Squeeze x here so the
   portal rect matches the squeezed GTE output: no more geometry popping in at the widescreen edges. */
int rt_hook_8009fd08(void) {
    if (cpu.r[31] == 0x800333b4u && opt.widescreen && opt.widecull) {
        int n = (int)cpu.r[18];
        if (n > 16) n = 16;
        for (int i = 0; i < n; i++) {
            uint32_t a = 0x1F8000C0u + (uint32_t)i * 16;
            mem_w32(a, (uint32_t)gte_ws_x((int32_t)mem_r32(a)));
        }
    }
    return 0;
}

/* Room/portal visibility test 80033278(portal, rect*, out rect*, ...), called once per portal by the scene renderer
   (80033df4). It culls the next room only when every projected portal corner lies past one side of the parent rect
   (a1 {x, y, w, h}); the room's own geometry in front of the portal plane (a door jamb next to the doorway) is then
   missing although it would be on screen, and popped in ~40 native px wide once the doorway itself reached the
   screen edge (2026-11-12, nudging the stick camera at a toy store door). The parent rect is widened by
   RUGRATS_PORTALPAD native px on every side for the call (default 64, 0 = old) and restored afterwards, but only
   when that parent rect covers the whole screen (portals seen directly). Padding nested rects too broke the game in
   several saves (picture became one wall colour for good, likely its room list overran). RUGRATS_PORTALLOG=1 logs
   every call. */
void f_80033278(void);
static int rcam_eye_in_use(uint32_t cam);
static uint32_t ow_over_frame = ~0u;   /* present_count when the stick camera's eye was over a wall (gap colour) */
static int hooks_gap_level(void);      /* level has a gap colour / back faces (table below) */
static int hooks_backface_level(void); /* room / prop back faces drawn (gap levels + bf_levels) */
static int portal_in;
/* Eye over the wall (below): is neighbour room nb's box on screen within rect? Runs the game's own portal test
   80033278 (RotTrans with the current room's matrix, near clip, project, compare with the rect) on four quads of
   the box, in the frame of the room being traversed (cur = its 0x70 entry; portal corners are room-local halfwords):
   top and bottom faces and the two vertical diagonals, so a box that spans the rect still counts. Called from inside
   the hook at function entry: sp and the caller's stack arguments (sp+16/20) are the real call's; scratch lies 2 KB
   below sp; all registers restored. */
static int ow_room_rect(uint32_t cur, int nb, uint32_t rect, int16_t *box);
static int ow_room_on_screen(uint32_t cur, int nb, uint32_t rect) { return ow_room_rect(cur, nb, rect, NULL); }
/* box != NULL: test all four quads and return in box[0..3] (x, y, w, h like a portal rect) the union of the rects
   the game's test gave the visible ones, i.e. where room nb's box covers the screen inside rect. */
static int ow_room_rect(uint32_t cur, int nb, uint32_t rect, int16_t *box) {
    const uint32_t tbl = mem_r32(0x800C4A8Cu), gp = 0x800C3E80u;
    const int n = (int32_t)mem_r32(gp + 0xc1c);
    if (nb < 0 || nb >= n || n > 4096) return 0;
    const uint32_t nr = tbl + (uint32_t)nb * 0x70;
    int lo[3], hi[3];
    for (int a = 0; a < 3; a++) {
        const int32_t o = (int32_t)mem_r32(cur + 4 * a);
        int32_t l = (int32_t)mem_r32(nr + 16 + 4 * a) - o, h = (int32_t)mem_r32(nr + 32 + 4 * a) - o;
        if (l < -32768) l = -32768; if (l > 32767) l = 32767;
        if (h < -32768) h = -32768; if (h > 32767) h = 32767;
        lo[a] = l; hi[a] = h;
    }
    /* quads in the portal's strip order (v0 v1 / v2 v3): {x, y, z} per corner */
    const int q[4][4][3] = {
        { { lo[0], lo[1], lo[2] }, { hi[0], lo[1], lo[2] }, { lo[0], lo[1], hi[2] }, { hi[0], lo[1], hi[2] } },
        { { lo[0], hi[1], lo[2] }, { hi[0], hi[1], lo[2] }, { lo[0], hi[1], hi[2] }, { hi[0], hi[1], hi[2] } },
        { { lo[0], lo[1], lo[2] }, { hi[0], lo[1], hi[2] }, { lo[0], hi[1], lo[2] }, { hi[0], hi[1], hi[2] } },
        { { lo[0], lo[1], hi[2] }, { hi[0], lo[1], lo[2] }, { lo[0], hi[1], hi[2] }, { hi[0], hi[1], lo[2] } },
    };
    uint32_t save[32], shi = cpu.hi, slo = cpu.lo;
    memcpy(save, cpu.r, sizeof save);
    const uint32_t P = (save[29] - 0x800u) & ~7u, O = P + 0x40;
    int vis = 0, x0 = 0x7fff, y0 = 0x7fff, x1 = -0x8000, y1 = -0x8000;
    for (int k = 0; k < 4 && (!vis || box); k++) {
        for (int v = 0; v < 4; v++) {
            mem_w16(P + v * 8, (uint16_t)q[k][v][0]); mem_w16(P + v * 8 + 2, (uint16_t)q[k][v][1]);
            mem_w16(P + v * 8 + 4, (uint16_t)q[k][v][2]); mem_w16(P + v * 8 + 6, 0);
        }
        memcpy(cpu.r, save, sizeof save);
        cpu.r[4] = P; cpu.r[5] = rect; cpu.r[6] = O; cpu.r[7] = mem_r8(gp + 345);
        portal_in = 1;
        f_80033278();
        portal_in = 0;
        if (cpu.r[2]) {
            vis = 1;
            if (box) {
                const int x = (int16_t)mem_r16(O), y = (int16_t)mem_r16(O + 2), w = (int16_t)mem_r16(O + 4), h = (int16_t)mem_r16(O + 6);
                if (w > 0 && h > 0) {
                    if (x < x0) x0 = x; if (y < y0) y0 = y;
                    if (x + w > x1) x1 = x + w; if (y + h > y1) y1 = y + h;
                }
            }
        }
    }
    memcpy(cpu.r, save, sizeof save);
    cpu.hi = shi; cpu.lo = slo;
    if (box) {
        if (!vis || x1 <= x0 || y1 <= y0) return 0;
        box[0] = (int16_t)x0; box[1] = (int16_t)y0; box[2] = (int16_t)(x1 - x0); box[3] = (int16_t)(y1 - y0);
    }
    return vis;
}
/* Low walls (below): is room nb, or a room up to `ahead` doorways past it (not back into a room already searched),
   on screen? Third user save (2026-11-14): the far side seen over the hedge hangs off room 51 (52-55 and on, the maze
   winds), and 51's own box left the screen as the camera turned left, so the whole chain derendered. Breadth-first
   from nb, at most LW_SEEN_MAX rooms looked at. */
/* Occlusion test for the rooms the low-wall rule adds (2026-11-16, user's save by the fence in Grandpa's Teeth:
   looking up, the rule passed 12 rooms whose boxes are on screen but lie behind the near hedge / fence: twice the
   vertices, CPU frame 2.0 -> 3.5 ms). Each candidate room's box goes to the GPU as an occlusion query against the
   frame's room depth (gpu_occl_box -> gpu_d3d11.c hw_occl_add); the answer comes back a frame or more later. A room
   counts as hidden only while the newest answer is recent and says so and it has not been visible for OCCL_HOLD
   presents; no answer = visible. The box is projected here with the GTE's current matrix (the room being
   traversed: corners are relative to its origin, as in ow_room_rect), clipped at z = 64; with the eye inside the
   box (+-256) nothing is sent, so the room stays visible. RUGRATS_OCCL=0 = off, RUGRATS_OCCLLOG=1. */
enum { OCCL_HOLD = 30, OCCL_IDS = 256 };
#define OCCL_PAD_PX 3.0
void gte_cam(double r[9], double t[3]);
void gte_proj_params(double *ox, double *oy, double *h, double *w);
void gpu_occl_box(uint32_t id, const float (*v)[3], int n);
int hw_occl_hidden(uint32_t id, int hold);
void hw_occl_reset(void);
static int occl_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_OCCL"); on = e ? atoi(e) != 0 : 1; }
    return on && gpu_hw_on();
}
static int occl_send(uint32_t key, const double *lo, const double *hi);
static void occl_box(uint32_t cur, int nb) {
    static uint32_t sent[OCCL_IDS];
    if (!occl_on() || nb < 0 || nb >= OCCL_IDS || sent[nb] == present_count + 1) return;
    sent[nb] = present_count + 1;
    const uint32_t nr = mem_r32(0x800C4A8Cu) + (uint32_t)nb * 0x70;
    double lo[3], hi[3];
    for (int a = 0; a < 3; a++) {
        const int32_t o = (int32_t)mem_r32(cur + 4 * a);
        lo[a] = (double)((int32_t)mem_r32(nr + 16 + 4 * a) - o); hi[a] = (double)((int32_t)mem_r32(nr + 32 + 4 * a) - o);
        if (hi[a] < lo[a]) return;
    }
    occl_send(0x100u + (uint32_t)nb, lo, hi);
}
/* box lo..hi in the coordinates of the GTE's current matrix -> occlusion query `key`; 0 = nothing sent (eye inside) */
static int occl_send(uint32_t key, const double *lo, const double *hi) {
    double R[9], T[3], ox, oy, hh, ww;
    gte_cam(R, T);
    gte_proj_params(&ox, &oy, &hh, &ww);
    /* The box is padded by OCCL_PAD_PX screen pixels' worth of units at its far end (second pass): the game's own
       projection (GTE divide approximation, whole pixels) can sit 1-2 px off this exact one, and a thin far strip
       seen edge-on then fell outside its box (floor line under the golf net, look-up regression 2026-11-16). */
    double c[8][3], pad = 0;
    for (int pass = 0; pass < 2; pass++) {
        double zmax = 0;
        for (int k = 0; k < 8; k++) {
            const double v[3] = { k & 1 ? hi[0] + pad : lo[0] - pad, k & 2 ? hi[1] + pad : lo[1] - pad, k & 4 ? hi[2] + pad : lo[2] - pad };
            for (int i = 0; i < 3; i++) c[k][i] = (R[i * 3] * v[0] + R[i * 3 + 1] * v[1] + R[i * 3 + 2] * v[2]) / 4096.0 + T[i];
            if (c[k][2] > zmax) zmax = c[k][2];
        }
        pad = OCCL_PAD_PX * zmax / (hh * ww > 1 ? hh * ww : 1);
        if (pad > 1024) pad = 1024;
    }
    /* faces: z lo, z hi, y lo, y hi, x lo, x hi; only the (at most 3) faces turned to the eye are drawn: they cover
       the same pixels as the whole box at its nearest depth, with half the fill */
    static const uint8_t face[6][4] = { { 0, 1, 3, 2 }, { 4, 5, 7, 6 }, { 0, 1, 5, 4 }, { 2, 3, 7, 6 }, { 0, 2, 6, 4 }, { 1, 3, 7, 5 } };
    /* eye distance in front of each face, in camera space (eye = origin): normal = cross product of two face edges,
       turned away from the box centre (works whatever scaling the game's matrix carries). No face more than 256 in
       front = eye inside the box (+-256): no query. */
    double fd[6], far = -1e30, ctr[3];
    for (int i = 0; i < 3; i++) ctr[i] = (c[0][i] + c[7][i]) * 0.5;
    for (int f = 0; f < 6; f++) {
        const double *p0 = c[face[f][0]], *p1 = c[face[f][1]], *p3 = c[face[f][3]];
        const double u[3] = { p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2] }, w[3] = { p3[0] - p0[0], p3[1] - p0[1], p3[2] - p0[2] };
        double nx = u[1] * w[2] - u[2] * w[1], ny = u[2] * w[0] - u[0] * w[2], nz = u[0] * w[1] - u[1] * w[0];
        const double len = sqrt(nx * nx + ny * ny + nz * nz);
        if (len <= 0) { fd[f] = 0; continue; }   /* flat box: this face has no area */
        if (nx * (p0[0] - ctr[0]) + ny * (p0[1] - ctr[1]) + nz * (p0[2] - ctr[2]) < 0) { nx = -nx; ny = -ny; nz = -nz; }
        fd[f] = -(nx * p0[0] + ny * p0[1] + nz * p0[2]) / len;
        if (fd[f] > far) far = fd[f];
    }
    if (far <= 256) return 0;
    float out[72][3];
    int n = 0;
    const double zn = 64.0;
    for (int f = 0; f < 6; f++) {
        if (fd[f] <= 0) continue;
        double p[8][3];
        int np = 0;
        for (int k = 0; k < 4; k++) {   /* clip the quad at z >= zn */
            const double *a = c[face[f][k]], *b = c[face[f][(k + 1) & 3]];
            if (a[2] >= zn) { memcpy(p[np++], a, sizeof p[0]); }
            if ((a[2] >= zn) != (b[2] >= zn)) {
                const double t = (zn - a[2]) / (b[2] - a[2]);
                p[np][0] = a[0] + (b[0] - a[0]) * t; p[np][1] = a[1] + (b[1] - a[1]) * t; p[np][2] = zn; np++;
            }
        }
        if (np < 3) continue;
        float q[8][3];
        for (int k = 0; k < np; k++) {
            double x = hh * ww * p[k][0] / p[k][2] + ox, y = hh * p[k][1] / p[k][2] + oy;
            if (x < -30000) x = -30000; if (x > 30000) x = 30000;
            if (y < -30000) y = -30000; if (y > 30000) y = 30000;
            q[k][0] = (float)x; q[k][1] = (float)y; q[k][2] = (float)(4096.0 / p[k][2]);
        }
        for (int k = 1; k + 1 < np && n + 3 <= 72; k++) {
            memcpy(out[n++], q[0], sizeof q[0]); memcpy(out[n++], q[k], sizeof q[0]); memcpy(out[n++], q[k + 1], sizeof q[0]);
        }
    }
    if (n) gpu_occl_box(key, out, n);
    return n != 0;
}
static int occl_hidden(int nb) {
    static int lg = -1;
    if (!occl_on() || nb < 0 || nb >= OCCL_IDS) return 0;
    const int h = hw_occl_hidden(0x100u + (uint32_t)nb, OCCL_HOLD);
    if (lg < 0) lg = getenv("RUGRATS_OCCLLOG") != NULL;
    if (lg && h) rt_logf("f%u room %d hidden (occlusion)\n", present_count, nb);
    return h;
}
/* Extended View Distance (2026-11-17, F1 Enhancements, opt.view_ext; user: the extra rooms the low-wall / over-wall
   rules bring in cost raw polygons in the maze and Reptar 2010). Those rules only force or widen a room whose box
   (room +0x10 min / +0x20 max, world words) lies within vd_lim of the eye (cam+20); the game's own passes and rects
   are never touched. 0 = Off (no extra rooms at all), 1 Short, 2 Medium, 3 Full (no limit = before this option).
   RUGRATS_VIEWDIST=<units> overrides the distance (debug; 0 = no limit). */
static double vd_lim2;            /* squared limit, < 0 = none */
static int32_t vd_eye[3];
static int vd_lg = -1;
static void vd_frame(uint32_t cam) {
    static const double lim[4] = { 0, 6000, 12000, -1 };   /* Off, Short, Medium, Full */
    static double env = -2;
    if (env == -2) { const char *e = getenv("RUGRATS_VIEWDIST"); env = e ? atof(e) : -1; }
    if (vd_lg < 0) vd_lg = getenv("RUGRATS_VIEWDISTLOG") != NULL;
    const int v = opt.view_ext < 0 ? 0 : opt.view_ext > 3 ? 3 : opt.view_ext;
    const double l = env >= 0 && v ? (env > 0 ? env : -1) : lim[v];
    vd_lim2 = l < 0 ? -1 : l * l;
    for (int a = 0; a < 3; a++) vd_eye[a] = (int32_t)mem_r32(cam + 20 + 4 * a);
}
static double vd_dist2(int rm) {
    const uint32_t room = mem_r32(0x800C4A8Cu) + (uint32_t)rm * 0x70;
    double d2 = 0;
    for (int a = 0; a < 3; a++) {
        const double e = vd_eye[a], mn = (int32_t)mem_r32(room + 16 + 4 * a), mx = (int32_t)mem_r32(room + 32 + 4 * a);
        const double d = e < mn ? mn - e : e > mx ? e - mx : 0;
        d2 += d * d;
    }
    return d2;
}
/* 1 = an extra room may be brought in (within the Extended View Distance) */
static int vd_ok(int rm) {
    if (opt.view_ext <= 0) return 0;
    if (vd_lim2 < 0 || rm < 0) return 1;
    const double d2 = vd_dist2(rm);
    if (vd_lg && d2 > vd_lim2) rt_logf("f%u room %d beyond view distance (%.0f)\n", present_count, rm, sqrt(d2));
    return d2 <= vd_lim2;
}
enum { LW_SEEN_MAX = 48 };
static int lw_room_seen(uint32_t cur, int nb, int from, uint32_t rect, int ahead) {
    const uint32_t tbl = mem_r32(0x800C4A8Cu);
    const int n = (int32_t)mem_r32(0x800C3E80u + 0xc1c);
    int q[LW_SEEN_MAX], d[LW_SEEN_MAX], nq = 0;
    if (nb < 0 || nb >= n || n > 4096) return 0;
    q[nq] = from; d[nq++] = -1;   /* visited, never tested */
    q[nq] = nb; d[nq++] = 0;
    for (int h = 1; h < nq; h++) {
        const int rm = q[h];
        if (!vd_ok(rm)) continue;   /* past the Extended View Distance: not drawn, not looked past */
        if (ow_room_on_screen(cur, rm, rect)) {   /* on screen and not known to be hidden behind nearer walls */
            occl_box(cur, rm);
            if (!occl_hidden(rm)) return 1;
        }
        if (d[h] >= ahead) continue;
        const uint32_t nr = tbl + (uint32_t)rm * 0x70;
        const int np = (int)(mem_r32(nr + 48) & 0xff);
        const uint32_t pa = mem_r32(nr + 52);
        if (np > 16 || (pa >> 24) != 0x80u) continue;
        for (int i = 0; i < np && nq < LW_SEEN_MAX; i++) {
            const int nb2 = (int16_t)mem_r16(pa + i * 48 + 14);
            if (nb2 < 0 || nb2 >= n) continue;
            int seen = 0;
            for (int k = 0; k < nq; k++) if (q[k] == nb2) { seen = 1; break; }
            if (!seen) { q[nq] = nb2; d[nq++] = d[h] + 1; }
        }
    }
    return 0;
}
int rt_hook_80033278(void) {
    static int pad = -1, all = -1, lg = -1, maxa;
    int in = portal_in;
    if (pad < 0) { const char *e = getenv("RUGRATS_PORTALPAD"); pad = e ? atoi(e) : 64; if (pad < 0) pad = 0; }
    if (all < 0) { const char *e = getenv("RUGRATS_PORTALPADALL"); all = e ? atoi(e) : 0; }
    static int eyeout = -1;
    if (lg < 0) lg = getenv("RUGRATS_PORTALLOG") != NULL;
    if (eyeout < 0) { const char *e = getenv("RUGRATS_EYEOUT"); eyeout = e ? atoi(e) != 0 : 1; }
    if (in || (!pad && !lg && !eyeout)) return 0;
    const uint32_t r = cpu.r[5], out = cpu.r[6], portal = cpu.r[4];
    const uint16_t s0 = mem_r16(r), s1 = mem_r16(r + 2), s2 = mem_r16(r + 4), s3 = mem_r16(r + 6);
    /* pad only a parent rect that covers the whole screen rect (0x800C4A00 {x, y, w, h}: the camera's own room and
       rooms seen through a portal that fills the screen); RUGRATS_PORTALPADALL=1: every level (overran the game in
       several saves: the picture turned into one wall colour for good) */
    const int16_t vx = (int16_t)mem_r16(0x800C4A00u), vy = (int16_t)mem_r16(0x800C4A02u);
    const int16_t vw = (int16_t)mem_r16(0x800C4A04u), vh = (int16_t)mem_r16(0x800C4A06u);
    const int full = (int16_t)s0 <= vx && (int16_t)s1 <= vy && (int16_t)s0 + (int16_t)s2 >= vx + vw &&
                     (int16_t)s1 + (int16_t)s3 >= vy + vh;
    (void)maxa;
    int use = pad && r != out && (int16_t)s2 > 0 && (int16_t)s3 > 0 && vw > 0 && vh > 0 && (all || full);
    if (use) {
        mem_w16(r, (uint16_t)((int16_t)s0 - pad)); mem_w16(r + 2, (uint16_t)((int16_t)s1 - pad));
        mem_w16(r + 4, (uint16_t)((int16_t)s2 + 2 * pad)); mem_w16(r + 6, (uint16_t)((int16_t)s3 + 2 * pad));
    }
    portal_in = 1;
    f_80033278();
    portal_in = 0;
    if (use) { mem_w16(r, s0); mem_w16(r + 2, s1); mem_w16(r + 4, s2); mem_w16(r + 6, s3); }
    vd_frame(mem_r32(cpu.r[29] + 124));
    const int vd_nb = (int16_t)mem_r16(portal + 14), vd_in = vd_ok(vd_nb);   /* Extended View Distance */
    /* Eye outside the camera room (2026-11-12, space station elevator, db 3x): the scripted elevator camera hangs
       ~3000 units beside the shaft and looks at it through the shaft's back-face-culled wall, so the room above is
       NOT seen only through the shaft-top portal; its projected rect (a thin band) culled the upper shaft walls and
       the starfield showed through. The game itself passes a portal with the parent rect when the eye is within
       2048 of it (800307f8). Same here when the camera room's own portals (parent = screen rect 0x800C4A00) are
       tested while the eye lies outside that room's box (room +0x10 min / +0x20 max, words): pass, out = screen
       rect. Only the camera room's neighbours, so the room list stays small (a full rect for every room overflowed
       the primitive buffer). RUGRATS_EYEOUT=0 = off. Eye = cam+20 (cam at the caller's sp+124), room index = s2. */
    if (eyeout && r == 0x800C4A00u && r != out) {
        const uint32_t cam = mem_r32(cpu.r[29] + 124), room = mem_r32(0x800C4A8Cu) + cpu.r[18] * 0x70;
        int outside = 0;
        for (int i = 0; i < 3; i++) {
            const int32_t e = (int32_t)mem_r32(cam + 20 + 4 * i);
            if (e < (int32_t)mem_r32(room + 16 + 4 * i) - 64 || e > (int32_t)mem_r32(room + 32 + 4 * i) + 64) outside = 1;
        }
        if (outside) {
            if (lg && !cpu.r[2]) rt_logf("f%u portal %08x: eye outside room %u, forced pass\n", present_count, portal, cpu.r[18]);
            cpu.r[2] = 1;
            mem_w16(out, s0); mem_w16(out + 2, s1); mem_w16(out + 4, s2); mem_w16(out + 6, s3);
        }
    }
    /* Eye over the wall (2026-11-14, Grandpa's Teeth hedge maze, user's save: still camera tilted high). The stick
       camera can lift the eye far above where the game's own camera ever goes (there 2700 units over the corridor
       floor, 2200 above the hedge tops), so it sees over the walls into rooms linked only through portals behind or
       below the view. The game's near rule (800307f8, eye within 2048 of the portal) then fails, the portal projects
       off screen, and that room and everything past it was culled: one big brown area (clear colour) across the
       hedge until the eye came back down. And a room that did pass got the portal's narrow rect, so its hedge
       geometry outside the doorway was clipped (a brown strip along the hedge top).
       While the manual camera's eye is in use and lies above the portal's top edge (y down: eye y < room origin y +
       min corner y), at every traversal level:
       - a passing portal keeps the parent rect (out = parent) instead of the narrowed one;
       - a failing portal passes with the parent rect when it is within 4096 units of the eye in x/z (a stepping
         stone: the hedge maze's far side hangs off a room behind the camera) or its room's box is on screen
         (ow_room_on_screen), at most OVERWALL_MAX per frame (passing every room overflowed the primitive buffer
         once: PORTALPADALL). Without these two gates the whole maze (24+ rooms) passed from one high view.
       The game's own camera never triggers it (eye must be the manual one). RUGRATS_OVERWALL=0 = off,
       2 = every level (debug).
       Only in the levels of the gap table (mazes, hooks_gap_level) since 2026-11-14: in the house hub (user's save
       in the hallway by the stairs) the eye is above the top of the stairway portal, so the passing stairs portal
       kept the full rect and the whole upstairs passed too: the picture turned into a mess of long lines for good
       (same failure as PORTALPADALL). Walls there reach the ceiling, so nothing is seen over them anyway.
       Also in the levels of ow_levels[] (outdoor levels the camera looks down on, without the maze's gap colour /
       back faces): Reptar 2010 (db 7, user's save looking down past a corner building: the street around the corner
       was black until the camera came down; with the rule the street and the truck on it show; 3-6 rooms pass a
       frame there).
       Room index = s2 (80033ac4 loop), eye = cam+20 (cam at the caller's sp+124). */
    {
        static int overwall = -1;
        static uint32_t ow_frame, ow_n;
        enum { OVERWALL_MAX = 24 };
        static const int ow_levels[] = { 7 };   /* Reptar 2010 */
        if (overwall < 0) { const char *e = getenv("RUGRATS_OVERWALL"); overwall = e ? atoi(e) : 1; }
        if (ow_frame != present_count) { ow_frame = present_count; ow_n = 0; }
        int ow_lvl = overwall == 2 || hooks_gap_level();
        if (overwall && !ow_lvl) {
            const int db = (int32_t)mem_r32(0x800C5678u);
            for (size_t i = 0; i < sizeof ow_levels / sizeof ow_levels[0]; i++) if (ow_levels[i] == db) ow_lvl = 1;
        }
        const uint32_t cam = mem_r32(cpu.r[29] + 124);
        if (overwall && ow_lvl && pkt_rooms_ok() && r != out && (int16_t)s2 > 0 && (int16_t)s3 > 0 &&
            rcam_eye_in_use(cam)) {
            const uint32_t room = mem_r32(0x800C4A8Cu) + cpu.r[18] * 0x70;
            int top = 0x7fffffff;
            for (int v = 0; v < 4; v++) { const int y = (int16_t)mem_r16(portal + v * 8 + 2); if (y < top) top = y; }
            if ((int32_t)mem_r32(cam + 24) < (int32_t)mem_r32(room + 4) + top) {
                /* gte.c NCLIP: draw room back faces this frame (hedge backs). Only in the levels of the gap table
                   (mazes): in the house they added thin slivers along door frames (regression 2026-11-14).
                   RUGRATS_BACKFACE=0 off, 2 = every level (debug). */
                static int backface = -1;
                if (backface < 0) { const char *e = getenv("RUGRATS_BACKFACE"); backface = e ? atoi(e) : 1; }
                if (backface == 2 || (backface && hooks_backface_level())) gte_backface_frame = present_count;
                ow_over_frame = present_count;
                int pass = cpu.r[2] != 0;
                if (!vd_in) pass = 0;   /* past the Extended View Distance: the game's own result and rect stay */
                else if (!pass && ow_n < OVERWALL_MAX) {
                    double hd2 = 0; /* horizontal distance from the eye to the portal's box (room-local x/z) */
                    for (int a = 0; a < 3; a += 2) {
                        int mn = 0x7fffffff, mx = -0x7fffffff;
                        for (int v = 0; v < 4; v++) {
                            const int c = (int16_t)mem_r16(portal + v * 8 + a * 2);
                            if (c < mn) mn = c;
                            if (c > mx) mx = c;
                        }
                        const double e = (double)(int32_t)mem_r32(cam + 20 + 4 * a) - (int32_t)mem_r32(room + 4 * a);
                        const double d = e < mn ? mn - e : e > mx ? e - mx : 0;
                        hd2 += d * d;
                    }
                    static double ow_dist = -1; /* RUGRATS_OVERWALLDIST: stepping-stone distance (debug) */
                    if (ow_dist < 0) { const char *e = getenv("RUGRATS_OVERWALLDIST"); ow_dist = e ? atof(e) : 4096; }
                    if (hd2 <= ow_dist * ow_dist || ow_room_on_screen(room, (int16_t)mem_r16(portal + 14), r)) {
                        if (lg) rt_logf("f%u portal %08x: eye over the wall of room %u, forced pass\n", present_count, portal, cpu.r[18]);
                        ow_n++;
                        pass = 1;
                    }
                }
                if (pass) {
                    cpu.r[2] = 1;
                    mem_w16(out, s0); mem_w16(out + 2, s1); mem_w16(out + 4, s2); mem_w16(out + 6, s3);
                }
            }
        }
    }
    /* Low walls (2026-11-14, Grandpa's Teeth hedge maze, user's save: game camera standing still): the hedges are
       lower than the camera, so a neighbour room's floor shows OVER the hedge as well as through the doorway. The
       game hands the room the doorway portal's projected rect and culls its floor chunks outside it: a jagged edge
       of missing floor between the trees past the hedge, filling in as the camera turned. In the levels of the gap
       table (mazes, hooks_gap_level) a passing portal keeps the parent rect, at any traversal level, while fewer
       than LOWWALL_PASSES portals have passed this frame (the game's own count: 2-4 in these levels). Unlimited (first
       version) the open backyard passed up to 51 rooms a frame and the game broke (picture turned to noise for good,
       same failure as PORTALPADALL; its room queue at 0x800E00C0 holds ~65). Camera room only (second version) left
       a doorway-shaped cut on the room two doorways away (user's second hedge save). RUGRATS_LOWWALL=0 = off.
       Also Reptar 2010 (hooks_backface_level, 2026-11-14, user's save looking down the street past a corner building:
       buildings / street at the top left missing until the camera moved): 4 rooms whose box is on screen pass; the
       frame is then pixel-identical to RUGRATS_PORTALPADALL=1 (every portal passes) on both user saves. */
    {
        static int lowwall = -1;
        static uint32_t lw_frame, lw_pass;
        enum { LOWWALL_PASSES = 12, LOWWALL_AHEAD = 6 };
        /* Box mode cap (Reptar 2010): 12 was hit in every frame on the user's street save, and which doorway got the
           last pass alternated frame to frame as the camera turned: a room (or part of one) on, off, on (2026-11-14,
           "polygons flicking along both sides of the street"). With the 2 MB packet ring the box mode gets 40
           (game's room queue 0x800E00C0 holds 98 entries, rect array 0x800E03D0 ~146). RUGRATS_LOWWALLBOX=<n>. */
        static int box_cap = -1;
        if (box_cap < 0) { const char *e = getenv("RUGRATS_LOWWALLBOX"); box_cap = e ? atoi(e) : 40; }
        if (lowwall < 0) { const char *e = getenv("RUGRATS_LOWWALL"); lowwall = e ? atoi(e) != 0 : 1; }
        if (lw_frame != present_count) {
            lw_frame = present_count; lw_pass = 0;
            /* occlusion answers describe the previous frames' view: after a camera cut (eye more than 600 units
               away from last frame's) they are dropped, so nothing is skipped until new answers arrive */
            static int32_t oe[3];
            const uint32_t cam = mem_r32(cpu.r[29] + 124);
            int jump = 0;
            for (int a = 0; a < 3; a++) {
                const int32_t e = (int32_t)mem_r32(cam + 20 + 4 * a);
                if (e - oe[a] > 600 || oe[a] - e > 600) jump = 1;
                oe[a] = e;
            }
            if (jump) hw_occl_reset();
        }
        /* Box mode (levels outside the gap table, i.e. Reptar 2010): the doorway's rect is widened only to where the
           room's box covers the screen (ow_room_rect), not to the parent rect. With the parent rect the park of
           Reptar 2010 went from 18 to 36 rooms a frame (the widened rects let the game pass more rooms on its own)
           and broke for good (lines, then noise textures). */
        int16_t bx[4];
        if (lowwall && vd_in && pkt_rooms_ok() && r != out && (int16_t)s2 > 0 && (int16_t)s3 > 0 &&
            lw_pass < (uint32_t)box_cap && !hooks_gap_level() && hooks_backface_level()) {
            const uint32_t cur = mem_r32(0x800C4A8Cu) + cpu.r[18] * 0x70;
            /* Hold (2026-11-14, user: polygons flicking along the street): a room whose box just touches the edge of
               the parent rect (1 px wide) was in one frame and out the next as the camera turned, so it and the rooms
               past it blinked. A doorway the box test passed keeps passing for 15 vblanks (0.25 s) with its last rect.
               RUGRATS_BOXHOLD=<vblanks>, 0 = off. */
            enum { BOXHOLD_N = 64 };
            static struct { uint32_t portal, vbl; int16_t rc[4]; } hold[BOXHOLD_N];
            static int hold_vbl = -1;
            if (hold_vbl < 0) { const char *e = getenv("RUGRATS_BOXHOLD"); hold_vbl = e ? atoi(e) : 15; }
            int vis = ow_room_rect(cur, (int16_t)mem_r16(portal + 14), r, bx), held = 0;
            const uint32_t now = hooks_frame();
            int slot = -1, oldest = 0;
            for (int k = 0; k < BOXHOLD_N; k++) {
                if (hold[k].portal == portal) { slot = k; break; }
                if ((int32_t)(hold[oldest].vbl - hold[k].vbl) > 0) oldest = k;
            }
            if (vis) {
                if (slot < 0) slot = oldest;
                hold[slot].portal = portal; hold[slot].vbl = now; memcpy(hold[slot].rc, bx, sizeof bx);
            } else if (!cpu.r[2] && hold_vbl && slot >= 0 && now - hold[slot].vbl <= (uint32_t)hold_vbl) {
                memcpy(bx, hold[slot].rc, sizeof bx);
                vis = held = 1;
            }
            if (vis) {
                if (held && lg) rt_logf("f%u portal %08x: low walls (box), held\n", present_count, portal);
                int x0 = bx[0], y0 = bx[1], x1 = bx[0] + bx[2], y1 = bx[1] + bx[3];
                if (cpu.r[2]) {   /* passing: union with the game's own rect */
                    const int ox = (int16_t)mem_r16(out), oy = (int16_t)mem_r16(out + 2);
                    const int ow = (int16_t)mem_r16(out + 4), oh = (int16_t)mem_r16(out + 6);
                    if (ow > 0 && oh > 0) {
                        if (ox < x0) x0 = ox; if (oy < y0) y0 = oy;
                        if (ox + ow > x1) x1 = ox + ow; if (oy + oh > y1) y1 = oy + oh;
                    }
                }
                if (lg) rt_logf("f%u portal %08x: low walls (box), %s, rect %d,%d %dx%d\n", present_count, portal,
                                cpu.r[2] ? "widened" : "forced pass", x0, y0, x1 - x0, y1 - y0);
                cpu.r[2] = 1;
                mem_w16(out, (uint32_t)x0); mem_w16(out + 2, (uint32_t)y0);
                mem_w16(out + 4, (uint32_t)(x1 - x0)); mem_w16(out + 6, (uint32_t)(y1 - y0));
            }
        } else if (lowwall && vd_in && pkt_rooms_ok() && r != out && (int16_t)s2 > 0 && (int16_t)s3 > 0 &&
            lw_pass < LOWWALL_PASSES && hooks_gap_level()) {
            /* a failing doorway (off screen, e.g. behind the camera's side) still passes when its room's box is on
               screen: that room shows over the hedge (user's second save: room 49 left of the camera room) */
            const uint32_t cur = mem_r32(0x800C4A8Cu) + cpu.r[18] * 0x70;
            const int nb = (int16_t)mem_r16(portal + 14);
            int widen = 1;
            if (!cpu.r[2]) {
                if (lw_room_seen(cur, nb, (int)cpu.r[18], r, LOWWALL_AHEAD)) {
                    if (lg) rt_logf("f%u portal %08x: low walls, room on screen, forced pass\n", present_count, portal);
                    cpu.r[2] = 1;
                }
            } else {
                /* the game's own pass: the doorway's rect is widened unless the room is hidden (occlusion test) and
                   so is everything on screen past it; then it keeps the game's own rect, as on the PS1 */
                occl_box(cur, nb);
                if (occl_hidden(nb) && !lw_room_seen(cur, nb, (int)cpu.r[18], r, LOWWALL_AHEAD)) widen = 0;
            }
            if (cpu.r[2] && widen) {
                if (lg) rt_logf("f%u portal %08x: low walls, parent rect kept\n", present_count, portal);
                mem_w16(out, s0); mem_w16(out + 2, s1); mem_w16(out + 4, s2); mem_w16(out + 6, s3);
            }
        }
        if (cpu.r[2]) lw_pass++;
        /* Tree and hedge backs (2026-11-14, user): in the same levels, room faces seen from behind are drawn in every
           frame, not only while the stick camera is over a wall (gte.c NCLIP, gte_backface_frame).
           RUGRATS_BACKFACEALL=0 = only over the wall (as before). */
        static int bfall = -1;
        if (bfall < 0) { const char *e = getenv("RUGRATS_BACKFACEALL"); bfall = e ? atoi(e) != 0 : 1; }
        /* Every frame only in the maze levels. Reptar 2010 (bf_levels) gets them only while the stick camera's eye is
           over the walls (over-wall block above): at street level the reverse sides of the short side walls where
           balcony sections step out came out as black bars that blinked as the camera bobbed (user, 2026-11-14). */
        if (bfall && hooks_gap_level()) gte_backface_frame = present_count;
    }
    if (lg)
        rt_logf("f%u portal %08x parent %08x %d,%d %dx%d%s -> %d out %08x %d,%d %dx%d\n", present_count, portal, r, (int16_t)s0,
                (int16_t)s1, (int16_t)s2, (int16_t)s3, use ? " padded" : "", (int)cpu.r[2], out, (int16_t)mem_r16(out),
                (int16_t)mem_r16(out + 2), (int16_t)mem_r16(out + 4), (int16_t)mem_r16(out + 6));
    return 1;
}

/* Object visibility test 80031834(radius, rect*), called by the object draw 80031b84 with the object's camera-space
   position in GTE TR. It projects the centre (TRx*H/TRz, TRy*H/TRz) and the radius (scaled by the screen size at
   0x800C4A04/06 over 320/240) on the CPU and returns 0 when the circle is outside rect {x, y, w, h}, 1 otherwise
   (also 1 when the object reaches the camera plane, 0 when it is fully behind). The CPU projection bypasses the GTE's
   widescreen squeeze, so objects vanished in the 16:9 side bands. Native copy of the same integer maths (32-bit
   products, truncating divides) plus the squeeze on the projected x and x radius when widescreen + widecull. */
/* Cutscene props (2026-11-13, user: Let There Be Light, Triangle on Spike, fridge cutscene). In-engine cutscene shots
   were framed for 4:3; widescreen culling (above) lets in props just past the 4:3 edge that were never staged for the
   shot. The fridge's right door swings through the dark prop standing beside the fridge (db 12, world 32081,181,11572;
   checked in PCSX-Redux: same door motion, prop culled there): a dark wedge cut through the open door. While a
   streamed cutscene runs (8007412c called in the last 10 vblanks), the props listed here keep the original 4:3 cull.
   RUGRATS_CUTPROPS=0 = off. */
static uint32_t cut_last_vbl, cut_seen;
static int cutscene_prop(uint32_t obj) {
    static const struct { int db; int32_t x, y, z; } props[] = {
        { 12, 32081, 181, 11572 },   /* beside the fridge (fridge cutscene) */
    };
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_CUTPROPS"); on = e ? atoi(e) != 0 : 1; }
    if (!on || !cut_seen || hooks_frame() - cut_last_vbl > 10) return 0;
    const int db = (int)mem_r32(0x800C5678u);
    const int32_t x = (int32_t)mem_r32(obj + 0x18), y = (int32_t)mem_r32(obj + 0x1c), z = (int32_t)mem_r32(obj + 0x20);
    for (size_t i = 0; i < sizeof props / sizeof props[0]; i++)
        if (props[i].db == db && props[i].x == x && props[i].y == y && props[i].z == z) return 1;
    return 0;
}

/* a streamed cutscene is running (8007412c called in the last 10 vblanks); gpu.c behind-camera faces */
int hooks_cutscene_running(void) { return cut_seen && hooks_frame() - cut_last_vbl <= 10; }

static int32_t div_trunc(int32_t a, int32_t b) {
    if (b == 0) return a >= 0 ? -1 : 1;                 /* MIPS div by zero (the game breaks before that) */
    if (a == INT32_MIN && b == -1) return INT32_MIN;
    return a / b;
}
static uint32_t occl_still_obj;   /* object being drawn when it is a still prop, else 0 (dcls_run) */
int rt_hook_80031834(void) {
    int32_t z = (int32_t)gte_read(39), x = (int32_t)gte_read(37), y = (int32_t)gte_read(38);
    int32_t h = (int32_t)gte_read(58);
    int32_t r = (int32_t)cpu.r[4];
    uint32_t rect = cpu.r[5];
    cpu.r[2] = 0;
    /* Armchair cushion (2026-12-02, user: Cookie Race armchair front flickers, also on a PS1). db 12 13 15 18 20 spawn
       object 0x83 (bank 412, an 8-vertex cushion box) inside the living-room armchair 0x82 (bank 413), whose model
       has its own cushion; the two cushion fronts lie ~7 units apart and the per-face sort swaps them as the camera
       turns. Option on: that object is never drawn (it has no handler; it is decoration). RUGRATS_CUSHION=0/1. */
    if (opt.chair_cushion && cpu.r[31] == 0x80031c9cu && cpu.r[16] >= 0x80000000u && cpu.r[16] < 0x80200000u &&
        mem_r16(cpu.r[16] + 150) == 0x83) {
        const int db = (int)mem_r32(0x800C5678u);
        if (db == 12 || db == 13 || db == 15 || db == 18 || db == 20) return 1;
    }
    if (z < -r) return 1;                               /* behind the camera */
    if (z < r) { cpu.r[2] = 1; return 1; }              /* touches the camera plane: draw */
    int32_t sx = div_trunc((int32_t)((uint32_t)x * (uint32_t)h), z);
    int32_t sy = div_trunc((int32_t)((uint32_t)y * (uint32_t)h), z);
    int32_t t = (int32_t)((uint32_t)r * (uint32_t)(int32_t)(int16_t)mem_r16(0x800C4A04u));
    int32_t rx = div_trunc((int32_t)((uint32_t)(t / 320) * (uint32_t)h), z);
    int32_t u = (int32_t)((uint32_t)r * (uint32_t)(int32_t)(int16_t)mem_r16(0x800C4A06u));
    int32_t ry = div_trunc((int32_t)((uint32_t)(u / 240) * (uint32_t)h), z);
    const int32_t sx43 = sx, rx43 = rx;
    if (opt.widescreen && opt.widecull && !(cpu.r[31] == 0x80031c9cu && cutscene_prop(cpu.r[16]))) {
        sx = gte_ws_x(sx); rx = gte_ws_x(rx);
    }
    int32_t rx0 = (int16_t)mem_r16(rect), ry0 = (int16_t)mem_r16(rect + 2);
    int32_t rw = (int16_t)mem_r16(rect + 4), rh = (int16_t)mem_r16(rect + 6);
    {   /* debug: RUGRATS_OBJCULLLOG=1 logs objects whose pass/cull differs between the 16:9 and the 4:3 test */
        static int lg = -1;
        if (lg < 0) lg = getenv("RUGRATS_OBJCULLLOG") != NULL;
        if (lg) {
            const int p43 = !(sx43 < rx0 - rx43 || rx0 + rw + rx43 < sx43), pw = !(sx < rx0 - rx || rx0 + rw + rx < sx);
            if (p43 != pw)
                rt_logf("f%u objcull ra %08x s0 %08x s1 %08x r %d z %d sx %d/%d rect %08x %d,%d %dx%d: %s\n", present_count,
                        cpu.r[31], cpu.r[16], cpu.r[17], r, z, sx43, sx, rect, rx0, ry0, rw, rh, pw ? "16:9 only" : "4:3 only");
        }
        static int hide = -1; static uint32_t hid;   /* debug: RUGRATS_OBJHIDE=<hex s0> culls that object */
        if (hide < 0) { const char *e = getenv("RUGRATS_OBJHIDE"); hide = e != NULL; if (e) hid = (uint32_t)strtoul(e, 0, 16); }
        if (hide && cpu.r[16] == hid) return 1;
        static int all = -1;   /* debug: RUGRATS_OBJCULLALL=1 logs every test (obj, centre, radius, rect, result) */
        if (all < 0) all = getenv("RUGRATS_OBJCULLALL") != NULL;
        if (all) {
            const int pass = !(sx < rx0 - rx || rx0 + rw + rx < sx) && !(sy < ry0 - ry || ry0 + rh + ry < sy);
            rt_logf("f%u objall ra %08x s0 %08x r %d z %d sx %d rx %d sy %d ry %d rect %d,%d %dx%d -> %d\n", present_count,
                    cpu.r[31], cpu.r[16], r, z, sx, rx, sy, ry, rx0, ry0, rw, rh, pass);
        }
    }
    if (sx < rx0 - rx || rx0 + rw + rx < sx) return 1;
    if (sy < ry0 - ry || ry0 + rh + ry < sy) return 1;
    cpu.r[2] = 1;
    /* Occlusion (2026-11-16, see occl_box): world objects of the object draw (ra 80031c9c, s0 = object) in the gap
       levels get an occlusion query too: a screen square around the sphere at its nearest depth (z - r). Hidden
       behind room walls = culled like the sphere test does. Only props that have not moved (prop_still, set by the
       object draw wrapper in occl_still_obj): characters and moving things draw more than what is inside their
       sphere (a small patch at the foot of the golf net went missing in the look-up regression, save bk_golf-aim).
       RUGRATS_OCCLOBJ=0 = off. */
    {
        static int on = -1;
        if (on < 0) { const char *e = getenv("RUGRATS_OCCLOBJ"); on = e ? atoi(e) != 0 : 1; }
        const uint32_t obj = cpu.r[16];
        if (on && cpu.r[31] == 0x80031c9cu && (obj >> 24) == 0x80u && obj == occl_still_obj && z - r >= 64 && r > 0 &&
            occl_on() && hooks_gap_level()) {
            int hw_occl_seen(uint32_t id, int age);
            if (!(hw_occl_seen(obj, 12) && ((present_count + (obj >> 3)) & 7))) {
                double ox, oy, hh, ww;
                gte_proj_params(&ox, &oy, &hh, &ww);
                /* screen bound of the sphere: the cube around it, each side projected at the cube's near and far
                   depth, whichever reaches further out */
                const double zf = (double)z - r, zb = (double)z + r, kx = hh * ww, ky = hh;
                const double xl = (double)x - r, xr = (double)x + r, yt = (double)y - r, yb = (double)y + r;
                double x0 = kx * (xl / zf < xl / zb ? xl / zf : xl / zb) + ox, x1 = kx * (xr / zf > xr / zb ? xr / zf : xr / zb) + ox;
                double y0 = ky * (yt / zf < yt / zb ? yt / zf : yt / zb) + oy, y1 = ky * (yb / zf > yb / zb ? yb / zf : yb / zb) + oy;
                x0 -= OCCL_PAD_PX; x1 += OCCL_PAD_PX; y0 -= OCCL_PAD_PX; y1 += OCCL_PAD_PX;
                if (x0 < -30000) x0 = -30000; if (x1 > 30000) x1 = 30000;
                if (y0 < -30000) y0 = -30000; if (y1 > 30000) y1 = 30000;
                const float iz = (float)(4096.0 / zf);
                const float q[6][3] = { { (float)x0, (float)y0, iz }, { (float)x1, (float)y0, iz }, { (float)x0, (float)y1, iz },
                                        { (float)x1, (float)y0, iz }, { (float)x1, (float)y1, iz }, { (float)x0, (float)y1, iz } };
                gpu_occl_box(obj, q, 6);
                if (hw_occl_hidden(obj, OCCL_HOLD)) cpu.r[2] = 0;
            }
        }
    }
    return 1;
}

/* ---- level changes (bench / RUGRATS_LEVEL) --------------------------------
   Main loop 80017c0c: s4 = 80018c38(5) runs the current database (hub, level) and returns the next database number;
   then 8006ee14 is called and 0x800C5678 (current database) is set to s4. 80018c38 loops until gp+0xa98
   (0x800C4918) is non-zero (a door / level script sets it; -1 = credits), tears the level down and returns that value.
   RUGRATS_LEVEL=<db> (1..31) lets the hub run for a moment and then sets 0x800C4918 = <db>: the hub leaves through
   its own exit path, as if Tommy took a door. (An earlier version skipped the hub loop entirely; that left its
   memory allocated and big levels, db 19 and 22, failed in MemAlloc.) */
uint32_t hooks_frame(void);
int hooks_level = -1;            /* database running now (as set by the main loop), -1 before the first */
uint32_t hooks_level_vbl;        /* vblank when it started */
static int level_want = -2;
static uint32_t level_exit_at;   /* vblank at which to request the level change (0 = none) */
int rt_hook_80018c38(void) {
    { extern void hooks_keep_progress_level(void); hooks_keep_progress_level(); } /* post-credits title is over */
    hooks_level = (int)mem_r32(0x800C5678u);
    hooks_level_vbl = hooks_frame();
    if (hooks_level != 0) { void hooks_db0_check(void); hooks_db0_check(); }   /* db 0's stand-ins after a state load */
    if (hooks_level == 8) { int icm_restore(void); icm_restore(); }   /* again: a reload or quick load of db 8 */
    { void tex_level(void); tex_level(); }   /* texpack.c */
    rt_logf("level: run db %d (mode %u) at vblank %u\n", hooks_level, cpu.r[4], hooks_level_vbl);
    if (level_want == -2) {
        const char *e = getenv("RUGRATS_LEVEL");
        level_want = e ? atoi(e) : -1;
        if (level_want == 0 || level_want > 31) { rt_logf("level: RUGRATS_LEVEL must be 1..31\n"); level_want = -1; }
        if (level_want > 0 && hooks_level != level_want) level_exit_at = hooks_level_vbl + 30;
    }
    return 0;
}
/* F1 Debug "Level Select" (host_win32.c): only while the level loop runs gameplay frames (not on the title,
   in cutscenes or in the pause screen); the request uses the same exit path as RUGRATS_LEVEL at the next vblank. */
int hooks_gameplay(void) { return hooks_level >= 0 && present_count - pace_present <= 2; }
void hooks_level_request(int db) {
    level_want = db;
    level_exit_at = hooks_frame() + 1;
    rt_logf("level: level select asks for db %d (now db %d)\n", db, hooks_level);
    { void rla_casual(const char *); rla_casual("debug"); }   /* rla.c: Recomp Achievements, not Ranked */
}
/* ---- Be Bad (db 19), the cut level (2026-11-24, user) -----------------------------------------------------------
   Its data is on the disc in DATA/DB19 but every db 19 slot in the file table (0x800B2C40, id*8: {LBA, size}) is zero,
   so the loader allocated junk sizes and failed. Before a level change to db 19 we fill the slots: its own LEVEL19.BIN
   / .COL, DB19A.RAW, TEXPOS.DAT, DB19LP.BIN; the model set it never had (MOD/ANM/FRM/ROT/HIE) and the voice bank come
   from the Training Level (db 16). Its own DB19ANM is an empty stub (all 1024 slots 0xFFFF). Each level's ANM only
   defines the slots its own moves need; Tommy's animation id -> ANM slots goes through static exe tables (player
   obj+0xEC -> 0x800B9CB4 row, obj+0xE8 -> 0x800BA824, 4 tracks), and an undefined slot gives frame -1, a garbage
   duration and an endless loop in the animation player 80056834 (8005698c). Be Bad's stairs play anim 46 = slots
   96-99, defined only by db 3 and db 16 (houses 1/12/13/15/18 and db 14 lack them: stepping on either staircase froze,
   user 2026-11-24). db 16 covers 171 of Tommy's 187 slots (not anims 34-37) and still fits next to the 348 KB map
   (Mirrorland's set ran MemAlloc out of 206024 bytes). Debug: RUGRATS_BEBADMOD / RUGRATS_BEBADANIM=<db> pick the model+
   voice / animation donor. The per-db jump
   table 0x80012820 (code 80017c70) gives db 8, 19 and 22 the multiplayer camera mode (0x800C3FB0 = 1 -> the player's
   camera is the never-filled 2nd camera 0x800DE550, nothing is drawn); db 19's entry is pointed at the single-player
   case 80017cb0. Written only when db 19 is requested, so other levels never see a change. LBAs are the USA disc's. */
#define FILE_SLOT(usa_id) (0x800B2C40u + FID((uint32_t)(usa_id)) * 8)   /* {place, size} of a file, by its USA id */
static void file_slot_set(uint32_t usa_id, uint32_t usa_lba, uint32_t size) {
    mem_w32(FILE_SLOT(usa_id), disc_lba(usa_lba) - REGION_LBA);
    mem_w32(FILE_SLOT(usa_id) + 4, size);
}
static void file_slot_copy(uint32_t to, uint32_t from) {
    mem_w32(FILE_SLOT(to), mem_r32(FILE_SLOT(from)));
    mem_w32(FILE_SLOT(to) + 4, mem_r32(FILE_SLOT(from) + 4));
}
static void bebad_restore(void) {
    static const uint32_t slot[][3] = {   /* file id, LBA, size */
        { 453, 123616, 348584 },  /* LEVEL19.BIN */   { 485, 123787, 46364 },   /* LEVEL19.COL */
        { 518, 123455, 294912 },  /* DB19A.RAW */     { 572, 123812, 5136 },    /* TEXPOS.DAT */
        { 421, 123602, 27748 },   /* DB19LP.BIN */
    };
    static const uint16_t base[] = { 242, 585, 617, 274, 306, 338, 370 };  /* MOD SPEECHTB ISF | ANM FRM ROT HIE bases */
    int anim_db = 16, mod_db = 16;
    { const char *e = getenv("RUGRATS_BEBADANIM"); if (e) anim_db = atoi(e); }   /* debug: animation-set donor */
    { const char *e = getenv("RUGRATS_BEBADMOD"); if (e) mod_db = atoi(e); }     /* debug: model / voice donor */
    for (unsigned i = 0; i < sizeof slot / sizeof slot[0]; i++) file_slot_set(slot[i][0], slot[i][1], slot[i][2]);
    for (unsigned i = 0; i < sizeof base / sizeof base[0]; i++)
        file_slot_copy(base[i] + 19u, base[i] + (i < 3 ? (uint32_t)mod_db : (uint32_t)anim_db));
    {   /* debug: RUGRATS_BEBADTEX=<db> = that level's texture file (A.RAW) instead of DB19A.RAW */
        const char *e = getenv("RUGRATS_BEBADTEX");
        if (e) file_slot_copy(518, 499u + (uint32_t)atoi(e));
    }
    mem_w32(0x80012820u + 19 * 4, 0x80017CB0u);
    rt_logf("level: Be Bad (db 19) restored: file slots filled, models db %d, animations db %d, single-player camera\n",
            mod_db, anim_db);
}

/* ---- db 22, the unused "Multiplayer Golf" house (2026-12-07, user) ----------------------------------------------
   Nothing in the game loads db 22 (the menu's Multiplayer Golf plays holes 23-31): a smaller copy of the house (14
   rooms: living room, front room with the closet door open, hall), staged as a scene. Its LEVEL / COL / LP / MOD /
   A.RAW / ANM / HIE slots are filled, but FRM (id 328) and ROT (id 360) are zero although DB22FRM / DB22ROT are on the
   disc, and its own animation set (108 slots, all byte-identical to db 20 / 21 / 23) lacks most of Tommy's moves
   (an undefined slot loops forever in the animation player, see Be Bad above). Before a level change to db 22: ANM /
   FRM / ROT from Touchdown Tommy (db 21, a superset of db 22's slots; its own HIE / MOD stay: they hold its extra
   skeletons), the single-player camera (jump table 0x80012820, as Be Bad), music row (0x800B82E8, NULL for db 22) =
   db 21's house music and effects, and cdrom.c rewrites Tommy's posed start record (db22_lp_fix).
   Stick input: the player mover 8005be24 treats every db >= 22 as golf and zeroes the stick while the golf object
   gp+0x430 (set only by the spawn of an object 724, 800494d8; never cleared on a level change) has +0x90 set. db 22
   spawns no 724, so it kept the hub's pointer into memory that db 22 reuses (+0x90 non-zero: Tommy could jump but
   never walk). It is pointed at a zeroed 0xA8-byte dummy object at DB22_GOLF (port RAM extension, after the portrait
   mesh), so the golf code that reads it finds no ball. RUGRATS_DB22ANIM=<db> = animation donor (debug). */
#define DB22_GOLF 0x807FFE00u
static void db22_restore(void) {
    extern int db22_lp_fix;
    static const uint16_t base[] = { 274, 306, 338 };   /* ANM FRM ROT */
    int anim_db = 21;
    { const char *e = getenv("RUGRATS_DB22ANIM"); if (e) anim_db = atoi(e); }
    for (unsigned i = 0; i < sizeof base / sizeof base[0]; i++) file_slot_copy(base[i] + 22u, base[i] + (uint32_t)anim_db);
    mem_w32(0x80012820u + 22 * 4, 0x80017CB0u);
    if (!mem_r32(0x800B82E8u + 22 * 4)) mem_w32(0x800B82E8u + 22 * 4, mem_r32(0x800B82E8u + 21 * 4));
    db22_lp_fix = 1;
    for (uint32_t a = 0; a < 0xA8; a += 4) mem_w32(DB22_GOLF + a, 0);
    mem_w32(0x800C3E80u + 0x430, DB22_GOLF);
    rt_logf("level: db 22 restored: animations db %d, single-player camera, db 21 music, Tommy's start upright, "
            "no golf object\n", anim_db);
}

/* Debug: RUGRATS_OBJLIST=<vblank>[,<vblank>...] (one value < 100: every n*100 vblanks) logs every object in the room lists (props +0x48, characters +0x4c)
   at those vblanks: address, list, room, id obj+150, flags, type obj+0xa6, position, skeleton obj+0x154. */
static void objlist_dump(void) {
    static int init; static uint32_t at[16]; static int n;
    if (!init) {
        init = 1;
        const char *e = getenv("RUGRATS_OBJLIST");
        while (e && *e && n < 16) { at[n++] = (uint32_t)strtoul(e, (char **)&e, 10); if (*e == ',') e++; else break; }
    }
    int hit = 0;
    for (int i = 0; i < n; i++) if (at[i] == hooks_frame()) hit = 1;
    if (n == 1 && at[0] < 100 && at[0] && hooks_frame() % (at[0] * 100u) == 0) hit = 1;   /* < 100: every n*100 */
    if (!hit) return;
    const uint32_t tbl = mem_r32(0x800C4A8Cu);
    const int nrooms = (int)mem_r32(0x800C4A9Cu);
    rt_logf("objlist vblank %u db %d rooms %d tbl %08x\n", hooks_frame(), (int)mem_r32(0x800C5678u), nrooms, tbl);
    {   /* the id -> object table 800461f4 searches (cutscene record ids): u16 ids gp+0x2bc, objects gp+0x2c0 */
        const int nid = (int16_t)mem_r16(0x800C3E80u + 0x2c4);
        const uint32_t ids = mem_r32(0x800C3E80u + 0x2bc), objs = mem_r32(0x800C3E80u + 0x2c0);
        for (int i = 0; i < nid && i < 4096; i++) {
            const uint32_t o = mem_r32(objs + (uint32_t)i * 4);
            rt_logf("objlist T id %4x obj %08x lp %4x type %u pos %d %d %d skel %08x\n", mem_r16(ids + (uint32_t)i * 2), o,
                    o ? mem_r16(o + 150) : 0, o ? mem_r8(o + 0xa6) : 0, o ? (int)mem_r32(o + 0x18) : 0,
                    o ? (int)mem_r32(o + 0x1c) : 0, o ? (int)mem_r32(o + 0x20) : 0, o ? mem_r32(o + 0x154) : 0);
        }
    }
    if (!tbl || nrooms <= 0 || nrooms > 128) return;
    for (int i = 0; i < nrooms; i++)
        for (int l = 0; l < 2; l++) {
            int g = 0;
            for (uint32_t nd = mem_r32(tbl + (uint32_t)i * 0x70 + 0x48 + l * 4); nd && g < 512; nd = mem_r32(nd + 4), g++) {
                const uint32_t o = mem_r32(nd + 8);
                if (!o) continue;
                rt_logf("objlist %c room %2d obj %08x id %4x flags %08x type %u pos %d %d %d skel %08x +84 %08x\n",
                        l ? 'C' : 'P', i, o, mem_r16(o + 150), mem_r32(o), mem_r8(o + 0xa6), (int)mem_r32(o + 0x18),
                        (int)mem_r32(o + 0x1c), (int)mem_r32(o + 0x20), mem_r32(o + 0x154), mem_r32(o + 84));
            }
        }
}
void hooks_level_vblank(void) {
    objlist_dump();
    {   /* debug: RUGRATS_LSELSEQ=<frame>:<db>,<frame>:<db>... = Level Select requests at those frames (hooks_frame) */
        static const char *seq; static int init;
        if (!init) { init = 1; seq = getenv("RUGRATS_LSELSEQ"); }
        unsigned f; int db, n;
        if (seq && sscanf(seq, "%u:%d%n", &f, &db, &n) == 2 && hooks_frame() >= f) {
            hooks_level_request(db);
            seq += n; if (*seq == ',') seq++; else seq = NULL;
        }
    }
    if (!level_exit_at || hooks_frame() < level_exit_at) return;
    level_exit_at = 0;
    if (level_want == 19) bebad_restore();
    if (level_want == 22) db22_restore();
    if (level_want == 8) { int icm_restore(void); icm_restore(); }   /* icecream.c: Ice Cream Mountain */
    rt_logf("level: leaving db %d for db %d\n", hooks_level, level_want);
    if (level_want == 0) {   /* 0 in the exit variable means "stay": leave for the hub, swapped at the loop's return */
        void hooks_next_db(int db);
        hooks_next_db(0);
        mem_w32(0x800C4918u, 1);
        return;
    }
    mem_w32(0x800C4918u, (uint32_t)level_want);
}
/* The game's debug "pause message" box (8001d480, e.g. "MemAlloc() failed to find %d bytes.", "Couldn't allocate %d
   bytes for object memory. (%ld left)") draws its text and then loops forever; the text only exists in guest RAM.
   Log it once so a hang like that can be read in rugrats.log. */
int rt_hook_8001d480(void) {
    static uint32_t logged;
    char t[160];
    int n = 0;
    for (uint32_t a = cpu.r[4]; n < (int)sizeof t - 1; a++) { const uint8_t c = mem_r8(a); if (!c) break; t[n++] = (char)(c >= 32 && c < 127 ? c : '?'); }
    t[n] = 0;
    if (logged++ < 4) rt_logf("game: pause message box (hangs here): \"%s\"\n", t);
    return 0;
}
/* Hub World Enhancements (hubrooms.c): the game's file readers take the file id in a0; the object pool setup the db */
void hubrooms_file(uint32_t id), hubrooms_pool(uint32_t db), crbath_file(uint32_t id), garage_file(uint32_t id);   /* crbath.c: Cookie Race bathroom */
static void night_file(uint32_t id);   /* Let There Be Light night colours: its model file is read again */
static void file_read(uint32_t id) { hubrooms_file(id); crbath_file(id); garage_file(id); night_file(id); }
int rt_hook_80019794(void) { file_read((uint32_t)usa_file((int)cpu.r[4])); return 0; }
int rt_hook_80019a04(void) { file_read((uint32_t)usa_file((int)cpu.r[4])); return 0; }
int rt_hook_80019da4(void) { file_read((uint32_t)usa_file((int)cpu.r[4])); return 0; }
int rt_hook_8001a058(void) { file_read((uint32_t)usa_file((int)cpu.r[4])); return 0; }
static int hubblk_done;   /* hub alphabet block shown this level load (hooks_hubblock_frame) */
int rt_hook_80046340(void) { hubblk_done = 0; hubrooms_pool(cpu.r[4]); return 0; }
void hooks_keep_progress_snap(void);
/* Cutscene Music (opt.cine_music, user 2026-11-28; game bug, HANDOFF Session log). 8006ee14 = the game's music stop:
   for the level's sequences (music block gp+0x4b8: +8 SEP id, +0xa / +0xb seq, -1 = none) it calls libsnd SsSepStop
   800a8d00 only when 800a5e88 says the sequence is playing (libsnd seq struct [0x800E9D00 + 4*sep] + 176*seq, byte
   +0x14). That byte is set by libsnd's tick, not by the play / resume call itself (those only set +0x98 bit 0, plus
   bit 3 for a resume). A cutscene with flag 0x20 (cine table 0x800B8BD0 +7) pauses the level music and resumes it at
   its end; when the next cutscene starts in the same frame (Chuckie's Glasses: cine 76 Phil Loses HideSeek -> 78
   Chuckie Wins HideSeek), its stop (ra 80074318) sees +0x14 = 0 and skips the stop, so the level music plays under
   the cutscene's own XA music. Fixed: for that caller, a sequence with a play/resume pending counts as playing (set
   +0x14 so the game's own stop path runs; SsSepStop clears it). RUGRATS_CINEMUSIC=0/1, RUGRATS_CINEMUSICLOG=1. */
static void cine_music_fix(void) {
    static int lg = -1;
    if (lg < 0) lg = getenv("RUGRATS_CINEMUSICLOG") != NULL;
    const uint32_t mb = mem_r32(cpu.r[28] + 0x4b8u);
    if (!mb) return;
    const uint32_t sep = mem_r8(mb + 8);
    for (int k = 0; k < 2; k++) {
        const int seq = (int8_t)mem_r8(mb + 0xa + k);
        if (seq < 0) continue;
        const uint32_t ss = mem_r32(0x800E9D00u + 4u * sep) + 176u * (uint32_t)seq;
        const uint32_t fl = mem_r32(ss + 0x98);
        if (lg) rt_logf("cinemusic: stop sep %u seq %d state %u flags %x vbl %u%s\n", sep, seq, mem_r8(ss + 0x14), fl,
                        hooks_frame(), (opt.cine_music && !mem_r8(ss + 0x14) && (fl & 1)) ? " -> pending, stopped" : "");
        if (opt.cine_music && !mem_r8(ss + 0x14) && (fl & 1)) mem_w8(ss + 0x14, 1);
    }
}
/* The same option, level music crossfades (2026-12-22, issue 45; game bug). A zone with flag 0x80 crossfades the level
   music through 8006efcc(-, seq, 30): music block +0xa = new seq, +0xb = old seq, +0x10 = 1500 ticks (5 s) until
   8006f170 stops the old one and notes the new one in +9.
   (1) 8006ede8 restarts seq +9 when a hint text closes. 7 Voyages of Cynthia's sewer exit (zone 40) has the garden
   music and a hint on the same zone, so +9 is still the old track: 8006eac4 stops the new track, finds the old one
   still "playing" (faded out) and leaves, and 8006f170 stops that one too: silence, with +0xa saying the garden music
   is on, so only a zone with other music brings it back. Fixed: the new track just plays on.
   (2) 8006efcc ignores a request for the track still fading out (walk back within 5 s: the wrong track stays).
   Fixed: the old fade is ended first, then the game crossfades as always. */
void f_800a8d00(void);
static uint32_t music_seq(uint32_t mb, int seq) {
    return mem_r32(0x800E9D00u + 4u * mem_r8(mb + 8)) + 176u * (uint32_t)seq;
}
int rt_hook_8006ede8(void) {
    const uint32_t mb = mem_r32(cpu.r[28] + 0x4b8u);
    if (!opt.cine_music || !mb || !mem_r32(mb + 0x10)) return 0;
    const int cur = (int8_t)mem_r8(mb + 0xa);
    if (cur < 0 || cur == (int8_t)mem_r8(mb + 9)) return 0;
    if (getenv("RUGRATS_CINEMUSICLOG"))
        rt_logf("cinemusic: restart of seq %d during the crossfade to %d, vbl %u\n", (int8_t)mem_r8(mb + 9), cur, hooks_frame());
    if (mem_r8(music_seq(mb, cur) + 0x14)) return 1;   /* it plays: nothing to restart */
    mem_w8(mb + 9, (uint8_t)cur);
    return 0;
}
int rt_hook_8006efcc(void) {
    const uint32_t mb = mem_r32(cpu.r[28] + 0x4b8u);
    if (!opt.cine_music || !mb || !mem_r32(mb + 0x10)) return 0;
    const int cur = (int8_t)mem_r8(mb + 0xa), old = (int8_t)mem_r8(mb + 0xb);
    if (old < 0 || (int32_t)cpu.r[5] != old || cur == old) return 0;
    if (getenv("RUGRATS_CINEMUSICLOG"))
        rt_logf("cinemusic: back to seq %d during the crossfade to %d, vbl %u\n", old, cur, hooks_frame());
    if (mem_r8(music_seq(mb, old) + 0x14)) {
        const uint32_t a0 = cpu.r[4], a1 = cpu.r[5], a2 = cpu.r[6], a3 = cpu.r[7], ra = cpu.r[31];
        cpu.r[4] = mem_r8(mb + 8);
        cpu.r[31] = 0x8006efccu;
        f_800a8d00();   /* SsSepStop */
        cpu.r[4] = a0; cpu.r[5] = a1; cpu.r[6] = a2; cpu.r[7] = a3; cpu.r[31] = ra;
    }
    mem_w8(mb + 0xb, 0xFF);
    mem_w32(mb + 0x10, 0);
    return 0;
}
/* ---- db 0, the "Animation Testing Database" (2026-12-07, user) -----------------------------------------------------
   The menus' database also holds a small level, LEVEL00.BIN / .COL with its own spawn list (DB00LP: Tommy at 3676
   -245 3609, a few objects): a developer's greybox room of two boxes (x 0..23552, z 0..19456) with ramps, wedges and
   blocks, named "Animation Testing Database" on its loading card. Nothing in the released game runs it: the level
   loop's exit variable 0x800C4918 = 0 means "stay". Level Select asks for it through the hub's db 1 and replaces the
   next database the loop returns (s4 here) with 0. Before it loads, the file slots of db 0 are changed (the menus use
   the same slots, so they are put back as soon as db 0's loop returns): ANM / FRM / ROT from db 21 (Touchdown Tommy;
   db 0's own set lacks moves Tommy needs and hangs the keyframe loop 800551a8, as db 22's), the texture sheet from
   cdrom.c (DB00A.RAW re-laid at the 576 width the loader expects, with stand-in grid textures for the room's
   textures, which were never on the disc). Camera table entry 0 is already the single-player case; music row 0 is
   set. Debug: RUGRATS_DB0ANIM=<db> animation donor. Original slots (USA disc): ANM 115595 / 5120, FRM 115598 / 5696,
   ROT 115751 / 23336, RAW 115467 / 262144.
   Sound (2026-12-07, user: "the music is horrendously loud, wrong instruments"): db 0's music row 14 (0x800B8180, also
   the menus') pairs INTRO.SEP, which never starts (row +0xa stays 0xFF here as in the menus), with the menus' effects
   bank DB00SFX (file 151: 11 programs, against 16 in a level's bank). The level's own sounds (Tommy, ambient loops on
   voices 15..23) ask for programs the menus' bank lacks and all landed on its first sample, a 1.5 s near-full-scale
   sound, at full level and at assorted pitches: that was the loud "music". While db 0 runs the row's effects bank
   (+2) is the Training Level's (db 16: DB16SFX, user's pick, the only shipped level whose egg throwers (type 611,
   six in db 0) have their own landing sound), put back to 151 with the slots. RUGRATS_DB0SFX=<db> another level's. */
static int next_db_override = -1;   /* >= 0: the database the level loop's return value is replaced with, once */
static const uint32_t db0_slot[4][3] = {   /* file id, disc LBA, size */
    { 274, 115595u, 5120 }, { 306, 115598u, 5696 }, { 338, 115751u, 23336 }, { 499, 115467u, 262144 } };
static void db0_restore(void) {
    uint32_t cd_db0_sheet_lba(void);
    int ad = 21;
    { const char *a = getenv("RUGRATS_DB0ANIM"); if (a) ad = atoi(a); }
    for (int i = 0; i < 3; i++) file_slot_copy(db0_slot[i][0], db0_slot[i][0] + (uint32_t)ad);
    mem_w32(FILE_SLOT(499), cd_db0_sheet_lba());
    mem_w32(FILE_SLOT(499) + 4, 576 * 256 * 2);
    int sd = 16;
    { const char *a = getenv("RUGRATS_DB0SFX"); if (a) sd = atoi(a); }
    const uint32_t row = mem_r32(0x800B82E8u + 4u * (uint32_t)sd);   /* that level's music row: its effects bank */
    const uint16_t sfx = (row >> 24) == 0x80 ? mem_r16(row + 2) : 191;
    mem_w16(0x800B8182u, sfx);
    rt_logf("level: db 0 restored: animations db %d, effects bank file %u, texture sheet 576 wide with stand-in room textures\n", ad, sfx);
}
static void db0_undo(void) {
    for (int i = 0; i < 4; i++) file_slot_set(db0_slot[i][0], db0_slot[i][1], db0_slot[i][2]);
    mem_w16(0x800B8182u, 151);   /* music row 14: the menus' effects bank DB00SFX */
    rt_logf("level: db 0 files put back for the menus\n");
}
/* RAM says (save states carry it): db 0's slots still point at the stand-ins -> put them back */
static void db0_check(void) {
    uint32_t cd_db0_sheet_lba(void);
    if (mem_r32(FILE_SLOT(499)) == cd_db0_sheet_lba()) db0_undo();
}
void hooks_db0_check(void) { db0_check(); }
void hooks_next_db(int db) { next_db_override = db; }
/* Training Level from the hub (Hub World Enhancements, 2026-12-07, user): hubrooms.c makes the toy chest in Tommy's
   room an entrance to db 16. The game only starts db 16 from the title menu, so its pause menu (800398bc) treats it
   like the hub: "Quit Level" opens "Quit Game?" (lw 0x800C5678 at 80039cc8; db 1 or 16 -> no level quit). When db 16
   was entered from the hub, that load reads 2 instead, and Quit Level takes the ordinary path back to the hub.
   Set when the level loop returns 16 from the hub with the option on, cleared when it returns anything but 16
   (a restart inside db 16 keeps it); kept in save states.
   Back in the hub the player start (80078f28..) puts Tommy at the return spot of the previous db (0x800C567C) from
   the table 0x800B8718 (hubrooms.c sets db 16's to the toy chest), except after db 16 (or none): default start.
   When db 16 came from the chest (train_ret, set as the loop returns 1 from it), the previous-db read for that check
   gives 0 and the x read that follows (indexed by it) gives db 16's x; y / z are read again from 0x800C567C = 16. */
static int train_from_hub, train_ret;
uint32_t rt_load_80039cc8(uint32_t v) { return v == 16 && train_from_hub ? 2 : v; }
uint32_t rt_load_80078f28(uint32_t v) { return v == 16 && train_ret ? 0 : v; }
uint32_t rt_load_80078f4c(uint32_t v) {
    if (!train_ret || mem_r32(0x800C567Cu) != 16) return v;
    train_ret = 0;
    rt_logf("level: back from the Training Level at the toy chest\n");
    return mem_r32(0x800B8718u + 16u * 16u);
}
int rt_hook_8006ee14(void) {
    if (cpu.r[31] == 0x80018210u) {
        rt_logf("level: loop returned, next db %d at vblank %u\n", (int)cpu.r[20], hooks_frame());
        {
            int hubrooms_on(void);
            const int cur = (int)mem_r32(0x800C5678u), nx = (int)cpu.r[20];
            train_ret = nx == 1 && cur == 16 && train_from_hub;
            if (nx == 16 && cur == 1) train_from_hub = hubrooms_on();
            else if (nx != 16) train_from_hub = 0;
            if (nx == 16) rt_logf("level: Training Level %s\n", train_from_hub ? "from the hub's toy chest" : "as on the disc");
        }
        if ((int32_t)cpu.r[20] == -1) hooks_keep_progress_snap();
        {   /* debug: RUGRATS_NEXTDB=<db> replaces the next database once (any db, also 0) */
            static int done;
            const char *e = getenv("RUGRATS_NEXTDB");
            if (e && !done && (int32_t)cpu.r[20] >= 0) { done = 1; next_db_override = atoi(e); }
        }
        if (next_db_override >= 0 && (int32_t)cpu.r[20] >= 0) {
            cpu.r[20] = (uint32_t)next_db_override;
            rt_logf("level: next db replaced by %d\n", next_db_override);
            if (next_db_override == 0) db0_restore();
        }
        next_db_override = -1;
        if ((int32_t)cpu.r[20] != 0) db0_check();   /* leaving db 0 (also after a state load): menus' files back */
    }
    if (cpu.r[31] == 0x80074318u) cine_music_fix();
    return 0;
}

/* Eye blink (2026-11-13; user: Tommy's blink plays way too fast at 120 fps). 80075698(id), called once per game frame
   per character (player update ra 8005a3c4, others ra 80073f94), steps a blink state machine: obj+0xA5 0 = open ->
   with its own LCG (seed 0x800C4C48) a 1-in-32 chance per call -> 1 = shut, 2 calls -> 2 = half, 2 calls -> 0, then
   80075304(id, state) uploads that eye frame (LoadImage). All counted in game frames: at 30 fps a shut lasts 1/15 s and
   blinks come ~1 per s; at 120 fps 4x shorter and 4x more often. The state machine now steps at the PS1's 30 Hz game
   rate (once per 10 ticks of game time, remainder carried, decided once per game frame for all characters); on the
   other frames only the eye upload runs with the current state (what the original does when nothing changes).
   Only with realtime_step on. RUGRATS_EYEBLINK=0 = every frame (old). */
static int32_t blink_acc;
static uint32_t blink_fc = 0xFFFFFFFFu;
static uint8_t blink_step = 1;
void f_800461f4(void);
void f_80075304(void);
int rt_hook_80075698(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_EYEBLINK"); on = e ? atoi(e) != 0 : 1; }
    if (!on || !opt.fixed_timestep) return 0;
    const uint32_t fc = mem_r32(0x800C3F24u);   /* game frame counter */
    if (fc != blink_fc) {
        blink_fc = fc;
        blink_acc += (int32_t)mem_r32(0x800C3F1Cu);   /* gp+156: ticks this game frame */
        blink_step = blink_acc >= 10;
        if (blink_step) blink_acc -= 10;
        if (blink_acc > 10) blink_acc = 10;
    }
    if (blink_step) return 0;
    const uint32_t ra = cpu.r[31], s0 = cpu.r[16];
    const uint32_t id = cpu.r[4] & 0xFFFF;
    uint32_t obj = 0x800E2B48u;
    if (id != mem_r16(obj + 0x38)) {
        cpu.r[4] = (uint32_t)(int32_t)(int16_t)id; cpu.r[31] = 0x800756ccu; f_800461f4();
        obj = cpu.r[2];
    }
    if (obj) {
        cpu.r[4] = (uint32_t)(int32_t)(int16_t)id; cpu.r[5] = mem_r8(obj + 0xa5); cpu.r[31] = 0x800757c0u;
        f_80075304();
    }
    cpu.r[31] = ra; cpu.r[16] = s0;
    return 1;
}

/* ---- save state (savestate.c) ---------------------------------------- */
#include "savestate.h"
void hooks_state(StateIO *s) {
    st_prefix(s, "hooks");
    if (st_loading(s)) hw_occl_reset();
    ST(s, step_last_cycles); ST(s, step_init); ST(s, acc_ticks); ST(s, acc_secs); ST(s, frame_counter);
    ST(s, blink_acc); ST(s, blink_fc); ST(s, blink_step);
    ST(s, hooks_level); ST(s, hooks_level_vbl); ST(s, level_exit_at);
    if (st_loading(s)) train_from_hub = train_ret = 0;   /* older states: as on the disc */
    ST(s, train_from_hub); ST(s, train_ret);
    /* presents the pacing hook has not consumed yet (the host present counter itself is not game state) */
    uint32_t pending = present_count - frame_present;
    ST(s, pending);
    if (st_loading(s)) frame_present = present_count - pending;
    void hooks_rcam_state(StateIO *s);
    hooks_rcam_state(s);
    void hooks_golf_state(StateIO *s);
    hooks_golf_state(s);
    void hooks_timer_state(StateIO *s);
    hooks_timer_state(s);
    void hooks_night_state(StateIO *s);
    hooks_night_state(s);
    void hooks_leaf_state(StateIO *s);
    hooks_leaf_state(s);
    void hubrooms_state(StateIO *s);
    hubrooms_state(s);
    void hooks_egg_state(StateIO *s);
    st_prefix(s, "hooks");
    hooks_egg_state(s);
    if (st_loading(s) && !st_has(s, "hubblk_done")) hubblk_done = 0;   /* older state: show it on load */
    ST(s, hubblk_done);
    void eggrival_state(StateIO *s);
    st_prefix(s, "eggrival");
    eggrival_state(s);
    st_prefix(s, "hooks");
    void hooks_grandpa_state(StateIO *s);
    hooks_grandpa_state(s);
    void hooks_didi_state(StateIO *s);
    hooks_didi_state(s);
    if (st_loading(s)) { void hooks_dmg_reset(void); hooks_dmg_reset(); }
}

/* ---- player collision probe look-ahead (ledge hop loop at high fps) ---------------------------------------
   80064a34(obj, mode) is the movement collision probe (walk body 8005e1f4 calls it with mode 2 from ra 8005e26c,
   the idle handler 8005d11c too). Its look-ahead distance is bbox extent + speed (obj+0x184) x ticks (gp+156 =
   0x800C3F1C); in mode 2 its step-up check 800645d8 also scales obj+0x178.. by ticks. The PS1 never runs a frame
   shorter than 10 ticks (30 fps), so the probe always looked at least that far ahead. Above 30 fps the look-ahead
   shrinks (half at 60 fps). Found on a low ledge in the sewer (7 Voyages of Cynthia): after the ledge hop (state 6,
   anim 5) Spike stands ~150 units short of the ledge face (x -67585); the 10-tick probe point lands past that thin
   face (no hit, he walks on), the 5-tick point lands inside it (hit), so the walk body's low-speed branch
   (80058da4, 80062cf4) starts the hop again from the OLD start point (obj+0x104/0x10c, back at the bottom): Spike
   hopped forever while the stick was held, and stayed on top only after release (idle). Pressing forward again on
   top teleported him back down. Port at 30 fps / RUGRATS_TICKS=10: hops once, walks on (same state, same spot).
   Fix: while the player's probe runs it sees max(ticks, 10) (the real value is put back right after the call).
   Debug: RUGRATS_PROBEFIX=0 (original), RUGRATS_PROBELOG=1 (logs every player probe run with a raised tick count). */
#define PROBE_PLAYER 0x800E2B48u
void f_80064a34(void);
int rt_hook_80064a34(void) {
    static int inside, on = -1, log;
    if (on < 0) {
        const char *e = getenv("RUGRATS_PROBEFIX");
        on = e ? atoi(e) != 0 : 1;
        log = getenv("RUGRATS_PROBELOG") != NULL;
    }
    if (inside || !on || cpu.r[4] != PROBE_PLAYER) return 0;
    const uint32_t tp = cpu.r[28] + 156, t = mem_r32(tp);
    if (t >= 10) return 0;
    const uint32_t ra = cpu.r[31], mode = cpu.r[5];
    mem_w32(tp, 10);
    inside = 1;
    f_80064a34();                                    /* the original, with the PS1's minimum frame step */
    inside = 0;
    mem_w32(tp, t);
    if (log) rt_logf("probe: vbl %u mode %u ra %08x ticks %u->10 result %u pos %d %d %d hit %d %d %d n %d %d %d\n", hooks_frame(), mode, ra, t,
                     cpu.r[2], (int32_t)mem_r32(PROBE_PLAYER + 0x18), (int32_t)mem_r32(PROBE_PLAYER + 0x1c), (int32_t)mem_r32(PROBE_PLAYER + 0x20),
                     (int32_t)mem_r32(PROBE_PLAYER + 0x104), (int32_t)mem_r32(PROBE_PLAYER + 0x108), (int32_t)mem_r32(PROBE_PLAYER + 0x10c),
                     (int32_t)mem_r32(PROBE_PLAYER + 0x114), (int32_t)mem_r32(PROBE_PLAYER + 0x118), (int32_t)mem_r32(PROBE_PLAYER + 0x11c));
    return 1;
}

/* ---- object movement collision look-ahead (thrown block flies through gates at high fps) ------------------
   80087594(obj, vel, newpos) is the wall test of the object mover 80087c5c (thrown items, particles). It probes a
   segment from the position (obj+16) to newpos + direction x radius (obj+28, min 10) through 80086668, which tests
   wall faces room by room (80086340): the current room, then each room the segment walks into through portals
   (8002ade0), then the COL grid (8002cd7c). Cookie Race fences: the gate face belongs to the room behind the gate but
   stands in front of the portal into it, so that room's faces are only tested on a frame whose segment reaches the
   portal. At 30 fps (10 ticks, ~271 units a frame) that segment still starts in front of the gate: hit, the block
   bounces. At 60 fps (5 ticks) the segment that would cross the gate ends short of the portal, and the next one
   starts already past the face: the block flew through. Fix: when a frame is shorter than 10 ticks, newpos is
   stretched for the call to where a 10-tick step would end (pos + (newpos - pos) x 10 / ticks); if the routine
   leaves newpos alone it is put back afterwards, so the object still moves its real step. Bounces at 60 / 120 fps
   match 30 fps (x 11862 / 11815 vs 11864, velocity -603 vs -602). RUGRATS_THROWFIX=0 = original. */
void f_80087594(void);
int rt_hook_80087594(void) {
    static int inside, on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_THROWFIX"); on = e ? atoi(e) != 0 : 1; }
    if (inside || !on) return 0;
    const uint32_t obj = cpu.r[4], np = cpu.r[6], t = mem_r32(cpu.r[28] + 156);
    if (t == 0 || t >= 10) return 0;
    int32_t real[3], wide[3];
    for (int i = 0; i < 3; i++) {
        real[i] = (int32_t)mem_r32(np + 4 * i);
        wide[i] = real[i] + (real[i] - (int32_t)mem_r32(obj + 16 + 4 * i)) * (int32_t)(10 - t) / (int32_t)t;
        mem_w32(np + 4 * i, (uint32_t)wide[i]);
    }
    inside = 1;
    f_80087594();                                    /* the original, with a 10-tick look-ahead */
    inside = 0;
    for (int i = 0; i < 3; i++)
        if ((int32_t)mem_r32(np + 4 * i) == wide[i]) mem_w32(np + 4 * i, (uint32_t)real[i]);
    return 1;
}

/* ---- ledge hop start point (player drifts sideways climbing stairs at high fps) ----------------------------
   The probe 80064a34 casts three rays from the player's feet, all reaching the same distance ahead along the move
   direction obj+0x178 (unit, 4.12): centre, and the two bbox corners (+-half width). Its hit (contact obj+0x104..,
   face normal obj+0x114..) is what the ledge hop snap 80062cf4 uses: position = contact + extent back along the
   normal, so the hop starts at the contact's sideways place. A corner ray walking slightly off-axis reaches a few
   units further toward the face than the centre ray (here ~8). At 30 fps (~170 units per frame) both cross the step
   edge on the same frame and the centre hit wins. At 60+ fps (~85 per frame or less) the corner ray often crosses
   one frame first, so its corner contact (~half a body width to the side) became the hop start: Chuckie stepped
   ~230 units sideways on every stair (Chuckie's Glasses, holding Up). Fix: for the player, when the contact is more
   than 64 units from where the centre ray (from the position along obj+0x178) meets the same face plane, the
   contact is moved there before the snap, but only when the centre ray fell just short of that plane (plane
   distance along the move direction > reach, by at most one 30 fps step); within reach, the centre ray passed the
   plane and met no face (a ledge corner caught off-centre), so the corner hit is real and stays (ledge_edge save).
   Centre-ray hits are left exactly as they are. RUGRATS_HOPSTART=0 = original,
   RUGRATS_HOPSTARTLOG=1 logs each correction. */
void f_80062cf4(void), f_80067ba4(void);
int rt_hook_80062cf4(void) {
    static int inside, on = -1, log;
    if (on < 0) {
        const char *e = getenv("RUGRATS_HOPSTART");
        on = e ? atoi(e) != 0 : 1;
        log = getenv("RUGRATS_HOPSTARTLOG") != NULL;
    }
    const uint32_t o = cpu.r[4];
    if (inside || !on || o != PROBE_PLAYER) return 0;
    const int64_t px = (int32_t)mem_r32(o + 0x18), pz = (int32_t)mem_r32(o + 0x20);
    const int64_t cx = (int32_t)mem_r32(o + 0x104), cz = (int32_t)mem_r32(o + 0x10c);
    const int64_t nx = (int32_t)mem_r32(o + 0x114), nz = (int32_t)mem_r32(o + 0x11c);
    const int64_t dx = (int32_t)mem_r32(o + 0x178), dz = (int32_t)mem_r32(o + 0x180);
    const int64_t nd = nx * dx + nz * dz;                    /* < 0: moving into the face */
    if (nd >= 0) return 0;
    const int64_t nc = nx * (cx - px) + nz * (cz - pz);      /* face plane distance from the position (x 4096) */
    const int64_t qx = px + dx * nc / nd, qz = pz + dz * nc / nd;   /* centre ray on that plane */
    const int64_t ex = qx - cx, ez = qz - cz;
    if (ex * ex + ez * ez <= 64 * 64) return 0;
    /* the centre ray's reach, as the probe had it: bbox extent (80067ba4 = the object's bbox) + speed x max(ticks, 10) */
    const uint32_t ra = cpu.r[31];
    f_80067ba4();                                            /* a0 = obj; returns the bbox pointer */
    const uint32_t bb = cpu.r[2];
    cpu.r[4] = o; cpu.r[31] = ra;
    int64_t e1 = (int16_t)mem_r16(bb + 4), e2 = (int16_t)mem_r16(bb + 0xc);
    if (e1 < 0) e1 = -e1;
    if (e2 < 0) e2 = -e2;
    uint32_t tk = mem_r32(0x800C3F1Cu);
    if (tk < 10) tk = 10;
    const int64_t speed = (int32_t)mem_r32(o + 0x184);
    const int64_t reach = (e1 > e2 ? e1 : e2) + speed * tk;
    const int64_t t = nc * 4096 / nd;                        /* distance along the move direction to the face plane */
    if (log) rt_logf("hopstart: vbl %u t %d reach %d step %d\n", hooks_frame(), (int)t, (int)reach, (int)(speed * 10));
    if (t <= reach || t > reach + speed * 10 + 16) return 0;   /* centre ray passed the plane (no face there) */
    mem_w32(o + 0x104, (uint32_t)(int32_t)qx);
    mem_w32(o + 0x10c, (uint32_t)(int32_t)qz);
    inside = 1;
    f_80062cf4();
    inside = 0;
    if (!cpu.r[2]) {                                         /* no hop: put the probe's contact back */
        mem_w32(o + 0x104, (uint32_t)(int32_t)cx);
        mem_w32(o + 0x10c, (uint32_t)(int32_t)cz);
    }
    if (log) rt_logf("hopfix: vbl %u pos %d,%d contact %d,%d -> %d,%d hop %u\n", hooks_frame(), (int)px, (int)pz,
                     (int)cx, (int)cz, (int)qx, (int)qz, cpu.r[2]);
    return 1;
}

/* ---- player damage cooldown --------------------------------------------------------------------------
   80077864(msg) is the damage event (from the event dispatcher at 800771ac): msg+4 = object, msg+0x10 = other
   object (when set, it is the one damaged), msg+0x14 = amount (int32; negative heals). It subtracts the amount from
   obj+0x1a4 (health, s16, 0..255; 0 -> 8007fd0c death) and runs the hurt reaction 8008c124. The game has no
   invincibility time after a hit: touching a hazard (sewer pipe in 7 Voyages of Cynthia: 15 per hit, Spike 195 HP)
   sends a new event whenever contact repeats, so a few events close together took a big bite at once.
   Here the player (0x800E2B48) ignores a damage event within 120 ticks (0.4 s game time) of the last one
   that went through: the whole event is dropped (no damage, no new knockback), like i-frames. Heals always pass.
   Debug: RUGRATS_DMGCOOL=<ms> (0 = off, the original), RUGRATS_DMGLOG=1 logs every damage event. */
#define DMG_PLAYER 0x800E2B48u
static uint32_t dmg_since = 1u << 30; /* game ticks since the player's last accepted hit */
void hooks_dmg_tick(uint32_t t) { if (dmg_since < (1u << 30)) dmg_since += t; }
void hooks_dmg_reset(void) { dmg_since = 1u << 30; }
int rt_hook_80077864(void) {
    static int cool = -1, log;
    if (cool < 0) {
        const char *e = getenv("RUGRATS_DMGCOOL");
        cool = e ? atoi(e) * 300 / 1000 : 120; /* 0.4 s */
        log = getenv("RUGRATS_DMGLOG") != NULL;
    }
    uint32_t msg = cpu.r[4];
    uint32_t other = mem_r32(msg + 0x10), obj = other ? other : mem_r32(msg + 4);
    int32_t amount = (int32_t)mem_r32(msg + 0x14);
    int drop = obj == DMG_PLAYER && amount > 0 && cool > 0 && dmg_since < (uint32_t)cool;
    if (log)
        rt_logf("dmg: vbl %u obj %08x amount %d health %d since %u ticks%s\n", hooks_frame(), obj, amount,
                (int16_t)mem_r16(obj + 0x1a4), dmg_since, drop ? " -> ignored (cooldown)" : "");
    if (drop) return 1;
    if (obj == DMG_PLAYER && amount > 0) dmg_since = 0;
    return 0;
}

/* ---- backyard tree touch damage in Let There Be Light (db 12) ----------------------------------------------
   The big backyard tree is object type 565 (spawn record 129 in DB12LP, at 27530,-3373,42443; the same tree in
   db 1, 13, 15, 18, 20, 21). Its entry in the object type table (*0x800C4300 + type * 56, byte +0x32 -> obj+0x6d)
   gives it 20 touch damage. The player update 8005e1f4 sends obj+0x6d of the object it bumped (player+0xf4) through
   800780ac(player, 0, amount) (ra 8005e624); 800780ac itself drops all damage in db 1, 11, 17 and 23..31, so the
   tree only hurts in the other levels. In the dark backyard of Let There Be Light walking into it cost 20 health
   per bump. Here that one send is dropped in db 12 when the bumped object is type 565 (obj+0x96).
   Debug: RUGRATS_TREEDMG=1 keeps the original damage. */
int rt_hook_800780ac(void) {
    static int orig = -1;
    if (orig < 0) { const char *e = getenv("RUGRATS_TREEDMG"); orig = e && atoi(e); }
    if (orig || cpu.r[31] != 0x8005e624u || mem_r32(0x800C5678) != 12) return 0;
    uint32_t o = mem_r32(cpu.r[4] + 0xf4);
    if (!o || mem_r16(o + 0x96) != 565) return 0;
    if (getenv("RUGRATS_DMGLOG")) rt_logf("dmg: vbl %u tree %08x touch damage %d dropped (db 12)\n", hooks_frame(), o, (int32_t)cpu.r[6]);
    return 1;
}

/* ---- right-stick camera (ini [input] rstick_camera / rstick_invert, F1 rows) ------------------------------
   The gameplay camera update 8002953c(cam, player) moves the eye (cam+0x14/18/1c, int32 world units, y down)
   with its own follow logic, then calls 8001e838(cam, ...) (from 80029df0), which builds the target point and
   calls LookAt 800211e8(eye*, target*, matrix*) (from 8001e928) and copies the matrix to cam+0. The camera is
   the struct at 0x800DE460 (MATRIX + eye), pointed to by player+0x224.
   At that LookAt call the eye is orbited around the target and also written to cam+0x14 (the drawing
   translation). At the next 8002953c entry the game's own eye is put back, so its follow logic never sees it.
   Yaw: once the stick turns the camera, its direction is held ABSOLUTE in the world (the game keeps distance,
   height and position). A plain offset spirals: movement is camera-relative, so the player turns toward the
   offset view, the game's follow camera swings behind the player, the offset adds again, and so on.
   Pitch: an offset on the game's elevation (no feedback there). Auto-center (rstick_camera=2): after 1.5 s
   without the stick, eases back to the game's own camera and hands control back. Nothing is changed while
   the stick hasn't been used (or after the hand-back). Other LookAt callers (cutscenes, transitions) are left
   alone; if the gameplay call stops for 1 s (cutscene, level change), the manual camera resets. */
static double rcam_az, rcam_pitch;      /* absolute azimuth (radians, atan2(dz, dx) of eye - target), pitch offset */
static int32_t rcam_game[3], rcam_ours[3];
static uint32_t rcam_cam, rcam_idle;    /* rcam_idle: game ticks (1/300 s) since the stick was last used */
static uint32_t rcam_active, rcam_miss; /* rcam_active: azimuth is ours; rcam_miss: ticks without the gameplay call */
static double rcam_pull;                /* 1 once rcam_eye is valid */
static double rcam_eye[3];             /* eye actually used (follows the placed eye with ~0.06 s lag) */
static double rcam_rest_h, rcam_rest_dy; /* the game's distance / height while the player stands still */
static double rcam_pp[3], rcam_still;   /* player x/z, target y last frame; seconds standing still */
static double rcam_tprev[3];            /* target last frame (teleport test) */
static double rcam_dn;                  /* debug: placed distance this frame (RUGRATS_RCAMLOG) */
static double rcam_r;                /* smoothed eye distance from the target (0 = take the placed one) */
#define RCAM_PLAYER 0x800E2B48u
static float rcam_sx, rcam_sy;          /* stick this frame */
static double rcam_dt;
static uint32_t rcam_recenter, rcam_r1_prev; /* R1 pressed: snap our view to the game's "behind the player" direction
                                                 (2 = waiting for the game's own camera to snap, 1 = snap frame) */
static double rcam_rc_az0, rcam_rc_wait;      /* game azimuth when R1 was seen, seconds waited */

/* the manual camera placed this frame's eye and the camera still holds it (portal hook: eye over the wall) */
static int rcam_eye_in_use(uint32_t cam) {
    if (rcam_pull <= 0 || !cam) return 0;
    for (int i = 0; i < 3; i++) if ((int32_t)mem_r32(cam + 20 + 4 * i) != rcam_ours[i]) return 0;
    return 1;
}

static double wrap_pi(double a) {
    const double pi2 = 6.283185307179586;
    while (a > pi2 / 2) a -= pi2;
    while (a < -pi2 / 2) a += pi2;
    return a;
}

/* Levels where the manual (right-stick) camera is off by default because the game's own camera works better there;
   opt.rcam_override (Enhancements "Override Camera") turns it back on everywhere. Level = database number at
   0x800C5678. 21 = Touchdown Tommy (2026-11-08: fixed sideline-style camera; turning it only made things worse).
   Add more levels here. */
static const int rcam_excluded[] = { 21 };
static int rcam_on(void) {
    if (!opt.rcam) return 0;
    if (opt.rcam_override) return 1;
    int db = (int32_t)mem_r32(0x800C5678u);
    for (unsigned i = 0; i < sizeof rcam_excluded / sizeof rcam_excluded[0]; i++)
        if (db == rcam_excluded[i]) return 0;
    return 1;
}

/* Camera mode (cam+0x4a, read by 800291f8): 1 = follow the player, 3 = follow (No More Cookies), 4 = fixed staged
   camera (zero offset) used by aiming minigames: the Incident on Aisle 7 pie gallery and the Circus Angelicus diving
   board. In mode 4 the player's facing / aim follows the camera, so a stick turn kept from earlier play turned Tommy
   ~175 degrees toward the kitchen doors (no targets in view, 2026-11-08, checked against PCSX-Redux). The manual camera
   never runs in mode 4 (Override Camera included) and forgets its turn, so the game's view also returns afterwards. */
static int rcam_fixed(uint32_t cam) { return (int16_t)mem_r16(cam + 0x4a) == 4; }

static void fc_update(uint32_t cam);
static void fp_update(uint32_t cam);
static int fp_run;                      /* First Person Camera: this frame's gameplay camera is ours */
static int fc_on;                       /* Debug Freecam: eye / angles valid (see "Debug Freecam" below) */
int rt_hook_8002953c(void) {
    uint32_t cam = cpu.r[4];
    if (rcam_cam && rcam_cam == cam) {
        int same = 1;
        for (int i = 0; i < 3; i++) same &= (int32_t)mem_r32(cam + 0x14 + i * 4) == rcam_ours[i];
        if (same) for (int i = 0; i < 3; i++) mem_w32(cam + 0x14 + i * 4, (uint32_t)rcam_game[i]);
    }
    rcam_cam = 0;
    rcam_sx = rcam_sy = 0;
    rcam_dt = 0;
    fc_update(cam);
    fp_update(cam);
    if (fp_run && !fc_on) { rcam_active = 0; rcam_pitch = 0; rcam_pull = 0; return 0; }   /* first person in charge */
    if (fc_on) { rcam_active = 0; rcam_pitch = 0; rcam_pull = 0; return 0; }   /* freecam in charge */
    if (!rcam_on()) { rcam_active = 0; rcam_pitch = 0; return 0; }
    if (rcam_fixed(cam)) { rcam_active = 0; rcam_pitch = 0; rcam_pull = 0; return 0; }
    uint32_t ticks = mem_r32(cpu.r[28] + 156);
    if (ticks > 40) ticks = 40;
    rcam_dt = ticks / 300.0;
    host_rstick(&rcam_sx, &rcam_sy);
    if (opt.rcam_invert) rcam_sy = -rcam_sy;
    {   /* R1 = the game's own "camera behind the player": our view snaps there too (rcam_recenter) */
        int r1 = !(host_pad_buttons(0) & 0x0800);
        if (r1 && !rcam_r1_prev && (rcam_active || rcam_pitch != 0)) { rcam_recenter = 2; rcam_rc_wait = 0; }
        rcam_r1_prev = r1;
    }
    if (rcam_sx != 0 || rcam_sy != 0) { rcam_idle = 0; rcam_recenter = 0; }
    else if (rcam_idle < 1000000) rcam_idle += ticks;
    if (rcam_miss < 1000000) rcam_miss += ticks;
    if (rcam_miss > 300) { rcam_active = 0; rcam_pitch = 0; rcam_pull = 0; rcam_rest_h = 0; } /* camera call gone for 1 s: back to the game */
    return 0;
}

/* While the manual camera is in charge (weight rcam_w, 1 = ours):
   - it aims at the player (0x800E2B48, pos at +0x18; checked via player+0x224 == cam) instead of the game's
     target, a pivot object (cam+0x4c = 0x800DE440) that swings up to ~1000 units around the player when the
     player turns quickly (spinning the left stick slid the camera sideways). The pivot's height is kept.
   - distance and height come from the game's eye, smoothed over about 1 s: during fast turns the game's eye
     cuts inside the circle (3200..5400 units instead of ~4000), which zoomed into the back of the head.
   Auto-center eases the weight back to 0 together with the yaw, so nothing snaps on the hand-back. */
static double rcam_h, rcam_dy, rcam_w;  /* smoothed horizontal distance / height of eye over target, weight */

/* Level collision grid: 8002b240(pos*, &ceiling, &floor, &cell) looks up the 1024-unit cell under pos (bounds at
   *(gp+0xbf8), columns at *(gp+0xc14)) and its stacked floor/ceiling spans; returns 0 when pos lies in open space
   (ceiling < y < floor, y down), 1 inside solid (under a floor / in a wall), 2 outside the grid. The game's own camera
   never asks (it stays behind the player); the manual camera does, so it can't swing through tunnel walls (golf
   pyramid maze, 2026-11-07). Called on a scratch area below the guest stack pointer; all registers restored. */
void f_8002b240(void);
static int32_t rcam_grid_ceil, rcam_grid_floor;   /* spans of the last rcam_grid call */
static int rcam_grid(const double p[3]) {
    uint32_t save[32], hi = cpu.hi, lo = cpu.lo;
    memcpy(save, cpu.r, sizeof save);
    uint32_t b = (save[29] - 0x100u) & ~7u;
    for (int a = 0; a < 3; a++) mem_w32(b + 0x10 + a * 4, (uint32_t)(int32_t)lround(p[a]));
    cpu.r[29] = b;
    cpu.r[4] = b + 0x10; cpu.r[5] = b + 0x20; cpu.r[6] = b + 0x24; cpu.r[7] = b + 0x28;
    cpu.r[31] = save[31];
    f_8002b240();
    int res = (int32_t)cpu.r[2];
    rcam_grid_ceil = (int32_t)mem_r32(b + 0x20); rcam_grid_floor = (int32_t)mem_r32(b + 0x24);
    memcpy(cpu.r, save, sizeof save);
    cpu.hi = hi; cpu.lo = lo;
    return res;
}

/* Level rooms are axis-aligned boxes: table *(gp+0xc0c), count *(gp+0xc1c), 0x70 bytes each, min x/y/z at +0x10,
   max at +0x20. After 8001e838 the game asks 8002b660(eye, cam+0x80 room) which room holds the eye (that room, its
   portal neighbours, then all rooms; -1 = none) and, when none, CLAMPS the eye into the box of room cam+0x80. A
   manual eye behind a wall therefore got pinned to a corner of the last room until the player walked far enough
   for the orbit point to land in a room again. rcam_room() is the same test (hint first, then all rooms). */
static int rcam_room(const double p[3], int hint) {
    uint32_t gp = 0x800C3E80u, tbl = mem_r32(gp + 0xc0c);
    int n = (int32_t)mem_r32(gp + 0xc1c);
    if (n <= 0 || n > 4096) return -1;
    for (int k = -1; k < n; k++) {
        int i = k < 0 ? hint : k;
        if (i < 0 || i >= n) continue;
        uint32_t b = tbl + (uint32_t)i * 0x70 + 0x10;
        int in = 1;
        for (int a = 0; a < 3 && in; a++) {
            double lo = (int32_t)mem_r32(b + a * 4), hi = (int32_t)mem_r32(b + 0x10 + a * 4);
            in = p[a] >= lo && p[a] <= hi;
        }
        if (in) return i;
    }
    return -1;
}
/* Is the eye at azimuth az (elevation el, distance r) clear of solid ground by the collision grid? Tests the line
   from the target to 300 units past the eye, and points 300 units left and right of the eye (the 16:9 view is wide;
   an eye right next to a tunnel wall still shows the outside past the wall's edge). */
static int rcam_az_open(const double t[3], double az, double el, double r) {
    double ch = cos(el), sh = sin(el), dx = ch * cos(az), dy = -sh, dz = ch * sin(az);
    double len = r + 300;
    int n = (int)(len / 150) + 1;
    for (int i = 1; i <= n; i++) {
        double s = len * i / n, p[3] = { t[0] + dx * s, t[1] + dy * s, t[2] + dz * s };
        if (rcam_grid(p) == 1) return 0;
    }
    double lx = -sin(az), lz = cos(az);
    for (int k = -1; k <= 1; k += 2) {
        double p[3] = { t[0] + dx * r + lx * 300 * k, t[1] + dy * r, t[2] + dz * r + lz * 300 * k };
        if (rcam_grid(p) == 1) return 0;
    }
    return 1;
}
/* how far (0..1) along t->e the line stays in open space: inside the room boxes (if the target is in one) and not
   inside solid ground by the collision grid (rcam_grid == 1; outside the grid counts as open). 1 = all the way.
   *last = the room of the last open point (-1 if the target is in no room); *solid = the line was stopped by the grid */
static int rcam_open(const double p[3], int room, int *r2) {
    *r2 = room < 0 ? -1 : rcam_room(p, room);
    if (room >= 0 && *r2 < 0) return 0;
    return rcam_grid(p) != 1;
}
static double rcam_reach(const double t[3], const double e[3], int hint, int *last, int *solid) {
    int room = rcam_room(t, hint), r2;
    *last = room;
    *solid = 0;
    if (rcam_grid(t) == 1) return 1;  /* target itself in solid (shouldn't happen): leave the eye alone */
    /* fixed 100-unit steps: with 24 steps over ~5000 units a thin pillar was hit on some frames and missed on
       others, so the eye jumped in and out for single frames */
    double len = sqrt((e[0] - t[0]) * (e[0] - t[0]) + (e[1] - t[1]) * (e[1] - t[1]) + (e[2] - t[2]) * (e[2] - t[2]));
    int N = (int)(len / 100) + 1;
    if (N < 24) N = 24;
    if (N > 200) N = 200;
    double ok = 0, bad = -1;
    for (int i = 1; i <= N; i++) {
        double s = (double)i / N, p[3];
        for (int a = 0; a < 3; a++) p[a] = t[a] + (e[a] - t[a]) * s;
        if (!rcam_open(p, room, &r2)) {
            int grid = room < 0 || r2 >= 0;
            if (grid) { /* thin solid (shelf edge, box corner; <= ~250 units along the line) with open space past it:
                           ignore it like the game's camera does. Grazing such edges pulled the eye in and out
                           while walking (toy store, 2026-11-07). Thick tunnel walls still stop the line. */
                int j = i + 1, maxrun = (int)(250.0 / (len / N)), r3 = -1, past = 0;
                for (; j <= N && j - i <= maxrun; j++) {
                    double q[3];
                    for (int a = 0; a < 3; a++) q[a] = t[a] + (e[a] - t[a]) * ((double)j / N);
                    if (rcam_open(q, room, &r3)) { past = 1; break; }
                }
                if (past) { i = j; room = r3; ok = (double)j / N; continue; }
            }
            bad = s; *solid = grid; break;
        }
        room = r2;
        ok = s;
    }
    *last = room;
    if (bad < 0) return 1;
    for (int it = 0; it < 6; it++) { /* refine the edge */
        double s = (ok + bad) / 2, p[3];
        for (int a = 0; a < 3; a++) p[a] = t[a] + (e[a] - t[a]) * s;
        if (!rcam_open(p, room, &r2)) bad = s;
        else { ok = s; room = r2; }
    }
    *last = room;
    return ok;
}
/* Where to put the eye: the wanted spot if the line from the target stays open; else slide it along the walls
   (clamp into the box of the room the line was in, like the game's own clamp but with the right room and a margin);
   if that is blocked too, pull it in along the line (never closer than ~700 units when that spot is open; solid
   ground from the grid keeps 250 units of margin, room walls 120). */
static void rcam_place(const double t[3], const double want[3], int hint, double out[3]) {
    int last, solid, l2, s2;
    double f = rcam_reach(t, want, hint, &last, &solid);
    for (int a = 0; a < 3; a++) out[a] = want[a];
    if (f >= 1) return;
    if (last >= 0 && !solid) {
        uint32_t b = mem_r32(0x800C3E80u + 0xc0c) + (uint32_t)last * 0x70 + 0x10;
        double c[3];
        const double m = 120;
        for (int a = 0; a < 3; a++) {
            double lo = (int32_t)mem_r32(b + a * 4) + m, hi = (int32_t)mem_r32(b + 0x10 + a * 4) - m;
            if (lo > hi) lo = hi = (lo + hi) / 2;
            c[a] = want[a] < lo ? lo : want[a] > hi ? hi : want[a];
        }
        double dx = c[0] - t[0], dz = c[2] - t[2];
        if (rcam_reach(t, c, hint, &l2, &s2) >= 1 && dx * dx + dz * dz > 900.0 * 900.0) {
            for (int a = 0; a < 3; a++) out[a] = c[a];
            return;
        }
    }
    double len = sqrt((want[0] - t[0]) * (want[0] - t[0]) + (want[1] - t[1]) * (want[1] - t[1]) +
                      (want[2] - t[2]) * (want[2] - t[2]));
    double g = f - (solid ? 250.0 : 120.0) / len, gmin = 700.0 / len;
    if (g < gmin) {
        double pm[3];
        for (int a = 0; a < 3; a++) pm[a] = t[a] + (want[a] - t[a]) * gmin;
        if (gmin <= 1 && rcam_reach(t, pm, hint, &l2, &s2) >= 1) g = gmin;
        else if (g < 150.0 / len) g = 150.0 / len;
    }
    if (g > 1) g = 1;
    for (int a = 0; a < 3; a++) out[a] = t[a] + (want[a] - t[a]) * g;
}

static int rcam_in_lookat;   /* running the original LookAt from inside its hook */
void f_800211e8(void);

/* ---- Debug Freecam (2026-11-23, user; F1 Debug page, not saved) --------------------------------------------------
   While on, the gameplay camera's LookAt call (same filter as the right-stick camera) gets our eye and a target one
   unit-vector ahead of it; the eye is also written to cam+0x14 (the drawing translation) and the game's own eye is put
   back at the next 8002953c entry (the rcam_game / rcam_ours mechanism), so the game's follow logic never sees it.
   The matrix is built from the exact direction (as RUGRATS_RCAMEXACT). host_pad_buttons() gives the game no buttons
   while the freecam is engaged (gameplay camera seen in the last 0.5 s), so the player stands still; menus, cutscenes
   and the title keep their input. Controls (host_pad_raw, so key / pad bindings apply): Up / Down = fly along the view,
   Left / Right = strafe (left stick analog via host_lstick; motion and turning eased, see fc_update), right stick (J L I K) = look, R1 / L1 = up / down, Cross held = x4, Square held = x1/4.
   No collision: see rt_hook_8002b660 (the game's eye clamp is skipped). Starts at the current camera eye and direction (again after a level change or cutscene: gameplay camera gone > 1 s). Debug: RUGRATS_FREECAM=1 turns it on from the start (tests),
   RUGRATS_FCLOG=1 logs the eye every game frame. */
int hooks_freecam;
static uint32_t fc_seen = 0x80000000u;  /* vblank of the last gameplay camera update */
static double fc_eye[3], fc_yaw, fc_pitch, fc_vel[3], fc_turn[2];   /* vel: units/s, turn: rad/s (eased) */
int hooks_freecam_engaged(void) { return hooks_freecam && fc_on && hooks_frame() - fc_seen < 30u; }
static void fc_matrix(uint32_t m, const double eye[3], const double tgt[3]) {   /* rows as in 800211e8 */
    double f[3] = { tgt[0] - eye[0], tgt[1] - eye[1], tgt[2] - eye[2] };
    double fl = sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    if (fl < 1e-9) return;
    for (int a = 0; a < 3; a++) f[a] /= fl;
    double r0[3] = { f[2], 0, -f[0] }, r1[3] = { -f[0] * f[1], f[0] * f[0] + f[2] * f[2], -f[1] * f[2] };
    double r2[3] = { r0[1] * r1[2] - r0[2] * r1[1], r0[2] * r1[0] - r0[0] * r1[2], r0[0] * r1[1] - r0[1] * r1[0] };
    double q0[3] = { r1[1] * r2[2] - r1[2] * r2[1], r1[2] * r2[0] - r1[0] * r2[2], r1[0] * r2[1] - r1[1] * r2[0] };
    double *rows[3] = { q0, r1, r2 };
    for (int i = 0; i < 3; i++) {
        double l = sqrt(rows[i][0] * rows[i][0] + rows[i][1] * rows[i][1] + rows[i][2] * rows[i][2]);
        if (l < 1e-9) return;
        for (int j = 0; j < 3; j++) mem_w16(m + (uint32_t)(i * 3 + j) * 2, (uint16_t)(int16_t)lround(rows[i][j] / l * 4096.0));
    }
}
/* once per game frame from 8002953c (gameplay camera update): input -> eye / angles */
static void fc_update(uint32_t cam) {
    static int lg = -1;
    if (lg < 0) { const char *e = getenv("RUGRATS_FREECAM"); if (e && atoi(e)) hooks_freecam = 1; lg = getenv("RUGRATS_FCLOG") != NULL; }
    uint32_t ticks = mem_r32(0x800C3E80u + 156);
    if (ticks > 40) ticks = 40;
    if (hooks_frame() - fc_seen > 60u) fc_on = 0;   /* camera gone > 1 s (level change, cutscene): start again from it */
    fc_seen = hooks_frame();
    if (!hooks_freecam) { fc_on = 0; return; }
    if (!fc_on) {   /* start where the camera is: its eye, looking along the matrix's view row (row 2 = forward) */
        for (int a = 0; a < 3; a++) fc_eye[a] = (int32_t)mem_r32(cam + 0x14 + 4u * a);
        double fx = (int16_t)mem_r16(cam + 12), fy = (int16_t)mem_r16(cam + 14), fz = (int16_t)mem_r16(cam + 16);
        fc_yaw = atan2(fz, fx);
        fc_pitch = atan2(-fy, sqrt(fx * fx + fz * fz));   /* y is down: positive pitch = looking up */
        {   /* debug: RUGRATS_FCPOS=x,y,z,yaw,pitch (degrees) = start pose (tests: look at a spot from a set place) */
            const char *e = getenv("RUGRATS_FCPOS");
            double p[5];
            if (e && sscanf(e, "%lf,%lf,%lf,%lf,%lf", &p[0], &p[1], &p[2], &p[3], &p[4]) == 5) {
                for (int a = 0; a < 3; a++) fc_eye[a] = p[a];
                fc_yaw = p[3] / 57.2958; fc_pitch = p[4] / 57.2958;
            }
        }
        fc_vel[0] = fc_vel[1] = fc_vel[2] = fc_turn[0] = fc_turn[1] = 0;
        fc_on = 1;
        rt_logf("freecam: on at %.0f %.0f %.0f yaw %.1f pitch %.1f\n", fc_eye[0], fc_eye[1], fc_eye[2],
                fc_yaw * 57.2958, fc_pitch * 57.2958);
    }
    const double dt = ticks / 300.0;
    /* Smooth control (2026-11-24): stick / button input sets a target velocity (move) and turn rate (look); the
       actual ones ease toward it (time constants FC_MOVE_TAU / FC_TURN_TAU), so starts, stops and direction
       changes glide instead of jumping. The left stick is analog (host_lstick: half-way = half speed); without
       it the d-pad / keys give full speed. Forward + strafe together are limited to full speed (no faster
       diagonals). */
    float sx = 0, sy = 0;
    host_rstick(&sx, &sy);
    if (opt.rcam_invert) sy = -sy;
    const double kt = 1 - exp(-dt / 0.06), km = 1 - exp(-dt / 0.12);   /* FC_TURN_TAU, FC_MOVE_TAU (s) */
    fc_turn[0] += (sx * 2.5 - fc_turn[0]) * kt;
    fc_turn[1] += (sy * 1.8 - fc_turn[1]) * kt;
    fc_yaw = wrap_pi(fc_yaw - fc_turn[0] * dt);         /* stick right = turn right (as the right-stick camera) */
    fc_pitch += fc_turn[1] * dt;
    if (fc_pitch > 1.5) fc_pitch = 1.5;
    if (fc_pitch < -1.5) fc_pitch = -1.5;
    const uint16_t b = (uint16_t)~host_pad_raw(0);      /* active high */
    double speed = 3000;                                 /* world units per second (camera follow distance ~4096) */
    if (b & 0x4000) speed *= 4;                          /* Cross */
    if (b & 0x8000) speed /= 4;                          /* Square */
    const double cp = cos(fc_pitch), f[3] = { cp * cos(fc_yaw), -sin(fc_pitch), cp * sin(fc_yaw) };
    /* screen right = the view matrix's x row (fc_matrix r0 = {f.z, 0, -f.x}). Before 2026-11-24 this was the
       opposite vector, so Right strafed left and Left strafed right. */
    const double r[3] = { sin(fc_yaw), 0, -cos(fc_yaw) };
    float lx = 0, ly = 0;
    host_lstick(&lx, &ly);
    double mv, st;
    if (lx != 0 || ly != 0) { mv = ly; st = lx; }       /* analog left stick */
    else {
        mv = ((b & 0x0010) ? 1 : 0) - ((b & 0x0040) ? 1 : 0);
        st = ((b & 0x0020) ? 1 : 0) - ((b & 0x0080) ? 1 : 0);
    }
    const double ml = sqrt(mv * mv + st * st);
    if (ml > 1) { mv /= ml; st /= ml; }
    double up = ((b & 0x0800) ? 1 : 0) - ((b & 0x0400) ? 1 : 0);
    for (int a = 0; a < 3; a++) {
        const double want = (f[a] * mv + r[a] * st) * speed - (a == 1 ? up * speed : 0);   /* y down */
        fc_vel[a] += (want - fc_vel[a]) * km;
        fc_eye[a] += fc_vel[a] * dt;
    }
    if (lg) rt_logf("freecam f%u eye %.0f %.0f %.0f yaw %.1f pitch %.1f buttons %04x\n", hooks_frame(), fc_eye[0], fc_eye[1],
                    fc_eye[2], fc_yaw * 57.2958, fc_pitch * 57.2958, b);
}
/* the gameplay LookAt while the freecam is on: our eye and direction */
static int fc_lookat(uint32_t cam) {
    const uint32_t pe = cpu.r[4], pt = cpu.r[5], m = cpu.r[6];
    const double cp = cos(fc_pitch);
    double tg[3] = { fc_eye[0] + cp * cos(fc_yaw) * 4096, fc_eye[1] - sin(fc_pitch) * 4096, fc_eye[2] + cp * sin(fc_yaw) * 4096 };
    for (int i = 0; i < 3; i++) {
        const int32_t e = (int32_t)lround(fc_eye[i]);
        rcam_game[i] = (int32_t)mem_r32(cam + 0x14 + i * 4);
        mem_w32(pe + i * 4, (uint32_t)e);
        mem_w32(pt + i * 4, (uint32_t)(int32_t)lround(tg[i]));
        mem_w32(cam + 0x14 + i * 4, (uint32_t)e);
        rcam_ours[i] = e;
    }
    rcam_cam = cam;
    rcam_in_lookat = 1;
    f_800211e8();                /* the original: its side effects (GTE registers, stack) */
    rcam_in_lookat = 0;
    fc_matrix(m, fc_eye, tg);
    return 1;
}

/* No collision for the freecam: after the camera update (80029df0 -> 8002b660 at ra 80029e20) the game asks which
   room holds the eye; -1 (inside a wall, outside the house) makes it CLAMP cam+0x14 (the eye the frame is drawn from)
   into the box of room cam+0x80, which pulled the view back while the direction stayed ours. While the freecam runs,
   -1 from that call is answered with the hint room (a1 = cam+0x80): no clamp, the level keeps drawing from the last
   room the eye was in; a real room is passed through (so cam+0x80 follows the eye into rooms). */
static int fc_in_room;
void f_8002b660(void);
int rt_hook_8002b660(void) {
    if (fc_in_room || !(hooks_freecam && fc_on) || cpu.r[31] != 0x80029e20u) return 0;
    const uint32_t hint = cpu.r[5];
    fc_in_room = 1;
    f_8002b660();
    fc_in_room = 0;
    if ((int32_t)cpu.r[2] == -1 && (int32_t)hint >= 0) cpu.r[2] = hint;
    return 1;
}


/* ---- First Person Camera (opt.first_person, user 2026-12-05) -----------------------------------------------------
   Same mechanism as the Debug Freecam: the gameplay LookAt call (800211e8 from 8001e928) gets our eye and direction,
   the eye is also written to cam+0x14 and the game's own eye is put back at the next 8002953c (rcam_game / rcam_ours),
   so the game's follow camera never sees it. Eye = the head joint of the player's skeleton (world joint records at
   player+0x248, 0x20 bytes each, translation at +0x14: joint 0 root, 1 torso, 2 head) lifted a little; direction =
   fp_yaw / fp_pitch, turned by the right stick (host_rstick, as the other cameras); R1 turns the view to the way the
   player faces. Movement stays camera relative, so forward walks where you look. The model is drawn without its head
   (see "Body in first person" below): torso, arms and legs show when looking down.
   Only while the game's gameplay camera follows the player: not in fixed staged cameras (cam mode 4), streamed
   cutscenes, or when the game's own camera target is far from the player (in-level cutscene shots); then the normal
   camera runs and the view starts again from it. RUGRATS_FIRSTPERSON=0/1, RUGRATS_FPLOG=1 logs the eye. */
static int fp_on;                       /* eye / angles valid */
static double fp_yaw, fp_pitch, fp_eye[3], fp_turn[2];
static uint32_t fp_seen = 0x80000000u;
static double fp_dy = 500;              /* head joint height over the root (scales the eye offset) */
static int fp_headj = -1;               /* joint used as the head (kept while no other joint is clearly higher) */
static int fp_head(double out[3]) {
    /* Joints differ per character (Tommy / Chuckie 15 joints with the head at 2, Angelica 17 with it at 14, Reptar's own
       rig): take the highest joint close to the body's centre line (arms and pigtails hang out to the side), and keep it
       until another is more than 150 units higher. */
    const uint32_t b = RCAM_PLAYER + 0x248;
    double j[24][3];
    int n = 0;
    for (; n < 24; n++) {
        const uint32_t a = b + 0x20u * (uint32_t)n + 0x14u;
        j[n][0] = (int32_t)mem_r32(a); j[n][1] = (int32_t)mem_r32(a + 4); j[n][2] = (int32_t)mem_r32(a + 8);
        if (n > 0 && j[n][0] == 0 && j[n][1] == 0 && j[n][2] == 0) break;
    }
    if (n < 3) return 0;
    const double rad = mem_r16(RCAM_PLAYER + 0x15c) == 9 ? 800 : 300;   /* 9 = Reptar (big, leans) */
    {   /* stale skeleton (user 2026-12-08: after Level Select from the Training Level back to the hub the view stayed
           in another room). The world joints are written when the player is drawn; after a level change they still
           hold the old level's spot, the eye goes there, the player's room is not drawn from there and they never
           update. Root joint far from the player's position (+0x18 / +0x20): -1, fp_update puts the eye over the
           position instead until a draw brings the joints back. */
        const double dx = j[0][0] - (int32_t)mem_r32(RCAM_PLAYER + 0x18), dz = j[0][2] - (int32_t)mem_r32(RCAM_PLAYER + 0x20);
        if (dx * dx + dz * dz > (rad + 700) * (rad + 700)) return -1;
    }
    int best = -1;
    for (int k = 1; k < n; k++) {
        const double dx = j[k][0] - j[0][0], dz = j[k][2] - j[0][2];
        if (dx * dx + dz * dz > rad * rad || j[0][1] - j[k][1] < 100) continue;
        if (best < 0 || j[k][1] < j[best][1]) best = k;
    }
    if (best < 0) return 0;
    if (fp_headj < 0 || fp_headj >= n || j[0][1] - j[fp_headj][1] < 100 || j[best][1] < j[fp_headj][1] - 150) fp_headj = best;
    const double dy = j[0][1] - j[fp_headj][1];
    if (dy > 4000) return 0;
    fp_dy = dy;
    for (int a = 0; a < 3; a++) out[a] = j[fp_headj][a];
    return 1;
}
/* The body follows the view (user 2026-12-08): standing still, the player faces fp_yaw, so the right stick turns the
   character and a throw goes where the camera looks. Facing = int16 player+0x24 (4096 = full turn; yaw = 90 deg - a,
   as R1 reads it; the game copies it to +0x2c and keeps it). Only standing (state player+0x18d == 0, also while
   holding a toy) with no direction held (walking, the game turns the body toward the motion, which is camera
   relative anyway). Checked: Cookie Race block save, view turned to -149 deg, Triangle -> block lands toward -144 deg
   (without: along the old facing, -13 deg). RUGRATS_FPTURN=0 = off (the old view-only turning), RUGRATS_FPTURNLOG=1. */
static void fp_face(void) {
    static int on = -1, lg = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_FPTURN"); on = e ? atoi(e) != 0 : 1; }
    if (lg < 0) lg = getenv("RUGRATS_FPTURNLOG") != NULL;
    if (!on) return;
    float lx = 0, ly = 0;
    host_lstick(&lx, &ly);
    const int dirs = (~host_pad_buttons(0)) & 0xF0;
    const int st = mem_r8(RCAM_PLAYER + 0x18d);
    const int a = (int)lround((1.5707963267948966 - fp_yaw) * (4096.0 / 6.283185307179586)) & 0xFFF;
    if (lg) rt_logf("fpturn f%u st %d dirs %x stick %.2f %.2f face %d -> %d (+2c %d)\n", hooks_frame(), st, dirs, lx, ly,
                    mem_r16(RCAM_PLAYER + 0x24), a, mem_r16(RCAM_PLAYER + 0x2c));
    if (st != 0 || dirs || lx * lx + ly * ly > 0.04f) return;   /* 0 = standing (also holding a toy); not climbing etc. */
    mem_w16(RCAM_PLAYER + 0x24, (uint16_t)a);
}
/* Body in first person: no head, arms and legs shown (user 2026-12-08). The player draw 8003205c draws the skeleton
   part by part; each part's centre depth (8001eb4c, ra 80032284) under the near limit (sp+0x50) or over 65000 makes it
   RETURN (L_80032470), not skip the part. Parts are in slot order (0 hips, 1 torso, 2 head, then arms / legs), so with
   the eye inside the head only hips and torso were ever drawn (and the post-loop hand carry, see fp_carry).
   Now, while the player is drawn with the first-person camera of this frame (fp_body): a part under the near limit
   gets the limit as its depth (the loop goes on) and its mesh is skipped (fp_skip_mesh), and the head part's mesh is
   always skipped (fp_hide_mesh), both in the part loop (rt_hook_80010000, ra 80032348). Skeleton obj+0x154: part =
   skel+0x34+slot*40, mesh at +0x24 (skel+0x14+bone = slot); the world joint records at player+0x248 are in slot
   order, so the head part is slot fp_headj (Tommy: slot 2 = bone 16, mesh 8016d394).
   Option First Person Limbs (opt.fp_limbs, user 2026-12-08, default Hidden): Hidden ends the loop at the head part
   (its depth returned as 0x10000, over the 65000 limit), as the game did with the eye inside the head: hips and
   torso only; Shown = the above. Only while fp_lookat set this frame's view (fp_look_frame): cutscenes, staged cameras
   and every other camera draw the whole player as the game does. RUGRATS_FPLIMBS=0/1 overrides the option;
   RUGRATS_FPHEAD=1 = the game's own cull, RUGRATS_FPHEADLOG=1 logs each part. */
static uint32_t fp_hide_mesh, fp_skip_mesh, fp_look_frame = 0x80000000u, fp_look_vbl;
/* fp_gf counts gameplay camera updates (fp_update), i.e. game frames. fp_look_frame used to hold hooks_frame(), a
   vblank count: the view is set in one vblank and the player drawn in the next, so the test never matched and
   Limbs Shown did nothing (found 2026-12-13). fp_look_vbl: the look must also be recent (no stale match when no
   gameplay camera runs). */
static uint32_t fp_gf;
static int fp_body;
/* Plain hand in first person (user 2026-12-22): in Let There Be Light skeleton slot 5 is a hand + flashlight model; the
   plain hand is still in the level's bank, right after the forearm (slot 4). With Limbs Shown it is used for the
   first-person draw, if all its points are also in the flashlight hand.
   RUGRATS_FPPLAINHAND=0 = off. */
static uint32_t fp_hand_at, fp_hand_old;   /* changed pointer, its value */
static int fp_hand_plain;   /* last drawn with the plain hand */
static int flash_held(void);
static uint32_t fp_hand_find(uint32_t arm, uint32_t hand) {
    const uint32_t tab = mem_r32(0x800C412Cu), base = mem_r32(0x800C4B6Cu);
    if (tab >> 24 != 0x80 || base >> 24 != 0x80 || arm < base || mem_r32(tab) != 0xc0de0001u) return 0;
    const int n = (int16_t)mem_r16(0x800C4130u);
    const uint32_t off = arm - base;
    uint32_t next = 0xffffffffu;
    for (int i = 0; i < n; i++) { const uint32_t o = mem_r32(tab + 8u + 4u * (uint32_t)i) & 0x1fffffu; if (o > off && o < next) next = o; }
    if (next == 0xffffffffu) return 0;
    const uint32_t m = base + next, nv = mem_r32(m + 0x10) & 0xFFFFu, vo = mem_r32(m + 0x14);
    const uint32_t hv = mem_r32(hand + 0x10) & 0xFFFFu, ho = mem_r32(hand + 0x14);
    if (nv < 4 || nv >= hv || hv > 200 || vo >> 24 != 0x80 || ho >> 24 != 0x80) return 0;
    for (uint32_t i = 0; i < nv; i++) {
        uint32_t k = 0;
        while (k < hv && (mem_r32(ho + 8u * k) != mem_r32(vo + 8u * i) || mem_r16(ho + 8u * k + 4u) != mem_r16(vo + 8u * i + 4u))) k++;
        if (k == hv) return 0;
    }
    return m;
}
static void fp_hand_set(void) {   /* after fp_head_hide_set */
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_FPPLAINHAND"); on = e ? atoi(e) != 0 : 1; }
    fp_hand_at = 0; fp_hand_plain = 0;
    if (!on || !fp_body || !opt.fp_limbs || !flash_held()) return;
    const uint32_t skel = mem_r32(RCAM_PLAYER + 0x154);
    if (skel >> 24 != 0x80) return;
    const uint32_t at = skel + 0x34u + 5u * 40u + 0x24u, arm = mem_r32(at - 40u), hand = mem_r32(at);
    if (arm >> 24 != 0x80 || hand >> 24 != 0x80) return;
    const uint32_t m = fp_hand_find(arm, hand);
    if (!m) return;
    fp_hand_at = at; fp_hand_old = hand; fp_hand_plain = 1;
    mem_w32(at, m);
}
static void fp_hand_restore(void) {
    if (fp_hand_at) mem_w32(fp_hand_at, fp_hand_old);
    fp_hand_at = 0;
}
static void fp_head_hide_set(void) {
    static int keep = -1, lg = -1;
    if (keep < 0) { const char *e = getenv("RUGRATS_FPHEAD"); keep = e ? atoi(e) != 0 : 0; lg = getenv("RUGRATS_FPHEADLOG") != NULL; }
    fp_hide_mesh = fp_skip_mesh = 0; fp_body = 0;
    if (keep || !opt.first_person || !fp_on || !fp_run || fp_look_frame != fp_gf || hooks_frame() - fp_look_vbl > 4u || fp_headj < 0) return;
    fp_body = 1;
    const uint32_t skel = mem_r32(RCAM_PLAYER + 0x154);
    if (!skel) return;
    const uint32_t sl = (uint32_t)fp_headj;
    fp_hide_mesh = mem_r32(skel + 0x34 + sl * 40u + 0x24);
    if (lg) rt_logf("fphead f%u slot %u mesh %08x\n", hooks_frame(), sl, fp_hide_mesh);
}
/* Carried toy in first person (user 2026-12-08: holding forward with a toy, Tommy got stuck and jittered in the
   living room). The held object (player+0x1f0) is put in the player's hand once per frame by 8005ff88(player, 1)
   (hand joint 15 + the offset at player+0x1f8 turned by the facing), and the game calls that only from the player's
   draw 8003205c (ra 800323b0), after the draw's visibility test 8004a5dc. With the eye inside the head that test
   fails, so the toy stayed where first person began; the carry collision then held Tommy against it.
   Here it is called each first-person frame while something is held (calling it again after the draw writes the
   same spot). RUGRATS_FPCARRY=0 = off. */
void f_8005ff88(void);
static void fp_carry(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_FPCARRY"); on = e ? atoi(e) != 0 : 1; }
    if (!on || !mem_r32(RCAM_PLAYER + 0x1f0)) return;
    uint32_t save[32], hi = cpu.hi, lo = cpu.lo;
    memcpy(save, cpu.r, sizeof save);
    cpu.r[29] = (save[29] - 0x100u) & ~7u;
    cpu.r[4] = RCAM_PLAYER; cpu.r[5] = 1;
    cpu.r[31] = 0x800323b0u;
    f_8005ff88();
    memcpy(cpu.r, save, sizeof save);
    cpu.hi = hi; cpu.lo = lo;
}
/* Held toy in the view's corner (user 2026-12-08). In first person the toy in the hand is not drawn (the game draws
   it from the player's draw 8003205c, culled with the eye inside the head) and would sit below the view anyway.
   - Corner: right after the player's draw (rt_hook_8003205c, same camera / clip rect a1 / a2) the toy is drawn once
     more by its own draw (obj+0x40: 80031b84 or 8003205c) with its position and rotation swapped for a pose fixed to
     the camera: centre at screen (VM_SX, VM_SY) of the 160 x 120 half view (GTE units; the 16:9 squeeze is divided out), depth z = H * radius / VM_PIX (model
     radius = model+8, so every toy shows about as big), turned VM_SPIN about the view's up axis and VM_TILT toward
     the eye; then put back (gameplay keeps the hand position, fp_carry). Drawn with no
     hi-res depth and after everything else (vm_top_draw), so walls and Tommy's body never cut it, and z >= H keeps
     it out of the near cull. The game's own draws of the held toy are skipped while it is shown (fp_vm_hidden).
   - Throw: Triangle while standing with a toy (walking, the game ignores it) turns the body to the view (player+0x24 / +0x2c) every frame until the toy
     leaves the hand, so the game's throw goes straight along the camera's heading; meanwhile the corner pose
     lifts toward the middle (wind-up, VM_WIND s).
   - Flight: when the toy leaves the hand its draws are moved from where the corner pose last showed it onto its
     real path over VM_FLY s (offset eased out, rotation slerped), so it leaves the view and lands on the floor
     where the game puts it. RUGRATS_FPHELD=0 = off (the old hidden toy), RUGRATS_FPHELDLOG=1 logs.
   - Flashlight (Let There Be Light, user 2026-12-13: Tommy starts the level holding it, nothing showed in first
     person): the game draws it as part of Tommy's hand (skeleton slot 5 mesh, hidden with the limbs); the held object
     player+0x1f0 has no draw routine (obj+0x40 = 0) but a flashlight model at +0x88, so the corner draws that
     model with 80031b84, lens forward. Triangle there turns the light on, so no throw window for it. With First
     Person Limbs Shown the drawn hand is the plain one (fp_hand_set), so there is only this flashlight. */
void f_80031b84(void);
void f_8003205c(void);
#define VM_SX    125.0
#define VM_SY     85.0
#define VM_PIX    80.0   /* was 62 (user 2026-12-08: the train looked small) */
#define VM_FRONT   5.0   /* a toy's front points this many degrees right of straight ahead (offsets the corner's perspective) */
#define VM_FSX   100.0   /* long toys (with a front) sit a little further in: the near end would leave the screen */
#define VM_FSY    68.0
#define VM_PICK   0.35   /* pickup ease into the corner, s */
#define VM_SPIN  -35.0
#define VM_TILT   18.0
#define VM_WIND   0.42   /* the game lets go about 0.45 s after Triangle */
#define VM_FLY    0.35
static int vm_on = -1, vm_lg;
static int vm_draw;                        /* 1 = our corner draw is running, 2 = a moved flight draw */
static uint32_t vm_obj;                    /* toy shown in the corner (0 = none) */
static uint32_t vm_seen;                   /* hooks_frame of its last corner draw */
static double vm_pos[3], vm_rot[9];        /* pose it was last drawn at */
static int vm_throw; static double vm_throw_t, vm_wind;
static double vm_pick_t = 99;              /* seconds since the toy was picked up (corner ease-in) */
static uint32_t vm_land; static double vm_land_t;   /* toy let go in first person, kept on the floor */
static int model_ymax(uint32_t model) {    /* lowest point of a model below its origin (vertex y max, y down) */
    static uint32_t cm; static int cy;
    if (model == cm) return cy;
    cm = model; cy = 0;
    const uint32_t nv = mem_r32(model + 0x10) & 0xFFFFu, vo = mem_r32(model + 0x14);
    if (nv < 1 || nv >= 2000 || (vo >> 24) != 0x80) return cy;
    for (uint32_t i = 0; i < nv; i++) { const int v = (int16_t)mem_r16(vo + 8u * i + 2u); if (v > cy) cy = v; }
    return cy;
}
static uint32_t vm_fly; static double vm_fly_t, vm_fly_off[3], vm_fly_rot[9]; static int vm_fly_new;
static int32_t vm_save_pos[3]; static int16_t vm_save_rot[9]; static uint32_t vm_save_flags;
static void cam_rows(const double eye[3], const double tgt[3], double R[9]) {   /* fc_matrix's rows (right, down, forward) */
    double f[3] = { tgt[0] - eye[0], tgt[1] - eye[1], tgt[2] - eye[2] };
    const double fl = sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    for (int a = 0; a < 3; a++) f[a] /= fl;
    double r0[3] = { f[2], 0, -f[0] }, r1[3] = { -f[0] * f[1], f[0] * f[0] + f[2] * f[2], -f[1] * f[2] };
    double r2[3] = { r0[1] * r1[2] - r0[2] * r1[1], r0[2] * r1[0] - r0[0] * r1[2], r0[0] * r1[1] - r0[1] * r1[0] };
    double q0[3] = { r1[1] * r2[2] - r1[2] * r2[1], r1[2] * r2[0] - r1[0] * r2[2], r1[0] * r2[1] - r1[1] * r2[0] };
    double *rows[3] = { q0, r1, r2 };
    for (int i = 0; i < 3; i++) {
        const double l = sqrt(rows[i][0] * rows[i][0] + rows[i][1] * rows[i][1] + rows[i][2] * rows[i][2]);
        for (int j = 0; j < 3; j++) R[i * 3 + j] = rows[i][j] / l;
    }
}
static void m_quat(const double m[9], double q[4]) {   /* rotation matrix -> quaternion (w, x, y, z) */
    const double t = m[0] + m[4] + m[8];
    if (t > 0) { double s = sqrt(t + 1) * 2; q[0] = s / 4; q[1] = (m[7] - m[5]) / s; q[2] = (m[2] - m[6]) / s; q[3] = (m[3] - m[1]) / s; }
    else if (m[0] > m[4] && m[0] > m[8]) { double s = sqrt(1 + m[0] - m[4] - m[8]) * 2; q[0] = (m[7] - m[5]) / s; q[1] = s / 4; q[2] = (m[1] + m[3]) / s; q[3] = (m[2] + m[6]) / s; }
    else if (m[4] > m[8]) { double s = sqrt(1 + m[4] - m[0] - m[8]) * 2; q[0] = (m[2] - m[6]) / s; q[1] = (m[1] + m[3]) / s; q[2] = s / 4; q[3] = (m[5] + m[7]) / s; }
    else { double s = sqrt(1 + m[8] - m[0] - m[4]) * 2; q[0] = (m[3] - m[1]) / s; q[1] = (m[2] + m[6]) / s; q[2] = (m[5] + m[7]) / s; q[3] = s / 4; }
}
static void quat_m(const double q[4], double m[9]) {
    const double w = q[0], x = q[1], y = q[2], z = q[3];
    m[0] = 1 - 2 * (y * y + z * z); m[1] = 2 * (x * y - z * w);     m[2] = 2 * (x * z + y * w);
    m[3] = 2 * (x * y + z * w);     m[4] = 1 - 2 * (x * x + z * z); m[5] = 2 * (y * z - x * w);
    m[6] = 2 * (x * z - y * w);     m[7] = 2 * (y * z + x * w);     m[8] = 1 - 2 * (x * x + y * y);
}
static void vm_put(uint32_t o, const double p[3], const double r[9]) {   /* save the toy's pose, write ours */
    vm_save_flags = mem_r32(o);
    for (int a = 0; a < 3; a++) vm_save_pos[a] = (int32_t)mem_r32(o + 0x18 + 4u * a);
    for (int k = 0; k < 9; k++) vm_save_rot[k] = (int16_t)mem_r16(o + 4 + 2u * k);
    mem_w32(o, vm_save_flags & ~0x20u);   /* 0x20 = draw from the angles at +0x24: use our matrix */
    for (int a = 0; a < 3; a++) mem_w32(o + 0x18 + 4u * a, (uint32_t)(int32_t)lround(p[a]));
    for (int k = 0; k < 9; k++) { double v = r[k] * 4096.0; if (v > 32767) v = 32767; if (v < -32768) v = -32768; mem_w16(o + 4 + 2u * k, (uint16_t)(int16_t)lround(v)); }
}
static void vm_restore(uint32_t o) {
    mem_w32(o, (mem_r32(o) & ~0x20u) | (vm_save_flags & 0x20u));
    for (int a = 0; a < 3; a++) mem_w32(o + 0x18 + 4u * a, (uint32_t)vm_save_pos[a]);
    for (int k = 0; k < 9; k++) mem_w16(o + 4 + 2u * k, (uint16_t)vm_save_rot[k]);
}
/* keep a toy let go in first person on the floor (fp_vm_tick, and right before each of its draws: the game's bounce
   keeps its own height and writes it again every frame) */
static void vm_land_fix(uint32_t o) {
    const uint32_t model = mem_r32(o + 0x88);
    const int ymax = model ? model_ymax(model) : 0;
    const int32_t y = (int32_t)mem_r32(o + 0x1c);
    const double p[3] = { (int32_t)mem_r32(o + 0x18), y - ymax - 64.0, (int32_t)mem_r32(o + 0x20) };
    if (ymax > 0 && rcam_grid(p) == 0 && y + ymax > rcam_grid_floor && y + ymax - rcam_grid_floor < 400) {
        if (vm_lg) rt_logf("fpheld f%u land %08x y %d -> %d (floor %d, bottom +%d)\n", hooks_frame(), o, y,
                           rcam_grid_floor - ymax, rcam_grid_floor, ymax);
        mem_w32(o + 0x1c, (uint32_t)(rcam_grid_floor - ymax));
    }
}
/* Toy Landing (part of Minor Fixes, opt.toy_land; user 2026-12-08: a thrown toy's bottom sat in the floor, first
   for first person, then for every camera). The game's bounce (8008821c from 80087fa8 writes obj+0x1c every frame
   from its own state) stops wherever the last bounce ends, often in the floor: the Cookie Race block (lowest vertex
   +256) thrown across open carpet, grid floor (8002b240) 1024, should rest at 768 but stops at 802 in PCSX-Redux
   (the original game, ~20 fps), 835 in the port at 30 fps, 852 at 60 (third person alike; against the wall it
   happens to stop at 771); the train set down with Circle 96 units in. A toy that leaves Tommy's hands (player+0x1f0
   goes from it to something else) is kept with its lowest vertex on the floor under it while it flies (flag
   0x10000000) and for 1 s after it stops - here once per game frame and right before each of its draws
   (fp_vm_fly). Only when it is below that floor by less than 400 (a toy on furniture, or a different floor level,
   is left alone). Runs from fp_update for every camera. RUGRATS_TOYLAND=0/1 = this part alone. */
static void land_tick(double dt) {
    static uint32_t prev;
    const uint32_t held = mem_r32(RCAM_PLAYER + 0x1f0);
    if (prev && held != prev && opt.toy_land) { vm_land = prev; vm_land_t = 0; }
    prev = held;
    if (!vm_land) return;
    const uint32_t o = vm_land;
    const int flying = (mem_r32(o) & 0x10000000u) != 0;
    if (flying) vm_land_t = 0; else vm_land_t += dt;
    if (!opt.toy_land || held == o || vm_land_t > 1.0 || !mem_r32(o + 0x88)) vm_land = 0;
    else vm_land_fix(o);
}
/* once per game frame (fp_update): throw facing, wind-up, start of the flight */
static void fp_vm_tick(double dt) {
    if (vm_on < 0) { const char *e = getenv("RUGRATS_FPHELD"); vm_on = e ? atoi(e) != 0 : 1; vm_lg = getenv("RUGRATS_FPHELDLOG") != NULL; }
    const uint32_t held = mem_r32(RCAM_PLAYER + 0x1f0);
    static int tri_prev = 1;
    const int tri = !(host_pad_buttons(0) & 0x1000);
    const int st = mem_r8(RCAM_PLAYER + 0x18d);   /* Triangle throws only standing (walking: the game ignores it) */
    if (vm_on && held && mem_r32(held + 0x40) && tri && !tri_prev && !vm_throw && st == 0) { vm_throw = 1; vm_throw_t = 0; if (vm_lg) rt_logf("fpheld f%u throw starts, obj %08x\n", hooks_frame(), held); }
    tri_prev = tri;
    if (vm_throw) {
        vm_throw_t += dt;
        if (!held || vm_throw_t > 0.8 || st != 0) vm_throw = 0;
        else {   /* straight along the view */
            const uint16_t a = (uint16_t)((int)lround((1.5707963267948966 - fp_yaw) * (4096.0 / 6.283185307179586)) & 0xFFF);
            mem_w16(RCAM_PLAYER + 0x24, a); mem_w16(RCAM_PLAYER + 0x2c, a);
        }
    }
    vm_wind = vm_throw ? (vm_throw_t >= VM_WIND ? 1 : vm_throw_t / VM_WIND) : 0;
    vm_wind = vm_wind * vm_wind * (3 - 2 * vm_wind);
    if (vm_obj && held != vm_obj && hooks_frame() - vm_seen <= 4u && !held) {   /* left the hand: fly from the corner */
        vm_fly = vm_obj; vm_fly_t = 0; vm_fly_new = 1;
        memcpy(vm_fly_rot, vm_rot, sizeof vm_fly_rot);
        if (vm_lg) rt_logf("fpheld f%u released %08x at %d %d %d, corner pose %.0f %.0f %.0f\n", hooks_frame(), vm_obj,
                           (int32_t)mem_r32(vm_obj + 0x18), (int32_t)mem_r32(vm_obj + 0x1c), (int32_t)mem_r32(vm_obj + 0x20), vm_pos[0], vm_pos[1], vm_pos[2]);
    } else if (vm_fly) {
        vm_fly_t += dt;
        if (vm_fly_t >= VM_FLY || mem_r32(RCAM_PLAYER + 0x1f0) == vm_fly) vm_fly = 0;
    }
    const uint32_t nobj = vm_on && fp_on ? held : 0;
    if (nobj && nobj != vm_obj) vm_pick_t = 0;   /* picked up: ease into the corner */
    else vm_pick_t += dt;
    vm_obj = nobj;
}
/* the game's own draw of the toy shown in the corner: skipped */
static int fp_vm_hidden(uint32_t o) {
    return !vm_draw && vm_obj && o == vm_obj && fp_run && mem_r32(RCAM_PLAYER + 0x1f0) == o;
}
/* after the player's draw: the corner pose */
/* Flashlight beam from the corner flashlight (Let There Be Light, user 2026-12-18: in first person the light should
   come from the end of the flashlight you hold). The beam is the game's light effect, entry type 1 (byte +0x30) of
   the effect list at 0x800E6EF0 (8 x 0x5c bytes, drawn by 80091590): 80090e70(a0, entry) draws a cone model (12 verts,
   13 additive gouraud triangles, tables at 0x800BB17C..) between entry+0x14/18/1c (int32 x,y,z: Tommy's hand, the
   bright end) and entry+4/8/0xc (the far end, ahead of him). In first person the hand is under the eye, so the light
   came from below the view (its projected centre off the bottom right of the screen). Here, while the corner
   flashlight is shown, the hand end is put at its lens for the draw (then put back): fp_vm_draw keeps the lens centre
   (the model's +z end: vertices within 24 of the largest z, averaged) in camera space (fp_beam_cam), slid along its
   line of sight to fp_beam_z() (300) in front of the eye, because the corner model is drawn big and far away; the
   hook rebuilds it in the world from this frame's eye and view, so the order of the two draws doesn't matter. Closer
   than ~150 the cone is near-clipped. The far end stays where the game aims it. Third person
   and other levels are untouched. RUGRATS_FPBEAM=0 = off, RUGRATS_FPBEAMZ=<z> (debug),
   RUGRATS_FPHELDLOG=1 logs. */
static double fp_beam_cam[3];
static double fp_beam_far[3];   /* the beam's far end (world), from its last draw */
static uint32_t fp_beam_far_seen;
static int fp_beam_fwd(void) {   /* RUGRATS_FPBEAMFWD=0: the far end stays where the game aims it (ahead of the body) */
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_FPBEAMFWD"); on = !e || atoi(e); }
    return on;
}
static double fp_beam_dc(void) {   /* where the beam and the flashlight point: this far straight ahead (RUGRATS_FPBEAMDC) */
    static double d = -1;
    if (d < 0) { const char *e = getenv("RUGRATS_FPBEAMDC"); d = e ? atof(e) : 1500; }
    return d;
}
static int fp_beam_aim(void) {   /* RUGRATS_FPBEAMAIM=0: the corner flashlight keeps the toys' fixed pose */
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_FPBEAMAIM"); on = !e || atoi(e); }
    return on;
}
static double fp_beam_z(void) {   /* start depth in front of the eye (RUGRATS_FPBEAMZ, debug) */
    static double z = -1;
    if (z < 0) { const char *e = getenv("RUGRATS_FPBEAMZ"); z = e ? atof(e) : 300; }
    return z;
}
static uint32_t fp_beam_seen;   /* hooks_frame of the last corner flashlight draw */
static void fp_beam_lens(uint32_t model, const double C[9], const double M[9]) {
    static uint32_t lm; static double lens[3];
    if (model != lm) {
        lm = model; lens[0] = lens[1] = lens[2] = 0;
        const uint32_t nv = mem_r32(model + 0x10) & 0xFFFFu, vo = mem_r32(model + 0x14);
        if (nv < 1 || nv > 2000 || (vo >> 24) != 0x80) return;
        int zmax = -32768, n = 0;   /* the lens is the +z end */
        for (uint32_t i = 0; i < nv; i++) { const int z = (int16_t)mem_r16(vo + 8u * i + 4u); if (z > zmax) zmax = z; }
        for (uint32_t i = 0; i < nv; i++) {
            if ((int16_t)mem_r16(vo + 8u * i + 4u) < zmax - 24) continue;
            for (int a = 0; a < 3; a++) lens[a] += (int16_t)mem_r16(vo + 8u * i + 2u * (uint32_t)a);
            n++;
        }
        for (int a = 0; a < 3; a++) lens[a] /= n;
    }
    double w[3];   /* world offset from the model's origin: (C^T L) v, and +4 holds its transpose M */
    for (int a = 0; a < 3; a++) w[a] = M[a] * lens[0] + M[3 + a] * lens[1] + M[6 + a] * lens[2];
    for (int a = 0; a < 3; a++) w[a] += vm_pos[a] - fp_eye[a];
    for (int k = 0; k < 3; k++) fp_beam_cam[k] = C[3 * k] * w[0] + C[3 * k + 1] * w[1] + C[3 * k + 2] * w[2];
    /* the corner model is drawn big and far (z = H * radius / 80), so its lens is nearly at the beam's far end: slide
       it along its own line of sight to fp_beam_z() in front of the eye, where it shows at the same screen spot */
    if (fp_beam_cam[2] > 1) { const double k = fp_beam_z() / fp_beam_cam[2]; for (int a = 0; a < 3; a++) fp_beam_cam[a] *= k; }
    fp_beam_seen = hooks_frame();
}
void f_80090e70(void);
int rt_hook_80090e70(void) {
    static int on = -1, in;
    if (on < 0) { const char *e = getenv("RUGRATS_FPBEAM"); on = !e || atoi(e); }
    if (!on || in || !fp_run || !vm_obj || hooks_frame() - fp_beam_seen > 4u || mem_r32(0x800C5678u) != 12) return 0;
    const uint32_t e = cpu.r[5];
    const double cp = cos(fp_pitch);
    const double tg[3] = { fp_eye[0] + cp * cos(fp_yaw) * 4096, fp_eye[1] - sin(fp_pitch) * 4096, fp_eye[2] + cp * sin(fp_yaw) * 4096 };
    double C[9];
    cam_rows(fp_eye, tg, C);
    uint32_t old[3], oldf[3];
    double len = 0, lens[3];
    for (int a = 0; a < 3; a++) {
        old[a] = mem_r32(e + 0x14 + 4u * a); oldf[a] = mem_r32(e + 4 + 4u * a);
        const double d = (double)(int32_t)oldf[a] - (int32_t)old[a];
        len += d * d;
        lens[a] = fp_eye[a] + fp_beam_cam[0] * C[a] + fp_beam_cam[1] * C[3 + a] + fp_beam_cam[2] * C[6 + a];
        mem_w32(e + 0x14 + 4u * a, (uint32_t)(int32_t)lround(lens[a]));
    }
    len = sqrt(len);
    /* the far end: as far from the lens as the game puts it, toward the point fp_beam_dc() straight ahead of the eye
       (the middle of the view, pitch too) */
    double dir[3] = { -fp_beam_cam[0], -fp_beam_cam[1], fp_beam_dc() - fp_beam_cam[2] }, n = 0;
    for (int k = 0; k < 3; k++) n += dir[k] * dir[k];
    n = sqrt(n);
    for (int a = 0; a < 3; a++) {
        fp_beam_far[a] = fp_beam_fwd() ? lens[a] + (dir[0] * C[a] + dir[1] * C[3 + a] + dir[2] * C[6 + a]) / n * len : (int32_t)oldf[a];
        mem_w32(e + 4 + 4u * a, (uint32_t)(int32_t)lround(fp_beam_far[a]));
    }
    fp_beam_far_seen = hooks_frame();
    static int lg = -1;
    if (lg < 0) lg = getenv("RUGRATS_FPHELDLOG") != NULL;
    double ox, oy, H, ww; gte_proj_params(&ox, &oy, &H, &ww);
    if (lg) rt_logf("fpbeam f%u screen %.0f,%.0f hand %d %d %d -> %d %d %d far %d %d %d\n", hooks_frame(),
                    H * ww * fp_beam_cam[0] / fp_beam_cam[2], H * fp_beam_cam[1] / fp_beam_cam[2], (int32_t)old[0], (int32_t)old[1], (int32_t)old[2],
                    (int32_t)mem_r32(e + 0x14), (int32_t)mem_r32(e + 0x18), (int32_t)mem_r32(e + 0x1c),
                    (int32_t)mem_r32(e + 4), (int32_t)mem_r32(e + 8), (int32_t)mem_r32(e + 12));
    in = 1; f_80090e70(); in = 0;
    for (int a = 0; a < 3; a++) { mem_w32(e + 0x14 + 4u * a, old[a]); mem_w32(e + 4 + 4u * a, oldf[a]); }
    return 1;
}
static void fp_vm_draw(uint32_t a1, uint32_t a2) {
    const uint32_t o = vm_obj;
    if (!o || !fp_run || mem_r32(RCAM_PLAYER + 0x1f0) != o || vm_draw) return;
    const uint32_t fn = mem_r32(o + 0x40), model = mem_r32(o + 0x88);
    if ((fn != 0x80031b84u && fn != 0x8003205cu && fn != 0) || !model) return;   /* 0 = the flashlight (below) */
    if (fn == 0 && opt.fp_limbs && !fp_hand_plain) return;   /* it is in the drawn hand */
    double ox, oy, H, ww;
    gte_proj_params(&ox, &oy, &H, &ww);
    static double vsx = VM_SX, vsy = VM_SY, vpix = VM_PIX, vspin = VM_SPIN, vtilt = VM_TILT, vfront = VM_FRONT; static int vinit;
    if (!vinit) { vinit = 1; const char *e = getenv("RUGRATS_FPHELDPOS"); if (e) sscanf(e, "%lf,%lf,%lf,%lf,%lf,%lf", &vsx, &vsy, &vpix, &vspin, &vtilt, &vfront); }   /* debug: sx,sy,pix,spin,tilt,front */
    double rad = mem_r16(model + 8);
    if (rad < 60) rad = 60;
    if (rad > 4000) rad = 4000;
    /* front (user 2026-12-08, the train): a toy clearly longer one way (x or z extent of its vertices, model+0x10
       low half = count, +0x14 = int16 x,y,z per 8 bytes) points the farther end of that axis (the train's cowcatcher,
       x -637 vs 549) forward (VM_FRONT), placed at VM_FSX / VM_FSY; squarish toys (blocks) keep VM_SPIN */
    static uint32_t fr_model; static int fr_has; static double fr_phi;
    if (model != fr_model) {
        fr_model = model; fr_has = 0;
        const uint32_t nv = mem_r32(model + 0x10) & 0xFFFFu, vo = mem_r32(model + 0x14);
        if (nv >= 4 && nv < 2000 && (vo >> 24) == 0x80) {
            int lo[3] = { 32767, 32767, 32767 }, hi[3] = { -32768, -32768, -32768 };
            for (uint32_t i = 0; i < nv; i++) for (int a = 0; a < 3; a++) {
                const int v = (int16_t)mem_r16(vo + 8u * i + 2u * (uint32_t)a);
                if (v < lo[a]) lo[a] = v;
                if (v > hi[a]) hi[a] = v;
            }
            const int lx = hi[0] - lo[0], lz = hi[2] - lo[2];
            if (lx > lz * 13 / 10) { fr_has = 1; fr_phi = -lo[0] > hi[0] ? -90 : 90; }        /* front -x / +x */
            else if (lz > lx * 13 / 10) { fr_has = 1; fr_phi = -lo[2] > hi[2] ? 180 : 0; }   /* front -z / +z */
            if (fn == 0 && fr_has) fr_phi += 180;   /* the flashlight: its lens end (+z) is the shorter one */
            if (vm_lg) rt_logf("fpheld model %08x x %d..%d z %d..%d front %s %.0f\n", model, lo[0], hi[0], lo[2], hi[2], fr_has ? "yes" : "no", fr_phi);
        }
    }
    const double spin0 = fr_has ? vfront - fr_phi : vspin;   /* Ry turns the model's angle phi (from +z toward +x) by spin */
    const double cp = cos(fp_pitch);
    const double tg[3] = { fp_eye[0] + cp * cos(fp_yaw) * 4096, fp_eye[1] - sin(fp_pitch) * 4096, fp_eye[2] + cp * sin(fp_yaw) * 4096 };
    double C[9];
    cam_rows(fp_eye, tg, C);
    const double w = vm_wind;
    const double z = H * rad / vpix * (1 + 0.15 * w);
    const double bsx = fr_has && !getenv("RUGRATS_FPHELDPOS") ? VM_FSX : vsx, bsy = fr_has && !getenv("RUGRATS_FPHELDPOS") ? VM_FSY : vsy;
    const double sx = bsx + (110 - bsx) * w, sy = bsy + (10 - bsy) * w;
    const double cx = sx * z / (H * ww), cy = sy * z / H;   /* camera space */
    for (int a = 0; a < 3; a++) vm_pos[a] = fp_eye[a] + cx * C[a] + cy * C[3 + a] + z * C[6 + a];
    /* camera-space orientation L = tilt about the view's x axis * spin about its y axis; world M = C^T L */
    double sp = (spin0 - 20 * w) * (3.141592653589793 / 180), tl = (vtilt + 25 * w) * (3.141592653589793 / 180);
    if (fn == 0 && fp_beam_aim() && hooks_frame() - fp_beam_far_seen <= 4u) {
        /* the flashlight (user 2026-12-18: the light came out at an angle): point its lens (+z, sp / tl turn it to
           (sin sp, -sin tl cos sp, cos tl cos sp) in camera space) along the beam. The beam starts on the lens's line
           of sight at fp_beam_z(); scaled about the eye by z / fp_beam_z() it starts at this corner model's lens, so
           aiming at its far end scaled the same way lines the two up on screen. */
        double f[3], d[3];
        for (int a = 0; a < 3; a++) d[a] = fp_beam_far[a] - fp_eye[a];
        for (int k = 0; k < 3; k++) f[k] = (C[3 * k] * d[0] + C[3 * k + 1] * d[1] + C[3 * k + 2] * d[2]) * (z / fp_beam_z());
        d[0] = f[0] - cx; d[1] = f[1] - cy; d[2] = f[2] - z;
        if (d[2] > 0) { sp = atan2(d[0], sqrt(d[1] * d[1] + d[2] * d[2])); tl = atan2(-d[1], d[2]); }
    }
    const double Ry[9] = { cos(sp), 0, sin(sp), 0, 1, 0, -sin(sp), 0, cos(sp) };
    const double Rx[9] = { 1, 0, 0, 0, cos(tl), -sin(tl), 0, sin(tl), cos(tl) };
    double L[9], M[9];
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) { double s = 0; for (int k = 0; k < 3; k++) s += Rx[i * 3 + k] * Ry[k * 3 + j]; L[i * 3 + j] = s; }
    /* stored transposed: the object matrix at +4 is kept column-major relative to C's rows (C^T L written as-is
       turned the toy with the view, user 2026-12-08), so +4 = (C^T L)^T = L^T C */
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) { double s = 0; for (int k = 0; k < 3; k++) s += C[k * 3 + j] * L[k * 3 + i]; M[i * 3 + j] = s; }
    if (vm_pick_t < VM_PICK) {   /* just picked up: from where the hand holds it into the corner */
        double t = vm_pick_t / VM_PICK; t = t * t * (3 - 2 * t);
        double R[9], qa[4], qb[4], q[4], n = 0;
        for (int k = 0; k < 9; k++) R[k] = (int16_t)mem_r16(o + 4 + 2u * k) / 4096.0;
        for (int a = 0; a < 3; a++) vm_pos[a] = (int32_t)mem_r32(o + 0x18 + 4u * a) + (vm_pos[a] - (int32_t)mem_r32(o + 0x18 + 4u * a)) * t;
        m_quat(R, qa); m_quat(M, qb);
        if (qa[0] * qb[0] + qa[1] * qb[1] + qa[2] * qb[2] + qa[3] * qb[3] < 0) for (int k = 0; k < 4; k++) qb[k] = -qb[k];
        for (int k = 0; k < 4; k++) { q[k] = qa[k] * (1 - t) + qb[k] * t; n += q[k] * q[k]; }
        n = sqrt(n); for (int k = 0; k < 4; k++) q[k] /= n;
        quat_m(q, M);
    }
    memcpy(vm_rot, M, sizeof vm_rot);
    if (fn == 0) fp_beam_lens(model, C, M);   /* the flashlight: where its lens is, for the light beam */
    vm_put(o, vm_pos, M);
    mem_w32(o + 0x60, mem_r32(0x800C3F24u) - 1u);   /* not drawn yet this frame */
    uint32_t save[32], hi = cpu.hi, lo = cpu.lo;
    memcpy(save, cpu.r, sizeof save);
    cpu.r[4] = o; cpu.r[5] = a1; cpu.r[6] = a2; cpu.r[31] = 0x800323ecu;
    vm_draw = 1;
    if (fn == 0x8003205cu) f_8003205c(); else f_80031b84();
    vm_draw = 0;
    memcpy(cpu.r, save, sizeof save);
    cpu.hi = hi; cpu.lo = lo;
    vm_restore(o);
    vm_seen = hooks_frame();
    if (vm_lg) rt_logf("fpheld f%u corner %08x r %.0f z %.0f pos %.0f %.0f %.0f wind %.2f (H %.0f ww %.2f ofs %.0f %.0f)\n", hooks_frame(), o, rad, z,
                       vm_pos[0], vm_pos[1], vm_pos[2], w, H, ww, ox, oy);
}
/* a draw of the toy in flight: moved from the corner pose onto its path (1 = moved, call vm_restore after) */
static int fp_vm_fly(uint32_t o) {
    if (vm_land && o == vm_land && !vm_draw) vm_land_fix(o);   /* on the floor in this draw too */
    if (!vm_fly || o != vm_fly || vm_draw) return 0;
    double cur[3], R[9];
    for (int a = 0; a < 3; a++) cur[a] = (int32_t)mem_r32(o + 0x18 + 4u * a);
    for (int k = 0; k < 9; k++) R[k] = (int16_t)mem_r16(o + 4 + 2u * k) / 4096.0;
    if (vm_fly_new) { for (int a = 0; a < 3; a++) vm_fly_off[a] = vm_pos[a] - cur[a]; vm_fly_new = 0; }
    double t = vm_fly_t / VM_FLY; if (t > 1) t = 1;
    const double e = 1 - t * t * (3 - 2 * t);
    double p[3], qa[4], qb[4], q[4], M[9];
    for (int a = 0; a < 3; a++) p[a] = cur[a] + vm_fly_off[a] * e;
    m_quat(vm_fly_rot, qa); m_quat(R, qb);
    double d = qa[0] * qb[0] + qa[1] * qb[1] + qa[2] * qb[2] + qa[3] * qb[3];
    if (d < 0) { for (int k = 0; k < 4; k++) qb[k] = -qb[k]; d = -d; }
    const double u = 1 - e;   /* nlerp: close enough for a 0.35 s blend */
    double n = 0;
    for (int k = 0; k < 4; k++) { q[k] = qa[k] * (1 - u) + qb[k] * u; n += q[k] * q[k]; }
    n = sqrt(n); for (int k = 0; k < 4; k++) q[k] /= n;
    quat_m(q, M);
    vm_put(o, p, M);
    return 1;
}
static void fp_update(uint32_t cam) {
    static int lg = -1;
    if (lg < 0) lg = getenv("RUGRATS_FPLOG") != NULL;
    fp_run = 0;
    fp_gf++;   /* game frame (fp_head_hide_set) */
    uint32_t ticks = mem_r32(0x800C3E80u + 156);
    if (ticks > 40) ticks = 40;
    if (hooks_frame() - fp_seen > 60u) fp_on = 0;   /* gameplay camera gone > 1 s: start again from the game's view */
    fp_seen = hooks_frame();
    land_tick(ticks / 300.0);   /* Minor Fixes: Toy Landing (every camera) */
    if (!opt.first_person) { fp_on = 0; return; }
    /* cutscene / staged camera tests */
    if (rcam_fixed(cam) || hooks_cutscene_running() || mem_r32(RCAM_PLAYER + 0x224) != cam) {
        if (lg) rt_logf("fp f%u off: fixed %d cut %d camptr %08x cam %08x\n", hooks_frame(), rcam_fixed(cam), hooks_cutscene_running(), mem_r32(RCAM_PLAYER + 0x224), cam);
        fp_on = 0; return;
    }
    {   /* the game's camera target (cam+0x4c pivot, pos at +0x14 / +0x1c) must be near the player: else an in-level cutscene shot */
        const uint32_t t = mem_r32(cam + 0x4c);
        if (t) {
            double dx = (int32_t)mem_r32(t + 0x14) - (int32_t)mem_r32(RCAM_PLAYER + 0x18);   /* pivot: x +0x14, z +0x1c */
            double dz = (int32_t)mem_r32(t + 0x1c) - (int32_t)mem_r32(RCAM_PLAYER + 0x20);
            if (dx * dx + dz * dz > 2500.0 * 2500.0) { if (lg) rt_logf("fp f%u off: target far %.0f\n", hooks_frame(), sqrt(dx * dx + dz * dz)); fp_on = 0; return; }
        }
    }
    {   /* golf: lining up (14), swinging (15) and following the rolling ball use the game's own view */
        const int db = (int32_t)mem_r32(0x800C5678u), st = mem_r8(RCAM_PLAYER + 0x18d);
        if (db >= 23 && db <= 31 && (st == 14 || st == 15 || mem_r32(0x800C4A64u) != RCAM_PLAYER)) { fp_on = 0; return; }   /* 0x800C4A64 = what the camera follows: the rolling ball */
    }
    double head[3];
    static double fp_lasthead[3]; static uint32_t fp_lastok;
    const int hj = fp_head(head);
    if (hj < 0) {   /* stale joints: eye over the player's position at the last head height */
        head[0] = (int32_t)mem_r32(RCAM_PLAYER + 0x18);
        head[1] = (int32_t)mem_r32(RCAM_PLAYER + 0x1c) - fp_dy;
        head[2] = (int32_t)mem_r32(RCAM_PLAYER + 0x20);
        if (lg) rt_logf("fp f%u stale joints: eye from the position\n", hooks_frame());
    }
    else if (hj) { for (int a = 0; a < 3; a++) fp_lasthead[a] = head[a]; fp_lastok = hooks_frame(); }
    else if (fp_on && hooks_frame() - fp_lastok < 30u) { for (int a = 0; a < 3; a++) head[a] = fp_lasthead[a]; }   /* joints invalid for a few frames (turn-in-place): keep the last head */
    else { if (lg) rt_logf("fp f%u off: no head\n", hooks_frame()); fp_on = 0; return; }
    if (!fp_on) {   /* start from the game's view direction */
        double fx = (int16_t)mem_r16(cam + 12), fy = (int16_t)mem_r16(cam + 14), fz = (int16_t)mem_r16(cam + 16);
        fp_yaw = atan2(fz, fx);
        fp_pitch = 0;
        (void)fy;
        fp_turn[0] = fp_turn[1] = 0;
        fp_headj = -1;
        fp_on = 1;
    }
    const double dt = ticks / 300.0;
    float sx = 0, sy = 0;
    host_rstick(&sx, &sy);
    if (opt.rcam_invert) sy = -sy;
    const double kt = 1 - exp(-dt / 0.05);
    fp_turn[0] += (sx * 2.6 - fp_turn[0]) * kt;
    fp_turn[1] += (sy * 1.8 - fp_turn[1]) * kt;
    fp_yaw = wrap_pi(fp_yaw - fp_turn[0] * dt);
    fp_pitch += fp_turn[1] * dt;
    if (fp_pitch > 1.3) fp_pitch = 1.3;
    if (fp_pitch < -1.45) fp_pitch = -1.45;
    {   /* R1: face the way the player does */
        static int r1p;
        const int r1 = !(host_pad_buttons(0) & 0x0800);
        if (r1 && !r1p) {
            const double a = (int16_t)mem_r16(RCAM_PLAYER + 0x24) * (6.283185307179586 / 4096.0);
            fp_yaw = wrap_pi(1.5707963267948966 - a);
            fp_pitch = 0;
        }
        r1p = r1;
    }
    fp_face();
    fp_carry();
    fp_vm_tick(ticks / 300.0);
    /* eye: the head joint, a little up and forward so the face does not fill the view */
    const double cp = cos(fp_pitch);
    fp_eye[0] = head[0] + cp * cos(fp_yaw) * fp_dy * 0.11;
    fp_eye[1] = head[1] - fp_dy * 0.25;
    fp_eye[2] = head[2] + cp * sin(fp_yaw) * fp_dy * 0.11;
    fp_run = 1;
    if (lg) rt_logf("fp f%u eye %.0f %.0f %.0f yaw %.1f pitch %.1f head %.0f %.0f %.0f face %.1f\n", hooks_frame(), fp_eye[0], fp_eye[1],
                    fp_eye[2], fp_yaw * 57.2958, fp_pitch * 57.2958, head[0], head[1], head[2],
                    90.0 - (int16_t)mem_r16(RCAM_PLAYER + 0x24) * (360.0 / 4096.0));
}
static int fp_lookat(uint32_t cam) {
    const uint32_t pe = cpu.r[4], pt = cpu.r[5], m = cpu.r[6];
    const double cp = cos(fp_pitch);
    double tg[3] = { fp_eye[0] + cp * cos(fp_yaw) * 4096, fp_eye[1] - sin(fp_pitch) * 4096, fp_eye[2] + cp * sin(fp_yaw) * 4096 };
    for (int i = 0; i < 3; i++) {
        const int32_t e = (int32_t)lround(fp_eye[i]);
        rcam_game[i] = (int32_t)mem_r32(cam + 0x14 + i * 4);
        mem_w32(pe + i * 4, (uint32_t)e);
        mem_w32(pt + i * 4, (uint32_t)(int32_t)lround(tg[i]));
        mem_w32(cam + 0x14 + i * 4, (uint32_t)e);
        rcam_ours[i] = e;
    }
    rcam_cam = cam;
    rcam_in_lookat = 1;
    f_800211e8();
    rcam_in_lookat = 0;
    fc_matrix(m, fp_eye, tg);
    fp_look_frame = fp_gf; fp_look_vbl = hooks_frame();   /* this frame is drawn from the eye (fp_head_hide_set) */
    return 1;
}

int rt_hook_800211e8(void) {
    if (rcam_in_lookat) return 0;
    if (fp_run && cpu.r[31] == 0x8001e928u && mem_r32(cpu.r[29] + 0xd0) == 0x80029df0u) return fp_lookat(cpu.r[18]);
    if (hooks_freecam && fc_on && cpu.r[31] == 0x8001e928u && mem_r32(cpu.r[29] + 0xd0) == 0x80029df0u)
        return fc_lookat(cpu.r[18]);
    if (!rcam_on()) return 0;
    if (cpu.r[31] != 0x8001e928u || mem_r32(cpu.r[29] + 0xd0) != 0x80029df0u) return 0; /* gameplay camera only */
    rcam_miss = 0;
    uint32_t cam = cpu.r[18], pe = cpu.r[4], pt = cpu.r[5];
    if (rcam_fixed(cam)) { rcam_active = 0; rcam_pitch = 0; rcam_pull = 0; return 0; }
    double e[3], t[3];
    for (int i = 0; i < 3; i++) {
        e[i] = (int32_t)mem_r32(pe + i * 4);
        t[i] = (int32_t)mem_r32(pt + i * 4);
    }
    double dx = e[0] - t[0], dy = e[1] - t[1], dz = e[2] - t[2];
    double h = sqrt(dx * dx + dz * dz);
    if (h < 1) return 0;
    double game_az = atan2(dz, dx);
    const double yaw_speed = 3.0, pitch_speed = 1.6; /* radians per second at full tilt */
    {   /* The game's eye only shows its real follow distance once the player has stood still for a moment:
           while walking it lags behind or (in some rooms) barely moves, so its distance grew to ~6000 instead of
           ~4000 when the player walked away from it with the camera turned (toy store, 2026-11-07). Learn the
           distance / height only after 1 s standing still (tracked also while the game is in charge, so turning
           the stick mid-walk starts from the resting distance). */
        double px = (int32_t)mem_r32(RCAM_PLAYER + 0x18), pz = (int32_t)mem_r32(RCAM_PLAYER + 0x20);
        double mx = px - rcam_pp[0], mz = pz - rcam_pp[1], my = t[1] - rcam_pp[2];
        rcam_pp[0] = px; rcam_pp[1] = pz; rcam_pp[2] = t[1];
        if (mx * mx + mz * mz > 4.0 * 4.0 || fabs(my) > 4.0 || rcam_dt <= 0) rcam_still = 0;
        else if (rcam_still < 100) rcam_still += rcam_dt;
        if (rcam_rest_h <= 0) { rcam_rest_h = h; rcam_rest_dy = dy; }
        else if (rcam_still >= 1.0) {
            double k = 1 - exp(-rcam_dt / 0.5);
            rcam_rest_h += (h - rcam_rest_h) * k;
            rcam_rest_dy += (dy - rcam_rest_dy) * k;
        }
    }
    double az_before = rcam_az;   /* azimuth before this frame's stick turn (open last frame) */
    int was_active = rcam_active != 0;
    if (rcam_sx != 0) {
        if (!rcam_active) { rcam_active = 1; rcam_az = game_az; rcam_h = h; rcam_dy = rcam_rest_dy; rcam_w = 1; }
        rcam_az = wrap_pi(rcam_az - rcam_sx * yaw_speed * rcam_dt); /* stick right = view turns right */
        rcam_w = 1;
    }
    rcam_pitch += rcam_sy * pitch_speed * rcam_dt;
    if (rcam_active) { /* ease toward the default distance / resting height (time constant ~1 s), moving or not.
                          Distance = the game's own ideal follow distance gp+0xbcc (set at level start by 80025e90:
                          0x1900 = 6400 in Reptar 2010 (db 7), else 0x1000 = 4096; the game's R1 snap puts its eye
                          exactly there). The learned resting distance followed the game's lazy follow camera, which
                          stops wherever the player stops (3254 in the hub, 6173 in space), so a too close / too far
                          view stayed until the player stood still again (user, 2026-11-22). */
        double k = 1 - exp(-rcam_dt / 1.0);
        int32_t ideal = (int32_t)mem_r32(0x800C3E80u + 0xbcc);
        double def_h = ideal >= 1000 && ideal <= 20000 ? ideal : rcam_rest_h;
        rcam_h += (def_h - rcam_h) * k;
        rcam_dy += (rcam_rest_dy - rcam_dy) * k;
    }
    if (opt.rcam == 2 && rcam_idle > 450) { /* 1.5 s untouched: ease back to the game's camera */
        double k = exp(-rcam_dt * 3.0);
        if (rcam_active) {
            double d = wrap_pi(game_az - rcam_az);
            rcam_az = wrap_pi(rcam_az + d * (1 - k));
            rcam_w *= k;
            if (fabs(d) < 0.01 && rcam_w < 0.01) rcam_active = 0;
        }
        rcam_pitch *= k;
        if (fabs(rcam_pitch) < 0.005) rcam_pitch = 0;
    }
    if (rcam_recenter == 1) rcam_recenter = 0; /* last frame's snap is placed */
    if (rcam_recenter == 2) { /* the game snaps its own camera 2 game frames after the press; wait for that (or 0.1 s
                                 if it was already behind), then take its direction in one frame, like the PS1 */
        if (rcam_rc_wait == 0) rcam_rc_az0 = game_az;
        rcam_rc_wait += rcam_dt;
        if (fabs(wrap_pi(game_az - rcam_rc_az0)) > 0.02 || rcam_rc_wait > 0.1) {
            if (rcam_active) rcam_az = game_az;   /* our camera stays in charge, now pointing the game's way */
            rcam_pitch = 0;                       /* the game's height too */
            rcam_pull = 0;                        /* place the eye at once (no 0.06 s follow / distance easing) */
            rcam_recenter = 1;                    /* this frame: no wall search (the game's eye is valid there) */
        }
    }
    {   /* debug: RUGRATS_RCAMLOG=1 logs the camera inputs every game frame */
        static int lg = -1;
        if (lg < 0) lg = getenv("RUGRATS_RCAMLOG") != NULL;
        if (lg)
            rt_logf("rcam f%u act %u w %.2f az %.1f game_az %.1f pitch %.2f | game eye %.0f %.0f %.0f tgt %.0f %.0f %.0f "
                    "h %.0f dy %.0f sm %.0f %.0f | player %d %d %d | mode %d bbc %08x c80 %d\n", hooks_frame(), rcam_active, rcam_w,
                    rcam_az * 57.2958, game_az * 57.2958, rcam_pitch, e[0], e[1], e[2], t[0], t[1], t[2], h, dy, rcam_h,
                    rcam_dy, (int32_t)mem_r32(RCAM_PLAYER + 0x18), (int32_t)mem_r32(RCAM_PLAYER + 0x1c),
                    (int32_t)mem_r32(RCAM_PLAYER + 0x20), (int16_t)mem_r16(cam + 0x4a), mem_r32(0x800C3E80u + 0xbbc), (int32_t)mem_r32(cam + 0x80));
    }
    if (!rcam_active && rcam_pitch == 0) { rcam_pull = 0; return 0; }
    double az = game_az, w = 0;
    if (rcam_active) {
        az = rcam_az;
        w = rcam_w;
        if (mem_r32(RCAM_PLAYER + 0x224) == cam) { /* aim at the player, not the swinging pivot */
            double px = (int32_t)mem_r32(RCAM_PLAYER + 0x18), pz = (int32_t)mem_r32(RCAM_PLAYER + 0x20);
            t[0] += (px - t[0]) * w;
            t[2] += (pz - t[2]) * w;
        }
        h += (rcam_h - h) * w;
        dy += (rcam_dy - dy) * w;
    }
    double r = sqrt(h * h + dy * dy);
    double el = atan2(-dy, h);                  /* y is down: eye above the target = positive elevation */
    const double el_min = -0.17, el_max = 1.35; /* about -10 .. 77 degrees */
    double want = el - rcam_pitch;              /* rcam_pitch > 0 = look up = eye lower */
    if (want > el_max) { rcam_pitch += want - el_max; want = el_max; }
    if (want < el_min) { rcam_pitch -= el_min - want; want = el_min; }
    if (!rcam_az_open(t, az, want, r) && fabs(el - want) > 0.01) { /* tilted into a ceiling / floor: tilt back first */
        double w2 = el;
        for (int k = 1; k <= 20; k++) {
            double c = want + (el - want) * k / 20;
            if (rcam_az_open(t, az, c, r)) { w2 = c; break; }
        }
        if (rcam_az_open(t, az, w2, r)) { rcam_pitch = el - w2; want = w2; }
    }
    double nh = r * cos(want);
    /* R1 snap frame: the game's own direction is valid, the edge search would stop it short (a hub pillar edge 65
       degrees short, 2026-11-22); rcam_place still keeps the eye out of walls */
    if (!rcam_recenter && !rcam_az_open(t, az, want, r)) { /* turned into solid ground (tunnels): nearest open direction, else the game's */
        double sg = wrap_pi(game_az - az) >= 0 ? 1 : -1, found = game_az;
        /* the stick just turned it from an open azimuth: stop at the edge between the two. The 6-degree search below
           snapped the view back one whole step every few frames while the stick was held against a pillar (whole
           picture shaking, toy store blocks, 2026-11-08). */
        double d0 = wrap_pi(az - az_before);
        int edge = rcam_active && was_active && fabs(d0) > 1e-6 && fabs(d0) < 0.5 && rcam_az_open(t, az_before, want, r);
        if (edge) {
            double lo = 0, hi = 1;   /* lo: open fraction of the turn, hi: blocked */
            for (int it = 0; it < 10; it++) {
                double m = (lo + hi) / 2;
                if (rcam_az_open(t, wrap_pi(az_before + d0 * m), want, r)) lo = m; else hi = m;
            }
            found = wrap_pi(az_before + d0 * lo);
        }
        else for (int k = 1; k <= 30; k++) {
            double d = k * (6.0 / 57.2958);
            if (rcam_az_open(t, az + sg * d, want, r)) { found = wrap_pi(az + sg * d); break; }
            if (rcam_az_open(t, az - sg * d, want, r)) { found = wrap_pi(az - sg * d); break; }
        }
        az = found;
        if (rcam_active) rcam_az = found; /* the stick can't wind past the wall */
    }
    double want_e[3] = { t[0] + nh * cos(az), t[1] - r * sin(want), t[2] + nh * sin(az) };
    /* keep the eye inside the level's rooms (slide along walls); moves toward the result quickly but not in one jump
       when the wall handling switches between sliding and pulling in */
    double pe2[3];
    rcam_place(t, want_e, (int32_t)mem_r32(cam + 0x80), pe2);
    double dd = 0, off[3]; /* teleport = the target jumped (a wall pull-in used to count too and popped for one frame) */
    for (int a = 0; a < 3; a++) dd += (t[a] - rcam_tprev[a]) * (t[a] - rcam_tprev[a]);
    for (int a = 0; a < 3; a++) { off[a] = rcam_eye[a] - rcam_tprev[a]; rcam_tprev[a] = t[a]; }
    if (rcam_pull <= 0 || dd > 2000.0 * 2000.0) { /* first frame / teleport */
        for (int a = 0; a < 3; a++) rcam_eye[a] = pe2[a];
        rcam_r = 0;
    }
    else {
        /* distance from the target: in fast (walls), back out slowly. An edge the line clips on and off (climbing
           onto a box) made the distance pump between ~1500 and ~4000 every few frames. Direction is not slowed. */
        double dn = sqrt((pe2[0] - t[0]) * (pe2[0] - t[0]) + (pe2[1] - t[1]) * (pe2[1] - t[1]) +
                         (pe2[2] - t[2]) * (pe2[2] - t[2]));
        if (rcam_r <= 0) rcam_r = dn;
        rcam_r += (dn - rcam_r) * (1 - exp(-rcam_dt / (dn > rcam_r ? 0.5 : 0.04)));
        rcam_dn = dn;
        if (dn > 1) for (int a = 0; a < 3; a++) pe2[a] = t[a] + (pe2[a] - t[a]) * (rcam_r / dn);
        /* the lag is on the offset from the target, not on the world position: a world-space lag let the
           eye trail the (fast) player, so walking toward / away from it changed the distance by ~400 */
        double k = 1 - exp(-rcam_dt / 0.06);
        double no[3], lo = 0, ln = 0, lw = 0;
        for (int a = 0; a < 3; a++) {
            no[a] = off[a] + (pe2[a] - t[a] - off[a]) * k;
            lo += off[a] * off[a]; ln += no[a] * no[a]; lw += (pe2[a] - t[a]) * (pe2[a] - t[a]);
        }
        /* keep the length on a big swing (the wall search flips the azimuth): easing straight across the arc cut
           the corner and dipped the distance by ~400 for a few frames */
        double L = sqrt(lo) + (sqrt(lw) - sqrt(lo)) * k;
        if (ln > 1) for (int a = 0; a < 3; a++) no[a] *= L / sqrt(ln);
        for (int a = 0; a < 3; a++) rcam_eye[a] = t[a] + no[a];
    }
    rcam_pull = 1;
    static int lgd = -1; /* debug: RUGRATS_RCAMLOG also logs the placed eye */
    if (lgd < 0) lgd = getenv("RUGRATS_RCAMLOG") != NULL;
    if (lgd) {
        double ex = rcam_eye[0] - t[0], ey = rcam_eye[1] - t[1], ez = rcam_eye[2] - t[2];
        int l3, s3;
        double f3 = rcam_reach(t, want_e, (int32_t)mem_r32(cam + 0x80), &l3, &s3);
        rt_logf("rcamd f%u dist %.0f h %.0f dy %.0f want %.0f %.0f %.0f placed %.0f %.0f %.0f | t %.0f %.0f %.0f reach %.3f last %d solid %d gridt %d hint %d rest %.0f %.0f still %.2f\n", hooks_frame(),
                sqrt(ex * ex + ey * ey + ez * ez), sqrt(ex * ex + ez * ez), ey, want_e[0] - t[0], want_e[1] - t[1],
                want_e[2] - t[2], pe2[0] - t[0], pe2[1] - t[1], pe2[2] - t[2], t[0], t[1], t[2], f3, l3, s3,
                rcam_grid(t), (int32_t)mem_r32(cam + 0x80), rcam_rest_h, rcam_rest_dy, rcam_still);
        rt_logf("rcame eye %.2f %.2f %.2f r %.2f dn %.2f dt %.5f\n", rcam_eye[0], rcam_eye[1], rcam_eye[2], rcam_r, rcam_dn, rcam_dt);
    }
    int32_t ne[3] = { (int32_t)lround(rcam_eye[0]), (int32_t)lround(rcam_eye[1]), (int32_t)lround(rcam_eye[2]) };
    for (int i = 0; i < 3; i++) {
        rcam_game[i] = (int32_t)mem_r32(cam + 0x14 + i * 4);
        mem_w32(pe + i * 4, (uint32_t)ne[i]);
        mem_w32(pt + i * 4, (uint32_t)(int32_t)lround(t[i]));
        mem_w32(cam + 0x14 + i * 4, (uint32_t)ne[i]);
        rcam_ours[i] = ne[i];
    }
    rcam_cam = cam;
    /* The original LookAt now aims from the moved eye at the (moved) target. It builds the rotation from the whole-unit
       difference target - eye, so while walking (eye ~4300 away, its distance easing by ~0.1 unit a frame) the x and z
       of that difference stepped by one unit on different frames and the view direction zigzagged by ~0.01 degrees
       frame to frame: the whole picture shifted a pixel back and forth and thin edge-on faces (door frame inner face,
       db 5 doorway, 2026-11-12) flickered; also while the eye settled after a load or a stop. The game's own camera
       does not do this. Fix: after the original, rebuild the same matrix (rows as in 800211e8, then MatrixNormal
       8009f398) from the exact direction, so a steady direction gives a steady matrix. Position stays whole units
       (<= 0.5 unit off, invisible). RUGRATS_RCAMEXACT=0 = old. */
    static int exact = -1;
    if (exact < 0) { const char *e = getenv("RUGRATS_RCAMEXACT"); exact = e ? atoi(e) != 0 : 1; }
    if (!exact) return 0;
    uint32_t m = cpu.r[6];
    rcam_in_lookat = 1;
    f_800211e8();                /* the original: keeps all its side effects (GTE registers, stack) */
    rcam_in_lookat = 0;
    double f[3] = { t[0] - rcam_eye[0], t[1] - rcam_eye[1], t[2] - rcam_eye[2] };
    double fl = sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    if (fl < 1) return 1;
    for (int a = 0; a < 3; a++) f[a] /= fl;
    double r0[3] = { f[2], 0, -f[0] }, r1[3] = { -f[0] * f[1], f[0] * f[0] + f[2] * f[2], -f[1] * f[2] };
    double r2[3] = { r0[1] * r1[2] - r0[2] * r1[1], r0[2] * r1[0] - r0[0] * r1[2], r0[0] * r1[1] - r0[1] * r1[0] };
    double q0[3] = { r1[1] * r2[2] - r1[2] * r2[1], r1[2] * r2[0] - r1[0] * r2[2], r1[0] * r2[1] - r1[1] * r2[0] };
    double *rows[3] = { q0, r1, r2 };
    int16_t mv[9], gv[9];
    for (int i = 0; i < 3; i++) {
        double l = sqrt(rows[i][0] * rows[i][0] + rows[i][1] * rows[i][1] + rows[i][2] * rows[i][2]);
        if (l < 1e-9) return 1;
        for (int j = 0; j < 3; j++) mv[i * 3 + j] = (int16_t)lround(rows[i][j] / l * 4096.0);
    }
    for (int k = 0; k < 9; k++) { gv[k] = (int16_t)mem_r16(m + (uint32_t)k * 2); mem_w16(m + (uint32_t)k * 2, (uint16_t)mv[k]); }
    if (lgd) rt_logf("rcamm game %d %d %d %d %d %d %d %d %d ours %d %d %d %d %d %d %d %d %d\n", gv[0], gv[1], gv[2], gv[3],
                     gv[4], gv[5], gv[6], gv[7], gv[8], mv[0], mv[1], mv[2], mv[3], mv[4], mv[5], mv[6], mv[7], mv[8]);
    return 1;
}

void hooks_rcam_state(StateIO *s) {
    st_prefix(s, "rcam");
    ST(s, rcam_az); ST(s, rcam_pitch); ST(s, rcam_game); ST(s, rcam_ours); ST(s, rcam_cam); ST(s, rcam_idle);
    ST(s, rcam_active); ST(s, rcam_miss); ST(s, rcam_h); ST(s, rcam_dy); ST(s, rcam_w);
    ST(s, rcam_pull); ST(s, rcam_eye);
    ST(s, rcam_rest_h); ST(s, rcam_rest_dy); ST(s, rcam_pp); ST(s, rcam_still); ST(s, rcam_tprev); ST(s, rcam_r);
    ST(s, rcam_recenter); ST(s, rcam_r1_prev); ST(s, rcam_rc_az0); ST(s, rcam_rc_wait);
}

/* ---- golf aim speed (ini [game] golf_aim, F1 Game page) ---------------------------------------------------
   In the golf levels (databases 22..31) left/right while aiming adds a fixed nudge to the target heading
   (player+0x2c) EVERY GAME FRAME inside the movement code 8005be24: R16 = +-25 (or +-8 in its fine mode, flag at
   0x800C4984[player+0x1a7] bit 0), capped by stick * ticks / 64 (which is far above 25 with a d-pad), added at
   8005c884. The heading (+0x24) then chases the target. So aiming turned 750 units/s (of 4096 per turn) on the PS1
   (30 game fps), 1500 at 60 fps, 3000 at 120. The wrapper runs the original function, and when the target moved by
   such a nudge (0 < |d| <= 25) rescales it by the real time that passed (ticks of 1/300 s at gp+156; a PS1 frame =
   10 ticks) and the option (percent of the PS1 speed; 0 = leave the game alone). The fraction is carried over. */
void f_8005be24(void);
static double golf_rem;   /* sub-unit remainder carried between frames */

/* Same nudge in the Incident on Aisle 7 pie gallery (database 3 with flag 0x8 in the level word at 0x800C56A8; the
   branch at 8005c648): R16 = +-25 per game frame (8 in fine mode). On the PS1 (PCSX-Redux, 2026-11-08) that scene
   runs at ~17 game fps (frames of 15 and 20 ticks, average ~17), so the reticle turned ~440 units/s; the port turned
   750 at 30 fps and ~3600 at 144. Rescaled to 25 per 17 ticks, never above the game's own step (the game clamps the
   aim range; slow frames on the PS1 also got just one nudge). No option: always the PS1 speed. */
static int gallery_aim(int32_t db) { return db == 3 && (mem_r32(0x800C56A8u) & 8); }

/* Aim lock (player+0x188 bit 0; e.g. Tommy aiming on the shuffleboard in database 2): outside databases 20..31 the
   same code (R22 != 0, branch at 8005c740) turns the target heading +0x2c by
   step = min(R16 / 8 (fine mode / 16), rate x tick >> 6), where R16 = wanted - facing (clamped to +-1536) and rate is
   the stick length (stored at +0x1b0). Both are per GAME FRAME: the 1/8 ease settled 2x faster at 60 fps, 4x at 120,
   5x at 150 (measured on the shuffleboard: 0.5 s at 30 fps vs 0.1 s at 150), and the rate cap (partial stick) uses
   max(ticks, 10) (rt_load_8005c7ec) so it ran fps/30 too fast as well. Fix: the original runs, then its step is
   rescaled by the real time that passed (ticks of 1/300 s) against the PS1's own game frame (ref ticks): an eased
   step d becomes d x k (1 - ((k-1)/k)^(ticks/ref)) (k = 8 or 16), a capped step d x ticks/ref. The fraction is
   carried over. RUGRATS_LOCKAIM=0 = off, RUGRATS_LOCKAIMLOG=1 logs each step. */
static double lockaim_rem;
static int lock_aim_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_LOCKAIM"); on = !(e && *e == '0'); }
    return on;
}
static void lock_aim_fix(uint32_t pl, int32_t before, uint32_t ticks, int32_t db) {
    /* ticks per game frame on the PS1 (PCSX-Redux): shuffleboard (db 2, Grandpa's Teeth) ~14 (frames of 15 and 10 ticks, 30 steps in
       83 vsyncs); elsewhere assume 30 game fps */
    double ref = db == 2 ? 14.0 : 10.0;
    int32_t after = (int16_t)mem_r16(pl + 0x2c);
    int32_t d = ((after - before + 2048) & 0xFFF) - 2048;
    if (d == 0 || d > 640 || d < -640) { lockaim_rem = 0; return; }
    if (ticks > 40) ticks = 40;
    int32_t rate = (int16_t)mem_r16(pl + 0x1b0);
    int32_t cap = (rate * (int32_t)(ticks < 10 ? 10 : ticks)) >> 6;  /* the game's own cap this frame */
    int fine = mem_r32(mem_r32(0x800C4984u + mem_r8(pl + 0x1a7) * 4)) & 1;
    double k = fine ? 16.0 : 8.0, scale;
    if ((d < 0 ? -d : d) >= cap) scale = ticks / ref;
    else scale = k * (1.0 - pow((k - 1.0) / k, ticks / ref));
    double x = d * scale + lockaim_rem;
    int32_t n = (int32_t)x;                 /* toward zero */
    lockaim_rem = x - n;
    int32_t t = (before + n) & 0xFFF;
    mem_w16(pl + 0x2c, (uint32_t)t);
    if (getenv("RUGRATS_LOCKAIMLOG"))
        rt_logf("lockaim: step %d ticks %u cap %d fine %d -> %d (target %d)\n", d, ticks, cap, fine, n, t);
}

/* ---- Analog Movement (opt.analog_move, user 2026-11-28) ----------------------------------------------------
   The game supports a DualShock in analog mode. Pad decoder 8001acc0 reads libpad's per-port buffers (0x800CDBB0,
   12 bytes per port: +0 status 0 = ok, +1 pad ID, +2/+3 buttons active low, +4..+7 RX RY LX LY). With ID bit 1
   set (0x73) it copies the stick bytes to input slots 17..20 (base 0x800CDA18, 21 words per port) and ALSO sets the
   d-pad slots when LX / LY pass 52 / 203. Axis objects (0x800CDAC0, 20 bytes: +0 value -4096..4096, +4 type, +8/+12
   slot ptrs): type 4 = two buttons (d-pad), type 2 = one stick byte (127 centre, +-24 dead zone, 103 -> full).
   Movement (8005be24, and the second mover around 80061448) takes, per axis, the larger of the d-pad axis
   (0x800C499C x / 0x800C49B4 y per player) and the stick axis (0x800C49A8 / 0x800C49C4). So even a real DualShock
   snaps toward the 8 directions once a stick axis passes the d-pad threshold (that axis jumps to full).
   Our SIO pad is digital (ID 0x41, misc.c) and the host turns the stick into d-pad bits, so the game only ever saw
   8 directions. Now: before the decoder runs, port 1's buffer is shown as ID 0x73 with the host left stick in LX/LY
   (radial dead zone from host_lstick; each axis mapped past the game's own +-24 dead zone, so axis = stick x 4096),
   right stick centred (127; it stays our camera). While the stick is live for player 0 (obj+423 == 0) the four d-pad
   axis loads in the movers read 0, so the stick alone sets the direction and speed: true 360 degrees, half stick =
   slower walk (the game's own analog path). The d-pad, keys and menus are unchanged (stick still navigates menus
   through the d-pad bits). RUGRATS_ANALOG=0/1; RUGRATS_ANALOGLOG=1 logs bytes per decode. */
static int analog_live;     /* stick outside the dead zone at the last decode (player 0) */
static int32_t analog_want_prev = -1;   /* last wanted heading seen by rt_load_8005c798; -1 = none (stick released) */
static double analog_rate;              /* its smoothed rotation rate, heading units per tick */
static uint8_t analog_byte(float c) {
    float a = c < 0 ? -c : c;
    if (a > 1) a = 1;
    int d = (int)(a * 103.0f + 0.5f);
    if (d <= 0) return 127;
    return (uint8_t)(c < 0 ? 127 - 24 - d : 127 + 24 + d);
}
int hooks_golf_holding(void);
int hooks_freecam_engaged(void);
/* "Skip scenes with": the scene player only ends on a new press of Triangle. While one runs, a new press of Start or
   Cross reaches the decoder as Triangle too (slot n+1 holds button bit n's last frames, newest in bit 0). */
static void skip_scene_press(void) {
    enum { START = 3, TRIANGLE = 12, CROSS = 14 };
    const uint32_t b = 0x800CDBB0u;
    if (!opt.skip_scenes || !hooks_cutscene_running() || mem_r8(b) != 0) return;
    const uint32_t up = mem_r16(b + 2);
    if ((!(up >> START & 1) && !(mem_r32(0x800CDA18u + 4 * (START + 1)) & 1)) ||
        (!(up >> CROSS & 1) && !(mem_r32(0x800CDA18u + 4 * (CROSS + 1)) & 1)))
        mem_w16(b + 2, up & ~(1u << TRIANGLE));
}
int rt_hook_8001acc0(void) {
    skip_scene_press();
    analog_live = 0;
    if (!opt.analog_move) return 0;
    const uint32_t b = 0x800CDBB0u;                 /* port 1 */
    /* no pad / not our digital pad. 0x73 = our own rewrite still there: the decoder can run again before libpad
       refreshes the buffer at the next vblank (then it must still count as live, or the d-pad axis wins that frame:
       30 degrees flickered with 45 at 60 fps in the first version) */
    if (mem_r8(b) != 0 || (mem_r8(b + 1) != 0x41 && mem_r8(b + 1) != 0x73)) return 0;
    float x = 0, y = 0;
    if (!hooks_golf_holding() && !hooks_freecam_engaged()) host_lstick(&x, &y);   /* x right, y up */
    {   /* outer dead zone: a push past 90% counts as full (sticks rarely read exactly 1 all the way round) */
        float m = sqrtf(x * x + y * y);
        if (m > 0.9f) { x /= m; y /= m; }
    }
    uint8_t lx = analog_byte(x), ly = analog_byte(-y);   /* PS1: LY 0 = up */
    analog_live = lx != 127 || ly != 127;
    if (!analog_live) { analog_want_prev = -1; analog_rate = 0; }
    mem_w8(b + 1, 0x73);
    mem_w8(b + 4, 127); mem_w8(b + 5, 127);
    mem_w8(b + 6, lx); mem_w8(b + 7, ly);
    static int lg = -1;
    if (lg < 0) lg = getenv("RUGRATS_ANALOGLOG") != NULL;
    if (lg && analog_live) rt_logf("analog: stick %.3f %.3f -> LX %u LY %u (frame %u)\n", x, y, lx, ly, hooks_frame());
    return 0;
}
static uint32_t analog_dpad(uint32_t v, uint32_t obj) {
    if (analog_live && mem_r8(obj + 423) == 0) return 0;
    return v;
}
/* Walk animation hitch (user 2026-11-28: walking in circles, the walk animation hitched). 8005be24 takes the stick
   vector's length (80076784, called from 8005c254, ra 8005c25c), clamps it to 4096 (s7, obj+0x1b0) and sets the
   speed obj+0x184 = s7 x walk speed (gp+896 = 17 here) >> 12. The state machine (8005d554..) picks state 2 (normal
   walk) when the speed is over 3933/4096 of the walk speed (80059008 / 800590d4), else state 1 (slow walk). So only
   s7 = 4096 exactly gives speed 17 = state 2; with the stick, the length of the integer axis pair comes out 4038..4095
   except straight along an axis, so going round flipped 2 <-> 1 every quarter turn (d-pad: always 4096). A length
   within 5% of full is now 4096 for player 0 while the stick is live (the near-full push already reads as full,
   see the outer dead zone in rt_hook_8001acc0). */
void f_80076784(void);
int rt_hook_80076784(void) {
    static int inside;
    if (inside || cpu.r[31] != 0x8005c25cu || !analog_live || mem_r8(cpu.r[17] + 423) != 0) return 0;
    inside = 1;
    f_80076784();           /* the original (enters this hook again: `inside`) */
    inside = 0;
    if ((int32_t)cpu.r[2] >= 3900 && (int32_t)cpu.r[2] < 4096) cpu.r[2] = 4096;
    return 1;
}
/* Spinning in place (same report: circling the stick fast, the character stopped and spun). In 8005be24 (s6 == 0),
   s0 = wanted heading - facing (wrapped, clamped +-1536), s5 = last frame's speed obj+0x184. If s5 < gp+1096 (100;
   walking speed is 17, so always) and |s0| > gp+1100 (1024 = 90 degrees), the character stops and turns in place
   first (made for flicking the d-pad behind you). The facing turns ~400 degrees/s, so a stick going round faster
   than that pulls ahead past 90 degrees, he stops, and never catches up: spins. Now, for player 0 with the stick
   live, while the wanted heading (s2, stick through the camera) is turning smoothly, 120..2000 degrees/s of game
   time (the stick going round, not held still and not flicked across), the threshold read at 8005c798 returns 0 so
   the game takes its own walk-while-turning path (8005c8bc: target = wanted, keep walking at speed; the facing
   still turns at its normal rate): he walks a tight circle instead. A held stick behind him, a flick, or the
   d-pad turn in place as before. Read on every frame with the stick pushed; it only matters when |s0| > 90 degrees.
   RUGRATS_ANALOGTURN=0 = original rule. */
/* Free turning in first person (user 2026-12-08: circling the stick fast in first person confused the controls).
   8005be24 sets the target heading (player+0x2c) to the stick direction (through the camera) at once, but the facing
   (+0x24), which the walk moves along, turns toward it at a fixed rate (80 units of 4096 per 5 ticks, ~420 deg/s);
   the stick going round faster leaves him walking off at an angle, then the 90-degree rule (rt_load_8005c798) stops
   him to turn in place. Measured (train save, 60 fps, stick at 1080 deg/s): facing 80 / frame behind a target moving
   205, then a bump. In first person (opt.first_person with the view live) for player 0 while walking (state
   +0x18c 1 / 2): the 90-degree rule is off and after each call the facing is set to the target, so he walks where the
   stick points at any turning speed (the next frame's step uses it). RUGRATS_FPFREE=0 = off, RUGRATS_FPFREELOG=1. */
static int fp_free_env(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_FPFREE"); on = e ? atoi(e) != 0 : 1; }
    return on;
}
static int fp_free_on(uint32_t pl) {
    return fp_free_env() && opt.first_person && fp_on && pl == RCAM_PLAYER && mem_r8(pl + 423) == 0;
}
static void fp_free_after(uint32_t pl) {
    static int lg = -1;
    if (lg < 0) lg = getenv("RUGRATS_FPFREELOG") != NULL;
    const int st = mem_r8(pl + 0x18c);
    const uint16_t f = mem_r16(pl + 0x24), t = mem_r16(pl + 0x2c);
    if ((st != 1 && st != 2) || ((f ^ t) & 0xfff) == 0) return;
    if (lg) rt_logf("fpfree f%u st %d face %d -> %d\n", hooks_frame(), st, f & 0xfff, t & 0xfff);
    mem_w16(pl + 0x24, t);
}
uint32_t rt_load_8005c798(uint32_t v) {
    if (fp_free_on(cpu.r[17])) { analog_want_prev = (int32_t)(cpu.r[18] & 0xfff); return 0; }
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_ANALOGTURN"); on = e ? atoi(e) != 0 : 1; }
    const int32_t want = (int32_t)(cpu.r[18] & 0xfff);
    const int32_t prev = analog_want_prev;
    analog_want_prev = want;
    if (!on || !opt.analog_move || !analog_live || mem_r8(cpu.r[17] + 423) != 0) { analog_want_prev = -1; return v; }
    if (prev < 0) return v;
    uint32_t ticks = mem_r32(cpu.r[28] + 156);
    if (ticks < 1) ticks = 1;
    if (ticks > 40) ticks = 40;
    int32_t d = ((want - prev + 2048) & 4095) - 2048;
    if (d < 0) d = -d;
    /* rotation rate in heading units per tick (4096 per turn, 300 ticks per second), averaged over ~0.1 s: the
       stick is read once per game frame and a thumb is not steady, so one frame's step is too noisy (a 720 deg/s
       circle read as flicks on some frames and stopped him). 120 deg/s = 4.6, 2000 deg/s = 75.9 */
    const double a = ticks / (ticks + 30.0);
    analog_rate = analog_rate * (1 - a) + (double)d / ticks * a;
    if (analog_rate < 4.6 || analog_rate > 75.9) return v;
    return 0;
}
uint32_t rt_load_8005c0b4(uint32_t v) { return analog_dpad(v, cpu.r[17]); }   /* s1 = player */
uint32_t rt_load_8005c0ec(uint32_t v) { return analog_dpad(v, cpu.r[17]); }
uint32_t rt_load_80061480(uint32_t v) { return analog_dpad(v, cpu.r[19]); }   /* s3 = player */
uint32_t rt_load_800614ec(uint32_t v) { return analog_dpad(v, cpu.r[19]); }

/* ---- Golf Jumping (part of Minigolf Fixes, opt.golf_fixes, user 2026-12-05) ---------------------------------------------------------------
   In the golf holes (db 23..31) the player's idle handler 8005d11c and walk body 8005e1f4 skip the Cross -> jump
   request (state 5): both compare the database number (loaded at 8005d4fc / 8005e770) against 23..31 and branch past
   it. Hole 22 (multiplayer golf) and every other level take the request. Fix: those two loads return 22 when the
   jump may happen, so the unchanged jump code (and the generic air / landing states) does the rest. Allowed only
   when the player is just standing or walking: no state change already requested this frame (obj+0x18c == +0x18d, so a
   Triangle that starts lining up the shot, which sets the next state before the jump code, wins) and Triangle / the other action button
   not down (pad tables 0x800C49D4 / 0x800C4988). Lining up / power meter / swing are other states, whose handlers never look for
   Cross. While the ball rolls the camera follows it (camera target word 0x800C4A64 != the player) and the pad is dead
   (no walking), so then there is no jump either. RUGRATS_GOLFJUMP=0/1 overrides the option; RUGRATS_GOLFJUMPLOG=1 logs each granted jump. */
static uint32_t golf_jump_gate(uint32_t v, uint32_t o) {
    static int env = -2, lg = -1;
    if (env == -2) { const char *e = getenv("RUGRATS_GOLFJUMP"); env = e ? atoi(e) != 0 : -1; lg = getenv("RUGRATS_GOLFJUMPLOG") != NULL; }
    if (v < 23 || v > 31 || !(env >= 0 ? env : opt.golf_fixes)) return v;
    if (mem_r8(o + 0x18c) != mem_r8(o + 0x18d)) return v;
    if (mem_r32(0x800C4A64u) != o) return v;   /* the camera follows something else (the rolling ball): the pad is dead then, so no jump either */
    {   /* the two action buttons the idle / walk code reads besides Cross (tables 0x800C49D4 / 0x800C4988, one pad
           word pointer per player index obj+0x1a7; bits 0-1 = pressed / held): any of them down -> no jump */
        const uint32_t idx = mem_r8(o + 0x1a7);
        if ((mem_r32(mem_r32(0x800C49D4u + 4u * idx)) | mem_r32(mem_r32(0x800C4988u + 4u * idx))) & 3u) return v;
    }
    if (lg) rt_logf("golfjump: gate open obj %08x state %u\n", o, mem_r8(o + 0x18d));
    return 22;
}
uint32_t rt_load_8005d4fc(uint32_t v) { return golf_jump_gate(v, cpu.r[16]); }   /* s0 = player */
uint32_t rt_load_8005e770(uint32_t v) { return golf_jump_gate(v, cpu.r[17]); }   /* s1 = player */

int rt_hook_8005be24(void) {
    static int inside;
    if (inside) return 0;
    {   /* debug: RUGRATS_MOVELOG=1 logs player 0's movement fields at each entry (= result of the last call) */
        static int ml = -1;
        if (ml < 0) ml = getenv("RUGRATS_MOVELOG") != NULL;
        const uint32_t o = cpu.r[4];
        if (ml && mem_r8(o + 423) == 0)
            rt_logf("move f%u t%u pos %d %d face %d tgt %d c184 %d st %u mag %d lx %u ly %u thr %d %d anim %08x %08x %08x\n",
                    hooks_frame(), mem_r32(cpu.r[28] + 156), (int32_t)mem_r32(o + 0x18), (int32_t)mem_r32(o + 0x20),
                    (int16_t)mem_r16(o + 0x24) & 0xfff, (int16_t)mem_r16(o + 0x2c) & 0xfff, (int32_t)mem_r32(o + 0x184),
                    mem_r8(o + 0x18c), (int16_t)mem_r16(o + 0x1b0), mem_r8(0x800CDBB6u), mem_r8(0x800CDBB7u),
                    (int32_t)mem_r32(cpu.r[28] + 1096), (int32_t)mem_r32(cpu.r[28] + 1100),
                    mem_r32(o + 0x130), (uint32_t)mem_r16(o + 0x15c), (uint32_t)mem_r16(o + 0xa8));
    }
    /* Camera-cut latch: on a camera cut (80027304 -> 80062a08) the game copies the camera matrix to 0x800E31C8 and
       sets player+0x188 bit 0x800; while a direction stays held, movement uses that copy with left/right MIRRORED
       (the cut is assumed to turn the view around). With the right-stick camera in charge the cut never reaches the
       screen, so the mirror reversed left/right until release (also restored from save states taken that way).
       Drop the latch while our camera owns the view. RUGRATS_RCAMLATCH=0 = old behaviour. */
    {
        static int fix = -1;
        if (fix < 0) { const char *e = getenv("RUGRATS_RCAMLATCH"); fix = !(e && *e == '0'); }
        uint32_t f = mem_r32(cpu.r[4] + 0x188);
        if (fix && rcam_active && (f & 0x800)) mem_w32(cpu.r[4] + 0x188, f & ~0x800u);
    }
    int32_t db = (int32_t)mem_r32(0x800C5678u);
    int gallery = gallery_aim(db);
    uint32_t pl = cpu.r[4];
    if (!gallery && (db < 20 || db > 31) && (mem_r32(pl + 0x188) & 1) && lock_aim_on()) {
        int32_t before = (int16_t)mem_r16(pl + 0x2c);
        uint32_t ticks = mem_r32(cpu.r[28] + 156);
        inside = 1;
        f_8005be24();
        inside = 0;
        lock_aim_fix(pl, before, ticks, db);
        return 1;
    }
    if (!gallery && (opt.golf_aim <= 0 || db < 22 || db > 31)) {
        if (!fp_free_on(pl)) return 0;
        inside = 1;
        f_8005be24();       /* the original */
        inside = 0;
        fp_free_after(pl);
        return 1;
    }
    int32_t before = (int16_t)mem_r16(pl + 0x2c);
    uint32_t ticks = mem_r32(cpu.r[28] + 156);
    inside = 1;
    f_8005be24();           /* the original */
    inside = 0;
    int32_t after = (int16_t)mem_r16(pl + 0x2c);
    int32_t d = ((after - before + 2048) & 0xFFF) - 2048;
    if (d == 0 || d > 25 || d < -25) { golf_rem = 0; return 1; }
    if (ticks > 40) ticks = 40;
    double scale = gallery ? (ticks < 17 ? ticks / 17.0 : 1.0) : (ticks / 10.0) * (opt.golf_aim / 100.0);
    double x = d * scale + golf_rem;
    int32_t n = (int32_t)x;                 /* toward zero */
    golf_rem = x - n;
    int32_t t = (before + n) & 0xFFF;       /* the game keeps it in 0..4095 */
    mem_w16(pl + 0x2c, (uint32_t)t);
    if (getenv("RUGRATS_GOLFLOG")) rt_logf("golf: nudge %d ticks %u -> %d (target %d)\n", d, ticks, n, t);
    return 1;
}
void hooks_meter_state(StateIO *s);
static double feather_acc;   /* goose feathers, see rt_hook_8008864c */
static void golfvox_state(StateIO *s);
static void circus_state(StateIO *s);
void hooks_golf_state(StateIO *s) {
    st_prefix(s, "golf");
    ST(s, golf_rem); ST(s, lockaim_rem); ST(s, feather_acc);
    hooks_meter_state(s);
    golfvox_state(s);
    circus_state(s);
}

/* ---- power meter speed (Triangle meter, e.g. Angelica's diving board) ------------------------------------
   80058a78 moves the meter (gp+0xd52, 0..220; second phase gp+0xd4e) by a fixed +-6 EVERY GAME FRAME. The PS1
   runs it at 30 game fps (checked in PCSX-Redux: full in ~73 vblanks), so at 120 fps it ran 4x fast. The three step
   instructions (STEP_HOOKS in recomp.py) now get 6 x (ticks / 10) per frame (ticks of 1/300 s at gp+156; a PS1
   frame = 10 ticks), with the fraction carried over, so the meter crosses at the PS1 speed at any frame rate. The
   game's own clamp at 220 / reset at 0 logic is unchanged. A step is at least 1 so the meter never stalls. */
static double meter_rem[2];   /* [0] = main meter (gp+0xd52), [1] = second phase (gp+0xd4e) */
static int32_t meter_step(int which, int32_t imm) {
    if (!opt.fixed_timestep) return imm;
    uint32_t ticks = mem_r32(cpu.r[28] + 156);
    if (ticks == 10 || ticks == 0) { meter_rem[which] = 0; return imm; }
    if (ticks > 40) ticks = 40;
    double sgn = imm < 0 ? -1 : 1;
    double x = fabs((double)imm) * ticks / 10.0 + meter_rem[which];
    int32_t n = (int32_t)x;
    if (n < 1) n = 1;
    meter_rem[which] = x - n;
    if (meter_rem[which] < -1) meter_rem[which] = 0;
    return (int32_t)(sgn * n);
}
int32_t rt_step_80058b34(int32_t imm) { return meter_step(0, imm); }
int32_t rt_step_80058b64(int32_t imm) { return meter_step(0, imm); }
int32_t rt_step_80058ba8(int32_t imm) { return meter_step(1, imm); }

/* ---- player turn step (turning around toward the camera at high fps) -------------------------------------
   In the player movement 8005be24, R20 = facing obj+0x24, R18 = wanted heading (stick through the camera matrix,
   atan2), R16 = wanted - facing (wrapped, clamped to +-1536). Turn step = rate (R23) x ticks >> 6 (the tick read at
   8005c7ec), clamped to |R16|. If what is left after that step is under gp+0x44c, the target obj+0x2c snaps to the
   wanted heading; otherwise obj+0x2c += step. That += builds on the target's own last value, not on the facing,
   so when it does not snap it keeps going round (-320 per frame at 60 fps) and the facing (which eases toward
   obj+0x2c) wobbles: Spike stood in idle shaking for ~0.75 s, turned slowly, then walked. On the PS1 (10 ticks per
   frame) a full-stick turn always snaps in its first frame (step 640 vs a 1536 clamp), so this never shows.
   Seen turning Spike around toward the camera (sewer save), with both the game camera and the right-stick camera
   (the camera is not involved: its yaw stayed constant). Fix: that one tick read sees max(ticks, 10), so the snap
   happens as on the PS1; the facing still turns at the real-time rate (its own code). RUGRATS_TURNFIX=0 = original. */
uint32_t rt_load_8005c7ec(uint32_t v) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_TURNFIX"); on = e ? atoi(e) != 0 : 1; }
    return on && v < 10 ? 10 : v;
}
void hooks_meter_state(StateIO *s) {
    st_prefix(s, "meter");
    ST(s, meter_rem);
}

/* ---- menu/HUD models in widescreen ------------------------------------------------------------------------
   8003f934(obj) draws a model with the menu camera (0x800E2580): the button icons next to "CANCEL" / "ACCEPT" on
   the title screen, "PRESS (X) TO CONTINUE", menu decorations. The text beside them is 2D and gets stretched to
   16:9 with the whole picture, but the GTE squeezes 3D x by 3/4 toward the centre, so the icons slid onto the
   words. Here the object's x position (obj+24) is widened by 4/3 for the draw: its centre lands where the 4:3
   layout put it, while its shape stays squeezed (not stretched). Restored right after. RUGRATS_HUDWIDE=0 = off. */
void f_8003f934(void);
int64_t ws_hud_num(void), ws_hud_den(void);
int rt_hook_8003f934(void) {
    static int inside, env = -1;
    if (env < 0) { const char *e = getenv("RUGRATS_HUDWIDE"); env = e ? atoi(e) != 0 : 1; }
    if (inside || !opt.widescreen || !env) return 0;
    uint32_t obj = cpu.r[4];
    if (!obj) return 0;
    static int hudlog = -1;
    if (hudlog < 0) hudlog = getenv("RUGRATS_HUDLOG") != NULL;
    if (hudlog) { unsigned hooks_frame(void);
        rt_logf("hud vbl %u obj %08x ra %08x pos %d,%d,%d\n", hooks_frame(), obj, cpu.r[31], (int32_t)mem_r32(obj + 24),
                (int32_t)mem_r32(obj + 28), (int32_t)mem_r32(obj + 32)); }
    int gpu_sq_mode(void);
    if (gpu_sq_mode()) {   /* Stretch 2D Off: the HUD layer is squeezed on the GPU, so draw the icon as on a 4:3 screen */
        const int ws = opt.widescreen;
        inside = 1;
        opt.widescreen = WS_OFF;
        f_8003f934();
        opt.widescreen = ws;
        inside = 0;
        return 1;
    }
    int32_t x = (int32_t)mem_r32(obj + 24);
    mem_w32(obj + 24, (uint32_t)(int32_t)((int64_t)x * ws_hud_num() / ws_hud_den()));
    inside = 1;
    f_8003f934();
    inside = 0;
    mem_w32(obj + 24, (uint32_t)x);
    return 1;
}

/* ---- HUD quads projected through the GTE ------------------------------------------------------------------
   8008f5d8 draws a HUD quad (e.g. the frame of the golf swing meter) by building a rotation/translation matrix and
   projecting its 4 corners with 8002407c (the general GTE point projector, also used by 800243fc for the world).
   The widescreen squeeze (x*3/4) made that frame 3/4 as wide, while the purple bar inside it is plain 2D and keeps
   its 4:3 width (stretched with the whole picture), so the bar ran past the frame's right end. When called from the
   HUD routine, the projection runs without the squeeze, so the frame lines up with the bar like on a 4:3 screen.
   RUGRATS_HUDGTE=0 = old behaviour. */
void f_8002407c(void);
int rt_hook_8002407c(void) {
    static int inside, env = -1;
    if (env < 0) { const char *e = getenv("RUGRATS_HUDGTE"); env = e ? atoi(e) != 0 : 1; }
    if (inside || !env || !opt.widescreen || cpu.r[31] != 0x8008f720u) return 0;
    const int ws = opt.widescreen;
    inside = 1;
    opt.widescreen = WS_OFF;
    f_8002407c();
    opt.widescreen = ws;
    inside = 0;
    return 1;
}

/* ---- hub level-name label (e.g. "Easy / Egg Hunt" over a level entrance) ---------------------------------
   The label is drawn by a timer callback (80049eec), not by the per-frame draw. The timer list 80072bf0 counts each
   timer down by game seconds and fires it every 1/30 s (period 136 in 4.12). On a PS1 that is every game frame; at
   120 fps it fires on 1 frame in 4, so the text flickered. After the timer pass we call the callback again for the
   label timers that did not fire this frame, with its sparkle spawn (80050fd0, at the end) skipped, so only the
   text is drawn. The callback decides by itself whether the text shows (player in the entrance, right level). */
void f_80072bf0(void);
void f_80049eec(void);
static int lbl_inside, lbl_redraw, lbl_nfired;
static uint32_t lbl_fired[16];
/* ---- Egg Hunt Toys (part of Egg Hunt Fixes, opt.egg_fixes; 2026-11-26) -------------------------------------------------------------------
   Egg Hunt (db 18) has the hub's living-room toys in the same places, but without the "can be picked up" bit. The
   spawner sets it from the object's definition (table *(0x800C4300), 56 bytes per id, u16 +40 != 0; 80046ae8), then
   takes it off every object again in db 18 and 21 (80045e40, which also clears obj+84). The idle handler (8005d3b4, Circle) lifts the faced object (finder 800631d8 -> player+244) only when
   obj+0 has bit 0x10000, it has no obj+84 handler and the db is not golf (23..31); state 7 then carries it
   (player+496) and a second Circle throws it (state 8). In the hub (db 1) these LP ids have the bit: 396 398 403 581 896
   (rooms 23 / 25; 401, the red car, is not in Egg Hunt). The alphabet block 392 (2026-11-30) has the definition flag
   too and can be picked up in Cookie Race (db 13); the hub spawns it but then hides it (room 255, in no room list)
   with the other blocks, 391..395, after the "Reptar Puzzle" cutscene (800732d4 case 7), so a list made from the
   hub's room lists misses it. Here they get it too, once per visit (the game may change
   the flag word while a toy is carried, so it is never forced again; `egg_done` is in save states and holds the list version, so a save
   made with an older list only gets the toys added since). Only the bit is
   added; the hub's hint callbacks on 403 / 581 are not copied. RUGRATS_EGGTOYS=0/1 overrides the option. */
static const struct { uint16_t id, ver; } egg_toys[] = {   /* ver = the list version that added it */
    { 396, 1 }, { 398, 1 }, { 403, 1 }, { 581, 1 }, { 896, 1 }, { 392, 2 },
    { 678, 3 }, { 679, 3 }, { 680, 3 },   /* backyard (rooms 37 / 38), pickable in the hub too: ball, stick, bone.
       Not reachable in Egg Hunt: its two glass doors (1193 / 1195) have no handler and are the only way out */
};
#define EGG_VER 3
static int egg_done;   /* list version applied this visit, 0 = none */
static int egg_toys_on(void) {
    static int env = -2;
    if (env == -2) { const char *e = getenv("RUGRATS_EGGTOYS"); env = e ? atoi(e) != 0 : -1; }
    return env >= 0 ? env : opt.egg_fixes;
}
static void egg_toys_frame(void) {
    if (mem_r32(0x800C5678u) != 18) { egg_done = 0; return; }
    if (egg_done >= EGG_VER || !egg_toys_on()) return;
    const uint32_t tbl = mem_r32(0x800C4A8Cu);
    const int nrooms = (int)mem_r32(0x800C4A9Cu);
    if (!tbl || nrooms <= 0 || nrooms > 128) return;
    int found = 0;
    for (int i = 0; i < nrooms; i++) {
        int g = 0;
        for (uint32_t n = mem_r32(tbl + (uint32_t)i * 0x70 + 0x48); n && g < 512; n = mem_r32(n + 4), g++) {
            const uint32_t o = mem_r32(n + 8);
            if (!o) continue;
            const uint16_t id = mem_r16(o + 150);
            for (size_t k = 0; k < sizeof egg_toys / sizeof egg_toys[0]; k++)
                if (id == egg_toys[k].id && egg_toys[k].ver > egg_done) {
                    const uint32_t f = mem_r32(o);
                    if (!(f & 0x10000u) && !mem_r32(o + 84)) mem_w32(o, f | 0x10000u);
                    found++;
                    static int lg = -1;
                    if (lg < 0) lg = getenv("RUGRATS_EGGTOYSLOG") != NULL;
                    if (lg) rt_logf("eggtoys: obj %08x id %u room %d flags %08x -> %08x\n", o, id, i, f, mem_r32(o));
                }
        }
    }
    if (found) egg_done = EGG_VER;
}
void hooks_egg_state(StateIO *s) { ST(s, egg_done); }
/* ---- Disable Stage Timers (opt.no_timers, 2026-11-26, default Off) ----------------------------------------------
   One stage timer for every level: gp+0x5b0 (0x800C4430), ticks of 1/300 s, set by 80078dd8(seconds) from level
   scripts, cleared (stopped) by 80078df8. 8007f5a8 runs each frame while it is not 0 (from 8007733c): subtracts the
   frame's ticks (gp+156), draws the seconds, and at 0 plays sound 117 and posts the level's timeout handler (per-db
   table 0x800158CC, db 2..18). Handlers that FAIL the stage: Grandpa's Teeth 2 (8007ecc4), 7 Voyages of Cynthia 4
   (8007e2e8), Mirrorland 15 (8007d4e4) = player death 8007fd0c; Gold Rush 17 (80079b38) and Egg Hunt 18 (800797ec)
   = death if the count (player+425) is short, else the win message. Aisle 7 (3, pie gallery end), Circus Angelicus
   (11) and the Training Level (16) use the timeout as an event, not a failure: left alone. With the option on, in
   the failing levels the ticks are given back before the original runs, so the clock stands still (and is still
   drawn). A timer of 1 tick is the game's "end now" (the pickup code 80051bfc sets it once enough is collected), so
   1 still runs out and the round ends as normal. RUGRATS_NOTIMERS=0/1 overrides the option. */
int rt_hook_8007f5a8(void) {
    static int env = -2;
    if (env == -2) { const char *e = getenv("RUGRATS_NOTIMERS"); env = e ? atoi(e) != 0 : -1; }
    if (!(env >= 0 ? env : opt.no_timers)) return 0;
    const uint32_t db = mem_r32(0x800C5678u);
    if (db != 2 && db != 4 && db != 15 && db != 17 && db != 18) return 0;
    const int32_t t = (int32_t)mem_r32(0x800C4430u);
    if (t > 1) mem_w32(0x800C4430u, (uint32_t)(t + (int32_t)mem_r32(0x800C3F1Cu)));
    return 0;
}
/* ---- TV to Final Level (part of opt.final_level) ---------------------------------------------------------------
   Once all 12 puzzle pieces are placed (80094b8c() == 12), the TV in the hub (model 135, found in the proximity list
   0x800C4C24 by its own enter callback 8004d0f0) becomes a level entrance like the game's own: obj+84 = 8004f78c
   (Triangle -> "leave for db obj+108"), obj+108 = 7 (Reptar 2010), obj+68 = 80049eec (label + sparkles timer callback).
   The TV keeps its own proximity callbacks (hint 203), so its label timer (obj+156) is started / stopped here: within
   2500 units (the game's entrance range), same room, and only while no other entrance label is running (the Egg Hunt
   basket is ~2490 away and labels draw at the same screen spot). The label's difficulty line says "Final" in red: for
   the TV's calls only, the level-7 entry of the difficulty jump table (0x80013790, normally the green "Easy" case) is
   pointed at the red "Hard" case 80049fa8 and the "Hard" text reads "Final"; both are put
   back right after. Other entrances are never touched. Runs once per game frame from the timer-pass hook. */
void f_80094b8c(void);
void f_80072b48(void);
void f_80072bac(void);
#define TV_MODEL 135u
#define TV_RANGE 2500
static uint32_t tv_obj;     /* the TV while it is an entrance this frame, else 0 */
static uint32_t tv_find(void) {
    int g = 0;
    for (uint32_t n = mem_r32(0x800C4C24u); n && g < 512; n = mem_r32(n + 4), g++) {
        uint32_t o = mem_r32(n + 8);
        if (o && mem_r16(o + 150) == TV_MODEL && mem_r32(o + 72) == 0x8004d0f0u) return o;
    }
    return 0;
}
static int tv_other_label(uint32_t tv) {   /* another entrance's label timer is running */
    int g = 0;
    for (uint32_t t = mem_r32(0x800C43B8u); t && g < 256; t = mem_r32(t), g++) {
        uint32_t obj = mem_r32(t + 16);
        if (obj && obj != tv && mem_r32(obj + 0x44) == 0x80049eecu) return 1;
    }
    return 0;
}
static void tv_frame(void) {
    tv_obj = 0;
    if (mem_r32(0x800C5678u) != 1) return;                    /* hub (Pickles' Home) only */
    uint32_t o = tv_find();
    if (!o) return;
    uint32_t save[32];
    memcpy(save, cpu.r, sizeof save);
    int on = 0;
    static int force = -1;                                     /* RUGRATS_TVFORCE=1: unlocked without the pieces (debug) */
    if (force < 0) force = getenv("RUGRATS_TVFORCE") != 0;
    if (opt.final_level) { cpu.r[31] = 0x80072bf0u; f_80094b8c(); on = cpu.r[2] == 12 || force; }
    uint32_t tmr = mem_r32(o + 156);
    int show = 0;
    if (on) {
        mem_w32(o + 84, 0x8004f78cu);
        mem_w8(o + 108, 7);
        mem_w8(o + 106, 0);
        mem_w32(o + 68, 0x80049eecu);
        tv_obj = o;
        const uint32_t P = 0x800E2B48u;
        double dx = (double)(int32_t)mem_r32(P + 24) - (int32_t)mem_r32(o + 24);
        double dz = (double)(int32_t)mem_r32(P + 32) - (int32_t)mem_r32(o + 32);
        show = dx * dx + dz * dz < (double)TV_RANGE * TV_RANGE && mem_r8(P + 59) == mem_r8(o + 59) && !tv_other_label(o);
    } else if (mem_r32(o + 84) == 0x8004f78cu) {               /* turned off / pieces gone: plain TV again */
        mem_w32(o + 84, 0);
        mem_w8(o + 108, 0);
    }
    if (show && !tmr) {
        cpu.r[4] = o; cpu.r[5] = 136; cpu.r[31] = 0x80072bf0u;
        f_80072b48();
        mem_w32(o + 156, cpu.r[2]);
    } else if (!show && tmr && mem_r32(o + 68) == 0x80049eecu) {
        cpu.r[4] = tmr; cpu.r[31] = 0x80072bf0u;
        f_80072bac();
        mem_w32(o + 156, 0);
    }
    memcpy(cpu.r, save, sizeof save);
}
/* ---- Bonus stage entrances in the hub (part of opt.hub_world, 2026-11-28, user) --------------------------------
   The game sends you to a bonus stage instead of the hub after a number of first-time level clears (80076d6c: count
   0x800C569A, 2nd clear -> db 20, 3rd -> 15, 5th -> 21 Touchdown Tommy, 7th -> 17 Gold Rush) and never again. Each
   finished level sets bit db in 0x800C56B0 (+0x38 of the progress block 0x800C5678). hubrooms.c puts Touchdown Tommy's
   chocolate milk bottle (object id 259, model bank 521, already in the hub's bank) on the family room floor with a
   spawn record that makes it an ordinary hub entrance to db 21 (record +66; the gate 8004689c lets db 21 through).
   Gold Rush (db 17): the silver coin pile from its ending cutscene (object 798) in the backyard, the same way.
   No More Cookies (db 20): the bowl of cookies from the kitchen table in Cookie Race / No More Cookies (object 67,
   model from DB13MOD) in the garage; matched by position too.
   Here, once per game frame: until bit 21 is set it is a plain bottle (obj+84 = 0 and obj+108 = 0: no Triangle, no
   label); once set, obj+84 = 8004f78c and obj+108 = 21. The label's difficulty line (db 21 = the green "Easy" case)
   reads "Bonus" for this object only (the "Easy" text's pointer is pointed at our own word on the game's stack,
   put back after the call). Only the hub's merged object file has the bottle, so Chuckie's Glasses (whose rooms
   it came from) and Touchdown Tommy are untouched. RUGRATS_BONUSFORCE=1 opens them without the clear (tests). */
int hubrooms_on(void);
void f_80049eec(void);
/* the label function with another word in place of a difficulty's (its USA text id) */
static void label_as(int text, const char *word) {
    const uint32_t ptr = 0x800BB4ECu + (uint32_t)text_id(text) * 4, was = mem_r32(ptr);
    const uint32_t sp = cpu.r[29], str = sp - 8;   /* under it the 16 bytes the callee may use of its caller's stack */
    for (int i = 0; i < 8; i++) mem_w8(str + (uint32_t)i, i < (int)strlen(word) ? (uint8_t)word[i] : 0);
    mem_w32(ptr, str);
    cpu.r[29] = sp - 24;
    f_80049eec();
    cpu.r[29] = sp;
    mem_w32(ptr, was);
}
/* hubrooms.c bonus[]; matched by x / z too, so only the spawned entrances are ever locked or relabelled */
static const struct { uint16_t id; uint8_t db; int32_t x, z; } bonus_ent[] = {
    { 259, 21, 35600, -6469 }, { 798, 17, 7216, 39404 }, { 67, 20, 49738, 12310 } };
static int bonus_is(uint32_t o) {
    for (size_t k = 0; k < sizeof bonus_ent / sizeof bonus_ent[0]; k++)
        if (mem_r16(o + 150) == bonus_ent[k].id && mem_r8(o + 108) == bonus_ent[k].db) return 1;
    return 0;
}
static void bonus_frame(void) {
    if (mem_r32(0x800C5678u) != 1 || !hubrooms_on()) return;
    static int force = -1;
    if (force < 0) force = getenv("RUGRATS_BONUSFORCE") != 0;
    const uint32_t done = mem_r32(0x800C56B0u);
    int g = 0;
    for (uint32_t n = mem_r32(0x800C4C24u); n && g < 512; n = mem_r32(n + 4), g++) {
        const uint32_t o = mem_r32(n + 8);
        if (!o) continue;
        for (size_t k = 0; k < sizeof bonus_ent / sizeof bonus_ent[0]; k++) {
            if (mem_r16(o + 150) != bonus_ent[k].id || mem_r32(o + 72) != 0x80049e18u) continue;
            if ((int32_t)mem_r32(o + 24) != bonus_ent[k].x || (int32_t)mem_r32(o + 32) != bonus_ent[k].z) continue;
            const int open = force || (done >> bonus_ent[k].db & 1);
            mem_w32(o + 84, open ? 0x8004f78cu : 0);
            mem_w32(o, mem_r32(o) & ~0x10000u);       /* object 259's own "can be picked up" bit: never carried */
            if (bonus_ent[k].id == 259 && (int32_t)mem_r32(o + 24) == 35600 && (int32_t)mem_r32(o + 32) == -6469 &&
                (int32_t)mem_r32(o + 28) == 204)
                mem_w32(o + 28, 448);                 /* states made by the first version: it floated at y 204 */
            mem_w8(o + 108, open ? bonus_ent[k].db : 0);
        }
    }
}
int rt_hook_80049eec(void) {
    static int inside;
    if (inside) return 0;
    if (!lbl_redraw && lbl_nfired < 16) lbl_fired[lbl_nfired++] = cpu.r[4];
    uint32_t o = cpu.r[4];
    if (o && mem_r32(0x800C5678u) == 1 && bonus_is(o)) {
        inside = 1;
        label_as(220, "Bonus");                                   /* "Easy" */
        inside = 0;
        return 1;
    }
    if (!o || o != tv_obj || mem_r8(o + 108) != 7) return 0;
    static const char *const word[] = { "Final", "Final", "Finale", "Finale", "Finale", "Final" };   /* by GAME_ */
    uint32_t jt = mem_r32(0x80013790u);
    mem_w32(0x80013790u, 0x80049fa8u);                          /* level 7 -> the red "Hard" case */
    inside = 1;
    label_as(221, word[REGION_LANG]);                           /* "Hard" */
    inside = 0;
    mem_w32(0x80013790u, jt);
    return 1;
}
int rt_hook_80050fd0(void) {
    if (lbl_redraw) { cpu.r[2] = 0; return 1; }
    return 0;
}
/* ---- timer callbacks get the time since they last fired --------------------------------------------------
   The timer pass 80072bf0 (list head gp+0x538; node +0 next, +8 period, +0xc countdown, both 4.12 s; +0x10 obj whose
   +0x44 is the callback) subtracts this frame's game seconds (gp+160) from each countdown and, when it runs out,
   calls the callback once (obj in a0; a negative return removes the timer via 80072af4 / 80072ac0). Callbacks that
   move things use this frame's ticks (gp+156) / seconds, which is right on a PS1 (the 1/30 s timers fire every game
   frame) but at 120 fps they fire on 1 frame in 4 and moved by a quarter: cookie bonus level, Angelica at ~1/4 of
   her speed (2026-11-07). This native copy of the pass is the original plus: each timer collects the ticks and
   seconds of the frames since it last fired, and its callback sees those totals in gp+156/160 (frame values put
   back afterwards). With one firing per frame (30 fps and below) that is exactly the frame's values, as before.
   RUGRATS_TIMERSTEP=0 = callbacks see the frame's values (old behaviour). */
void f_80072af4(void);
void f_80072ac0(void);
#define TM_MAX 128
static uint32_t tm_node[TM_MAX], tm_ticks[TM_MAX], tm_secs[TM_MAX], tm_n;

/* ---- smooth platform movers between their 1/30 s steps (2026-11-13, space station elevator) ------------------
   Timer callback 8004ee00(obj) is the generic mover (elevators, moving platforms): per axis i (x, y, z) it adds a FIXED
   step obj+184+2i (sign: obj+190 bit i) to the travel obj+168+2i and the position obj+24+4i while |travel| < limit
   obj+176+2i (moving out) or travel != 0 (moving back), flips the bit at the end, then 8004a34c(obj) re-files the
   object into the room it now sits in. It does not use ticks, so at 120 fps it moves 60 units on 1 frame in 4 and
   stands still on the other 3: Angelica's elevator jerked while the camera glided. The fire frames stay exactly the
   game's: before the callback runs, the partial offset below is taken back off the position. In between, the object
   is placed at base + delta * (time since the fire / period), where delta is what the last fire moved on that axis,
   only while the next fire would move it again (same travel test). Rides follow since the player stands on the
   object's position. RUGRATS_MOVERSMOOTH=0 = off (30 Hz steps, as before). */
#define MV_MAX 16
static uint32_t mv_obj[MV_MAX], mv_n;
static int32_t mv_base[MV_MAX][3], mv_delta[MV_MAX][3], mv_part[MV_MAX][3];
void f_8004a34c(void);
static int mv_find(uint32_t obj) {
    for (uint32_t i = 0; i < mv_n; i++) if (mv_obj[i] == obj) return (int)i;
    return -1;
}
static void mv_drop(int k) { mv_n--; if ((uint32_t)k != mv_n) { mv_obj[k] = mv_obj[mv_n];
    memcpy(mv_base[k], mv_base[mv_n], 12); memcpy(mv_delta[k], mv_delta[mv_n], 12); memcpy(mv_part[k], mv_part[mv_n], 12); } }
static void mv_place(int k, const int32_t part[3]) {   /* position = base + part, then re-file the room */
    const uint32_t obj = mv_obj[k];
    int ch = 0;
    for (int i = 0; i < 3; i++) {
        if (part[i] != mv_part[k][i]) ch = 1;
        mem_w32(obj + 24 + 4 * i, (uint32_t)(mv_base[k][i] + part[i]));
        mv_part[k][i] = part[i];
    }
    if (ch) { cpu.r[4] = obj; cpu.r[31] = 0x80072c64u; f_8004a34c(); }
}
static int mv_will_move(uint32_t obj, int i) {         /* the next 8004ee00 call moves axis i (its travel test) */
    const int16_t lim = (int16_t)mem_r16(obj + 176 + 2 * i), tr = (int16_t)mem_r16(obj + 168 + 2 * i);
    if (!lim) return 0;
    if (mem_r16(obj + 190) & (1u << i)) { int a = tr < 0 ? -tr : tr, l = lim < 0 ? -lim : lim; return a < l; }
    return tr != 0;
}
/* ---- smooth timer-driven characters between their 1/30 s updates (2026-11-14, Chuckie following Tommy) --------
   Companions (Chuckie: callback 80084084) run their whole update, movement and animation, inside a 1/30 s timer
   callback, which calls the character update 8005a068 -> anim update 80056834(obj). At 144 fps that fires on 1 frame
   in 4-5, so the pose and the position stepped at 30 Hz with uneven 4/5 spacing while the player moved every frame.
   A timer object whose callback called 80056834 on itself is tracked here (cs_*). Only what is DRAWN changes; the game
   never sees the in-between values:
   - Pose: on frames between fires, the timer pass copies the anim channels (obj+0xa4..0xe8) and the pose block
     (obj+0x600..0xc00; bones ~0x6d8..0x914), runs 80056834 with the ticks since the last fire (the pose the next fire
     will have reached at this moment), keeps the result in cs_vis and writes the game's bytes straight back. The RAM
     diff of an extra 80056834 call touched only those ranges.
   - Position: interpolated along the real path, one step behind: base = position after the last fire, delta = what
     that fire moved; drawn at base - delta * (1 - ticks since the fire / that fire's ticks). (Extrapolating overshot:
     Chuckie's path zig-zags in z from one 30 Hz step to the next.)
   - Heading: the yaw obj+0x24 (s16, 4096 = 360; what the draw reads) is interpolated the same way (turns over 90
     degrees in one step stay snaps). Chuckie swings ~+-30 degrees around his target heading on every step.
   - The object draws 80031b84 / 8003205c swap cs_vis + the offset in around the call, only on the frame the timer
     pass computed them, and swap back after (byte by byte, only where memory still holds the swapped-in value).
   RUGRATS_AISMOOTH=0 = off. */
#define CS_MAX 8
#define CS_A0 0xa4
#define CS_A1 0x100
#define CS_B0 0x600
#define CS_B1 0xc00
#define CS_LEN ((CS_A1 - CS_A0) + (CS_B1 - CS_B0))
static uint32_t cs_obj[CS_MAX], cs_cb[CS_MAX], cs_n;
static uint8_t cs_true[CS_MAX][CS_LEN], cs_vis[CS_MAX][CS_LEN], cs_pose[CS_MAX];
static int32_t cs_delta[CS_MAX][3], cs_part[CS_MAX][3], cs_fticks[CS_MAX];
static int32_t cs_dyaw[CS_MAX], cs_vyaw[CS_MAX];   /* heading obj+0x24 (4096 = 360): last fire's turn, drawn yaw */
static uint32_t cs_stamp[CS_MAX];               /* present_count + 1 of the timer pass that computed cs_vis / cs_part */
static uint16_t cs_yaw_save, cs_yaw_vis; static int cs_yaw_on;
static uint32_t cs_watch, cs_seen, cs_inside;   /* set by rt_hook_80056834 while a timer callback runs */
void f_80056834(void);
static uint32_t cs_addr(uint32_t obj, int j) {
    return obj + (j < CS_A1 - CS_A0 ? (uint32_t)(CS_A0 + j) : (uint32_t)(CS_B0 + j - (CS_A1 - CS_A0)));
}
static int cs_find(uint32_t obj) {
    for (uint32_t i = 0; i < cs_n; i++) if (cs_obj[i] == obj) return (int)i;
    return -1;
}
static void cs_drop(int k) {
    cs_n--;
    if ((uint32_t)k == cs_n) return;
    cs_obj[k] = cs_obj[cs_n]; cs_cb[k] = cs_cb[cs_n]; cs_pose[k] = cs_pose[cs_n]; cs_fticks[k] = cs_fticks[cs_n];
    cs_dyaw[k] = cs_dyaw[cs_n]; cs_vyaw[k] = cs_vyaw[cs_n];
    cs_stamp[k] = cs_stamp[cs_n];
    memcpy(cs_true[k], cs_true[cs_n], CS_LEN); memcpy(cs_vis[k], cs_vis[cs_n], CS_LEN);
    memcpy(cs_delta[k], cs_delta[cs_n], 12); memcpy(cs_part[k], cs_part[cs_n], 12);
}
/* timer pass, every frame for a tracked object: at = ticks since its last fire (0 on the fire frame) */
static void cs_compute(int k, uint32_t at, int pose) {
    const uint32_t obj = cs_obj[k];
    cs_pose[k] = 0;
    if (pose) {
        const uint32_t gp = 0x800C3E80u, t = mem_r32(gp + 156);
        for (int j = 0; j < CS_LEN; j++) cs_true[k][j] = mem_r8(cs_addr(obj, j));
        mem_w32(gp + 156, at);
        cs_inside = 1;
        cpu.r[4] = obj; cpu.r[31] = 0x80072c64u;
        f_80056834();
        cs_inside = 0;
        mem_w32(gp + 156, t);
        for (int j = 0; j < CS_LEN; j++) {
            const uint32_t a = cs_addr(obj, j);
            cs_vis[k][j] = mem_r8(a);
            mem_w8(a, cs_true[k][j]);
        }
        cs_pose[k] = 1;
    }
    const int32_t ft = cs_fticks[k];
    int32_t f = ft > 0 ? (int32_t)at : 0;
    if (f > ft) f = ft;
    for (int i = 0; i < 3; i++)
        cs_part[k][i] = ft > 0 ? (int32_t)((int64_t)cs_delta[k][i] * (f - ft) / ft) : 0;
    cs_vyaw[k] = (int16_t)mem_r16(obj + 0x24) + (ft > 0 ? cs_dyaw[k] * (f - ft) / ft : 0);
    cs_stamp[k] = present_count + 1;
}
static int cs_draw_on(uint32_t obj) {
    const int k = cs_find(obj);
    if (k < 0 || cs_stamp[k] != present_count + 1) return -1;
    static int lg = -1;
    if (lg < 0) lg = getenv("RUGRATS_AISMOOTHLOG") != NULL;
    if (lg) rt_logf("aismooth f%u obj %08x ra %08x pose %d part %d %d %d\n", present_count, obj, cpu.r[31], cs_pose[k],
                    cs_part[k][0], cs_part[k][1], cs_part[k][2]);
    if (cs_pose[k])
        for (int j = 0; j < CS_LEN; j++) {
            const uint32_t a = cs_addr(obj, j);
            if (mem_r8(a) == cs_true[k][j]) mem_w8(a, cs_vis[k][j]);
        }
    for (int i = 0; i < 3; i++) if (cs_part[k][i]) mem_w32(obj + 24 + 4 * i, mem_r32(obj + 24 + 4 * i) + (uint32_t)cs_part[k][i]);
    /* heading: the draw builds the rotation from the yaw at obj+0x24 (s16, 4096 = 360; the matrix at obj+4 is not
       what it reads: swapping that alone changed nothing) */
    cs_yaw_on = 0;
    if (cs_vyaw[k] != (int16_t)mem_r16(obj + 0x24)) {
        cs_yaw_save = mem_r16(obj + 0x24); cs_yaw_vis = (uint16_t)cs_vyaw[k];
        mem_w16(obj + 0x24, cs_yaw_vis); cs_yaw_on = 1;
    }
    return k;
}
static void cs_draw_off(int k) {
    const uint32_t obj = cs_obj[k];
    if (cs_yaw_on && mem_r16(obj + 0x24) == cs_yaw_vis) mem_w16(obj + 0x24, cs_yaw_save);
    cs_yaw_on = 0;
    if (cs_pose[k])
        for (int j = 0; j < CS_LEN; j++) {
            const uint32_t a = cs_addr(obj, j);
            if (mem_r8(a) == cs_vis[k][j]) mem_w8(a, cs_true[k][j]);
        }
    for (int i = 0; i < 3; i++) if (cs_part[k][i]) mem_w32(obj + 24 + 4 * i, mem_r32(obj + 24 + 4 * i) - (uint32_t)cs_part[k][i]);
}
int rt_hook_80056834(void) {
    if (cs_watch && !cs_inside && cpu.r[4] == cs_watch) cs_seen = 1;
    return 0;
}

static void timer_pass(void) {
    static int on = -1, mvs = -1, css = -1;
    if (css < 0) { const char *e = getenv("RUGRATS_AISMOOTH"); css = e ? atoi(e) != 0 : 1; }
    if (on < 0) { const char *e = getenv("RUGRATS_TIMERSTEP"); on = e ? atoi(e) != 0 : 1; }
    if (mvs < 0) { const char *e = getenv("RUGRATS_MOVERSMOOTH"); mvs = e ? atoi(e) != 0 : 1; }
    const uint32_t gp = 0x800C3E80u;
    uint32_t ticks = mem_r32(gp + 156), secs = mem_r32(gp + 160);
    uint32_t keep_n = 0, keep_node[TM_MAX], keep_t[TM_MAX], keep_s[TM_MAX];
    uint32_t save[32];
    memcpy(save, cpu.r, sizeof save);
    int guard = 0;
    for (uint32_t node = mem_r32(gp + 0x538); node && guard < 4096; guard++) {
        uint32_t next = mem_r32(node);
        int32_t cd = (int32_t)(mem_r32(node + 0xc) - secs);
        mem_w32(node + 0xc, (uint32_t)cd);
        uint32_t at = ticks, as = secs;      /* time since this timer last fired, this frame included */
        for (uint32_t i = 0; i < tm_n; i++)
            if (tm_node[i] == node) { at += tm_ticks[i]; as += tm_secs[i]; break; }
        if (cd > 0) {
            if (keep_n < TM_MAX) { keep_node[keep_n] = node; keep_t[keep_n] = at; keep_s[keep_n] = as; keep_n++; }
            const uint32_t o = mem_r32(node + 0x10);
            if (css && o) { const int c = cs_find(o); if (c >= 0) cs_compute(c, at, 1); }
            const int k = (mvs && o && mem_r32(o + 0x44) == 0x8004ee00u) ? mv_find(o) : -1;
            if (k >= 0) {   /* between fires: the fraction of the coming step */
                const int32_t per = (int32_t)mem_r32(node + 8);
                int32_t part[3];
                for (int i = 0; i < 3; i++) {
                    int64_t p = per > 0 ? (int64_t)mv_delta[k][i] * (int64_t)as / per : 0;
                    if (p > 0 && p > mv_delta[k][i]) p = mv_delta[k][i];
                    if (p < 0 && p < mv_delta[k][i]) p = mv_delta[k][i];
                    part[i] = (int32_t)p;
                }
                mv_place(k, part);
            }
            node = next;
            continue;
        }
        int32_t period = (int32_t)mem_r32(node + 8);
        int g2 = 0;
        do { cd += period; mem_w32(node + 0xc, (uint32_t)cd); } while (cd <= 0 && ++g2 < 100000);
        uint32_t obj = mem_r32(node + 0x10), cb = obj ? mem_r32(obj + 0x44) : 0;
        const int mover = mvs && cb == 0x8004ee00u;
        int16_t tr0[3] = {0, 0, 0};
        if (mover) {    /* fire frame: take the partial offset back off, the game's step then runs unchanged */
            int k = mv_find(obj);
            if (k >= 0) {
                const int32_t z[3] = {0, 0, 0};
                for (int i = 0; i < 3; i++)   /* the game may have moved it itself meanwhile: keep that */
                    mv_base[k][i] = (int32_t)mem_r32(obj + 24 + 4 * i) - mv_part[k][i];
                mv_place(k, z);
            }
            for (int i = 0; i < 3; i++) tr0[i] = (int16_t)mem_r16(obj + 168 + 2 * i);
        }
        if (cb) {
            static int tlog = -1;
            if (tlog < 0) tlog = getenv("RUGRATS_TIMERLOG") != NULL;
            if (tlog) rt_logf("timer f%u node %08x obj %08x cb %08x period %d ticks %u\n", present_count, node, obj, cb,
                              period, at);
            int c = css ? cs_find(obj) : -1;
            int32_t p0[3];
            const int16_t yaw0 = obj ? (int16_t)mem_r16(obj + 0x24) : 0;
            for (int i = 0; i < 3; i++) p0[i] = (int32_t)mem_r32(obj + 24 + 4 * i);
            cs_watch = css ? obj : 0; cs_seen = 0;
            if (on) { mem_w32(gp + 156, at); mem_w32(gp + 160, as); }
            cpu.r[4] = obj;
            cpu.r[31] = 0x80072c64u;
            rt_dispatch(cb);
            mem_w32(gp + 156, ticks); mem_w32(gp + 160, secs);
            cs_watch = 0;
            if (css) {
                if (cs_seen && (int32_t)cpu.r[2] >= 0) {
                    if (c < 0 && cs_n < CS_MAX) { c = (int)cs_n++; cs_obj[c] = obj; }
                    if (c >= 0) {
                        cs_cb[c] = cb; cs_fticks[c] = (int32_t)at;
                        for (int i = 0; i < 3; i++) {
                            int32_t d = (int32_t)mem_r32(obj + 24 + 4 * i) - p0[i];
                            cs_delta[c][i] = (d > 1024 || d < -1024) ? 0 : d;   /* teleports are not motion */
                        }
                        int32_t dy = ((int16_t)mem_r16(obj + 0x24) - yaw0) & 4095;
                        if (dy >= 2048) dy -= 4096;
                        cs_dyaw[c] = (dy > 1024 || dy < -1024) ? 0 : dy;   /* snap turns stay snaps */
                        cs_compute(c, 0, 0);   /* fire frame: drawn at the previous fire's position */
                    }
                } else if (c >= 0) cs_drop(c);
            }
            if (mover) {
                int k = mv_find(obj), any = 0;
                int32_t d[3];
                for (int i = 0; i < 3; i++) {
                    d[i] = (int16_t)((int16_t)mem_r16(obj + 168 + 2 * i) - tr0[i]);
                    if (d[i] && !mv_will_move(obj, i)) d[i] = 0;
                    any |= d[i] != 0;
                }
                if ((int32_t)cpu.r[2] < 0 || !any) { if (k >= 0) mv_drop(k); }
                else {
                    if (k < 0 && mv_n < MV_MAX) { k = (int)mv_n++; mv_obj[k] = obj; }
                    if (k >= 0) {
                        for (int i = 0; i < 3; i++) {
                            mv_base[k][i] = (int32_t)mem_r32(obj + 24 + 4 * i); mv_delta[k][i] = d[i]; mv_part[k][i] = 0;
                        }
                    }
                }
            }
            if ((int32_t)cpu.r[2] < 0) {
                cpu.r[4] = node; cpu.r[31] = 0x80072c74u; f_80072af4();
                cpu.r[4] = node; cpu.r[31] = 0x80072c7cu; f_80072ac0();
            }
        }
        node = next;
    }
    tm_n = keep_n;
    memcpy(tm_node, keep_node, keep_n * 4); memcpy(tm_ticks, keep_t, keep_n * 4); memcpy(tm_secs, keep_s, keep_n * 4);
    for (uint32_t k = 0; k < mv_n;) {   /* forget movers whose timer is gone (level change, removed elsewhere) */
        int alive = 0, g = 0;
        for (uint32_t nd = mem_r32(gp + 0x538); nd && g < 4096; g++, nd = mem_r32(nd))
            if (mem_r32(nd + 0x10) == mv_obj[k] && mem_r32(mv_obj[k] + 0x44) == 0x8004ee00u) { alive = 1; break; }
        if (alive) k++; else mv_drop((int)k);
    }
    for (uint32_t k = 0; k < cs_n;) {   /* forget characters whose timer is gone */
        int alive = 0, g = 0;
        for (uint32_t nd = mem_r32(gp + 0x538); nd && g < 4096; g++, nd = mem_r32(nd))
            if (mem_r32(nd + 0x10) == cs_obj[k] && mem_r32(cs_obj[k] + 0x44) == cs_cb[k]) { alive = 1; break; }
        if (alive) k++; else cs_drop((int)k);
    }
    memcpy(cpu.r, save, sizeof save);
}
void hooks_timer_state(StateIO *s) {
    st_prefix(s, "timer");
    ST(s, tm_node); ST(s, tm_ticks); ST(s, tm_secs); ST(s, tm_n);
    ST(s, mv_obj); ST(s, mv_n); ST(s, mv_base); ST(s, mv_delta); ST(s, mv_part);
    ST(s, cs_obj); ST(s, cs_n); ST(s, cs_cb); ST(s, cs_delta); ST(s, cs_fticks); ST(s, cs_dyaw);   /* cs_vis is per frame: not saved */
}

/* Arrow over a character's head (cookie bonus level and others): 80031a28(obj) picks its colour by the game's frame
   counter (0x800C3F24, +1 per game frame): counter % 10 < 5 -> bright (0xd0) else normal (0x80), i.e. 5 frames each.
   PS1 (30 fps): 3 blinks per second; 120 fps: 12. The draw gets a 30 Hz real-time counter instead (vblanks / 2) and
   the real counter is put back after. Only above 30 fps with the real-time step; RUGRATS_BLINK=0 = old behaviour. */
void f_80031a28(void);
int rt_hook_80031a28(void) {
    static int inside, on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_BLINK"); on = e ? atoi(e) != 0 : 1; }
    if (inside || !on || !opt.fixed_timestep || PRESENT_FPS <= 30) return 0;
    uint32_t fc = mem_r32(0x800C3F24u);
    mem_w32(0x800C3F24u, hooks_frame() / 2);
    inside = 1;
    f_80031a28();
    inside = 0;
    mem_w32(0x800C3F24u, fc);
    return 1;
}

/* Proximity checker 80072d38(full): full != 0 checks every object on the list (head 0x800C4C20/gp+0xda4) and calls
   obj+0x48 for those in range; full == 0 (once per game frame from the level loops) steps through the list 5 objects
   at a time and calls obj+0x48 (player came in range) / obj+0x4c (player left) on each check. A door's "left"
   callback 8004d0b0 plays the closing sound 0x47 and is called again on every re-check until the door has shut, so at
   high fps the sound stacked up: 2 plays at 30 fps (PCSX-Redux: 2), 3 at 60, 5 at 120, 6 at 144. The incremental pass
   now runs at the PS1's 30 Hz game rate: once per 10 ticks of game time (remainder carried, at most one pass per frame;
   only with realtime_step on). RUGRATS_PROXRATE=0 = every frame (old), RUGRATS_SFXLOG shows the 0x47 calls. */
int rt_hook_80072d38(void) {
    static int on = -1, acc;
    if (on < 0) { const char *e = getenv("RUGRATS_PROXRATE"); on = e ? atoi(e) != 0 : 1; }
    if (!on || !opt.fixed_timestep || (cpu.r[4] & 0xff)) return 0;
    acc += (int32_t)mem_r32(0x800C3F1Cu);           /* gp+156: ticks this game frame */
    if (acc < 10) return 1;                         /* skip this frame's pass */
    acc -= 10;
    if (acc > 10) acc = 10;
    return 0;
}
static void egg_lamp_frame(void);
int rt_hook_80072bf0(void) {
    if (!lbl_inside) { tv_frame(); bonus_frame(); }   /* TV to Final Level, bonus entrances: once per game frame */
    if (!lbl_inside) egg_toys_frame();   /* Egg Hunt Toys */
    if (!lbl_inside) egg_lamp_frame();   /* Egg Hunt Fixes: kitchen lamp, wall cupboards */
    if (!lbl_inside) { void eggrival_frame(void); eggrival_frame(); }   /* Angelica in Egg Hunt (eggrival.c) */
    if (!lbl_inside) { void hooks_hubblock_frame(void); hooks_hubblock_frame(); }   /* Hub World Enhancements: alphabet block */
    if (!lbl_inside) { void hooks_gate_frame(void); hooks_gate_frame(); }   /* Hub World Enhancements: baby gate */
    if (!lbl_inside) { void hooks_grandpa_frame(void); hooks_grandpa_frame(); }   /* Hub World Enhancements: Grandpa asleep */
    if (!lbl_inside) { void hooks_didi_frame(void); hooks_didi_frame(); }       /* Hub World Enhancements: DiDi at the sink, Stu at the computer */
    if (!lbl_inside) { void posefile_frame(void); posefile_frame(); }   /* Pose Kit preview (posefile.c), after the posed parents */
    if (!lbl_inside) { void hooks_objmove_frame(void); hooks_objmove_frame(); }
    if (!lbl_inside) { void hooks_night_frame(void); hooks_night_frame(); void hooks_leaf_frame(void); hooks_leaf_frame();
                       void hooks_sky_rooms_log(void); hooks_sky_rooms_log();
                       void hooks_garage_sky(void); hooks_garage_sky();
                       void hooks_ltbl_doghouse(void); hooks_ltbl_doghouse(); void hooks_flowers(void); hooks_flowers(); }   /* "Let There Be Light" Fixes (furniture) */
    if (lbl_inside || !opt.fixed_timestep) return 0;
    lbl_inside = 1;
    lbl_nfired = 0;
    timer_pass();           /* the original timer pass, callbacks with the time since they last fired */
    lbl_inside = 0;
    if (getenv("RUGRATS_LABEL_FLICKER")) return 1;
    uint32_t save[32];
    memcpy(save, cpu.r, sizeof save);
    int guard = 0;
    for (uint32_t t = mem_r32(0x800C43B8u); t && guard < 256; t = mem_r32(t), guard++) {   /* head = gp+1336 */
        uint32_t obj = mem_r32(t + 16);
        if (!obj || mem_r32(obj + 0x44) != 0x80049eecu) continue;
        int fired = 0;
        for (int i = 0; i < lbl_nfired; i++) fired |= lbl_fired[i] == obj;
        if (fired) continue;
        lbl_redraw = 1;
        cpu.r[4] = obj;
        cpu.r[31] = save[31];
        f_80049eec();
        lbl_redraw = 0;
    }
    memcpy(cpu.r, save, sizeof save);
    return 1;
}


/* Depth check (opt.depthfix, see gpu.c exec_poly): the game sorts room polygons by their farthest corner, so a big
   room face near the camera (a shelf top seen from above) can sort behind a world object that is actually behind it,
   and the object paints over it (the Reptar box through the toy-store shelf, 2026-11-08; same on a PS1, the
   right-stick camera's views just show it more). These wrappers tell the GTE which kind of geometry it projects:
   80010e14 = room geometry renderer (from 80033818), 80031b84 / 8003205c = world object draws (both end in the
   model renderer 80010000). HUD / menu models (8003f934 etc.) stay DCLS_NONE and are never depth tested. */
int gte_dcls = DCLS_NONE;
uint32_t gte_backface_frame = ~0u;   /* eye over the wall (rt_hook_80033278): room back faces drawn this frame */

/* Gap colour (2026-11-14, user: hedge maze seen from above). Some walls have no top polygon (hedge tops between
   two corridors), so looking down over them shows the frame's background clear (gpu.c exec_fill, full-screen fill;
   Grandpa's Teeth: 285078 = brown 120,80,40) as a thin band. In frames where the eye is over the wall (this or the
   previous frame: the clear comes before the room traversal) that fill takes the level's gap colour instead, a
   shade of its walls. Levels not in the table keep the game's colour. Colours 0xBBGGRR like GP0.
   RUGRATS_GAPCOLOR=<rrggbb> = that colour in every level, RUGRATS_GAPCOLOR=0 = off. */
static const struct { int db; uint32_t bgr; } gap[] = {   /* also the levels that get room back faces */
    { 2, 0x184018 },   /* Grandpa's Teeth (hedge maze): hedge shadow green 24,64,24 */
};
static int hooks_gap_level(void) {
    const int db = (int32_t)mem_r32(0x800C5678u);
    for (size_t i = 0; i < sizeof gap / sizeof gap[0]; i++)
        if (gap[i].db == db) return 1;
    return 0;
}
/* Levels that draw room / prop back faces (gte.c NCLIP) without being in the gap table: Reptar 2010 (db 7, user
   2026-11-14: "keep the buildings on"; the facades have no backs or roofs, seen from the high stick camera). */
static int hooks_backface_level(void) {
    static const int bf_levels[] = { 7 };
    if (hooks_gap_level()) return 1;
    const int db = (int32_t)mem_r32(0x800C5678u);
    for (size_t i = 0; i < sizeof bf_levels / sizeof bf_levels[0]; i++)
        if (bf_levels[i] == db) return 1;
    return 0;
}
uint32_t hooks_gap_fill(uint32_t col) {
    static int ov = -2; static uint32_t ovc;
    if (ov == -2) {
        const char *e = getenv("RUGRATS_GAPCOLOR");
        ov = -1;
        if (e && !strcmp(e, "0")) ov = 0;
        else if (e && *e) { unsigned v = (unsigned)strtoul(e, NULL, 16); ov = 1; ovc = (v >> 16 & 255) | (v & 0xff00) | (v & 255) << 16; }
    }
    if (!ov) return col;
    /* Out-of-bounds colour (2026-11-14, user): clear colours that show past the level edge over the hedges, swapped
       in every frame (keyed by the original colour, so the backyard sky of the same level is untouched).
       RUGRATS_GAPCOLOR=0 = off. */
    static const struct { int db; uint32_t from, to; } oob[] = {
        { 2, 0x3b0513, 0x102810 },   /* Grandpa's Teeth maze, night purple 19,5,59 -> tree canopy green 16,40,16 */
        { 7, 0x000100, 0x3a1c1c },   /* Reptar 2010, black 0,1,0 (missing roofs, past the edge) -> building blue 28,28,58 */
    };
    if (ov < 0) {
        const int db = (int32_t)mem_r32(0x800C5678u);
        for (size_t i = 0; i < sizeof oob / sizeof oob[0]; i++)
            if (oob[i].db == db && oob[i].from == col) return oob[i].to;
    }
    if (ow_over_frame == ~0u || present_count - ow_over_frame > 1) return col;
    if (ov == 1) return ovc;
    const int db = (int32_t)mem_r32(0x800C5678u);
    for (size_t i = 0; i < sizeof gap / sizeof gap[0]; i++)
        if (gap[i].db == db) return gap[i].bgr;
    return col;
}
/* Characters stay in front of props behind them (part of opt.objsort; gpu.c OID_ACTOR). The scene renderer 80033818
   draws each room's objects from two lists: room+0x48 = props (draw calls return to 80033a10) and room+0x4c = the
   moving characters, player included (return to 80033a7c). Each face is depth-sorted on its own, so a big prop face
   (a tall curtain whose top is near the camera) can sort in front of a character standing in front of it and cut a
   piece out of him (Tommy's head, 2026-11-09). While the player object is drawn, its model ids carry OID_ACTOR;
   props that never move carry OID_STATIC, and their faces clearly behind a player pixel are hidden (gpu.c
   exec_poly; not faces seen from above: the game draws shadows and floors like the toy store soap over a
   character's feet on purpose). Props that move (the lazy tongs Tommy carries, vehicles, thrown things) keep the
   game's order, also while they rest: a prop counts as fixed after ACTOR_STILL draws with the words at
   obj+0x10..0x3f unchanged, and never again once they changed (forgotten when it was not drawn for 5 s).
   Other characters (pie gallery clerks next to the stands) are left alone.
   RUGRATS_ACTORFRONT=0 off, 1 (default), 2 = every character, every prop and every face (the first try; debug). */
#define ACTOR_LIST_RA 0x80033a7cu
#define ACTOR_STILL 10
unsigned gte_oid_bits;
unsigned gte_oid_fixed;
int gte_obj_backface;
int hooks_actor_front(void) {
    static int m = -1;
    if (m < 0) { const char *e = getenv("RUGRATS_ACTORFRONT"); m = e ? atoi(e) : 1; }
    return opt.objsort ? m : 0;
}
static int prop_still(uint32_t obj) {
    static struct { uint32_t obj, sum, seen; int n, moved; } t[256];
    uint32_t sum = 0;
    for (uint32_t o = 0x10; o < 0x40; o += 4) sum = sum * 31u + mem_r32(obj + o);
    const unsigned i = (obj >> 2) * 2654435761u >> 24;
    const uint32_t now = hooks_frame();
    if (t[i].obj != obj || now - t[i].seen > 300) { t[i].obj = obj; t[i].sum = sum; t[i].n = 0; t[i].moved = 0; }
    t[i].seen = now;
    if (t[i].sum != sum) { t[i].sum = sum; t[i].moved = 1; }
    if (t[i].moved) return 0;
    if (t[i].n < ACTOR_STILL) t[i].n++;
    return t[i].n >= ACTOR_STILL;
}
/* Flashlight in Tommy's hand (Let There Be Light, 2026-12-15, user: slivers of the barrel were missing and his diaper
   showed through). Nothing was missing: the flashlight is part of the hand mesh (skeleton slot 5), and the game sorts
   each face by its average depth, so a diaper face could be drawn over a long barrel face that is nearer at that
   spot. The same-model sort fix did not apply, each body part being its own model. While he holds it, his parts share
   the model id OID_FLASH (gte.c never hashes to it), with the usual object gap.
   (Only the hand and the hips was tried: his belly still cut into the barrel.) RUGRATS_FLASHSORT=0 = off. */
static int flash_sort(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_FLASHSORT"); on = e ? atoi(e) != 0 : 1; }
    return on && flash_held();
}
static int flash_held(void) {
    if (mem_r32(0x800C5678u) != 12) return 0;
    const uint32_t held = mem_r32(RCAM_PLAYER + 0x1f0);
    if (held >> 24 != 0x80 || mem_r32(held + 0x40) || !mem_r32(held + 0x88)) return 0;   /* no draw routine = the flashlight */
    return 1;
}
static int dcls_run(void (*fn)(void), int *inside, int cls) {
    if (*inside || !opt.depthfix) return 0;
    int prev = gte_dcls;
    const unsigned prev_bits = gte_oid_bits;
    const int prev_bf = gte_obj_backface;
    const unsigned prev_fixed = gte_oid_fixed;
    *inside = 1; gte_dcls = cls;
    if (cls == DCLS_OBJ) {
        const int m = hooks_actor_front();
        const int actor = m == 2 ? cpu.r[31] == ACTOR_LIST_RA : cpu.r[4] == RCAM_PLAYER;
        /* prop that has not moved (prop list, not the player): also the only kind the occlusion test may skip */
        const int still = cpu.r[31] != ACTOR_LIST_RA && cpu.r[4] != RCAM_PLAYER ? prop_still(cpu.r[4]) : 0;
        occl_still_obj = still ? cpu.r[4] : 0;
        gte_oid_bits = !m ? 0 : actor ? OID_ACTOR : cpu.r[31] == ACTOR_LIST_RA ? 0 : (m == 2 || still) ? OID_STATIC : 0;
        /* Posed parents (Hub World Enhancements: Grandpa, DiDi, Stu, 2026-11-26, user: Stu's thigh and shin polygons
           flickered while the camera turned). Each bone has its own model id (the GTE hashes the matrix in use), so the
           same-model sort fix never applied between the bent thigh, knee and shin faces and the game's per-face order,
           which changes with the camera, decided. Now every point of such a character gets one id, so his own faces
           hide those clearly behind them; other models keep the game's order (a first try that marked him a still prop
           drew his thigh over the crate's near side). RUGRATS_POSEDSORT=0 = off. */
        { int hooks_posed_obj(uint32_t obj);
          const int pk = m && !actor && cpu.r[31] == ACTOR_LIST_RA ? hooks_posed_obj(cpu.r[4]) : 0;
          gte_oid_fixed = pk ? 4092u + (unsigned)pk : 0;   /* 4093..4095: gpu.c gives them their own small gap */
          if (m && cpu.r[4] == RCAM_PLAYER && flash_sort()) gte_oid_fixed = OID_FLASH;
          /* and they are characters: still props (Stu's crate) drawn after them are hidden behind their pixels, as
             behind the player (2026-11-28, user: the crate showed through Stu's back and seat from a close camera
             behind him; the game's sort drew the crate top after him). RUGRATS_POSEDACTOR=0 = off. */
          /* Stu's crate: the game's sort drew its top after Stu, over his back and seat (2026-11-28, user, close camera
             behind him). Its faces get OID_GLASS = hidden behind any stored model pixel clearly nearer (true depth
             order against every model). Marking Stu a character (OID_ACTOR) instead hatched his own and Grandpa's
             faces. RUGRATS_BOXBEHIND=0 = off. */
          extern uint32_t stu_box_obj;
          static int bb = -1;
          if (bb < 0) { const char *e = getenv("RUGRATS_BOXBEHIND"); bb = e ? atoi(e) != 0 : 1; }
          /* It also gets the fixed model id 4091: Stu's legs (4092) drawn after it are hidden where it is nearer by
             true depth (gpu.c POSED_CRATE_GAP; 2026-11-28, user: his shins hanging in front of the crate drew over
             its near side from a camera behind him). RUGRATS_LEGCRATE=0 = off. */
          static int lc = -1;
          if (lc < 0) { const char *e = getenv("RUGRATS_LEGCRATE"); lc = e ? atoi(e) != 0 : 1; }
          if (stu_box_obj && cpu.r[4] == stu_box_obj && cpu.r[31] != ACTOR_LIST_RA && mem_r32(0x800C5678u) == 1) {
              if (bb) gte_oid_bits |= OID_GLASS;
              if (lc) gte_oid_fixed = 4091u;
          }
          /* and Stu himself the same way (2026-11-28, user: turning the camera left, pieces of his shorts drew over the
             crate and vanished again: the seat dips into the crate top, and faces the game sorted after the crate were
             never tested against it). Both now meet along their true intersection. RUGRATS_STUBEHIND=0 = off. */
          static int sbh = -1;
          if (sbh < 0) { const char *e = getenv("RUGRATS_STUBEHIND"); sbh = e ? atoi(e) != 0 : 0; }
          if (sbh && pk == 1) gte_oid_bits |= OID_GLASS; }
        /* Tree backs (2026-11-14, user, hedge maze): props (the prop list, not characters) get their back faces drawn
           in the gap-table levels, so flat tree cards seen from behind stay. RUGRATS_TREEBACK=0 = off. */
        static int tb = -1;
        if (tb < 0) { const char *e = getenv("RUGRATS_TREEBACK"); tb = e ? atoi(e) != 0 : 1; }
        gte_obj_backface = tb && cpu.r[31] != ACTOR_LIST_RA && cpu.r[4] != RCAM_PLAYER &&
                           (hooks_gap_level() || (hooks_backface_level() && gte_backface_frame == present_count));
        { static int sb = -1; if (sb < 0) { const char *e = getenv("RUGRATS_STUBACK"); sb = e ? atoi(e) : 0; }
          if (sb && gte_oid_fixed == 4093u) gte_obj_backface = 1; }
    }
    fn();                                   /* the original */
    *inside = 0; gte_dcls = prev; gte_oid_bits = prev_bits; gte_obj_backface = prev_bf; gte_oid_fixed = prev_fixed;
    if (cls == DCLS_OBJ) occl_still_obj = 0;
    return 1;
}
void f_80010e14(void);
void f_80031b84(void);
void f_8003205c(void);
int rt_hook_80010e14(void) { static int in; return dcls_run(f_80010e14, &in, DCLS_ROOM); }
static int obj_draw(void (*fn)(void), int *in, int cls) {   /* object draw + smoothed characters (cs_*) */
    if (*in) return 0;
    const int k = cs_n ? cs_draw_on(cpu.r[4]) : -1;
    if (k < 0) return dcls_run(fn, in, cls);
    if (!dcls_run(fn, in, cls)) { *in = 1; fn(); *in = 0; }
    cs_draw_off(k);
    return 1;
}
/* Back-to-back signs (2026-11-14, user: Reptar 2010 "L&K" sign mirrored at the middle). The sign is TWO objects,
   front and back, placed ~33 units apart and facing opposite ways; each model is a flat panel whose faces are all
   double-sided (face +0 bit 0: the mesh code skips NCLIP), so both panels are drawn from either side and the
   ordering table decides which one ends up on top: the lower half showed the mirrored back panel (same with the CPU
   renderer and every depth fix off: game data / original behaviour).
   Model draw 80010000(model) from the object draw (ra 80031d18, s0 = object): +0x10 vertex count, +0x14 vertices
   (8 bytes: x, y, z shorts), +0x1c face groups (word: type low 16, count high 16; type 0xff ends): 0x34 / 0x24 tri
   0x18 bytes, 0x30 / 0x20 tri 0xc, 0x3c / 0x2c quad 0x18, 0x28 / 0x38 quad 0xc; face +4 = vertex indices (bytes).
   Each model is checked once: "panel" = every face double-sided and every vertex on one plane. A panel object with
   another panel object of the same size within PAIR_DIST (world position obj+0x18/1c/20, seen this or last frame)
   is drawn one-sided: faces with screen area <= 0 (the game's NCLIP rule) are skipped, so each side shows only its
   own panel. Lone double-sided panels (leaves, flags) are untouched. RUGRATS_PAIRCULL=0 = off, RUGRATS_PAIRLOG=1. */
#define PAIR_DIST 96
static int pair_model;                       /* drawing a panel object that has a back-to-back partner */
static struct { uint32_t model, sig; uint8_t used, panel; int16_t lo[3], hi[3]; } pair_mc[1024];
static struct { uint32_t obj, model, frame; int32_t pos[3]; int16_t lo[3], hi[3]; } pair_obj[64];
static int pair_level = -2;
static int pair_panel(uint32_t m, int16_t lo[3], int16_t hi[3]) {
    const uint32_t verts = mem_r32(m + 0x14);
    const int nverts = (int16_t)mem_r16(m + 0x10);
    if (nverts < 3 || nverts > 64) return 0;
    double v[64][3];
    for (int k = 0; k < 3; k++) { lo[k] = 32767; hi[k] = -32768; }
    for (int i = 0; i < nverts; i++)
        for (int k = 0; k < 3; k++) {
            const int16_t c = (int16_t)mem_r16(verts + i * 8 + k * 2);
            v[i][k] = c;
            if (c < lo[k]) lo[k] = c;
            if (c > hi[k]) hi[k] = c;
        }
    uint32_t p = mem_r32(m + 0x1c);
    int faces = 0;
    double nrm[3] = { 0, 0, 0 }, d0 = 0;
    for (int g = 0; g < 64; g++) {
        const uint32_t w = mem_r32(p);
        const int type = (int)(w & 0xffffu), cnt = (int)(w >> 16);
        if (type == 0xff || cnt <= 0) break;
        int size;
        switch (type) {
        case 0x34: case 0x24: case 0x3c: case 0x2c: size = 0x18; break;
        case 0x30: case 0x20: case 0x28: case 0x38: size = 0x0c; break;
        default: return 0;
        }
        p += 4;
        for (int i = 0; i < cnt; i++, p += size) {
            if (!(mem_r32(p) & 1u)) return 0;   /* a one-sided face: not a panel */
            const uint32_t ix = mem_r32(p + 4);
            const int a = ix & 0xff, b = (ix >> 8) & 0xff, c = (ix >> 16) & 0xff;
            if (a >= nverts || b >= nverts || c >= nverts) return 0;
            if (!faces) {
                const double ax = v[b][0] - v[a][0], ay = v[b][1] - v[a][1], az = v[b][2] - v[a][2];
                const double bx = v[c][0] - v[a][0], by = v[c][1] - v[a][1], bz = v[c][2] - v[a][2];
                nrm[0] = ay * bz - az * by; nrm[1] = az * bx - ax * bz; nrm[2] = ax * by - ay * bx;
                const double l = sqrt(nrm[0] * nrm[0] + nrm[1] * nrm[1] + nrm[2] * nrm[2]);
                if (l < 1e-6) return 0;
                for (int k = 0; k < 3; k++) nrm[k] /= l;
                d0 = nrm[0] * v[a][0] + nrm[1] * v[a][1] + nrm[2] * v[a][2];
            }
            faces++;
        }
    }
    if (!faces) return 0;
    for (int i = 0; i < nverts; i++)
        if (fabs(nrm[0] * v[i][0] + nrm[1] * v[i][1] + nrm[2] * v[i][2] - d0) > 2.0) return 0;
    return 1;
}
void f_80010000(void);
static int obj_trace;   /* (declared again below; debug RUGRATS_OBJTRACE) */
int hooks_posed_low_mesh(uint32_t mesh);
int rt_hook_80010000(void) {
    static int in, on = -1, lg = -1;
    if (in) return 0;
    /* posed parent part (character draw loop 8003205c, one call per skeleton slot): Stu's shins / feet get id 4092 */
    if (fp_body && cpu.r[31] == 0x80032348u) {   /* first person: the head and parts at the eye */
        static int lg = -1;
        if (lg < 0) lg = getenv("RUGRATS_FPHEADLOG") != NULL;
        const int skip = cpu.r[4] == fp_hide_mesh || cpu.r[4] == fp_skip_mesh;
        if (lg) rt_logf("fphead part mesh %08x%s\n", cpu.r[4], skip ? " (hidden)" : "");
        if (skip) return 1;
    }
    if (cpu.r[31] == 0x80032348u && (gte_oid_fixed == 4093u || gte_oid_fixed == 4092u)) {
        gte_oid_fixed = hooks_posed_low_mesh(cpu.r[4]) ? 4092u : 4093u;
        int hooks_posed_hide_mesh(uint32_t mesh);
        if (hooks_posed_hide_mesh(cpu.r[4])) return 1;   /* debug RUGRATS_STUHIDE */
    }
    {   /* debug RUGRATS_STUHANDLOG=<bone>: that part's GTE rotation (camera space) and mesh extents, once per frame */
        static int hb = -2;
        if (hb == -2) { const char *e = getenv("RUGRATS_STUHANDLOG"); hb = e ? atoi(e) : -1; }
        uint32_t hooks_stu_bone_mesh(int bone);
        if (hb >= 0 && cpu.r[31] == 0x80032348u && cpu.r[4] && cpu.r[4] == hooks_stu_bone_mesh(hb)) {
            static uint32_t lastf;
            if (present_count != lastf) {
                lastf = present_count;
                const int16_t *R = gte_rot();
                const uint32_t m = cpu.r[4]; const int nv = (int16_t)mem_r16(m + 0x10); const uint32_t vp = mem_r32(m + 0x14);
                int lo[3] = { 99999, 99999, 99999 }, hi[3] = { -99999, -99999, -99999 };
                for (int i = 0; i < nv && i < 512; i++) for (int c = 0; c < 3; c++) {
                    const int v = (int16_t)mem_r16(vp + i * 8u + c * 2u); if (v < lo[c]) lo[c] = v; if (v > hi[c]) hi[c] = v; }
                rt_logf("stuhand f%u bone %d R %d %d %d / %d %d %d / %d %d %d  verts %d x %d..%d y %d..%d z %d..%d\n", present_count, hb,
                        R[0], R[1], R[2], R[3], R[4], R[5], R[6], R[7], R[8], nv, lo[0], hi[0], lo[1], hi[1], lo[2], hi[2]);
            }
        }
    }
    {   /* Stu's shins drawn stretched along their length (hooks_stu_stretch) */
        int hooks_stu_shin(uint32_t mesh, double *k, int *col);
        double k; int col;
        if (cpu.r[31] == 0x80032348u && hooks_stu_shin(cpu.r[4], &k, &col)) {
            int16_t *R = gte_rot(), sv[3];
            for (int i = 0; i < 3; i++) { sv[i] = R[i * 3 + col]; R[i * 3 + col] = (int16_t)lround(sv[i] * k); }
            in = 1; f_80010000(); in = 0;
            for (int i = 0; i < 3; i++) R[i * 3 + col] = sv[i];
            return 1;
        }
    }
    if (on < 0) { const char *e = getenv("RUGRATS_PAIRCULL"); on = e ? atoi(e) != 0 : 1; }
    if (lg < 0) lg = getenv("RUGRATS_PAIRLOG") != NULL;
    const uint32_t m = cpu.r[4], obj = cpu.r[16];
    if (obj_trace) rt_logf("f%u objtrace model %08x draw (ra %08x, %d vertices)\n", present_count, m, cpu.r[31], (int16_t)mem_r16(m + 0x10));
    if (!on || !m || cpu.r[31] != 0x80031d18u) return 0;
    if (hooks_level != pair_level) {   /* new level: models are reloaded */
        pair_level = hooks_level;
        memset(pair_mc, 0, sizeof pair_mc); memset(pair_obj, 0, sizeof pair_obj);
    }
    const uint32_t sig = mem_r32(m + 0x10) ^ mem_r32(m + 0x14) * 3u ^ mem_r32(m + 0x1c) * 7u ^ mem_r32(mem_r32(m + 0x1c));
    uint32_t h = (m >> 2) * 2654435761u >> 22;
    int k = 0;
    while (k < 1024 && pair_mc[h].used && pair_mc[h].model != m) { h = (h + 1) & 1023; k++; }
    if (k >= 1024) return 0;
    if (!pair_mc[h].used || pair_mc[h].sig != sig) {
        pair_mc[h].used = 1; pair_mc[h].model = m; pair_mc[h].sig = sig;
        pair_mc[h].panel = (uint8_t)pair_panel(m, pair_mc[h].lo, pair_mc[h].hi);
        if (lg && pair_mc[h].panel) rt_logf("pair: panel model %08x\n", m);
    }
    if (!pair_mc[h].panel) return 0;
    const int32_t pos[3] = { (int32_t)mem_r32(obj + 0x18), (int32_t)mem_r32(obj + 0x1c), (int32_t)mem_r32(obj + 0x20) };
    int me = -1, old = 0, partner = 0;
    for (int i = 0; i < 64; i++) {
        if (pair_obj[i].obj == obj) me = i;
        else if (pair_obj[i].obj && present_count - pair_obj[i].frame <= 2) {
            int near = 1, same = 1;
            for (int c = 0; c < 3; c++) {
                near &= abs(pair_obj[i].pos[c] - pos[c]) <= PAIR_DIST;
                same &= abs((pair_obj[i].hi[c] - pair_obj[i].lo[c]) - (pair_mc[h].hi[c] - pair_mc[h].lo[c])) <= 8;
            }
            if (near && same) partner = 1;
        }
        if ((int32_t)(pair_obj[old].frame - pair_obj[i].frame) > 0) old = i;
    }
    if (me < 0) me = old;
    pair_obj[me].obj = obj; pair_obj[me].model = m; pair_obj[me].frame = present_count;
    memcpy(pair_obj[me].pos, pos, sizeof pos);
    memcpy(pair_obj[me].lo, pair_mc[h].lo, sizeof pair_obj[me].lo); memcpy(pair_obj[me].hi, pair_mc[h].hi, sizeof pair_obj[me].hi);
    if (!partner) return 0;
    if (lg) rt_logf("f%u pair: obj %08x model %08x drawn one-sided\n", present_count, obj, m);
    pair_model = 1;
    in = 1; f_80010000(); in = 0;
    pair_model = 0;
    return 1;
}
static int near_pass;   /* this object draw was let through the near cull (rt_hook_8001eb4c): lens faces dropped */
static int obj_trace;   /* debug RUGRATS_OBJTRACE=<hex obj>: this object's face setups are logged (near_face) */
static int near_hide;   /* ... and most of its faces were at the lens last frame: drop them all (camera inside it) */
static int near_slot = -1;
static struct { uint32_t obj, frame; int kept, lens, hidden; } near_tab[16];
/* Per object, faces drawn vs dropped at the lens in its last near-passed draw. When the camera moves into a big prop
   (the kitchen counter, radius 3901: the eye ends up 250 units from its centre) its faces pass the lens one by one
   and a stray far face is left floating (counter-top wedge). Hide the whole object once lens faces outnumber the drawn
   ones; show it again once fewer than a third are at the lens (hysteresis: no flicker at the switch). The counts keep
   running while it is hidden (faces are set up and counted, then dropped). */
static void near_begin(uint32_t obj) {
    int k = -1, old = 0;
    for (int i = 0; i < 16; i++) {
        if (near_tab[i].obj == obj) { k = i; break; }
        if ((int32_t)(near_tab[old].frame - near_tab[i].frame) > 0) old = i;
    }
    if (k < 0) { k = old; near_tab[k].obj = obj; near_tab[k].kept = near_tab[k].lens = near_tab[k].hidden = 0; }
    else if (present_count - near_tab[k].frame > 2) near_tab[k].kept = near_tab[k].lens = near_tab[k].hidden = 0;
    const int kept = near_tab[k].kept, lens = near_tab[k].lens;
    if (!near_tab[k].hidden && lens > kept) near_tab[k].hidden = 1;
    else if (near_tab[k].hidden && lens * 3 < kept + lens) near_tab[k].hidden = 0;
    near_tab[k].frame = present_count;
    near_tab[k].kept = near_tab[k].lens = 0;
    near_slot = k;
    near_hide = near_tab[k].hidden;
}
/* Lights-off darkness in widescreen (2026-11-23, user: Visitors from Outer Space intro, Stu turns the nursery light
   off; the dark covered the middle only, bright strips at both 16:9 edges). The darkness is not 2D: it is a world
   object (hub bank db 1, where the level intros run; obj+0x38 = 0x03000202, prop list ra 80033a10; model: 9 vertices,
   flat, x +-2580 y +-2048) - a flat semi-transparent panel the game keeps
   about 5100 units in front of the camera, sized to just cover a 4:3 view (+-4150 x at that depth = SX +-233 of the
   +-256 drawing area after the 3/4 squeeze; unsqueezed +-311). It is drawn without the widescreen squeeze, so it is
   4/3 wider and covers the whole 16:9 picture (the panel is flat and plain, nothing on it looks stretched).
   It is also drawn with no hi-res depth (gte_dcls DCLS_NONE): while the camera swings into the shot the panel stands
   at an angle (left side z ~4960, right ~2800) and the depth check hid it behind the near floor, leaving a bright
   triangle in the bottom-left corner (4:3 too). The PS1 has no depth buffer; the game sorts the panel over the room.
   And its depth (SZ) is reported at 1/4 while it is projected (gte_near_sort, gte.c), so the game's ordering table puts
   it in front of the room: in a few frames of that swing near floor quads (z 3300-4300) sorted after the angled panel
   (z 4200-5000) and drew over it, a thin bright sliver along the bottom-left (original game, 4:3 too). Side effect:
   things between the panel and ~1/4 of its distance (props near the camera) are darkened too, as the lights-off
   scene means.
   Match the whole obj+0x38 word: the high half 0x300 alone is a prop kind shared with other hub props - the first
   version (high half only) also caught the Reptar doll downstairs (0x03000206, 2026-11-23, user: doll shows through
   the upstairs floor with the stick camera turned: no depth test + sorted to the front).
   RUGRATS_DARKPANEL=0 = old. */
static int dark_panel(uint32_t obj) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_DARKPANEL"); on = e ? atoi(e) != 0 : 1; }
    return on && opt.widescreen && obj && cpu.r[31] == 0x80033a10u && mem_r32(0x800C5678u) == 1 &&
           mem_r32(obj + 0x38) == 0x03000202u;
}
/* First person: the corner item is drawn over the rest of the world (Tommy's shirt covered it). It is
   drawn into an emptied ordering table (2048 buckets: first, last packet; index OTZ / 8, 0 drawn last; a bit per used
   bucket), then its packets are chained after bucket 0's last. RUGRATS_FPTOP=0 = the old depth / 4. */
#define OT_TAB  0x800CE238u
#define OT_BITS 0x800CE138u
#define OT_N    2048u
static void vm_top_draw(void (*fn)(void)) {
    static int on = -1;
    static uint32_t tab[OT_N * 2], bits[OT_N / 32];
    if (on < 0) { const char *e = getenv("RUGRATS_FPTOP"); on = e ? atoi(e) != 0 : 1; }
    if (!on) { gte_near_sort = 1; fn(); gte_near_sort = 0; return; }
    for (uint32_t i = 0; i < OT_N * 2; i++) { tab[i] = mem_r32(OT_TAB + 4u * i); mem_w32(OT_TAB + 4u * i, 0); }
    for (uint32_t i = 0; i < OT_N / 32; i++) { bits[i] = mem_r32(OT_BITS + 4u * i); mem_w32(OT_BITS + 4u * i, 0); }
    fn();
    uint32_t first = 0, last = 0;
    for (uint32_t i = OT_N; i-- > 0; ) {
        const uint32_t h = mem_r32(OT_TAB + 8u * i), t = mem_r32(OT_TAB + 8u * i + 4u);
        if (!h) continue;
        if (last) mem_w32(last, (mem_r32(last) & 0xFF000000u) | (h & 0xFFFFFFu)); else first = h;
        last = t;
    }
    for (uint32_t i = 0; i < OT_N * 2; i++) mem_w32(OT_TAB + 4u * i, tab[i]);
    for (uint32_t i = 0; i < OT_N / 32; i++) mem_w32(OT_BITS + 4u * i, bits[i]);
    if (!first) return;
    if (tab[0]) mem_w32(tab[1], (mem_r32(tab[1]) & 0xFF000000u) | (first & 0xFFFFFFu));
    else { mem_w32(OT_TAB, first); mem_w32(OT_BITS, bits[0] | 0x80000000u); }
    mem_w32(OT_TAB + 4u, last);
}
int rt_hook_80031b84(void) {
    static int in;
    if (!in) { void hooks_night_obj(uint32_t obj); hooks_night_obj(cpu.r[4]); }   /* "Let There Be Light" Fixes */
    if (!in) { void hooks_spin_far(uint32_t obj); hooks_spin_far(cpu.r[4]); }     /* spinners in inactive rooms */
    if (!in) { void hooks_banister_obj(uint32_t obj); hooks_banister_obj(cpu.r[4]); }   /* Minor Fixes: banister gap */
    if (!in && vm_draw == 1) {   /* first person: the held toy in the view's corner (fp_vm_draw), over everything */
        const int prev = gte_dcls;
        gte_dcls = DCLS_NONE; in = 1;
        vm_top_draw(f_80031b84);
        gte_dcls = prev; in = 0;
        near_pass = 0; near_hide = 0; near_slot = -1;
        return 1;
    }
    if (!in && fp_vm_hidden(cpu.r[4])) return 1;   /* ... its hand position is not drawn */
    if (!in && fp_vm_fly(cpu.r[4])) {              /* ... thrown: from the corner onto its path */
        const uint32_t o = cpu.r[4];
        vm_draw = 2; f_80031b84(); vm_draw = 0;
        vm_restore(o);
        return 1;
    }
    if (!in && dark_panel(cpu.r[4])) {   /* Visitors from Outer Space lights-off panel: no widescreen squeeze */
        const int prev = gte_dcls, ws = opt.widescreen;
        opt.widescreen = WS_OFF; gte_dcls = DCLS_NONE; gte_near_sort = 1; in = 1;
        f_80031b84();
        opt.widescreen = ws; gte_dcls = prev; gte_near_sort = 0; in = 0;
        near_pass = 0; near_hide = 0; near_slot = -1;
        return 1;
    }
    {   /* debug: RUGRATS_OBJTRACE=<hex obj> logs every face setup of that object (near_face) */
        static uint32_t want = 1;
        if (want == 1) { const char *e = getenv("RUGRATS_OBJTRACE"); want = e ? (uint32_t)strtoul(e, NULL, 16) : 0; }
        if (!in) obj_trace = want && cpu.r[4] == want;
        if (obj_trace) rt_logf("f%u objtrace %08x draw (ra %08x, stamp %08x now %08x, gp+194 %d)\n", present_count, cpu.r[4], cpu.r[31],
                               mem_r32(cpu.r[4] + 0x60), mem_r32(0x800C3F24u), (int16_t)mem_r16(0x800C3E80u + 0x194));
    }
    if (!in) {   /* "Let There Be Light" Fixes: the oven next to the fridge gets the house's front (ltbl_oven.c) */
        uint32_t hooks_oven_front(uint32_t obj);
        const uint32_t o = cpu.r[4], m = hooks_oven_front(o);
        if (m) {
            if (!obj_draw(f_80031b84, &in, DCLS_OBJ)) { in = 1; f_80031b84(); in = 0; }
            mem_w32(o + 0x88, m);
            near_pass = 0; near_hide = 0; near_slot = -1; obj_trace = 0;
            return 1;
        }
    }
    const int outer = !in;
    const int r = obj_draw(f_80031b84, &in, DCLS_OBJ);
    if (r) { near_pass = 0; near_hide = 0; near_slot = -1; }
    if (outer) obj_trace = 0;
    return r;
}
/* Mesh face setup 800102dc (quads) / 80010174 (triangles), rooms + objects: s0 = face, t6 = projected vertex table
   (8 bytes per vertex, +0 SXY, +4 SZ (low 16) | outcode bits), face +4 = vertex indices (bytes). Returns t9 > 0 =
   draw. Objects the game never drew this close (near_pass) have corners at or behind the lens; the GTE gives those
   SZ 0 and a screen position anywhere, or pins them at the +-1024 screen limit (a slab from the counter edge to
   Tommy). Such faces are skipped: any corner SZ < RUGRATS_NEARFACE (default 48; 0 = keep all) or pinned.
   RUGRATS_NEARLOG=1 also logs every face of those objects. */
static int obj_lens_on(void);
static void obj_lens_rescue(int nv);
int gte_sxp(int s, double out[3]);
static void near_face(void (*fn)(void), int *in, int nv) {
    static int lim = -1, lg = -1;
    if (lim < 0) { const char *e = getenv("RUGRATS_NEARFACE"); lim = e ? atoi(e) : 48; }
    if (lg < 0) lg = getenv("RUGRATS_NEARLOG") != NULL;
    const uint32_t ix = mem_r32(cpu.r[16] + 4), tab = cpu.r[14];
    *in = 1; fn(); *in = 0;
    if (obj_trace) {
        char b[300]; int m = 0;
        for (int i = 0; i < nv; i++) {
            const uint32_t o = i == 0 ? (ix & 0xffu) << 3 : (ix >> (i * 8 - 3)) & 0x7f8u, fl = mem_r32(tab + o + 4);
            m += snprintf(b + m, sizeof b - m, " %d,%d/%u/%02x", (int16_t)mem_r16(tab + o), (int16_t)mem_r16(tab + o + 2), fl & 0xffffu, (fl >> 16) & 0x7f);
        }
        rt_logf("f%u objtrace face%s t9 %d\n", present_count, b, (int32_t)cpu.r[25]);
    }
    {   /* debug RUGRATS_FACECHECK=1: the lens rescue's 3D facing test vs the game's NCLIP on faces fully in front */
        static int fc = -1; static unsigned agree, disagree;
        if (fc < 0) fc = getenv("RUGRATS_FACECHECK") != NULL;
        if (fc && cpu.r[25] && !(mem_r32(cpu.r[16]) & 1) && gte_dcls == DCLS_OBJ) {
            int ok = 1;
            const uint32_t hp = gte_read(58) & 0xffffu;
            double P[4][3];
            for (int i = 0; i < nv && ok; i++) {
                const uint32_t o = i == 0 ? (ix & 0xffu) << 3 : (ix >> (i * 8 - 3)) & 0x7f8u;
                const int sx = (int16_t)mem_r16(tab + o), sy = (int16_t)mem_r16(tab + o + 2);
                ok = (mem_r32(tab + o + 4) & 0xffffu) >= hp && sx > -1024 && sx < 1023 && sy > -1024 && sy < 1023;
                static const int reg[4] = { 17, 18, 19, 20 };
                if (ok) { gte_mtc2_sxy(12, cpu.r[reg[i]], tag_ld[reg[i]]); ok = gte_sxp(0, P[i]); }
            }
            if (ok) {
                #define DET3(a, b, c) ((a)[0] * ((b)[1] * (c)[2] - (b)[2] * (c)[1]) - (a)[1] * ((b)[0] * (c)[2] - (b)[2] * (c)[0]) + (a)[2] * ((b)[0] * (c)[1] - (b)[1] * (c)[0]))
                const int front = DET3(P[0], P[1], P[2]) > 0;
                #undef DET3
                if (front == ((int32_t)cpu.r[25] > 0)) agree++; else disagree++;
                if ((agree + disagree) % 5000 == 0) rt_logf("facecheck: %u agree, %u disagree\n", agree, disagree);
            }
            gte_mtc2_sxy(12, cpu.r[17], tag_ld[17]); gte_mtc2_sxy(13, cpu.r[18], tag_ld[18]); gte_mtc2_sxy(14, cpu.r[19], tag_ld[19]);
        }
    }
    if ((int32_t)cpu.r[25] <= 0) { if (!near_pass && obj_lens_on()) obj_lens_rescue(nv); return; }
    if (!near_pass && !pair_model) return;   /* hooked only for the lens rescue */
    if (pair_model) {   /* back-to-back panel (rt_hook_80010000): only the side facing the camera */
        int32_t sx[3], sy[3];
        for (int i = 0; i < 3; i++) {
            const uint32_t off = i == 0 ? (ix & 0xffu) << 3 : (ix >> (i * 8 - 3)) & 0x7f8u;
            sx[i] = (int16_t)mem_r16(tab + off); sy[i] = (int16_t)mem_r16(tab + off + 2);
        }
        const int64_t a = (int64_t)(sx[1] - sx[0]) * (sy[2] - sy[0]) - (int64_t)(sx[2] - sx[0]) * (sy[1] - sy[0]);
        if (a <= 0) { cpu.r[25] = 0; return; }
    }
    if (!near_pass || lim <= 0) return;
    int lens = 0;
    for (int i = 0; i < nv && !lens; i++) {
        const uint32_t off = i == 0 ? (ix & 0xffu) << 3 : (ix >> (i * 8 - 3)) & 0x7f8u;
        const uint32_t sz = mem_r32(tab + off + 4) & 0xffffu;
        const int sx = (int16_t)mem_r16(tab + off), sy = (int16_t)mem_r16(tab + off + 2);
        lens = sz < (uint32_t)lim || sx <= -1024 || sx >= 1023 || sy <= -1024 || sy >= 1023;
    }
    if (near_slot >= 0) { if (lens) near_tab[near_slot].lens++; else near_tab[near_slot].kept++; }
    if (lg) {
        char b[200]; int n = 0;
        for (int i = 0; i < nv; i++) {
            const uint32_t off = i == 0 ? (ix & 0xffu) << 3 : (ix >> (i * 8 - 3)) & 0x7f8u;
            n += snprintf(b + n, sizeof b - n, " %d,%d/%u", (int16_t)mem_r16(tab + off), (int16_t)mem_r16(tab + off + 2),
                          mem_r32(tab + off + 4) & 0xffffu);
        }
        rt_logf("f%u nearface %s%s\n", present_count, lens ? "lens" : near_hide ? "hidden" : "kept", b);
    }
    if (lens || near_hide) cpu.r[25] = 0;
}
void f_800102dc(void);
void f_80010174(void);
/* Room faces reaching behind the camera (2026-11-20, user: Reptar 2010, a dark bar across the street in front of
   Reptar until the camera moved). The room renderer 80010e14 flags each projected vertex (table t6, 8 bytes: +0 SXY,
   +4 SZ | bit 16-19 outcodes vs the room rect at a2+0x18 / +0x1c, bit 20 SZ < H, 21 SZ < 8192, 22 SZ < 4096), and
   its face setups 800112dc (tri) / 800113c8 (quad) drop a face when all corners share an outcode (or all are near).
   A long street strip with corners behind the camera: those project mirrored and pin at the far screen edge, their
   outcode matched the in-front corners off that edge, and the strip was dropped although its middle crossed the
   screen (clear colour showed as a bar). For a room face culled that way with a corner near / behind the camera
   (bit 20): its corners' camera-space points (SXY tags) are clipped against z >= 16 and the room rect; when
   something is left and the true face looks at the camera, it passes as the game's own pass path would (SXY loaded,
   OTZ = max SZ / 4 < 16250, t9 = 1). gpu.c draws it from its true points (clamp_draw). RUGRATS_NEARROOM=0 = off,
   RUGRATS_NEARROOMLOG=1. */
int gte_sxp(int s, double out[3]);
void gte_proj_params(double *ox, double *oy, double *h, double *w);
static int nr_clip(double (*in)[3], int n, double (*out)[3], double a0, double a1, double a2) {   /* keep a.p >= 0 */
    int m = 0;
    for (int i = 0; i < n && m < 12; i++) {
        const double *A = in[i], *B = in[(i + 1) % n];
        const double fa = a0 * A[0] + a1 * A[1] + a2 * A[2], fb = a0 * B[0] + a1 * B[1] + a2 * B[2];
        if (fa >= 0) { memcpy(out[m], A, sizeof out[m]); m++; }
        if (((fa < 0 && fb > 0) || (fa > 0 && fb < 0)) && m < 12) {
            const double t = fa / (fa - fb);
            for (int k = 0; k < 3; k++) out[m][k] = A[k] + (B[k] - A[k]) * t;
            m++;
        }
    }
    return m;
}
static void near_room(void (*fn)(void), int *in, int nv) {
    static int on = -1, lg = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_NEARROOM"); on = e ? atoi(e) != 0 : 1; }
    if (lg < 0) lg = getenv("RUGRATS_NEARROOMLOG") != NULL;
    *in = 1; fn(); *in = 0;
    const uint32_t w = mem_r32(cpu.r[16]), tab = cpu.r[14];
    const uint32_t off[4] = { (w & 0xffu) << 3, (w >> 5) & 0x7f8u, (w >> 13) & 0x7f8u, (w >> 21) & 0x7f8u };
    if (obj_trace) {
        char b[300]; int m = 0;
        for (int i = 0; i < nv; i++) {
            const uint32_t fl = mem_r32(tab + off[i] + 4);
            m += snprintf(b + m, sizeof b - m, " %d,%d/%u/%02x", (int16_t)mem_r16(tab + off[i]), (int16_t)mem_r16(tab + off[i] + 2), fl & 0xffffu, (fl >> 16) & 0x7f);
        }
        rt_logf("f%u objtrace splitface dcls %d%s t9 %d t7 %08x\n", present_count, gte_dcls, b, (int32_t)cpu.r[25], cpu.r[23]);
    }
    if (gte_dcls != DCLS_ROOM) return;   /* an object face (traced above): nothing else here */
    /* No 2D split with perspective textures (2026-11-20, user: Grandpa's Teeth, the bricks along the hedge border
       bend upward past a certain camera position). The caller splits a face that passed in 2D (flags 0x20: all
       corners SZ < 8192 -> 2 pieces, 0x40: < 4096 -> 4; t7 bits 21 / 22), with each new corner at the average
       texture coordinate, to hide the PS1's affine warp. The garden wall's quads have texture coordinates that are
       not a flat function of their 3D corners (trapezoid stretch, up to ~30 texels off), so with perspective-correct
       pieces the bricks bend along whatever cut the pieces have, and the cut changes when the camera crosses the
       split distance: the texture jumps there. With perspective textures on, a face that is not at the lens (every
       corner SZ >= RUGRATS_NOSPLITZ, default 160: below ~158 = H / 2 the GTE divide overflows; 1000 until 2026-12-22,
       the Pig Cop's LAPD text jumped there) and within the PS1's polygon size limit (< 1024 x 512) is drawn
       whole (first try capped it at 512 x 256: tall hedge faces beside the wall kept their splits and still bent).
       RUGRATS_NOSPLIT=0 = the game's splits (old). */
    if ((int32_t)cpu.r[25] > 0 && (cpu.r[23] & (3u << 21)) && opt.perspective && gte_dcls == DCLS_ROOM) {
        static int ns = -1, zmin = -1;
        if (ns < 0) { const char *e = getenv("RUGRATS_NOSPLIT"); ns = e ? atoi(e) != 0 : 1; }
        if (zmin < 0) { const char *e = getenv("RUGRATS_NOSPLITZ"); zmin = e ? atoi(e) : 160; }
        if (ns) {
            int x0 = 1 << 20, x1 = -(1 << 20), y0 = 1 << 20, y1 = -(1 << 20), ok = 1;
            for (int k = 0; k < nv && ok; k++) {
                const uint32_t sxy = mem_r32(tab + off[k]), fl = mem_r32(tab + off[k] + 4);
                const int sx = (int16_t)sxy, sy = (int16_t)(sxy >> 16);
                ok = (int)(fl & 0xffffu) >= zmin && sx > -1024 && sx < 1023 && sy > -1024 && sy < 1023;
                if (sx < x0) x0 = sx;
                if (sx > x1) x1 = sx;
                if (sy < y0) y0 = sy;
                if (sy > y1) y1 = sy;
            }
            if (ok && x1 - x0 < 1024 && y1 - y0 < 512) cpu.r[23] &= ~(3u << 21);
            else if (lg) {
                int zm = 1 << 30;
                for (int k = 0; k < nv; k++) { const int z = (int)(mem_r32(tab + off[k] + 4) & 0xffffu); if (z < zm) zm = z; }
                rt_logf("f%u nosplit kept split: %s min SZ %d bbox %d,%d..%d,%d\n", present_count, ok ? "size" : "near/pinned", zm, x0, y0, x1, y1);
            }
        }
    }
    if ((int32_t)cpu.r[25] > 0 || !on || gte_dcls != DCLS_ROOM || !opt.subpixel) return;
    uint32_t all = 0xffffffffu, anynear = 0;
    for (int k = 0; k < nv; k++) { const uint32_t fl = mem_r32(tab + off[k] + 4); all &= fl; anynear |= fl & (1u << 20); }
    if (lg && atoi(getenv("RUGRATS_NEARROOMLOG")) == 2) {   /* debug: every culled room face */
        char b[300]; int m = 0;
        for (int k = 0; k < nv; k++) {
            const uint32_t fl = mem_r32(tab + off[k] + 4), sxy = mem_r32(tab + off[k]);
            m += snprintf(b + m, sizeof b - m, " (%d,%d sz%u fl%02x)", (int16_t)sxy, (int16_t)(sxy >> 16), fl & 0xffffu, (fl >> 16) & 0x7f);
        }
        rt_logf("f%u roomcull %s and %02x t23 %08x%s\n", present_count, nv == 4 ? "quad" : "tri", (all >> 16) & 0x7f, cpu.r[23], b);
    }
    if (!((all >> 16) & 0x1f) || ((all >> 16) & 0x10)) return;   /* culled for another reason / all near */
    if (!anynear) {
        /* Just outside the room rect (2026-11-20, same bar, the actual cause): the far room was entered through a
           portal whose rect ends at the street; that room's next row of street tiles lies a little in front of the
           portal plane, projects just below the rect's bottom edge, and every corner's "below" outcode culled it,
           while the near room's floor ends before it. A face culled only by "below the rect" passes when it reaches
           within RUGRATS_ROOMRECTPAD native pixels (default 16, 0 = off) of the rect's bottom edge; it then goes
           through the game's own pass path (OTZ limit, double-sided flag, NCLIP). Below only: padding every side
           also let far buildings poke up past a near roofline in 16 px ragged bits. */
        static int pad = -1;
        if (pad < 0) { const char *e = getenv("RUGRATS_ROOMRECTPAD"); pad = e ? atoi(e) : 16; }
        if (pad <= 0 || ((all >> 16) & 0xf) != 8) return;   /* below the rect only (floor in front of the doorway) */
        const uint32_t ry = mem_r32(cpu.r[6] + 0x1c);
        const int y1 = (int16_t)(ry >> 16) + pad;
        int below = 1;
        for (int k = 0; k < nv && below; k++) below = (int16_t)(mem_r32(tab + off[k]) >> 16) > y1;
        if (below) return;
        gte_mtc2_sxy(12, cpu.r[17], tag_ld[17]);
        gte_mtc2_sxy(13, cpu.r[18], tag_ld[18]);
        gte_mtc2_sxy(14, cpu.r[19], tag_ld[19]);
        const int32_t otz = (int32_t)cpu.r[21] >> 2;
        cpu.r[21] = (uint32_t)otz;
        if (otz >= 16250) { cpu.r[25] = 0; return; }
        if (cpu.r[23] & 0x200u) { cpu.r[25] = 1; }
        else {
            gte_op(0x1400006u);
            int32_t a = (int32_t)gte_read(24);
            if (nv == 4) {
                gte_mtc2_sxy(12, cpu.r[20], tag_ld[20]);
                if (a <= 0) { gte_op(0x1400006u); a = -(int32_t)gte_read(24); }
            }
            cpu.r[25] = (uint32_t)a;
        }
        if (lg) rt_logf("f%u roomrect %s outside the rect by < %d px: %s\n", present_count, nv == 4 ? "quad" : "tri", pad,
                        (int32_t)cpu.r[25] > 0 ? "drawn" : "back face");
        return;
    }
    /* camera-space points: load the corners through the GTE's tag path (R17..R20 hold them with their sources) */
    double P[4][3];
    static const int reg[4] = { 17, 18, 19, 20 };
    for (int k = 0; k < nv; k++) {
        gte_mtc2_sxy(12, cpu.r[reg[k]], tag_ld[reg[k]]);
        if (!gte_sxp(0, P[k])) return;
    }
    /* facing: det(P0, P1, P2) > 0 = front (same sign as the screen area when all are in front); quads also try the
       game's second triangle (v3, v1, v2), negated */
    #define DET3(a, b, c) ((a)[0] * ((b)[1] * (c)[2] - (b)[2] * (c)[1]) - (a)[1] * ((b)[0] * (c)[2] - (b)[2] * (c)[0]) + (a)[2] * ((b)[0] * (c)[1] - (b)[1] * (c)[0]))
    const int front = DET3(P[0], P[1], P[2]) > 0 || (nv == 4 && -DET3(P[3], P[1], P[2]) > 0);
    #undef DET3
    if (!front) return;
    /* anything left inside the room rect in front of the lens? (quad corner order 0 1 3 2 around) */
    double ox, oy, hh, ww;
    gte_proj_params(&ox, &oy, &hh, &ww);
    const uint32_t rx = mem_r32(cpu.r[6] + 0x18), ry = mem_r32(cpu.r[6] + 0x1c);
    const double x0 = (int16_t)rx, x1 = (int16_t)(rx >> 16), y0 = (int16_t)ry, y1 = (int16_t)(ry >> 16);
    double a[12][3], b[12][3];
    static const int ring4[4] = { 0, 1, 3, 2 };
    int n = nv;
    for (int k = 0; k < nv; k++) memcpy(a[k], P[nv == 4 ? ring4[k] : k], sizeof a[k]);
    n = nr_clip(a, n, b, 0, 0, 1);  for (int k = 0; k < n; k++) b[k][2] -= 16;   /* z >= 16: shift, clip, shift back */
    n = nr_clip(b, n, a, 0, 0, 1);  for (int k = 0; k < n; k++) a[k][2] += 16;
    n = nr_clip(a, n, b, hh * ww, 0, ox - x0);     /* sx >= x0 */
    n = nr_clip(b, n, a, -hh * ww, 0, x1 - ox);    /* sx <= x1 */
    n = nr_clip(a, n, b, 0, hh, oy - y0);          /* sy >= y0 */
    n = nr_clip(b, n, a, 0, -hh, y1 - oy);         /* sy <= y1 */
    if (lg) {
        rt_logf("f%u nearroom %s %d corners z %.0f %.0f %.0f%s%.0f -> %d left (rect %.0f,%.0f..%.0f,%.0f", present_count,
                nv == 4 ? "quad" : "tri", nv, P[0][2], P[1][2], P[2][2], nv == 4 ? " " : "", nv == 4 ? P[3][2] : 0.0, n, x0, y0, x1, y1);
        for (int k = 0; k < nv; k++)
            if (P[k][2] > 1) rt_logf(" c%d %.0f,%.0f", k, ox + hh * ww * P[k][0] / P[k][2], oy + hh * P[k][1] / P[k][2]);
        rt_logf(")\n");
    }
    if (n < 3) return;
    /* the game's pass path: SXY0-2 = corners 0-2, OTZ check, draw */
    gte_mtc2_sxy(12, cpu.r[17], tag_ld[17]);
    gte_mtc2_sxy(13, cpu.r[18], tag_ld[18]);
    gte_mtc2_sxy(14, cpu.r[19], tag_ld[19]);
    const int32_t otz = (int32_t)cpu.r[21] >> 2;
    if (otz >= 16250) return;
    cpu.r[21] = (uint32_t)otz;
    cpu.r[25] = 1;
}
void f_800112dc(void);
void f_800113c8(void);
int rt_hook_800112dc(void) { static int in; if (in || (gte_dcls != DCLS_ROOM && !obj_trace)) return 0; near_room(f_800112dc, &in, 3); return 1; }
int rt_hook_800113c8(void) { static int in; if (in || (gte_dcls != DCLS_ROOM && !obj_trace)) return 0; near_room(f_800113c8, &in, 4); return 1; }
/* Object faces reaching behind the camera (2026-11-26, user: hub living room, the stick camera right beside the blue
   end table; most of its top and side were missing and the wall showed through). The object face setups 800102dc
   (quad) / 80010174 (tri) drop a face when all corners share an outcode, and otherwise test its 2D winding (NCLIP,
   unless face flag bit 0 = two-sided). A corner behind the camera projects mirrored (or pins at the screen limit), so
   a face that really faces the camera fails NCLIP and never reaches the GPU. Like near_room for room faces: a dropped
   object face with a corner near / behind the camera (SZ < H, 0 behind it, or pinned at the +-1024 screen limit;
   object vertices get no outcode bits, unlike room vertices) is tested with its corners' true
   camera-space points (GTE tags): it must face the camera (or be two-sided) and keep some area after clipping to
   z >= 16 and a band around the screen; then it passes with the game's own OTZ (AVSZ, < 16000). gpu.c draws it from
   its true points (clamp_draw). Not for objects the near-side rule let through (near_pass: their lens faces are
   dropped on purpose). RUGRATS_OBJLENS=0 = off (old), RUGRATS_OBJLENSLOG=1 logs each rescue. */
static int obj_lens_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_OBJLENS"); on = e ? atoi(e) != 0 : 1; }
    return on && opt.subpixel && opt.objsort && opt.depthfix && (gte_dcls == DCLS_OBJ || on == 2);   /* part of "Fix model sort glitches" */
}
static void obj_lens_rescue(int nv) {
    static int lg = -1;
    if (lg < 0) { const char *e = getenv("RUGRATS_OBJLENSLOG"); lg = e ? atoi(e) : 0; }
    const uint32_t w = mem_r32(cpu.r[16] + 4), flags = mem_r32(cpu.r[16]), tab = cpu.r[14];
    const uint32_t off[4] = { (w & 0xffu) << 3, (w >> 5) & 0x7f8u, (w >> 13) & 0x7f8u, (w >> 21) & 0x7f8u };
    /* a corner at / behind the lens: object vertices get no "near" outcode bit; SZ below the projection distance H
       (0 when behind the camera) or a position pinned at the GTE's +-1024 screen limit */
    uint32_t anynear = 0;
    const uint32_t hproj = gte_read(58) & 0xffffu;
    for (int k = 0; k < nv; k++) {
        const uint32_t sxy = mem_r32(tab + off[k]), sz = mem_r32(tab + off[k] + 4) & 0xffffu;
        const int sx = (int16_t)sxy, sy = (int16_t)(sxy >> 16);
        anynear |= sz < hproj || sx <= -1024 || sx >= 1023 || sy <= -1024 || sy >= 1023;
    }
    if (lg > 1) {
        rt_logf("f%u objlens? %s dcls %d flags %08x", present_count, nv == 4 ? "quad" : "tri", gte_dcls, flags);
        for (int k = 0; k < nv; k++) { const uint32_t sxy = mem_r32(tab + off[k]), fl = mem_r32(tab + off[k] + 4);
            rt_logf(" (%d,%d sz%u fl%02x)", (int16_t)sxy, (int16_t)(sxy >> 16), fl & 0xffffu, (fl >> 16) & 0x7f); }
        rt_logf("\n");
    }
    if (!anynear) return;
    double P[4][3];
    static const int reg[4] = { 17, 18, 19, 20 };
    for (int k = 0; k < nv; k++) {
        gte_mtc2_sxy(12, cpu.r[reg[k]], tag_ld[reg[k]]);
        if (!gte_sxp(0, P[k])) return;
    }
    if (!(flags & 1)) {
        #define DET3(a, b, c) ((a)[0] * ((b)[1] * (c)[2] - (b)[2] * (c)[1]) - (a)[1] * ((b)[0] * (c)[2] - (b)[2] * (c)[0]) + (a)[2] * ((b)[0] * (c)[1] - (b)[1] * (c)[0]))
        const int front = DET3(P[0], P[1], P[2]) > 0 || (nv == 4 && -DET3(P[3], P[1], P[2]) > 0);
        #undef DET3
        if (!front) return;
    }
    double ox, oy, hh, ww;
    gte_proj_params(&ox, &oy, &hh, &ww);
    const double x0 = -400, x1 = 400, y0 = -200, y1 = 200;   /* the drawing area (16:9 too) plus a band */
    double a[12][3], b[12][3];
    static const int ring4[4] = { 0, 1, 3, 2 };
    int n = nv;
    for (int k = 0; k < nv; k++) memcpy(a[k], P[nv == 4 ? ring4[k] : k], sizeof a[k]);
    n = nr_clip(a, n, b, 0, 0, 1);  for (int k = 0; k < n; k++) b[k][2] -= 16;   /* z >= 16 */
    n = nr_clip(b, n, a, 0, 0, 1);  for (int k = 0; k < n; k++) a[k][2] += 16;
    n = nr_clip(a, n, b, hh * ww, 0, ox - x0);
    n = nr_clip(b, n, a, -hh * ww, 0, x1 - ox);
    n = nr_clip(a, n, b, 0, hh, oy - y0);
    n = nr_clip(b, n, a, 0, -hh, y1 - oy);
    if (lg) rt_logf("f%u objlens %s z %.0f %.0f %.0f%s%.0f -> %d left\n", present_count, nv == 4 ? "quad" : "tri",
                    P[0][2], P[1][2], P[2][2], nv == 4 ? " " : "", nv == 4 ? P[3][2] : 0.0, n);
    if (n < 3) return;
    gte_mtc2_sxy(12, cpu.r[17], tag_ld[17]);
    gte_mtc2_sxy(13, cpu.r[18], tag_ld[18]);
    gte_mtc2_sxy(14, cpu.r[19], tag_ld[19]);
    gte_op(0x158002du);   /* AVSZ3 over SZ1-3 (written by the setup), as the game does for both */
    const int32_t otz = (int32_t)gte_read(7);
    if (otz >= 16000) return;
    cpu.r[21] = (uint32_t)otz;
    cpu.r[25] = 1;
}
int rt_hook_800102dc(void) { static int in; if (in || !(near_pass || pair_model || obj_lens_on() || obj_trace)) return 0; near_face(f_800102dc, &in, 4); return 1; }
int rt_hook_80010174(void) { static int in; if (in || !(near_pass || pair_model || obj_lens_on() || obj_trace)) return 0; near_face(f_80010174, &in, 3); return 1; }
/* Angelica in Egg Hunt (eggrival.c): the egg in her hands, drawn right after her. The level's eggs (model id 0x1f0) are
   sprites: their draw 800324a0 calls 8008afc4(+0xb0, position, &size +0xb4, &colour +0xb8, [sp+16] picture +0xac).
   The same call with the taken egg's values (kept by eggrival.c) and her hands' position. */
void f_8008afc4(void);
static void er_draw(uint32_t o) {
    int eggrival_egg(uint32_t obj, double pos[3], uint32_t spr[6]);
    double p[3];
    uint32_t spr[6];
    if (vm_draw || !eggrival_egg(o, p, spr)) return;
    uint32_t save[32], hi = cpu.hi, lo = cpu.lo;
    memcpy(save, cpu.r, sizeof save);
    const uint32_t sp = cpu.r[29] = save[29] - 80;
    for (int a = 0; a < 3; a++) mem_w32(sp + 24 + 4u * (uint32_t)a, (uint32_t)(int32_t)lround(p[a]));
    mem_w32(sp + 36, 0);
    for (int k = 2; k < 6; k++) mem_w32(sp + 32 + 4u * (uint32_t)k, spr[k]);   /* size at +40, colour at +44 .. +52 */
    mem_w32(sp + 16, spr[0]);
    cpu.r[4] = spr[1]; cpu.r[5] = sp + 24; cpu.r[6] = sp + 40; cpu.r[7] = sp + 44; cpu.r[31] = 0x8003250cu;
    f_8008afc4();
    memcpy(cpu.r, save, sizeof save);
    cpu.hi = hi; cpu.lo = lo;
}
/* The contest's rules (eggrival.c): */
int eggrival_contest(void); int eggrival_count(void); void eggrival_round(void);
void f_800797ec(void);
int rt_hook_80079670(void) { if (mem_r32(0x800C5678u) == 18) eggrival_round(); return 0; }   /* a round begins */
int rt_hook_800797ec(void) {   /* the round is over: lost if player+425 < the goal 0x800E2744 */
    static int in;
    if (in || !eggrival_contest()) return 0;
    const uint32_t goal = mem_r32(0x800E2744u);
    const int mine = mem_r8(0x800E2B48u + 425), hers = eggrival_count();
    mem_w32(0x800E2744u, mine > hers ? 0 : 1000);
    in = 1; f_800797ec(); in = 0;
    mem_w32(0x800E2744u, goal);
    rt_logf("eggrival: round over, player %d, Angelica %d: %s\n", mine, hers, mine > hers ? "won" : "lost");
    return 1;
}
int rt_hook_80090214(void) {   /* set a counter's text (a0 = text object, a1 = string): the player's eggs count up */
    if (cpu.r[4] && cpu.r[4] == mem_r32(0x800E2B48u + 544) && eggrival_contest()) {
        char s[8];
        snprintf(s, sizeof s, "%d", mem_r8(0x800E2B48u + 425));
        for (int i = 0; i < 4; i++) { mem_w8(cpu.r[5] + (uint32_t)i, (uint8_t)s[i]); if (!s[i]) break; }
    }
    return 0;
}
static void kb_draw(uint32_t o, uint32_t a1, uint32_t a2, int *in);
int rt_hook_8003205c(void) {
    static int in;
    if (!in) { void hooks_night_obj(uint32_t obj); hooks_night_obj(cpu.r[4]); }   /* "Let There Be Light" Fixes */
    if (!in) { void hooks_spin_far(uint32_t obj); hooks_spin_far(cpu.r[4]); }     /* spinners in inactive rooms */
    if (!in) { void hooks_banister_obj(uint32_t obj); hooks_banister_obj(cpu.r[4]); }   /* Minor Fixes: banister gap */
    if (in) return 0;
    if (vm_draw == 1) {   /* first person: the held toy in the view's corner (fp_vm_draw), over everything */
        const int prev = gte_dcls;
        gte_dcls = DCLS_NONE; in = 1;
        vm_top_draw(f_8003205c);
        gte_dcls = prev; in = 0;
        return 1;
    }
    if (fp_vm_hidden(cpu.r[4])) return 1;
    if (fp_vm_fly(cpu.r[4])) {
        const uint32_t fo = cpu.r[4];
        vm_draw = 2; f_8003205c(); vm_draw = 0;
        vm_restore(fo);
        return 1;
    }
    void hooks_stu_stretch(uint32_t obj, int on);
    const uint32_t o = cpu.r[4], a1 = cpu.r[5], a2 = cpu.r[6];
    hooks_stu_stretch(o, 1);                  /* Stu's longer shins: foot offsets only for this draw */
    if (o == RCAM_PLAYER) fp_head_hide_set();   /* first person: no head, the rest of the body drawn (rt_hook_80010000) */
    if (o == RCAM_PLAYER) fp_hand_set();
    const int r = obj_draw(f_8003205c, &in, DCLS_OBJ);
    if (!r) { in = 1; f_8003205c(); in = 0; }
    fp_hand_restore();
    fp_hide_mesh = fp_skip_mesh = 0; fp_body = 0;
    hooks_stu_stretch(o, 0);
    if (o == RCAM_PLAYER) fp_vm_draw(a1, a2);   /* first person: the held toy in the corner */
    else er_draw(o);                            /* Angelica in Egg Hunt: the egg in her hands */
    kb_draw(o, a1, a2, &in);                    /* Hub World Enhancements: Susie, drawn with Chuckie's object */
    return 1;
}
/* Object near cull in widescreen (2026-11-14, user: kitchen counter cabinet popping at the left screen edge while
   turning the stick camera right). The object draw 80031b84 gets the object's camera-space centre z from 8001eb4c
   (ra 80031c3c) and skips the object when z < H (projection distance, 315 here) unless obj+0 bit 0x800 is set; only
   then does the sphere test 80031834 run. In 4:3 an object that close is either in front of the lens (hiding it is
   intended) or off to the side and out of view anyway; the 16:9 side bands show the side ones, so a big prop (the
   kitchen counter, obj 800ee864, centre x -3584 at z 314) vanished whole while its far end was still on screen.
   Widescreen + widecull: a centre past the 4:3 frustum side (|x| * H > half width * z, screen width at 0x800C4A04, or z <= 0)
   gets z = H returned, so it reaches 80031834, which keeps the original rules there (fully behind: cull, touching
   the camera plane: draw, else the squeezed circle vs the rect). Objects in front of the lens keep the near cull.
   The multi-part draw 8003205c (ra 80032284) keeps the z for sorting and is left alone.
   RUGRATS_NEARSIDE=0 = off, RUGRATS_NEARLOG=1 logs every near-culled object (and whether it was let through). */
void f_8001eb4c(void);
int rt_hook_8001eb4c(void) {
    static int in, lg = -1, on = -1;
    if (in) return 0;
    if (lg < 0) lg = getenv("RUGRATS_NEARLOG") != NULL;
    if (on < 0) { const char *e = getenv("RUGRATS_NEARSIDE"); on = e ? atoi(e) != 0 : 1; }
    const uint32_t ra = cpu.r[31], obj = cpu.r[16];
    in = 1; f_8001eb4c(); in = 0;
    if (ra == 0x80032284u && fp_body) {   /* first person: a near part of the player is skipped, not the rest of the body */
        const int32_t z = (int32_t)cpu.r[2], nearz = (int32_t)mem_r32(cpu.r[29] + 0x50u);
        fp_skip_mesh = 0;
        if (!opt.fp_limbs && (cpu.r[21] == (uint32_t)fp_headj * 0x28u || z < nearz)) {   /* Limbs Hidden: end the draw at the head (or an earlier part at the eye) */
            cpu.r[2] = 0x10000u;   /* > 65000: the loop returns */
            return 1;
        }
        if (z < nearz) {
            fp_skip_mesh = mem_r32(mem_r32(cpu.r[20] + 0x154u) + cpu.r[21] + 0x58u);
            cpu.r[2] = (uint32_t)nearz;
        }
        return 1;
    }
    if (ra != 0x80031c3cu) return 1;
    near_pass = 0; near_hide = 0; near_slot = -1;
    const int32_t z = (int32_t)cpu.r[2], h = (int32_t)gte_read(58);
    if (z >= h || z > 0xfde8) return 1;
    const int32_t x = (int32_t)gte_read(37);
    const int32_t hw = (int16_t)mem_r16(0x800C4A04u) / 2;   /* screen half width (256) */
    const int side = z <= 0 || (int64_t)(x < 0 ? -(int64_t)x : x) * h > (int64_t)hw * z;
    const int pass = on && opt.widescreen && opt.widecull && side && !(mem_r32(obj) & 0x800u);
    if (pass) { cpu.r[2] = (uint32_t)h; near_pass = 1; near_begin(obj); }
    if (lg)
        rt_logf("f%u near obj %08x z %d h %d x %d r %d flags %08x%s\n", present_count, obj, z, h, x,
                (int)mem_r16(mem_r32(obj + 0x88) + 8), mem_r32(obj),
                !pass ? "" : near_hide ? " -> sphere test, hidden (lens)" : " -> sphere test");
    return 1;
}

/* Room geometry chunk visibility 80032cf4(box*, rect*) (called by the scene renderer 80033818 per chunk, room +0x40
   list, box = node+4: min x,y,z at +0/+2/+4, max at +8/+a/+c, room-local shorts). It projects the 8 corners through
   the GTE (SXY to scratch 0x1F800100.., SZ to 0x1F800180..), returns 0 when every SZ is 0 or every SZ > 65000,
   else outcodes each corner against the rect and culls when all share a side. */
void f_80032cf4(void);
int rt_hook_80032cf4(void) {
    static int in, lg = -1;
    if (in) return 0;
    if (lg < 0) lg = getenv("RUGRATS_CHUNKLOG") != NULL;
    const uint32_t box = cpu.r[4], rect = cpu.r[5], ra = cpu.r[31];
    in = 1; f_80032cf4(); in = 0;
    /* Occlusion (2026-11-16, see occl_box): a chunk that passed goes to the GPU as an occlusion query of its box
       (the GTE holds the room's matrix here); once the answers say it is behind nearer room walls it is skipped.
       Levels of the gap table only (where the low-wall rule draws many rooms the PS1 never did).
       RUGRATS_OCCLCHUNK=0 = off. */
    {
        static int on = -1;
        if (on < 0) { const char *e = getenv("RUGRATS_OCCLCHUNK"); on = e ? atoi(e) != 0 : 1; }
        if (on && cpu.r[2] && occl_on() && hooks_gap_level()) {
            const double lo[3] = { (int16_t)mem_r16(box), (int16_t)mem_r16(box + 2), (int16_t)mem_r16(box + 4) };
            const double hi[3] = { (int16_t)mem_r16(box + 8), (int16_t)mem_r16(box + 10), (int16_t)mem_r16(box + 12) };
            /* a chunk known to be visible is tested again only every 8th present (staggered by address): its box
               passes the depth test over its whole area, which costs GPU fill at high internal resolutions (40
               boxes a frame: +0.4 ms at 9x); hidden and unknown ones are tested every frame */
            int hw_occl_seen(uint32_t id, int age);
            if (hw_occl_seen(box, 12) && ((present_count + (box >> 4)) & 7)) {
            } else if (occl_send(box, lo, hi) && hw_occl_hidden(box, OCCL_HOLD)) {
                cpu.r[2] = 0;
                if (lg) rt_logf("f%u chunk %08x hidden (occlusion)\n", present_count, box);
            }
        }
    }
    if (lg) {
        char b[400]; int n = 0;
        for (int i = 0; i < 8; i++)
            n += snprintf(b + n, sizeof b - n, " %d,%d/%d", (int16_t)mem_r16(0x1F800100u + i * 4),
                          (int16_t)mem_r16(0x1F800102u + i * 4), (int)mem_r32(0x1F800180u + i * 4));
        rt_logf("f%u chunk %08x ra %08x box %d,%d,%d..%d,%d,%d rect %d,%d %dx%d -> %d |%s\n", present_count, box, ra,
                (int16_t)mem_r16(box), (int16_t)mem_r16(box + 2), (int16_t)mem_r16(box + 4), (int16_t)mem_r16(box + 8),
                (int16_t)mem_r16(box + 10), (int16_t)mem_r16(box + 12), (int16_t)mem_r16(rect), (int16_t)mem_r16(rect + 2),
                (int16_t)mem_r16(rect + 4), (int16_t)mem_r16(rect + 6), (int)cpu.r[2], b);
    }
    return 1;
}

/* Room water surfaces (sewer brown water, 2026-11-10): the scene renderer 80033818 calls 80030ce0 per room water plane
   (room+0x3c list); it projects a grid with RotTransPers3 and draws translucent quads. The grid runs on under the
   raised floor next to it, and the game sorts those quads after the floor, so square bits of water showed through
   the ledge (they popped in and out as the camera turned). Its points now get object depth: the depth check hides
   water clearly behind nearer room geometry. No model-sort bits (water is not a prop or the player).
   RUGRATS_WATERDEPTH=0 = old (never tested). */
void f_80030ce0(void);
int rt_hook_80030ce0(void) {
    static int in, on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_WATERDEPTH"); on = e ? atoi(e) != 0 : 1; }
    if (in || !opt.depthfix || !on) return 0;
    const int prev = gte_dcls;
    const unsigned prev_bits = gte_oid_bits;
    in = 1; gte_dcls = DCLS_OBJ; gte_oid_bits = 0;
    f_80030ce0();
    in = 0; gte_dcls = prev; gte_oid_bits = prev_bits;
    return 1;
}
/* The room renderer splits near polygons in 2D: 800120fc (triangle) and 80011854 (quad) put the edge midpoints
   ((a+b)>>1 of the packed screen x/y in s1..s4) in t1..t4 / t9. Those points never went through the GTE, so they had
   no depth and every piece touching one skipped the depth check (box showing through a split wall). Give each
   midpoint the average depth of its two ends; nested splits chain through the earlier midpoints. */
void f_800120fc(void);
void f_80011854(void);
void subpx_split(int n, const uint32_t *v, const uint32_t *src, int nm, const int (*mids)[3]);
int rt_hook_800120fc(void) {
    static int in;
    if (in || !opt.depthfix) return 0;
    const uint32_t v[3] = { cpu.r[17], cpu.r[18], cpu.r[19] }, src[3] = { tag_ld[17], tag_ld[18], tag_ld[19] };
    in = 1; f_800120fc(); in = 0;
    static const int mids[3][3] = { { 9, 0, 1 }, { 11, 0, 2 }, { 10, 1, 2 } };   /* register, ends */
    subpx_split(3, v, src, 3, mids);
    return 1;
}
int rt_hook_80011854(void) {
    static int in;
    if (in || !opt.depthfix) return 0;
    const uint32_t v[4] = { cpu.r[17], cpu.r[18], cpu.r[19], cpu.r[20] };
    const uint32_t src[4] = { tag_ld[17], tag_ld[18], tag_ld[19], tag_ld[20] };
    in = 1; f_80011854(); in = 0;
    /* register, ends (0..3 = corners, 4.. = earlier midpoints): ab, ac, cd, bd, centre = mid(bd, ac) */
    static const int mids[5][3] = { { 9, 0, 1 }, { 12, 0, 2 }, { 11, 2, 3 }, { 10, 1, 3 }, { 25, 7, 5 } };
    subpx_split(4, v, src, 5, mids);
    return 1;
}

/* 80011a28: the quad split's texture coordinates ((a+b)>>1 of s1..s4 into t1..t4/t9, right after 80011854 split the
   positions): keep each split point's exact texture fraction (gpu.c subpx_split_uv). */
void f_80011a28(void);
void subpx_split_uv(const uint32_t *uv);
int rt_hook_80011a28(void) {
    static int in;
    if (in || !opt.depthfix || !opt.perspective) return 0;
    const uint32_t uv[4] = { cpu.r[17], cpu.r[18], cpu.r[19], cpu.r[20] };
    in = 1; f_80011a28(); in = 0;
    subpx_split_uv(uv);
    return 1;
}

/* Idle voice lines (opt.chatter). 800818e0 runs the current level's chatter function (table 0x800B9618 by database;
   e.g. 80080a20 in the toy store). Each one counts the timer gp+0xe40 down by the frame's ticks (gp+156, 1/300 s of
   real time, so the same on a PS1 at any frame rate) and when it runs out plays a random line (8008da4c = XA voice
   line) and resets it, mostly to 1800 + rand(0..255) * 16 ticks = 6.0 .. 19.6 s (some levels rand * 8 = 0 .. 6.8 s).
   Every chatter output is gated by that timer, so the option only touches it: after a reset the new gap is scaled
   (x2 / x4); Off keeps it from running out. Cutscene and event lines call 8008da4c from elsewhere: unchanged. */
void f_800818e0(void);
static int chatter_inside; /* 1 while the level's chatter function runs (Restored Lines below) */
static int chatter_db;     /* the level 800818e0 dispatches on (0x800C5678; -1 = golf hole) */
static int hub_force;      /* 1 while hub_chatter (timed chatter) asks 8008da4c for a restored line (no 50% gate, no fallback) */
void f_8008da4c(void);
static int golf_frame(int32_t dt);   /* Golf Reactions (below) */
static void circus_frame(int32_t dt); /* Circus target line (below) */
static int golf_mute;                /* 1 while the held hole finish runs: its own voice requests are skipped */
/* Timed chatter (part of Restored Lines, user 2026-11-17) for levels with no chatter function (0x800B9618[db] = 0)
   whose restored lines would stay unheard: hub (db 1: 29 196 200 225, Tommy; 159 193 are the game's own, 800601e4), Egg Hunt (db 18: 686 687
   688); none of them used by those levels' triggers / hint objects (RAM scan of in-level states, 2026-11-17).
   Not The Return of Mr. Friend (db 14): it runs with the HUB's voice bank loaded (gp+0x77c ISF and the 34-line
   table = db 1's), its own bank with 1135 never loads; 1135 is also in The Mysterious Mr. Friend's bank (db 9,
   has chatter; there it only stands in for a chase line, RS_CHASE). After a gap of game time (timed_chatter_gap;
   gp+156 ticks, 1/300 s, the same clock the level chatter uses; paused / menus don't call 800818e0) this asks the game's voice player for one of them
   (unheard first, then repeats; see rt_hook_8008da4c). Off with Restored Lines Off or Chatter Frequency Off. A
   line already playing -> retry in 5 s. The timer re-arms each time such a level is entered. (No More Cookies has
   a chatter function, 8008046c, so its lines come through the normal swap.) */
static int timed_chatter_level(int db) { return db == 1 || db == 18; }
/* Gap until the next timed line: hub 60..120 s (user); Egg Hunt like the game's own level chatter, 1800 +
   rand(0..255) * 16 ticks = 6.0..19.6 s, x2 / x4 for Chatter Frequency Less / Rare (user, 2026-11-17). */
static int32_t timed_chatter_gap(uint32_t r) {
    if (chatter_db == 1) return 18000 + (int32_t)(r % 18001u);
    int32_t g = 1800 + (int32_t)(r & 0xffu) * 16;
    return opt.chatter == 1 ? g * 2 : opt.chatter == 2 ? g * 4 : g;
}
static void hub_chatter(int32_t dt) {
    static int32_t left = -1;
    static int last_db = -2;
    static uint32_t rng = 0x9E3779B9u;
    if (chatter_db != last_db) { left = -1; last_db = chatter_db; }
    if (!timed_chatter_level(chatter_db) || !opt.voice_restore || opt.chatter == 3 || (chatter_db == 1 && !opt.voice_hub)) {
        left = -1; return;                               /* hub: own switch, Unused Hub Lines (opt.voice_hub) */
    }
    rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
    if (left < 0) { left = timed_chatter_gap(rng); return; }
    if (dt > 0 && dt < 3000) left -= dt;
    if (left > 0) return;
    const int16_t st = (int16_t)mem_r16(cpu.r[28] + 0x758);
    if (st != 0 && st != 9) { left = 1500; return; }     /* a line is playing (cutscene, hint) */
    uint32_t save[32], hi = cpu.hi, lo = cpu.lo;
    memcpy(save, cpu.r, sizeof save);
    cpu.r[4] = 0;                                        /* replaced by the hook; never played as is */
    chatter_inside = 1; hub_force = 1;
    f_8008da4c();
    chatter_inside = 0; hub_force = 0;
    memcpy(cpu.r, save, sizeof save);
    cpu.hi = hi; cpu.lo = lo;
    left = timed_chatter_gap(rng);
}
int rt_hook_800818e0(void) {
    static int inside;
    if (inside) return 0;
    const uint32_t tmr = cpu.r[28] + 0xe40u;
    int32_t t0 = (int32_t)mem_r32(tmr);
    if (opt.chatter == 3) {
        if (t0 < 0x01000000) mem_w32(tmr, 0x7F000000u); /* never runs out */
    } else if (t0 >= 0x01000000) {
        mem_w32(tmr, 1800u);                             /* back from Off: the game's minimum gap */
    }
    t0 = (int32_t)mem_r32(tmr);
    int32_t dt = (int32_t)mem_r32(cpu.r[28] + 156);
    chatter_db = mem_r8(0x800C5699u) == 1 ? -1 : (int)mem_r32(0x800C5678u);
    {   static int vlog = -1; static uint32_t last_who = 0xffffffffu;
        if (vlog < 0) vlog = getenv("RUGRATS_VOXLOG") != NULL;
        uint32_t who = mem_r32(0x800C5680u);                 /* playing character = player obj+0x15c (8005928c..) */
        if (vlog && who != last_who) rt_logf("vox character %u (db %d) vbl %u\n", who, chatter_db, hooks_frame());
        last_who = who; }
    circus_frame(dt);                                    /* Circus: 762 waiting for a free voice */
    if (golf_frame(dt)) return 1;                        /* Golf Reactions: holding a hole end -> no chatter */
    inside = 1; chatter_inside = 1;
    f_800818e0();                                        /* the original */
    inside = 0; chatter_inside = 0;
    int32_t t1 = (int32_t)mem_r32(tmr);
    if ((opt.chatter == 1 || opt.chatter == 2) && t1 > t0 - dt && t1 >= 0 && t1 < 0x00100000)
        mem_w32(tmr, (uint32_t)(t1 * (opt.chatter == 1 ? 2 : 4)));
    hub_chatter(dt);
    return 1;
}

/* Restored Lines (opt.voice_restore). Each level's SPEECHTB.DAT lists its voice clips by id; 116 ids (133 entries,
   ~5.7 min) are never requested by the game: not by any call site, id list in the EXE (0x800B9220.., 0x800B96C8..),
   level trigger or hint object (survey 2026-11-17, HANDOFF). 2026-11-24: 44 ids taken out that the game does request
   (the survey missed computed ids and literals far from the call): golf hole ends / ball lines 70 270 336-338 347
   586-589 598 809-812 820 868 939 949 995 (8007a9d8, golf chatter; audible through Golf Reactions); Reptar 2010's
   chatter 80080cd8 1123-1132 (1123 + rand%10), 1181 (once), 1182 1184 1186-1194 (1182 + rand%13, 1183/1185 -> +1);
   Tommy's player action 800601e4 159 193 (with 234 235); Gold Rush 8007f5a8 859 986; object 80084314 143 (or 21). Every clip on the disc has an entry, so these are all
   of them. When the level's chatter function (800818e0 above) asks 8008da4c for a random line, this swaps the id,
   half the time, for one of those that the CURRENT level's table holds and that has not played yet (byte at
   gp+0x778 + index, bit 0 = played: ids < 2040 get it when they play. The game itself only blocks a line whose
   bits are exactly 1; table entries with initial flag 2 (135 of 811) stay repeatable that way, so this tests bit 0
   alone: unheard restored lines go first; once all have played they repeat, see below). The game's own player does the rest (line already playing -> skipped,
   Dialogue volume). Levels without a chatter function (hub, Cookie Race, Return of Mr. Friend,
   Egg Hunt: 13 entries) never call it, so their lines stay unheard. Own RNG: the game's rand sequence is untouched. */
static const uint16_t restore_ids[] = {
    29, 33, 34, 35, 36, 37, 73, 82, 94, 95, 97, 103, 123, 136, 137, 141, 142, 147, 148, 196, 200, 215, 220, 221,
    224, 225, 230, 231, 233, 268, 275, 279, 280, 288, 296, 297, 298, 299, 300, 303, 308, 310, 315, 360, 397, 398,
    404, 407, 470, 517, 524, 528, 537, 552, 553, 581, 593, 617, 618, 624, 625, 626, 627, 628, 634, 635, 636, 642,
    647, 648, 653, 656, 658, 666, 667, 670, 671, 685, 686, 687, 688, 692, 693, 728, 762, 769, 770, 771, 772, 773,
    774, 775, 897, 898, 899, 900, 901, 904, 920, 930, 980, 981, 983, 984, 1052, 1073, 1080, 1083, 1084, 1118, 1133,
    1135, 1185, 1211, 1212, 1218,
};
static int restore_listed(unsigned id) {
    int lo = 0, hi = (int)(sizeof restore_ids / sizeof restore_ids[0]) - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if (restore_ids[m] == id) return 1;
        if (restore_ids[m] < id) lo = m + 1; else hi = m - 1;
    }
    return 0;
}
/* Who says a restored line, in levels where the player character changes (sorted by ear, 2026-11-17). who = the
   playing character, 0x800C5680 (= player object 0x800E2B48 +0x15c, written by the player swaps 800585b0 /
   8005928c / 80059328; also what 8008df78 adds to 2040 for the baby's own lines): 1 Tommy, 2 Chuckie, 3 Phil,
   4 Lil (seen on golf hole states: 4 = Lil; 3 = Phil by elimination - NOTE: on the golf holes 3 is Angelica and
   5 Phil, seen 2026-11-18; no entry below depends on 3), 6 Angelica, 9 Reptar. Toy Palace's own
   chatter (80080a20) branches on it too (1 = Tommy half, 2 = Chuckie half). RS_ANY = plays whoever is playing
   (Angelica, present but not playable); RS_SKIP = never restore in that level (a copy of a line the game already
   plays, or a line in the wrong level). Ids not listed for a level play in any part of it. */
#define RS_ANY 0
#define RS_SKIP 0xff
#define RS_CHASE 0xfe   /* only in place of one of the level's enemy chase lines (Mr. Friend, db 9) */
enum { RS_TOMMY = 1, RS_CHUCKIE = 2, RS_PHIL = 3, RS_LIL = 4 };
static const struct { uint8_t db; uint8_t who; uint16_t id; } restore_speaker[] = {
    /* Toy Palace */
    {6, RS_TOMMY, 94}, {6, RS_TOMMY, 95}, {6, RS_TOMMY, 136},
    {6, RS_CHUCKIE, 279}, {6, RS_CHUCKIE, 280}, {6, RS_CHUCKIE, 288}, {6, RS_CHUCKIE, 310}, {6, RS_CHUCKIE, 315},
    {6, RS_CHUCKIE, 398}, {6, RS_CHUCKIE, 470},
    {6, RS_SKIP, 1135},
    /* Touchdown Tommy: its chatter (8008046c, shared with No More Cookies) picks from 31 lines of all babies and
       Angelica whoever is playing, so restored lines do too (user, 2026-11-17). Sorted by ear: Tommy 34-37,
       Chuckie 298 299 300 303 308, Phil 772-775, Lil 899 900 901 904 920 930, Angelica 685. */
    {21, RS_SKIP, 360},                                  /* sounds misplaced (user) */
    /* The Mysterious Mr. Friend: 1135 is the 11th of Mr. Friend's own clips (1135..1146 = ISF offsets 1..8 + 3
       more). Its chatter 80080e08 speaks only while gp+0xe58 > 0 and one of objects 0x2e / 0x320 / 0x5b (800461f4)
       has +0x54 set, i.e. while Mr. Friend is after the player, and then picks rand % 10 of 1136..1146 (list
       0x800B9468); otherwise it asks for id 0. User: 1135 only while that enemy chases, never ambient -> RS_CHASE:
       swapped in only for a request of one of those 10 lines. (The Return of Mr. Friend, db 14, runs with the hub's
       voice bank: none of Mr. Friend's lines are loaded there, the game's own included.) */
    {9, RS_CHASE, 1135},
    /* Taken out by ear (user, 2026-11-24): 1052 in 7 Voyages of Cynthia, 1118 in Chuckie's Glasses, 686 in Gold Rush. */
    {4, RS_SKIP, 1052}, {10, RS_SKIP, 1118}, {17, RS_SKIP, 686},
    /* Incident on Aisle 7: its chatter 80080330 (timer gp+0xe40), while the pie gallery runs (level word 0x800C56A8
       & 8), picks rand & 7 of the deli clerks' list 0x800B92DC [1067 1074 1075 1078 1081 1082 1085 1086], gap 2000
       ticks (6.7 s); outside it Tommy's lines. 1073 1080 1083 1084 are the clerks' other clips (sorted by ear by the
       user, 2026-11-18): only in place of one of those 8 (deli_line). Tommy's restored lines (103 215 220 221 224
       230 231 233) never replace a clerk's line. Rule in restore_allowed (db 3). */
};
static int mrfriend_chase_line(unsigned id) { return id >= 1136 && id <= 1146 && id != 1143; }
static int deli_line(unsigned id) {
    return id == 1067 || id == 1074 || id == 1075 || id == 1078 || id == 1081 || id == 1082 || id == 1085 || id == 1086;
}
static int restore_allowed(int db, unsigned id, unsigned requested) {
    if (db >= 23 && db <= 31) return 0;  /* golf holes: all 27 restored DB08 lines have their own trigger (Golf Reactions) */
    if (db == 3) return deli_line(requested) ? (id >= 1073 && id <= 1084) : id < 1073; /* clerks <-> clerks, Tommy <-> Tommy */
    /* Circus Angelicus: 33 97 141 are leftover copies of No More Cookies' cookie lines (they stay in db 20's chatter);
       762 plays only on the trike target landing (rt_hook_8007db6c). Angelica's 667 670 671 stay. */
    if (db == 11 && (id == 33 || id == 97 || id == 141 || id == 762)) return 0;
    for (size_t i = 0; i < sizeof restore_speaker / sizeof restore_speaker[0]; i++)
        if (restore_speaker[i].db == db && restore_speaker[i].id == id) {
            const unsigned who = restore_speaker[i].who;
            if (who == RS_SKIP) return 0;
            if (who == RS_CHASE) return mrfriend_chase_line(requested);
            return who == RS_ANY || who == mem_r32(0x800C5680u);
        }
    return 1;
}
int rt_hook_8008da4c(void) {
    static uint32_t rng = 0x2545F491u;
    static int log = -1;
    if (log < 0) log = getenv("RUGRATS_VOXLOG") != NULL;
    const uint32_t gp = cpu.r[28];
    if (log) rt_logf("vox play %u ra %08x chatter %d state %d vbl %u\n", cpu.r[4], cpu.r[31], chatter_inside,
                     (int16_t)mem_r16(gp + 0x758), hooks_frame());
    if (golf_mute) { if (log) rt_logf("vox golf: muted %u (reaction already played)\n", cpu.r[4]); return 1; }
    if (!opt.voice_restore || !chatter_inside) return 0;
    const int none = hub_force;                          /* hub chatter: nothing to swap in -> play nothing */
    int16_t st = (int16_t)mem_r16(gp + 0x758);
    if (st != 0 && st != 9) return none;                 /* a line is playing: the game skips this request anyway */
    const uint32_t ids = mem_r32(gp + 0x76c), played = mem_r32(gp + 0x778);
    const int n = (int16_t)mem_r16(gp + 0x76a);
    if (!ids || !played || n <= 0 || n > 1024) return none;
    rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
    if (!hub_force && (rng & 1)) return 0;               /* half the picks stay the game's own */
    /* fresh = restored lines of this level / part that have not played; when none are left, all of them repeat
       (repeat = 1): then the played bit of the pick is cleared (the game refuses a line whose flags are exactly 1
       and sets bit 0 again when it plays), the line just restored is not picked twice in a row, and the swap
       chance drops to nc / (nc + 8) so a few restored lines don't crowd out the level's own chatter. */
    static unsigned last_pick;
    int cand[1024], nc = 0, repeat = 0;
    for (int pass = 0; pass < 2 && !nc; pass++) {
        for (int i = 0; i < n; i++) {
            unsigned id = mem_r16(ids + 2u * (uint32_t)i) & 0xfffu;
            if (!restore_listed(id) || !restore_allowed(chatter_db, id, cpu.r[4] & 0xfffu)) continue;
            if (pass == 0 && (mem_r8(played + (uint32_t)i) & 1u)) continue; /* bit 0 = played */
            cand[nc++] = i;
        }
        repeat = pass;
    }
    if (repeat && nc > 1)                                /* no line twice in a row */
        for (int k = 0; k < nc; k++)
            if ((mem_r16(ids + 2u * (uint32_t)cand[k]) & 0xfffu) == last_pick) { cand[k] = cand[--nc]; break; }
    if (log) rt_logf("vox candidates %d repeat %d (db %d part %u)\n", nc, repeat, chatter_db, mem_r32(0x800C5680u));
    if (!nc) return none;
    if (!hub_force && repeat && (rng >> 20) % (uint32_t)(nc + 8) >= (uint32_t)(2 * nc)) return 0; /* 50% x 2nc/(nc+8) */
    const int pi = cand[(rng >> 8) % (uint32_t)nc];
    unsigned pick = mem_r16(ids + 2u * (uint32_t)pi) & 0xfffu;
    if (repeat) mem_w8(played + (uint32_t)pi, (uint8_t)(mem_r8(played + (uint32_t)pi) & ~1u));
    last_pick = pick;
    if (log) rt_logf("vox restored %u instead of %u%s (db %d part %u)\n", pick, cpu.r[4], repeat ? " (repeat)" : "",
                     chatter_db, mem_r32(0x800C5680u));
    cpu.r[4] = pick;
    return 0;                                            /* the original plays the swapped id */
}

/* Gold Rush's own voice bank (user 2026-11-26: in Gold Rush only Tommy's unused hub lines played). The voice bank
   loader 8008d8e8(db) reads file 0x249+db (SPEECHTB) and 0x269+db (ISF) through the file index table 0x800B2C40
   ({LBA, size} per file id), and the shipped table gives db 17 the HUB's files (DB01/SPEECHTB.DAT 116333, DB01.ISF
   175162), like db 14. DATA/DB17/SPEECHTB.DAT + DB17.ISF (33 clips) are on the disc but never load, so every Gold
   Rush line (id lists 0x800B94A0..0x800B9508 / 0x800B96D8, timer lines 859 / 986 in 8007f5a8) misses the lookup and is
   dropped; only 2041-2046 (in both tables) played, and Restored Lines swapped the hub's 29 196 200 225 into Gold
   Rush's chatter. Its chatter 800813a0 asks for ids 0..4 (only 4 is in DB01), and its triggers only for ids < 5 (SFX)
   (RAM scan 2026-11-26). Here: when db 17's bank loads, point its two slots at DB17's own files. Only if the slots
   hold the known hub values, and the disc has the files (the German, Dutch and Spanish ones don't). RUGRATS_GOLDRUSHVOX=0 = original. */
int rt_hook_8008d8e8(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_GOLDRUSHVOX"); on = !e || atoi(e) != 0; }
    if (!on || cpu.r[4] != 17) return 0;
    static const uint32_t slot[2][5] = {   /* file id, hub LBA, hub size, own LBA, own size */
        { 0x249 + 17, 116333, 208, 123006, 204 },          /* DB17/SPEECHTB.DAT */
        { 0x269 + 17, 175162, 5830656, 227906, 6438912 },  /* SOUND/XA/DB17.ISF */
    };
    if (!disc_lba(slot[0][3]) || !disc_lba(slot[1][3])) return 0;
    for (int i = 0; i < 2; i++) {
        const uint32_t a = FILE_SLOT(slot[i][0]);
        if (mem_r32(a) == disc_lba(slot[i][1]) - REGION_LBA && mem_r32(a + 4) == region_size(slot[i][1], slot[i][2])) {
            file_slot_set(slot[i][0], slot[i][3], region_size(slot[i][3], slot[i][4]));
            rt_logf("vox: Gold Rush voice bank file %u -> own (lba %u)\n", slot[i][0], disc_lba(slot[i][3]));
        }
    }
    return 0;
}

/* ---- Golf Reactions (opt.voice_golf, user 2026-11-18; HANDOFF has the trace) ------------------------------------
   Golf holes are db 23..31 (all use Ice Cream Mountain's DB08 voice bank). Golf character = player obj +0x15c:
   1 Tommy, 2 Chuckie, 3 Angelica, 4 Lil, 5 Phil. Hole index = 80057d50(db) (table below), par = byte 0x800B7FFC[idx],
   strokes = player +0x1b6[idx] (counted at ball launch, 8005fcb8).
   Hole finish 8007a9d8(player) (ball in cup, 800580a8) asks the voice player for ONE line and in the same frame
   queues the next hole (holes 1-8: the scorecard music's Setloc takes the drive before a voice sector is read) or
   the "You were over par" screen (8008dbec pauses the CD), so in the shipped game these lines are never heard.
   Only hole 9 at / under par (announcer + course end) was audible, and only ~0.85 s of it (the course-end
   cinematic stops the voice) when it was not refused (played once already, or a line still playing). Here: pick
   the line the game would (plus the restored ones, per character, sorted by ear by the user; hole 9 at par: an
   announcer line not played yet, golf_announcer), start it, and run 8007a9d8 only when it has finished
   (its own voice requests muted; pad ignored meanwhile). No line for this result -> 8007a9d8 runs at once.
   Ball rolling: the game's chatter plays these only if its timer runs out during the 0.67 s swing (state 15);
   here 1 swing in 3 gets one 0.3 s after launch (unheard first, never the same twice in a row). */
void f_8007a9d8(void);
static uint32_t golf_hold;                  /* player object while a hole end waits for its line, else 0 */
static int32_t golf_hold_left, golf_hold_tail, golf_ball_left = -1;
static uint32_t golf_rng = 0x6C8E9CF5u;
static uint32_t golf_ball_last, golf_hold_id;  /* golf_hold_id: reaction still to say once the playing line ends */
static void golfvox_state(StateIO *s) {
    ST(s, golf_hold); ST(s, golf_hold_left); ST(s, golf_hold_tail); ST(s, golf_ball_left); ST(s, golf_ball_last);
    ST(s, golf_hold_id);
}
int hooks_golf_holding(void) { return golf_hold != 0; }
static int golf_log(void) { static int l = -1; if (l < 0) l = getenv("RUGRATS_VOXLOG") != NULL; return l; }
static uint32_t golf_rand(void) {
    static int seeded;
    if (!seeded) {                               /* else the first swing after every launch would get a ball line */
        seeded = 1;
        const char *e = getenv("RUGRATS_GOLFSEED");      /* tests: fixed seed */
        golf_rng ^= e ? (uint32_t)strtoul(e, 0, 0) : (uint32_t)time(NULL) * 2654435761u;
        if (!golf_rng) golf_rng = 1;
    }
    golf_rng ^= golf_rng << 13; golf_rng ^= golf_rng >> 17; golf_rng ^= golf_rng << 5; return golf_rng;
}
/* golf db -> hole index (80057d50), -1 = not a golf hole / title demo */
static int golf_idx(void) {
    static const int8_t idx[9] = { 4, 2, 0, 6, 8, 1, 3, 5, 7 };   /* db 23..31 */
    const uint32_t db = mem_r32(0x800C5678u);
    if (db < 23 || db > 31 || mem_r8(0x800C5699u) == 1) return -1;
    return idx[db - 23];
}
enum { GT = 1, GC = 2, GA = 3, GL = 4, GP = 5 };
#define GPICK(a) ((a)[golf_rand() % (sizeof(a) / sizeof((a)[0]))])
static int golf_table_index(unsigned id);
/* hole 9 at / under par: the game's announcer, rand%3 of [1202 1205 1210] (8007a9d8). 1205 and 1210 are also in
   Tommy's hole 9 chatter (0x800B950C), and each id plays once per table load (gp+0x778 bit 0), so the game's own
   pick was often refused in silence. Here: one that has not played yet (any of them if all have; golf_say clears
   the bit), and the course end waits for it (in the original the cinematic stopped it after ~0.85 s). */
static unsigned golf_announcer(void) {
    static const uint16_t an[] = { 1202, 1205, 1210 };
    const uint32_t played = mem_r32(cpu.r[28] + 0x778);
    unsigned cand[3]; int nc = 0;
    for (int pass = 0; pass < 2 && !nc; pass++)
        for (int k = 0; k < 3; k++) {
            const int i = golf_table_index(an[k]);
            if (i < 0) continue;
            if (pass == 0 && played && (mem_r8(played + (uint32_t)i) & 1u)) continue;
            cand[nc++] = an[k];
        }
    return nc ? cand[golf_rand() % (uint32_t)nc] : 0;
}
/* the line for this hole result, or 0 = none (then the game runs as usual) */
static unsigned golf_pick(int who, int s, int p, int idx) {
    if (s <= p) {
        if (idx >= 8) return golf_announcer();   /* hole 9: announcer, then the course end */
        if (s == 1) {                            /* hole in one */
            if (who == GT) return 70;
            if (who == GA) return 586;
            if (who == GP) return 812;
        }
        if (s == p - 1) {                        /* birdie (Tommy 73 restored: the game has no Tommy birdie) */
            if (who == GT) return 73;
            if (who == GC) return 338;
            if (who == GA) return 589;
            if (who == GP) return 811;
            if (who == GL) return 939;
        }
        /* the game's own pick (lists 0x800B92A8 / B4 / BC / C4); Tommy has none */
        static const uint16_t c[] = { 1195, 1206, 305, 335, 339 }, a[] = { 1195, 1206, 590, 620 },
                              ph[] = { 1195, 1206, 813 }, l[] = { 1195, 1206, 936, 940, 994 };
        switch (who) {
        case GC: return GPICK(c);
        case GA: return GPICK(a);
        case GP: return GPICK(ph);
        case GL: return GPICK(l);
        }
        return 0;
    }
    if (s == p + 1) {                            /* bogey */
        if (who == GC) return 336;
        if (who == GA) return 587;
        if (who == GP) return 809;
    }
    if (s == p + 2) {                            /* double bogey */
        if (who == GT) return 72;
        if (who == GC) return 337;
        if (who == GA) return 588;
        if (who == GP) return 810;
        if (who == GL) return 938;
    }
    /* other over-par results: the game's fail list for the character (0x800B9250 / 60 / 70 / 84 / 98) plus the
       restored announcer lines 1211 1212 1218 (anyone) and Angelica's 524 593 */
    static const uint16_t ft[] = { 1209, 1213, 1216, 79, 81, 78, 77, 12, 1211, 1212, 1218 },
                          fc[] = { 1209, 1213, 1216, 342, 343, 344, 346, 1211, 1212, 1218 },
                          fa[] = { 1209, 1213, 1216, 523, 525, 594, 595, 592, 596, 597, 1211, 1212, 1218, 524, 593 },
                          fp[] = { 1209, 1213, 1216, 743, 814, 815, 817, 818, 819, 1211, 1212, 1218 },
                          fl[] = { 1209, 1213, 1216, 942, 944, 946, 947, 1211, 1212, 1218 };
    switch (who) {
    case GT: return GPICK(ft);
    case GC: return GPICK(fc);
    case GA: return GPICK(fa);
    case GP: return GPICK(fp);
    case GL: return GPICK(fl);
    }
    return 0;
}
/* index of id in the loaded voice table (gp+0x76c ids, n at gp+0x76a), -1 = not loaded */
static int golf_table_index(unsigned id) {
    const uint32_t gp = cpu.r[28], ids = mem_r32(gp + 0x76c);
    const int n = (int16_t)mem_r16(gp + 0x76a);
    if (!ids || n <= 0 || n > 1024) return -1;
    for (int i = 0; i < n; i++) if ((mem_r16(ids + 2u * (uint32_t)i) & 0xfffu) == id) return i;
    return -1;
}
static int golf_voice_idle(void) { int16_t st = (int16_t)mem_r16(cpu.r[28] + 0x758); return st == 0 || st == 9; }
/* ask the game's voice player for id; 1 = it started */
static int golf_say(unsigned id) {
    const int i = golf_table_index(id);
    if (i < 0 || !golf_voice_idle()) {
        if (golf_log()) rt_logf("vox golf: say %u refused (table %d, state %d)\n", id, i, (int16_t)mem_r16(cpu.r[28] + 0x758));
        return 0;
    }
    const uint32_t played = mem_r32(cpu.r[28] + 0x778);
    if (played) mem_w8(played + (uint32_t)i, (uint8_t)(mem_r8(played + (uint32_t)i) & ~1u)); /* may repeat */
    uint32_t save[32], hi = cpu.hi, lo = cpu.lo;
    memcpy(save, cpu.r, sizeof save);
    cpu.r[4] = id;
    f_8008da4c();
    memcpy(cpu.r, save, sizeof save);
    cpu.hi = hi; cpu.lo = lo;
    if (golf_log()) rt_logf("vox golf: say %u (table %d) state now %d\n", id, i, (int16_t)mem_r16(cpu.r[28] + 0x758));
    return !golf_voice_idle();
}
static void golf_finish(uint32_t player) {           /* the original hole finish, its own voice requests muted */
    uint32_t save[32], hi = cpu.hi, lo = cpu.lo;
    memcpy(save, cpu.r, sizeof save);
    cpu.r[4] = player;
    golf_mute = 1;
    f_8007a9d8();
    golf_mute = 0;
    memcpy(cpu.r, save, sizeof save);
    cpu.hi = hi; cpu.lo = lo;
}
int rt_hook_8007a9d8(void) {
    if (golf_mute || !opt.voice_golf) return 0;
    const uint32_t pl = cpu.r[4];
    const int idx = golf_idx();
    if (idx < 0) return 0;
    const int who = (int16_t)mem_r16(pl + 0x15c), s = mem_r8(pl + 0x1b6 + (uint32_t)idx),
              p = mem_r8(0x800B7FFCu + (uint32_t)idx);
    const unsigned id = golf_pick(who, s, p, idx);
    int ok = 0, wait = 0;
    if (id && golf_table_index(id) >= 0) {
        if (golf_voice_idle()) ok = golf_say(id);
        else wait = 1;                                   /* a line still playing (ball rolling): ours right after it */
    }
    if (golf_log()) rt_logf("vox golf: hole %d par %d strokes %d character %d -> line %u%s vbl %u\n", idx + 1, p, s, who,
                            id, !id ? " (none)" : ok ? " (holding)" : wait ? " (holding, after the line playing)" : " (not started)",
                            hooks_frame());
    if (!ok && !wait) return 0;                          /* nothing to say: the game goes on as usual */
    golf_hold = pl;
    golf_hold_id = wait ? id : 0;
    golf_hold_left = 3000;                               /* 10 s safety (longest golf line 5.3 s, + a ball line) */
    golf_hold_tail = 60;                                 /* 0.2 s after the line before the screen changes */
    golf_ball_left = -1;
    return 1;
}
/* every gameplay frame (from rt_hook_800818e0, before the level chatter); 1 = skip the chatter this frame */
static int golf_frame(int32_t dt) {
    if (dt <= 0 || dt >= 3000) dt = 0;
    if (golf_hold) {
        golf_hold_left -= dt;
        if (golf_hold_id) {                              /* waiting for the line that was playing */
            if (golf_hold_left > 0 && !golf_voice_idle()) return 1;
            const unsigned id = golf_hold_id;
            golf_hold_id = 0;
            if (golf_hold_left <= 0 || !golf_say(id)) golf_hold_tail = 0;
            else if (golf_log()) rt_logf("vox golf: line %u after the one playing vbl %u\n", id, hooks_frame());
        } else if (golf_voice_idle()) golf_hold_tail -= dt;
        if (golf_hold_tail > 0 && golf_hold_left > 0) return 1;
        const uint32_t pl = golf_hold;
        golf_hold = 0;
        if (golf_log()) rt_logf("vox golf: release%s vbl %u\n", golf_hold_left <= 0 ? " (timeout)" : "", hooks_frame());
        golf_finish(pl);
        return 1;
    }
    if (golf_ball_left < 0) return 0;
    if (!opt.voice_golf || golf_idx() < 0) { golf_ball_left = -1; return 0; }
    golf_ball_left -= dt;
    if (golf_ball_left > 0) return 0;
    golf_ball_left = -1;
    static const uint16_t bt[] = { 270, 82 }, bc[] = { 347 }, ba[] = { 598 }, bl[] = { 949, 995 }, bp[] = { 820, 868 };
    const int who = (int16_t)mem_r16(0x800E2B48u + 0x15c);
    const uint16_t *list = who == GT ? bt : who == GC ? bc : who == GA ? ba : who == GL ? bl : who == GP ? bp : NULL;
    const int n = (who == GT || who == GL || who == GP) ? 2 : list ? 1 : 0;
    if (!n || !golf_voice_idle()) return 0;
    const uint32_t played = mem_r32(cpu.r[28] + 0x778);
    unsigned cand[2]; int nc = 0;
    for (int pass = 0; pass < 2 && !nc; pass++)          /* unheard first, then any but the last one */
        for (int k = 0; k < n; k++) {
            const int i = golf_table_index(list[k]);
            if (i < 0) continue;
            if (pass == 0 && played && (mem_r8(played + (uint32_t)i) & 1u)) continue;
            if (pass == 1 && n > 1 && list[k] == golf_ball_last) continue;
            cand[nc++] = list[k];
        }
    if (!nc) return 0;
    const unsigned id = cand[golf_rand() % (uint32_t)nc];
    const int ok = golf_say(id);
    if (ok) golf_ball_last = id;
    if (golf_log()) rt_logf("vox golf: ball rolling, character %d -> line %u%s vbl %u\n", who, id, ok ? "" : " (not started)",
                            hooks_frame());
    return 0;
}
void f_8005fcb8(void);
int rt_hook_8005fcb8(void) {
    static int inside;
    if (inside) return 0;
    const uint32_t pl = cpu.r[4];
    const unsigned before = mem_r8(pl + 0x1bf);
    inside = 1;
    f_8005fcb8();                                        /* the original */
    inside = 0;
    if (opt.voice_golf && golf_idx() >= 0 && !golf_hold && mem_r8(pl + 0x1bf) != before && golf_rand() % 3u == 0) {
        golf_ball_left = 90;                             /* 0.3 s: the ball is rolling */
        if (golf_log()) rt_logf("vox golf: swing, ball line armed vbl %u\n", hooks_frame());
    }
    return 1;
}

/* ---- Circus Angelicus: Phil's "landed on the target" line 762 (part of Restored Lines, user 2026-11-18) ----------
   Trike act (stage byte gp+0xd50: 9 ride, 2 landing check 80058998 = surface flags & 3 == 1 under the trike, 3
   result): on the target (player +248 = object type 812) stage 3 calls 8007db6c EVERY frame, which queues event 57
   -> 8007dbf4 (player swap to object 600, object 508's callback starts a cinematic from CINEPAKA.BIN, which takes
   the CD drive at once, event 58 -> diving board, stage 5); miss -> event 56, ride again. The game says nothing
   there; 762 has no call site, list or trigger (HANDOFF). Here: the first 8007db6c call starts 762 (or waits for a
   ride line 743 766 804 still playing) and is skipped (circus_hold). While it plays, stage 3 keeps running each
   frame: both its outcomes are skipped, 8007db6c (hit) and 8007db90 (miss, event 56: the hit must not turn into a
   miss if the object under the trike changes meanwhile). When the voice is idle again (or after 5 s) we call the
   original 8007db6c once ourselves (event 57 queued, the game goes on as usual); further calls of either stay
   skipped until the stage leaves 3 (circus_done). Off with Restored Lines Off. Not in random chatter
   (restore_allowed, db 11). */
void f_8007db6c(void);
static int circus_hold, circus_say, circus_done, circus_inside;  /* holding / 762 still to start / result queued */
static int32_t circus_left;
static uint32_t circus_player;
static void circus_state(StateIO *s) {
    ST(s, circus_hold); ST(s, circus_say); ST(s, circus_done); ST(s, circus_left); ST(s, circus_player);
}
static void circus_frame(int32_t dt) {
    if (!circus_hold && !circus_done) return;
    if (mem_r32(0x800C5678u) != 11) { circus_hold = circus_say = circus_done = 0; return; }
    if (circus_done) { if (mem_r8(0x800C4BD0u) != 3) circus_done = 0; return; }
    if (dt > 0 && dt < 3000) circus_left -= dt;
    if (circus_say && golf_voice_idle()) {
        circus_say = 0;
        if (golf_say(762)) { if (golf_log()) rt_logf("vox circus: 762 (target, after the ride line) vbl %u\n", hooks_frame()); return; }
    }
    if ((!circus_say && golf_voice_idle()) || circus_left <= 0) {
        if (golf_log()) rt_logf("vox circus: release%s vbl %u\n", circus_left <= 0 ? " (timeout)" : "", hooks_frame());
        circus_hold = circus_say = 0; circus_done = 1;
        uint32_t save[32], hi = cpu.hi, lo = cpu.lo;
        memcpy(save, cpu.r, sizeof save);
        cpu.r[4] = circus_player;
        circus_inside = 1;
        f_8007db6c();                                    /* the original: queues event 57 (success) */
        circus_inside = 0;
        memcpy(cpu.r, save, sizeof save);
        cpu.hi = hi; cpu.lo = lo;
    }
}
int rt_hook_8007db6c(void) {
    if (circus_inside || !opt.voice_restore || mem_r32(0x800C5678u) != 11) return 0;
    if (circus_hold || circus_done) return 1;
    if (golf_table_index(762) < 0) return 0;
    circus_player = cpu.r[4];
    circus_hold = 1; circus_left = 1500;                     /* 5 s safety (762 is 1.7 s) */
    circus_say = 1;
    if (golf_voice_idle()) {
        circus_say = 0;
        if (!golf_say(762)) { circus_hold = 0; return 0; }   /* refused: go on as usual */
        if (golf_log()) rt_logf("vox circus: 762 (target) vbl %u\n", hooks_frame());
    } else if (golf_log()) rt_logf("vox circus: 762 waits for the playing line vbl %u\n", hooks_frame());
    return 1;
}
int rt_hook_8007db90(void) {                                 /* trike missed (event 56): not while a hit is held */
    if (circus_inside || !opt.voice_restore || mem_r32(0x800C5678u) != 11) return 0;
    if (circus_hold || circus_done) { if (golf_log()) rt_logf("vox circus: miss skipped (hit held)\n"); return 1; }
    return 0;
}

/* debug: RUGRATS_SFXLOG=1 logs every call of the game's sound-effect wrappers and the libsnd key-on (args, caller) */
static void sfx_log(const char *fn) {
    static int on = -1;
    if (on < 0) on = getenv("RUGRATS_SFXLOG") != NULL;
    if (!on) return;
    uint32_t sp = cpu.r[29];
    rt_logf("sfx %s a %x %x %x %x st %x %x %x %x ra %08x vbl %u\n", fn, cpu.r[4], cpu.r[5], cpu.r[6], cpu.r[7],
            mem_r32(sp + 0x10), mem_r32(sp + 0x14), mem_r32(sp + 0x18), mem_r32(sp + 0x1c), cpu.r[31], hooks_frame());
}
/* Reptar bar "Chime only": set by rt_hook_8006f26c for its own SsUtKeyOnV call (the next one; a0 = voice) */
static int bar_cut_armed, bar_cut_at, bar_cut_fade;
static uint32_t bar_cut_vbl;   /* only a key-on in the same vblank (the call itself) counts */
void spu_cut_next(int voice, int samples, int fade);
int rt_hook_800a99a8(void) {
    sfx_log("keyonv");
    if (bar_cut_armed && hooks_frame() == bar_cut_vbl) { bar_cut_armed = 0; spu_cut_next((int)cpu.r[4], bar_cut_at, bar_cut_fade); }
    return 0;
}
/* Reptar bar pickup (opt.bar_roar): 800517a8 (bar collected: sound, then the HUD counter) plays sound 0x1c through
   8006f26c (program 15, sample at SPU 0x61b40). That one sample is the chime (rising tones, first ~0.42 s) followed
   by the roar (~1.2 s of noise). opt.bar_roar: 1 chime + roar (original); 0 chime only: let it start and have the
   SPU fade that voice out from 0.42 s to 0.43 s (the voice is taken from the SsUtKeyOnV call this sound makes next:
   rt_hook_800a99a8; the sample's SPU address differs per level) (user's pick after trying 0.40 / 0.415 / 0.45 s; RUGRATS_BARCUT=
   <start ms>,<fade ms> to try others); 2 no sound: skip the call (its return value is not used there).
   (8007013c from 8005ea28, program 0 notes 0x1b / 0x19 around the same time, is a different sound.) */
int rt_hook_8006f26c(void) {
    sfx_log("f26c");
    if (opt.bar_roar != 1 && cpu.r[4] == 0x1c && cpu.r[31] == 0x800517b0u) {
        if (opt.bar_roar == 2) return 1;
        static int at = -1, fade;
        if (at < 0) { at = 420; fade = 10; const char *e = getenv("RUGRATS_BARCUT"); if (e) sscanf(e, "%d,%d", &at, &fade); }
        bar_cut_armed = 1; bar_cut_vbl = hooks_frame(); bar_cut_at = at * 441 / 10; bar_cut_fade = fade * 441 / 10;
    }
    return 0;
}
/* After Last Piece (part of opt.final_level): 800781f8(obj, db) queues a message (type 3) whose handler 800771d4 writes db to
   0x800C4918, so the level loop exits to that database. When the 12th puzzle piece is earned / placed the game sends
   db 7 (final level) from the bar pickup 800517a8 (ra 8005180c, via 80094978 = all 12 pieces) or from the end of the
   puzzle screen 80092c68 (ra 80092d7c, 80091d28() == 12). The puzzle and its "You did it!" screen run inside that
   frame, so dropping the message just lets the level carry on from where the bar was taken. Other db 7 senders
   (80018364, 8004d414) are left alone. */
/* Debug (RUGRATS_ENTLOG=1): hub level entrances. 800631d8(player) = Triangle target finder (sets player+244);
   8004f78c(obj, player) = entrance handler (obj+108 = db). Logs only, behaviour unchanged. */
static int entlog = -1;
static int entlog_on(void) { if (entlog < 0) entlog = getenv("RUGRATS_ENTLOG") != 0; return entlog; }
void f_800631d8(void);
int rt_hook_800631d8(void) {
    static int inside;
    if (inside) return 0;
    uint32_t p = cpu.r[4], ra = cpu.r[31], before = mem_r32(p + 244);
    void hooks_gate_reach(uint32_t p);
    inside = 1;
    f_800631d8();
    inside = 0;
    hooks_gate_reach(p);   /* Hub World Enhancements: the baby gate's far half */
    if (!entlog_on()) return 1;
    uint32_t t = mem_r32(p + 244);
    rt_logf("ent: finder ra %08x player %08x target %08x -> %08x (cand %08x n %d) model %d\n", ra, p, before, t,
            mem_r32(p + 256), mem_r8(p + 255), t ? mem_r16(t + 150) : -1);
    return 1;
}
int rt_hook_8004f78c(void) {
    { void hooks_beaten_doors(void); hooks_beaten_doors(); }   /* "Keep progress after the credits": flag 0x10 */
    if (!entlog_on()) return 0;
    uint32_t o = cpu.r[4];
    rt_logf("ent: entrance handler obj %08x model %d db %d sub %d ra %08x\n", o, mem_r16(o + 150), mem_r8(o + 108),
            mem_r8(o + 106), cpu.r[31]);
    return 0;
}
int rt_hook_800781f8(void) {
    if (cpu.r[5] != 7) return 0;
    uint32_t ra = cpu.r[31];
    rt_logf("level: go-to-db-7 message from ra %08x (db %d)%s\n", ra, hooks_level,
            opt.final_level && (ra == 0x8005180cu || ra == 0x80092d7cu) ? " dropped: Final Level Behavior = Enhanced" : "");
    if (opt.final_level && (ra == 0x8005180cu || ra == 0x80092d7cu)) return 1;
    return 0;
}
/* Level-end exits (part of opt.final_level, 2026-11-23, user: Mirrorland's last balloon with 11 pieces -> Reptar 2010).
   80094978 = "earned all 12?" check that also runs the "You did it!" screen; returns 1 the one time the 12th piece
   is earned. Callers: bar pickup (ra 800517f8, its db 7 send dropped above), level-complete handler 80076d6c
   (ra 80076ea8: 1 and flag 0x200 clear -> 800781f8(player, 7) from ra 80077030, which also skips the story
   counter / db 15's own hub exit) and the main loop's level exit 80018208 (ra 80018318: same, db 7 from 80018364).
   Enhanced: for the last two the result reads 0, so the level ends exactly as it does for pieces 1-11. */
void f_80094978(void);
int rt_hook_80094978(void) {
    static int inside;
    uint32_t ra = cpu.r[31];
    if (inside || !opt.final_level || (ra != 0x80076ea8u && ra != 0x80018318u)) return 0;
    inside = 1;
    f_80094978();
    inside = 0;
    if (cpu.r[2]) rt_logf("level: all pieces at level end (ra %08x, db %d) -> normal exit: Final Level Behavior = Enhanced\n",
                          ra, hooks_level);
    cpu.r[2] = 0;
    cpu.r[31] = ra;
    return 1;
}
/* "Final level unlocked!" screen (part of opt.final_level): 80093048 = one
   puzzle message screen (fade in, wait for X, fade out). Its caller 80094978 (all 12 pieces, ra 800949d0) first sets
   up the "You did it!" text with 80094178: three line objects (0x2c bytes each) at 0x800E7300 (yellow, pink, pink)
   and their drop shadows at 0x800E7390 (x + 2, y + 2); +0x14 = string, +8 = x, +0xa = y; 8002e144(obj, 1) centres
   a line. After that screen we point the lines at our two strings, hide the third and run 80093048 again.
   The strings are put on the game's stack for the time of the call. */
void f_80093048(void);
void f_8002e144(void);
int rt_hook_80093048(void) {
    static int inside;
    uint32_t ra = cpu.r[31];
    if (inside || ra != 0x800949d0u || !opt.final_level) return 0;
    inside = 1;
    f_80093048();                                              /* "You did it!" */
    const uint32_t T = 0x800E7300u, SH = 0x800E7390u, L = 0x2cu;
    static const char *const say[][2] = {   /* by GAME_ */
        { "Final level unlocked!", "Go see what's on TV!" }, { "Dernier niveau ouvert !", "Regarde la TV !" },
        { "Letztes Level frei!", "Schau auf den Fernseher!" }, { "Livello finale sbloccato!", "Guarda la TV!" },
        { "Laatste level open!", "Kijk op de TV!" }, { "Nivel final abierto", "Mira la tele" } };
    const char *top = say[REGION_LANG][0], *bot = say[REGION_LANG][1];
    const uint32_t sp = cpu.r[29], a_top = sp - 64, a_bot = sp - 32, a_none = sp - 4;
    for (unsigned i = 0; i < 64; i++) mem_w8(a_top + i, 0);
    for (unsigned i = 0; top[i]; i++) mem_w8(a_top + i, (uint8_t)top[i]);
    for (unsigned i = 0; bot[i]; i++) mem_w8(a_bot + i, (uint8_t)bot[i]);
    cpu.r[29] = sp - 80;
    uint32_t okeep[2][3][3];                                   /* string, x, y of each line + shadow */
    for (int s = 0; s < 2; s++)
        for (int n = 0; n < 3; n++) {
            uint32_t o = (s ? SH : T) + n * L;
            okeep[s][n][0] = mem_r32(o + 0x14); okeep[s][n][1] = mem_r16(o + 8); okeep[s][n][2] = mem_r16(o + 0xa);
        }
    uint32_t str[3] = { a_top, a_bot, a_none };
    int16_t y[3] = { -53, -28, -15 };                          /* two lines centred where the three were (-65..-15) */
    uint32_t save[32];
    memcpy(save, cpu.r, sizeof save);
    for (int n = 0; n < 3; n++) {
        uint32_t o = T + n * L, sh = SH + n * L;
        mem_w32(o + 0x14, str[n]); mem_w32(sh + 0x14, str[n]);
        mem_w16(o + 0xa, (uint16_t)y[n]); mem_w16(sh + 0xa, (uint16_t)(y[n] + 2));
        if (n < 2) { cpu.r[4] = o; cpu.r[5] = 1; cpu.r[31] = 0x800949d0u; f_8002e144(); }
        mem_w16(sh + 8, (uint16_t)(mem_r16(o + 8) + 2));
    }
    memcpy(cpu.r, save, sizeof save);
    rt_logf("puzzle: all pieces -> extra screen \"%s / %s\"\n", top, bot);
    cpu.r[31] = ra;
    f_80093048();                                              /* "Final level unlocked! / Go see what's on TV!" */
    for (int s = 0; s < 2; s++)
        for (int n = 0; n < 3; n++) {
            uint32_t o = (s ? SH : T) + n * L;
            mem_w32(o + 0x14, okeep[s][n][0]); mem_w16(o + 8, (uint16_t)okeep[s][n][1]); mem_w16(o + 0xa, (uint16_t)okeep[s][n][2]);
        }
    cpu.r[29] = sp;
    inside = 0;
    return 1;
}
/* Walk After Shooting (opt.shot_walk): 80057214(obj, speed) stores the animation speed obj+0xe4 (4096 = 1x, clamped
   2048..16384); the keyframe step 80055d40 uses ticks * e4 >> 12 for both animation layers (anim ids obj+0xa8,
   obj+0xb4). Firing while walking (Angelica's laser, Triangle) sets anim 0x27 at 0x2000 through 800572a8 (from
   8005a7a4; the store has ra 800572fc and the anim in s1); the layers play anim 0x32 and then go back to the walk
   anims without touching e4, so the walk goes on at 2x until the player stops (a state change through 8005b2d8 sets
   0x1000 again). Same in PCSX-Redux, i.e. the original game. Fixed (1): the walk body hook below puts the walk's
   own speed back (0x800 for model 8, else 0x1000, as 8005a068 picks) on the first walking frame where neither layer
   plays 0x27 / 0x32 any more. RUGRATS_SHOTWALK=0/1, RUGRATS_ANIMSPEEDLOG=1 logs the player's speed writes. */
#define ANIM_PLAYER 0x800E2B48u
static int shot_walk_pending;   /* the player's last speed write was a shot's 0x2000 */
int rt_hook_80057214(void) {
    static int logon = -1;
    if (logon < 0) logon = getenv("RUGRATS_ANIMSPEEDLOG") != NULL;
    if (cpu.r[4] != ANIM_PLAYER) return 0;
    if (logon) rt_logf("animspeed: %d ra %08x s1 %d state %d vbl %u\n", (int32_t)cpu.r[5], cpu.r[31],
                       (int16_t)cpu.r[17], mem_r8(cpu.r[4] + 397), hooks_frame());
    shot_walk_pending = cpu.r[31] == 0x800572fcu && (int16_t)cpu.r[17] == 0x27 && cpu.r[5] == 0x2000;
    return 0;
}
static void shot_walk_check(uint32_t obj) {
    if (!shot_walk_pending || obj != ANIM_PLAYER) return;
    if (!opt.shot_walk) { shot_walk_pending = 0; return; }
    const int a = (int16_t)mem_r16(obj + 0xa8), b = (int16_t)mem_r16(obj + 0xb4);
    if (a == 0x27 || a == 0x32 || b == 0x27 || b == 0x32) return;   /* shot still playing */
    shot_walk_pending = 0;
    if ((int16_t)mem_r16(obj + 0xe4) != 0x2000) return;
    mem_w16(obj + 0xe4, mem_r16(obj + 0x96) == 8 ? 0x800 : 0x1000);
    if (getenv("RUGRATS_ANIMSPEEDLOG")) rt_logf("animspeed: walk after shot -> %d vbl %u\n", (int16_t)mem_r16(obj + 0xe4), hooks_frame());
}
/* Wall Bonk (opt.wall_bonk): the player's walk state body 8005e1f4 (only caller: state 2 handler 8005ec7c) asks for
   state 9 = bonk (byte obj+396; anim 6, sound 8 for Tommy, ~0.4 s without control; handler 8005d030) when the player
   hits a wall with the stick still held (request sites 8005e530 / 8005e69c, the only ones in the game). Off: that
   request becomes 0 (idle), which the game itself picks for a soft stop; holding into the wall from idle stays idle. */
void f_8005e1f4(void);
int rt_hook_8005e1f4(void) {
    static int inside;
    if (!inside) shot_walk_check(cpu.r[4]);              /* Walk After Shooting */
    if (inside || opt.wall_bonk) return 0;
    uint32_t obj = cpu.r[4];
    inside = 1;
    f_8005e1f4();                                        /* the original */
    inside = 0;
    if (mem_r8(obj + 396) == 9) mem_w8(obj + 396, 0);
    return 1;
}
/* Character Turning (opt.npc_turn). AI characters (obj+0 flag 0x4000, set up by 80081bac: Spike, babies following the
   player, Angelica, clerks and other NPCs) turn toward their goal obj+0x67c in 800820e0 (called from the character
   update 8005a068 via 80082264): it sets the target heading obj+0x2c, steps the yaw obj+0x24 by up to gp+0x5c4, and
   while the character is idle (obj+0x18c == 0) with heading left to turn it sets obj+0x688 bit 0x10000. The idle
   handler 8005d11c asks 80059204(obj), which for AI characters returns -1 while that bit is set (never +1: always
   the left turn), and then plays generic anim 0x35 = anim 0x3f (8005bbf4 also asks it for the anim speed). The turn
   ids 0x3f / 0x40 are no turn animations: each character's anim row (obj+0xEC) points them at the data of anims 2 / 1,
   the two halves of its walk cycle. When the goal keeps moving (a follower's goal is the player, Spike's leash in the
   hub yard keeps him home while his goal tracks Tommy), the character walks in place for as long as it turns
   (original game; user report 2026-11-28: Spike in the hub, Tommy / Phil / Lil in Chuckie's Glasses, Angelica in
   Circus Angelicus, Chuckie in Toy Palace). Fixed: 80059204 answers 0 for AI characters, so they turn in their idle
   pose (800820e0 still does the turning; the idle handler puts the idle anim back). The player (no 0x4000 flag) keeps
   the step-turn. RUGRATS_TURNLOG=1 logs each AI character the first time it would have started the step-turn. */
int rt_hook_80059204(void) {
    const uint32_t obj = cpu.r[4];
    static int log = -1;
    if (log < 0) log = getenv("RUGRATS_TURNLOG") != NULL;
    if (log && (mem_r32(obj) & 0x4000u) && (mem_r32(obj + 0x688) & 0x10000u) && cpu.r[31] == 0x8005d81cu) {
        static uint32_t seen[64]; static int nseen, lvl = -1;
        if (lvl != hooks_level) { lvl = hooks_level; nseen = 0; }
        int i = 0;
        while (i < nseen && seen[i] != obj) i++;
        if (i == nseen && nseen < 64) {
            seen[nseen++] = obj;
            rt_logf("turnlog: db %d obj %08x id %x type %d ai %d state %d anim %x vbl %u\n", hooks_level, obj,
                    mem_r16(obj + 0x96), (int16_t)mem_r16(obj + 0x15c), mem_r16(obj + 0x66e), mem_r8(obj + 0x699),
                    (int16_t)mem_r16(obj + 0xa8), hooks_frame());
        }
    }
    if (!opt.npc_turn || !(mem_r32(obj) & 0x4000u)) return 0;
    cpu.r[2] = 0;
    return 1;
}
/* Circus Jump Carryover (opt.circus_jump). gp+0xd50 (byte 0x800C4BD0) is Circus Angelicus' (db 11) ride state, stepped
   by the player update 8005a068 only in db 11 (8005878c sets 8 at the ride start; the trike ramp goes 2 -> 3 -> 1 -> 9,
   the diving-board launch sets 7). Nothing clears it when the level ends, but two player routines read it in every
   level: the jump/fall launch 80060f1c (anim 0x26 with state 7: vertical launch speed x2 plus the push at 0x800E31E8)
   and the air movement 80061330 (state 7: horizontal air step << 3). So after a Circus run that ended in state 7,
   Tommy jumps much further everywhere until the game is restarted (original game; user report 2026-11-28, hub stair
   hops 591 vs 494 units). A fresh boot has 0 there. Fixed: outside db 11 both routines first put it back to 0. */
static void circus_state_clear(void) {
    if (opt.circus_jump && mem_r32(0x800C5678u) != 11 && mem_r8(0x800C4BD0u)) {
        static int log = -1;
        if (log < 0) log = getenv("RUGRATS_CJLOG") != NULL;
        if (log) rt_logf("circus jump: cleared ride state %u in db %u (vbl %u)\n", mem_r8(0x800C4BD0u),
                         mem_r32(0x800C5678u), hooks_frame());
        mem_w8(0x800C4BD0u, 0);
    }
}
int rt_hook_80060f1c(void) { circus_state_clear(); return 0; }
int rt_hook_80061330(void) { circus_state_clear(); return 0; }
/* Player walk step 8005e134(obj), called by the walk body every frame: adds dir * step to this frame's velocity
   (obj+216/218/220, int16; reset every frame), with dir = VectorNormal(obj+376..384) (8009f278, 4096 = 1) and
   step = trunc(speed obj+388 * ticks * 400 / 4096), each axis then truncated again (80076944: v * step >> 12, rounded
   toward 0). Fine at 30 fps (10 ticks), but at high fps the per-frame steps are small and the rounding eats them: in
   the soap (speed 17) Tommy walked 454 u/s at 30 fps, 424 at 60, 300 at 144, 120 at 240 (PCSX-Redux: ~463). Normal
   walking lost ~1-2% at 120 fps the same way. Native version: the 30 fps step (10 ticks, the game's own rounding),
   times ticks / 10 per frame, with the remainder carried per object, so every frame rate moves exactly like 30 fps.
   RUGRATS_WALKSTEP=0 = original (A/B). */
void f_8009f278(void);
int rt_hook_8005e134(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_WALKSTEP"); on = e ? atoi(e) != 0 : 1; }
    if (!on) return 0;
    static struct { uint32_t obj; int32_t rem[3]; } acc[8];
    const uint32_t obj = cpu.r[4], sp = cpu.r[29], ra = cpu.r[31];
    const int32_t ticks = (int32_t)mem_r32(cpu.r[28] + 156);
    int32_t step = (int32_t)mem_r32(obj + 388) * 10 * 400;   /* the original step at 10 ticks */
    if (step < 0) step += 4095;
    step >>= 12;
    /* dir = VectorNormal(obj+376) into free stack below sp (the guest's own routine, same rounding) */
    const uint32_t tmp = sp - 0x40;
    cpu.r[4] = obj + 376; cpu.r[5] = tmp; cpu.r[29] = sp - 0x80;
    f_8009f278();
    cpu.r[29] = sp; cpu.r[31] = ra;
    int k = 0;
    while (k < 8 && acc[k].obj != obj && acc[k].obj) k++;
    if (k == 8) { k = 0; }
    if (acc[k].obj != obj) { acc[k].obj = obj; acc[k].rem[0] = acc[k].rem[1] = acc[k].rem[2] = 0; }
    for (int i = 0; i < 3; i++) {
        int32_t c = (int32_t)mem_r32(tmp + 4 * i) * step;
        if (c < 0) c += 4095;
        c >>= 12;                                            /* this axis' 30 fps step, game rounding */
        int32_t t = c * ticks + acc[k].rem[i];               /* tenths of it per frame, remainder kept */
        int32_t d = t / 10;
        acc[k].rem[i] = t - d * 10;
        const uint32_t va = obj + 216 + 2 * i;
        mem_w16(va, (mem_r16(va) + (uint32_t)d) & 0xFFFF);
    }
    return 1;
}
/* Streamed in-engine cutscenes: 8007412c (once per cutscene frame) waits for the CD callback 80019c88's flag gp+104,
   takes the packet at gp+96 and returns 1 = "cutscene over" if its frame number (halfword +0) is below the current
   frame gp+3508 (or the packet is 0xDDDDDDDD). OPEN.BIN (opening cinematic, 1412 frames) has empty padding sectors
   (submode 0, all zero, on the filter's channel: LBA 27, 29-31) between the first frames. A PS1 renders slowly enough
   that a real frame sector has replaced them by its next fetch (PCSX-Redux plays all 1412 frames); our fast loop
   fetched one at once, read it as frame 0 < 1 and ended the cinematic after one frame. So: a ready packet whose first
   8 bytes are zero is dropped (flag cleared) and we keep advancing time until a real one arrives. A real packet never
   starts with 8 zero bytes (frame number + size, or a header magic). RUGRATS_CUTPAD=0 = old behaviour.
   Debug: RUGRATS_CUTLOG=1 logs each packet taken (frame number vs counter) and each new stream header. */
/* Smooth cutscenes (2026-11-21, user: in-engine cutscenes ran at ~18.8 fps). The stream is CD paced: one packet per
   4 data sectors = 18.75 packets/s, and the player loop 8007424c renders once per packet. A packet (after its 0x18
   byte header: +0 frame, +4/+8/+c camera position, +0x10/+0x14 camera quaternion as 4 x 13-bit, top 6 bits of each
   = object / character record counts) holds only absolute transforms:
   - objects (80073c34, 0x18 B): quaternion (w0/w1, 13-bit each) -> matrix obj+4 (8001f9fc), position +8..+10 ->
     obj+0x18..0x20, id +0x14 (800461f4); top bits = face / anim handlers 80074ec0 / 80075304;
   - characters (80073f08, 0x10 B + bones x 8 B): position -> obj+0x18, id +0xc, bone count +0xe; each bone = index
     (top 6 bits) + quaternion into the skeleton (obj+0x154), then 8002b240 builds the bone matrices.
   So between packets the loop is let run once per presented frame (the cutscene chain gets the gameplay pacing,
   menu_loop) and each frame shows camera, objects and bones blended between the last two packets (positions lerp,
   quaternions nlerp), t = time since the newest packet arrived (80019c88 hook) / packet interval. That shows the
   picture one packet (~53 ms) late; face / mouth changes and sounds stay on time. Camera cut (big jump) or a frame
   number gap: no blend. Fade-out at the end (loop s2 += 25 per pass) is undone on the extra passes so it keeps its
   speed. Only with the real-time step on. RUGRATS_CUTSMOOTH=0 = off (old 18.75 fps); RUGRATS_CUTSMLOG=1 logs packets. */
#define CUTP_MAX 2048
#define CUTH 4
static uint8_t cuth[CUTH][CUTP_MAX];       /* the last packets (copies: the CD ring gets reused), oldest first */
static int32_t cuth_f[CUTH];               /* their frame numbers */
static uint8_t cuth_cut[CUTH];             /* 1: camera cut / frame gap from the copy before it (no blend) */
/* Companions of objects 0x1fe / 0x1ff (0x259 / 0x25a: the fridge door halves, flag 0x20 = drawn from the Euler angle
   obj+0x24): 80073c34 adds 50 to their angle per packet from frame 51 (a 90-degree swing over ~20 packets). That
   counter is per packet, not in the packet: kept per copy (value after the packet), blended like the rest, and the
   true value is put back before the next packet so the += 50 does not drift. */
static int16_t cuth_ang[CUTH][2]; static uint8_t cuth_angv[CUTH][2];
static int cut_ang_i = -1, cut_ang_b;   /* the pair cut_apply is drawing (copy indices) */
static int cutp_n;                         /* valid copies */
#define CUTA 32
static int32_t ca_f[CUTA]; static uint64_t ca_t[CUTA]; static int ca_n;   /* arrivals (frame, time), oldest first */
static uint32_t cut_ready_cyc;             /* when the CD callback last set the packet-ready flag */
static uint64_t cclk64; static uint32_t cclk32;
static uint64_t cut_now64(void) { cclk64 += (uint32_t)(cpu.cycles - cclk32); cclk32 = cpu.cycles; return cclk64; }
static uint32_t cutsm_last_vbl;
static int cutsm_lg = -1;
static int cutsm_active(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_CUTSMOOTH"); on = e ? atoi(e) != 0 : 1; }
    return on && opt.fixed_timestep && opt.cut_smooth;
}
static uint32_t cutp_r32(const uint8_t *p, uint32_t o) { uint32_t v; memcpy(&v, p + o, 4); return v; }
static int32_t sx13(uint32_t v) { return (int32_t)(v << 19) >> 19; }
/* packet length from its record counts, 0 if malformed */
static uint32_t cutp_len(uint32_t p) {
    uint32_t n = 0x18, no = mem_r32(p + 0x10) >> 26, nc = mem_r32(p + 0x14) >> 26;
    n += no * 0x18;
    for (uint32_t i = 0; i < nc; i++) {
        if (n + 0x10 > CUTP_MAX) return 0;
        n += 0x10 + mem_r8(p + n + 0xe) * 8u;
    }
    return n <= CUTP_MAX ? n : 0;
}
static void q_unpack(uint32_t w0, uint32_t w1, int32_t q[4]) {
    q[0] = sx13(w0); q[1] = sx13(w0 >> 13); q[2] = sx13(w1); q[3] = sx13(w1 >> 13);
}
/* nlerp a -> b by t, keeping b's length (the game normalises anyway; this keeps 13-bit range) */
static void q_blend(const int32_t a[4], const int32_t b[4], double t, int32_t r[4]) {
    double d = 0, lb = 0, o[4], lo = 0;
    for (int i = 0; i < 4; i++) { d += (double)a[i] * b[i]; lb += (double)b[i] * b[i]; }
    const double s = d < 0 ? -1.0 : 1.0;
    for (int i = 0; i < 4; i++) { o[i] = s * a[i] + (b[i] - s * a[i]) * t; lo += o[i] * o[i]; }
    const double k = lo > 0 ? sqrt(lb / lo) : 1.0;
    for (int i = 0; i < 4; i++) {
        double v = o[i] * k; v = v > 4095 ? 4095 : v < -4096 ? -4096 : v;
        r[i] = (int32_t)lround(v);
    }
}
static int32_t lerp32(int32_t a, int32_t b, double t) { return (int32_t)lround(a + ((double)b - a) * t); }
static uint32_t gcall(uint32_t fn_ra, void (*fn)(void), uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    cpu.r[4] = a0; cpu.r[5] = a1; cpu.r[6] = a2; cpu.r[7] = a3; cpu.r[31] = fn_ra;
    fn();
    return cpu.r[2];
}
void f_80073b08(void); void f_800461f4(void); void f_8001f88c(void); void f_8001f9fc(void); void f_8004a34c(void);
void f_8004a218(void); void f_8002b240(void); void f_80019c88(void);
/* ---- Alphabet block in the hub (part of Hub World Enhancements, 2026-11-30, user) --------------------------------
   The hub spawns five alphabet blocks (391..395, script ids 55..59) on the living room floor, but the set-up after the
   "Reptar Puzzle" cutscene (800732d4 case 7, also run on every later hub load: bit 4 of 0x800C56A8) hides them:
   80078bc4 takes the object out of its room list and sets its room (obj+59) to 255. With the option on, the one block
   Egg Hunt also has (392, script id 57) is put back at its Egg Hunt spot with the game's own room call (8004a34c, what
   its show-by-id 80078c68 uses); the other four stay hidden. Only once it IS hidden (so never before the set-up), not
   in a cutscene, and once per level load (`hubblk_done`, reset by 80046340, in save states): a carried or moved block
   is left alone. It already has the pick-up bit. Debug: RUGRATS_HUBBLOCKLOG=1. */
void hooks_hubblock_frame(void) {
    if (hubblk_done || mem_r32(0x800C5678u) != 1 || !hubrooms_on()) return;
    if (!(mem_r32(0x800C56A8u) & 4u) || hooks_cutscene_running()) return;
    uint32_t save[32];
    memcpy(save, cpu.r, sizeof save);
    const uint32_t obj = gcall(0x80078be4u, f_800461f4, 57, 0, 0, 0);
    if (obj && mem_r16(obj + 150) == 392 && mem_r8(obj + 59) == 0xff) {
        mem_w32(obj + 24, 10295); mem_w32(obj + 28, 765); mem_w32(obj + 32, 9197);
        gcall(0x80078cbcu, f_8004a34c, obj, 0, 0, 0);
        if (mem_r8(obj + 59) != 0xff) hubblk_done = 1;
        if (getenv("RUGRATS_HUBBLOCKLOG")) rt_logf("hubblock: obj %08x shown, room %d flags %08x\n", obj, mem_r8(obj + 59), mem_r32(obj));
    }
    memcpy(cpu.r, save, sizeof cpu.r);
}
/* ---- Baby gate (part of Hub World Enhancements, 2026-12-20, user) --------------------------------------------------
   The playpen gate in the living room (object 431, spawn id 453) is an ordinary hinged door (init 8004860c, Triangle
   handler obj+0x54 = 8004f4a0, step obj+0x44 = 8004f868 every 1/30 s) that was never finished: the hub places it
   already open (base yaw 1308 = 115 degrees), so Triangle swung it another 110 degrees into its own fence, at speed 32
   (doors: 512 / 1024), where a step is 1 unit and the "past the target" end test is never met: stuck for good.
   Here it gets a real shut position (base yaw 0 = the gap in the pen, as in the unused house db 22) and starts open at
   1308, so the room looks as before. Triangle shuts it, or opens it away from Tommy: outward (1308) from inside the
   pen, inward (GATE_IN, clear of the fence beside the hinge) from outside. The game's own step does the rest; it waits
   while someone stands in the way. Fields: +0xa8 angle, +0xae shut, +0xb0 speed, +0xb6 open, +0xba target, +0xc0 base
   yaw, +0xcc timer, +0xd0 1 = door sounds, +0x3c bit 1 = open. Also repairs states saved with the old gate.
   A streamed cutscene gets it back in the disc's pose. Option off: back to the disc's values. RUGRATS_GATELOG=1 logs. */
#define GATE_OPEN 1308
#define GATE_IN   (-1024)
#define GATE_Z    18532
static int gate_is(uint32_t o) {
    return o && mem_r16(o + 150) == 431 && mem_r32(o + 0x54) == 0x8004f4a0u && (int32_t)mem_r32(o + 24) == 4843 &&
           (int32_t)mem_r32(o + 32) == GATE_Z;
}
static int gate_fixed(uint32_t o) { return mem_r32(o + 0xc0) == 0; }   /* the disc's gate has 1308 here */
static void gate_pose(uint32_t o, int fix) {   /* standing open where the disc has it, no swing running */
    const uint32_t tmr = mem_r32(o + 0xcc);
    if (tmr) gcall(0x80072bf0u, f_80072bac, tmr, 0, 0, 0);
    mem_w32(o + 0xcc, 0);
    mem_w32(o + 0xc0, fix ? 0 : GATE_OPEN);
    mem_w16(o + 0xa8, fix ? GATE_OPEN : 0);
    mem_w16(o + 0xb0, fix ? 512 : 32);
    mem_w16(o + 0xb6, fix ? GATE_OPEN : 1250);
    mem_w16(o + 0xba, 0);
    mem_w8(o + 0xd0, fix ? 1 : 0);
    mem_w16(o + 0x24, GATE_OPEN);
    mem_w32(o + 0x3c, fix ? mem_r32(o + 0x3c) | 2u : mem_r32(o + 0x3c) & ~2u);
    if (getenv("RUGRATS_GATELOG")) rt_logf("gate: obj %08x %s\n", o, fix ? "open, can be shut" : "as on the disc");
}
static void gate_check(int cutscene) {
    if (mem_r32(0x800C5678u) != 1) return;
    uint32_t save[32];
    memcpy(save, cpu.r, sizeof save);
    const uint32_t o = gcall(0x80078be4u, f_800461f4, 453, 0, 0, 0);
    if (gate_is(o)) {
        const int fix = hubrooms_on();
        if (gate_fixed(o) != fix) gate_pose(o, fix);
        else if (cutscene && fix && (mem_r32(o + 0xcc) || (int16_t)mem_r16(o + 0xa8) != GATE_OPEN)) gate_pose(o, 1);
    }
    memcpy(cpu.r, save, sizeof cpu.r);
}
void hooks_gate_frame(void) { if (!hooks_cutscene_running()) gate_check(0); }
void hooks_gate_cut(void) { gate_check(1); }
/* The Triangle finder 800631d8 measures reach and facing to an object's origin, for a door its hinge. The gate is longer
   (2151) than the doors, so its latch half could not be used. When the finder found nothing: the gate counts if the
   player stands within GATE_REACH of any point along it and faces that point (within 60 degrees). Same result fields. */
#define GATE_REACH 900
void hooks_gate_reach(uint32_t p) {
    if (p != 0x800E2B48u || mem_r32(p + 244) || mem_r32(p + 248) || mem_r32(0x800C5678u) != 1 || !hubrooms_on() ||
        mem_r8(cpu.r[28] + 0x484)) return;
    uint32_t save[32];
    memcpy(save, cpu.r, sizeof save);
    const uint32_t o = gcall(0x80078be4u, f_800461f4, 453, 0, 0, 0);
    memcpy(cpu.r, save, sizeof cpu.r);
    if (!gate_is(o) || !gate_fixed(o)) return;
    const double a = (int16_t)mem_r16(o + 0x24) * 6.283185307 / 4096, dx = cos(a), dz = -sin(a);
    const double px = (int32_t)mem_r32(p + 24) - (int32_t)mem_r32(o + 24), pz = (int32_t)mem_r32(p + 32) - (int32_t)mem_r32(o + 32);
    double t = px * dx + pz * dz;
    t = t < 0 ? 0 : t > 2151 ? 2151 : t;
    const double vx = t * dx - px, vz = t * dz - pz, d = sqrt(vx * vx + vz * vz);
    const double fx = (int16_t)mem_r16(p + 8) / 4096.0, fz = (int16_t)mem_r16(p + 20) / 4096.0;
    if (abs((int32_t)mem_r32(p + 28) - 779) > 400 || d > GATE_REACH || vx * fx + vz * fz < 0.5 * d) return;
    mem_w32(p + 244, o);
    mem_w8(p + 252, 0);
}
void f_8006f26c(void);
int rt_hook_8004f4a0(void) {   /* Triangle on a hinged door (door, player) */
    const uint32_t o = cpu.r[4], pl = cpu.r[5];
    if (mem_r32(0x800C5678u) != 1 || !gate_is(o) || !gate_fixed(o)) return 0;
    if (mem_r32(o + 0xcc)) { cpu.r[2] = 1; return 1; }                 /* still swinging */
    const int open = (mem_r32(o + 0x3c) & 2u) != 0;
    const int to = (int32_t)mem_r32(pl + 32) > GATE_Z ? GATE_OPEN : GATE_IN;
    if (!open) mem_w16(o + 0xb6, (uint16_t)to);
    mem_w16(o + 0xba, open ? 0 : (uint16_t)to);
    uint32_t save[32];
    memcpy(save, cpu.r, sizeof save);
    gcall(0x8004f690u, f_8006f26c, open ? 0xf : 0xe, 0, 0, 0);          /* the doors' own sounds */
    const uint32_t tmr = gcall(0x8004f6b4u, f_80072b48, o, 0x88, 0, 0);
    memcpy(cpu.r, save, sizeof cpu.r);
    mem_w32(o + 0xcc, tmr);
    if (getenv("RUGRATS_GATELOG")) rt_logf("gate: %s to %d\n", open ? "shutting" : "opening", open ? 0 : to);
    cpu.r[2] = (uint32_t)-1;
    return 1;
}
/* ---- Sleeping Grandpa (part of Hub World Enhancements, 2026-11-26, user) -------------------------------------------
   The opening cinematic (OPEN.BIN, before the title) shows Grandpa asleep in the living room's green armchair. He is
   character record id 0xd there (LP 5, 16 bones), at 8652,-70,13155 for packets 1..169 (then moved below the floor).
   In the hub the same object (id 0xd via 800461f4) exists but is parked out of sight (room 0). With the option on,
   in db 1 gameplay he is put back in the chair each game frame with the cinematic's own sleeping animation: the
   169 poses are read once from the player's disc (OPEN.BIN at LBA 26: one packet per data sector, header 0x18 B,
   object records 0x18 B, character records 0x10 B + 8 B per bone, see "Smooth cutscenes" below), played at the
   cinematic's 30 poses/s forwards then backwards (no pop at the loop), blended between poses (q_blend). Placement is
   what the cutscene player does: Euler obj+0x24 = 0, position obj+0x18, 8004a218 (re-files it in the room for that
   position), bone quaternions into the skeleton obj+0x154, 8002b240 builds the bone matrices. Not while a streamed
   cutscene runs (hub cutscenes place him themselves). RUGRATS_GRANDPA=0/1 overrides; RUGRATS_GRANDPALOG=1 logs. */
#define GPA_MAXF 256
#define GPA_MAXB 24
#define GPA_ID 0xd
static int gpa_ok, gpa_nf, gpa_nb, gpa_lg = -1;
static int32_t gpa_pos[3];
static uint8_t gpa_bi[GPA_MAXB];
static int16_t gpa_q[GPA_MAXF][GPA_MAXB][4];
static uint32_t gpa_ticks;                 /* game ticks (1/300 s) he has been asleep in the chair (saved in states) */
int cd_disc_read(uint32_t lba, uint8_t *out);
int hubrooms_on(void);
static int gpa_load(void) {
    if (gpa_ok) return gpa_ok > 0;
    gpa_ok = -1;
    static uint8_t sec[2352];
    const uint32_t first = disc_lba(26);
    if (!first || !cd_disc_read(first, sec) || cutp_r32(sec + 24, 0) != 0xF00DBABEu) { rt_logf("grandpa: OPEN.BIN header not found\n"); return 0; }
    for (uint32_t lba = first + 1; lba < first + 7071 && gpa_nf < GPA_MAXF; lba++) {
        if (!cd_disc_read(lba, sec)) break;
        if (sec[18] != 0x08) continue;                         /* data sectors only (XA audio / padding: not 0x08) */
        const uint8_t *p = sec + 24;
        const uint32_t w0 = cutp_r32(p, 0);
        if (!w0 || w0 == 0xDDDDDDDDu || (int)(w0 & 0xFFFF) != gpa_nf + 1) continue;
        const uint32_t no = cutp_r32(p, 0x10) >> 26, nc = cutp_r32(p, 0x14) >> 26;
        uint32_t o = 0x18 + no * 0x18;
        int found = 0;
        for (uint32_t i = 0; i < nc && o + 0x10 <= 2048; i++) {
            const uint32_t nb = p[o + 0xe];
            if (o + 0x10 + nb * 8 > 2048) break;
            if ((cutp_r32(p, o + 0xc) & 0xFFFF) == GPA_ID) {
                int32_t pos[3];
                for (int k = 0; k < 3; k++) pos[k] = (int32_t)cutp_r32(p, o + k * 4);
                if (gpa_nf == 0) {
                    if (!nb || nb > GPA_MAXB) break;
                    memcpy(gpa_pos, pos, sizeof pos); gpa_nb = (int)nb;
                    for (uint32_t b = 0; b < nb; b++) gpa_bi[b] = (uint8_t)(cutp_r32(p, o + 0x10 + b * 8) >> 26);
                } else if (memcmp(pos, gpa_pos, sizeof pos) || (int)nb != gpa_nb) break;   /* moved away: shot over */
                int same = 1;
                for (uint32_t b = 0; b < nb; b++) {
                    const uint32_t a = cutp_r32(p, o + 0x10 + b * 8), c = cutp_r32(p, o + 0x14 + b * 8);
                    if ((a >> 26) != gpa_bi[b]) same = 0;
                    int32_t q[4]; q_unpack(a, c, q);
                    for (int k = 0; k < 4; k++) gpa_q[gpa_nf][b][k] = (int16_t)q[k];
                }
                if (same) { gpa_nf++; found = 1; }
                break;
            }
            o += 0x10 + nb * 8;
        }
        if (!found) break;
    }
    if (gpa_nf >= 30) gpa_ok = 1;
    rt_logf("grandpa: %d sleeping poses from OPEN.BIN, %d bones, at %d %d %d%s\n", gpa_nf, gpa_nb, gpa_pos[0],
            gpa_pos[1], gpa_pos[2], gpa_ok > 0 ? "" : " (too few, off)");
    return gpa_ok > 0;
}
static int grandpa_on(void) {
    static int env = -2;
    if (env == -2) { const char *e = getenv("RUGRATS_GRANDPA"); env = e ? atoi(e) != 0 : -1; }
    return env >= 0 ? env : hubrooms_on();
}
/* Eyes (2026-11-26, user: "his eyes aren't closed"). Character eye frames are 4bpp 32x32 TIM strips on the disc
   (DATA/MENU/TIMS/xxEYES.TIM: 64-byte header + frames of 512 bytes: 0 open, 1 shut, 2 half). Which characters' strips
   a level loads is a per-db mask (table 0x800B91A0 + 4*db -> gp+3568 = 0x800C4C70, stored at 80017e7c / before
   8007489c; loader 80074b9c: bit set -> file read 800195e0(id) -> buffer + 64 into gp+35xx). Grandpa (id 13) = bit 0x40,
   GREYES.TIM file id 538 -> gp+3548; 80075304(13, frame) LoadImages that frame to VRAM (832,384) 8x32 (his mouth is
   bit 0x80, gp+3592, 856,384: not touched). Only Aisle 7 (db 3) and Touchdown Tommy (21) have bit 0x40; the hub (0x2b3b)
   does not, so its VRAM keeps the sheet's own copy = frame 0, open (checked byte-identical). With the option on, the
   hub's mask gets bit 0x40 when the loader runs (the game then loads and later frees the 1.6 KB strip itself), and the
   shut frame is uploaded once per visit through 80075304 (again after a streamed cutscene, which may upload its own
   frames). A state saved in the hub by an older build has no strip loaded: eyes stay open until the house loads again. */
static int gpa_eyes;                       /* shut frame uploaded this visit */
int rt_hook_80074b9c(void) {
    if (grandpa_on() && mem_r32(0x800C4C70u) == mem_r32(0x800B91A4u) && !(mem_r32(0x800C4C70u) & 0x40u)) {
        mem_w32(0x800C4C70u, mem_r32(0x800C4C70u) | 0x40u);
        if (getenv("RUGRATS_GRANDPALOG")) rt_logf("grandpa: hub eye mask -> %08x (GREYES.TIM)\n", mem_r32(0x800C4C70u));
    }
    gpa_eyes = 0;
    return 0;
}
/* ---- Mini golf mouths (Minigolf Fixes, 2026-12-02, user: Chuckie's mouth doesn't move when he cheers) ----------------
   80074ec0(a0 = frame, a1 = character id) copies mouth frame a0 (>= 10: minus 10) of that character's strip, 8x32
   16-bit pixels = 512 B each after a 0x40-byte header, to the face's spot in VRAM, but only when the strip's bit is
   in the level's mask gp+3568 (loader 80074b9c). The golf holes (db 23..31) load few mouth strips (most: 0x1015 =
   eyes only; db 25 0x3337, db 27 0x333f, db 30 0x1017), so the cutscene's mouth frames for the others are dropped.
   With the option on, in golf a frame for a strip that is not loaded is read from the player's disc (the same file
   the loader would read) and written to that VRAM spot here; no game memory is used. The twins (0x260/0x261) share
   strip bit 13 (file 0x220, VRAM 704,384). Chuckie: the group cheer at the end of the last hole (and others) gives
   mouth frames to Tommy, Angelica and the twins but none to Chuckie (0x6f0); when two or more of the others got the
   same frame within the last 4 vblanks and Chuckie's own record in that packet has none, he gets that frame too
   (cutscene record hook 80073f08). RUGRATS_MOUTHFIX=0/1 overrides; RUGRATS_MOUTHLOG logs; RUGRATS_MOUTHDISC=1 uses
   the disc even where the strip is loaded (checked: db 27 cheer byte-identical to the game's strips). */
typedef struct { int16_t id; uint8_t bit; uint16_t file, x, y; } Mouth;
static const Mouth mouths[] = {
    { 0x5d4, 1, 0x213, 704, 256 },    /* Tommy */
    { 0x6f0, 3, 0x214, 704, 320 },    /* Chuckie */
    { 0x258, 5, 0x221, 736, 320 },    /* Angelica */
    { 0x260, 13, 0x220, 704, 384 },   /* Phil / Lil */
    { 0x261, 13, 0x220, 704, 384 } };
#define NMOUTH ((int)(sizeof mouths / sizeof mouths[0]))
void gpu_vram_patch(int x, int y, int w, int h, const uint16_t *px);
static int mouth_lg = -1;
static int mouth_on(void) {
    static int env = -2;
    if (env == -2) { const char *e = getenv("RUGRATS_MOUTHFIX"); env = e ? atoi(e) != 0 : -1; }
    if (!(env >= 0 ? env : opt.golf_fixes)) return 0;
    const int db = (int32_t)mem_r32(0x800C5678u);
    return db >= 23 && db <= 31;
}
static const Mouth *mouth_of(int id) {
    for (int i = 0; i < NMOUTH; i++) if (mouths[i].id == id) return &mouths[i];
    return NULL;
}
/* frame of a strip not loaded, from the disc; 0 = no */
static int mouth_disc(const Mouth *m, int frame) {
    static const uint16_t ids[4] = { 0x213, 0x214, 0x221, 0x220 };
    static uint8_t *file[4]; static uint32_t size[4]; static int tried[4];
    int k = 0;
    while (k < 4 && ids[k] != m->file) k++;
    if (k == 4) return 0;
    if (!tried[k]) {
        uint8_t *crbath_disc_file(uint32_t, uint32_t *);
        file[k] = crbath_disc_file(m->file, &size[k]); tried[k] = 1;
        if (!file[k]) rt_logf("mouths: can't read file %u\n", m->file);
    }
    if (!file[k]) return 0;
    if (frame >= 10) frame -= 10;
    if (frame < 0 || 0x40u + 512u * (uint32_t)(frame + 1) > size[k]) return 0;
    uint16_t px[8 * 32];
    const uint8_t *f = file[k] + 0x40 + 512 * frame;
    for (int i = 0; i < 8 * 32; i++) px[i] = (uint16_t)(f[2 * i] | f[2 * i + 1] << 8);
    gpu_vram_patch(m->x, m->y, 8, 32, px);
    return 1;
}
int rt_hook_80074ec0(void) {
    if (!mouth_on()) return 0;
    const Mouth *m = mouth_of((int16_t)cpu.r[5]);
    static int force = -1;   /* debug RUGRATS_MOUTHDISC=1: the disc even when the game has the strip (check against it) */
    if (force < 0) force = getenv("RUGRATS_MOUTHDISC") != NULL;
    if (!m || ((mem_r32(0x800C4C70u) >> m->bit & 1u) && !force)) return 0;   /* the game's own strip */
    if (mouth_lg < 0) mouth_lg = getenv("RUGRATS_MOUTHLOG") != NULL;
    const int ok = mouth_disc(m, (int)cpu.r[4]);
    if (mouth_lg) rt_logf("mouths: %03x frame %d from the disc%s\n", m->id, (int)cpu.r[4], ok ? "" : " FAILED");
    return ok;
}
void f_80074ec0(void);
/* cutscene record player: one character's record (gp+0xdc0: +0xc u16 id, bits 24-27 mouth frame) */
int rt_hook_80073f08(void) {
    static uint32_t got_vbl[NMOUTH]; static int got_frame[NMOUTH];
    if (!mouth_on()) return 0;
    const uint32_t rec = mem_r32(0x800C3E80u + 0xdc0u), w = mem_r32(rec + 0xc);
    const int id = (int16_t)(w & 0xffffu), frame = (int)(w >> 24 & 0xfu);
    const uint32_t now = hooks_frame();
    if (id != 0x6f0) {
        for (int i = 0; i < NMOUTH; i++) if (mouths[i].id == id && frame) { got_vbl[i] = now; got_frame[i] = frame; }
        return 0;
    }
    if (frame) return 0;                              /* Chuckie has his own */
    int best = 0, n = 0;
    for (int i = 0; i < NMOUTH; i++) {
        if (mouths[i].id == 0x6f0 || now - got_vbl[i] > 4u || !got_vbl[i]) continue;
        int same = 0;
        for (int j = 0; j < NMOUTH; j++)
            if (j != i && mouths[j].id != 0x6f0 && got_vbl[j] && now - got_vbl[j] <= 4u && got_frame[j] == got_frame[i]) same++;
        if (same + 1 > n) { n = same + 1; best = got_frame[i]; }
    }
    if (n < 2) return 0;
    static int last = -1; static uint32_t last_vbl;
    if (best == last && now - last_vbl <= 1u) return 0;
    last = best; last_vbl = now;
    if (mouth_lg < 0) mouth_lg = getenv("RUGRATS_MOUTHLOG") != NULL;
    if (mouth_lg) rt_logf("mouths: Chuckie joins the group, frame %d (%d babies)\n", best, n);
    uint32_t save[32];
    memcpy(save, cpu.r, sizeof save);
    gcall(0x80073fe4u, f_80074ec0, (uint32_t)best, 0x6f0u, 0, 0);   /* the game's strip, or the disc (hook above) */
    memcpy(cpu.r, save, sizeof cpu.r);
    return 0;
}
void f_80075304(void);
void gpu_vram_patch(int x, int y, int w, int h, const uint16_t *px);
/* Fallback when the game has no strip loaded (2026-11-28, user's save: hub mask 0x2b3b, strip pointer 0 - a state
   chain that began before the eye fix, so the house loader never added bit 0x40): read GREYES.TIM straight from the
   player's disc (LBA 128219, 1600 B: 4bpp, CLUT block 0x2c, image block 8 x 96 (header x,y 256,384; the game LoadImages it to 832,384) = frames 0 open / 1 shut /
   2 half, 512 B each) and write that frame to VRAM 832,384 8x32 ourselves. Header checked; 0 = not found. */
#define GPA_EYES_LBA 128219u
static int gpa_eye_disc(int frame) {
    static uint8_t sec[2352];
    static int ok = 0;   /* 1 = sector read and checked, -1 = failed */
    if (!ok) {
        const uint8_t *d = sec + 24;
        ok = disc_lba(GPA_EYES_LBA) && cd_disc_read(disc_lba(GPA_EYES_LBA), sec) && cutp_r32(d, 0) == 0x10u && cutp_r32(d + 4, 0) == 0x08u &&
             cutp_r32(d + 52, 0) == 0x60cu && cutp_r32(d + 56, 0) == (256u | 384u << 16) && cutp_r32(d + 60, 0) == (8u | 96u << 16) ? 1 : -1;
        if (ok < 0) rt_logf("grandpa: GREYES.TIM not found at LBA %u\n", GPA_EYES_LBA);
    }
    if (ok < 0) return 0;
    uint16_t px[8 * 32];
    const uint8_t *f = sec + 24 + 64 + 512 * frame;
    for (int i = 0; i < 8 * 32; i++) px[i] = (uint16_t)(f[2 * i] | f[2 * i + 1] << 8);
    gpu_vram_patch(832, 384, 8, 32, px);
    return 1;
}
static int gpa_eyes_disc;                  /* the shut frame came from the disc (no game strip) */
static void gpa_shut_eyes(void) {
    if (gpa_eyes) return;
    if (!(mem_r32(0x800C4C70u) & 0x40u) || !mem_r32(0x800C3E80u + 3548)) {
        if (!gpa_eye_disc(1)) return;
        gpa_eyes = gpa_eyes_disc = 1;
        if (getenv("RUGRATS_GRANDPALOG")) rt_logf("grandpa: eyes shut from the disc (no strip loaded)\n");
        return;
    }
    gcall(0x80073f94u, f_80075304, 13, 1, 0, 0);
    gpa_eyes = 1; gpa_eyes_disc = 0;
    if (getenv("RUGRATS_GRANDPALOG")) rt_logf("grandpa: eyes shut (GREYES frame 1 -> VRAM 832,384)\n");
}
/* a streamed cutscene starts (packet hook 8007412c): put the open frame back, as the hub had it, so an awake Grandpa
   in a cutscene is not drawn with shut eyes; the cutscene may set its own frames, gameplay shuts them again after */
void hooks_grandpa_cut(void) {
    if (!gpa_eyes) return;
    gpa_eyes = 0;
    if (mem_r32(0x800C5678u) != 1) return;
    if (gpa_eyes_disc || !(mem_r32(0x800C4C70u) & 0x40u) || !mem_r32(0x800C3E80u + 3548)) { gpa_eye_disc(0); return; }
    uint32_t save[32];
    memcpy(save, cpu.r, sizeof save);
    gcall(0x80073f94u, f_80075304, 13, 0, 0, 0);
    memcpy(cpu.r, save, sizeof cpu.r);
    if (getenv("RUGRATS_GRANDPALOG")) rt_logf("grandpa: cutscene, eyes open again\n");
}
void hooks_grandpa_frame(void) {
    if (mem_r32(0x800C5678u) != 1) { gpa_eyes = 0; return; }
    if (hooks_cutscene_running()) { gpa_eyes = 0; return; }
    if (!grandpa_on() || !gpa_load()) return;
    if (gpa_lg < 0) gpa_lg = getenv("RUGRATS_GRANDPALOG") != NULL;
    uint32_t save[32];
    memcpy(save, cpu.r, sizeof save);
    const uint32_t obj = gcall(0x80073c68u, f_800461f4, GPA_ID, 0, 0, 0);
    const uint32_t skel = obj ? mem_r32(obj + 0x154) : 0;
    if (!obj || mem_r8(obj + 0xa6) != 1 || !skel) { memcpy(cpu.r, save, sizeof cpu.r); return; }
    { extern uint32_t gpa_obj_set(uint32_t); gpa_obj_set(obj); }
    gpa_shut_eyes();
    gpa_ticks +=mem_r32(0x800C3F1Cu);                         /* gp+156: this game frame's ticks */
    const int last = gpa_nf - 1;
    const double per = 2.0 * last, ph = fmod(gpa_ticks / 10.0, per);   /* 30 poses/s, forwards then back */
    const double u = ph > last ? per - ph : ph;
    int i = (int)u; if (i >= last) i = last - 1;
    const double t = u - i;
    mem_w16(obj + 0x24, 0); mem_w16(obj + 0x26, 0); mem_w16(obj + 0x28, 0);
    int moved = 0;
    for (int k = 0; k < 3; k++) if ((int32_t)mem_r32(obj + 0x18 + k * 4) != gpa_pos[k]) { mem_w32(obj + 0x18 + k * 4, (uint32_t)gpa_pos[k]); moved = 1; }
    if (moved) gcall(0x80074030u, f_8004a218, obj, 0, 0, 0);   /* into the chair's room list (once per visit) */
    for (int b = 0; b < gpa_nb; b++) {
        const uint32_t slot = mem_r8(skel + 0x14 + gpa_bi[b]);
        if (slot == 0xff) continue;
        int32_t qa[4], qb[4], q[4];
        for (int k = 0; k < 4; k++) { qa[k] = gpa_q[i][b][k]; qb[k] = gpa_q[i + 1][b][k]; }
        q_blend(qa, qb, t, q);
        for (int k = 0; k < 4; k++) mem_w32(skel + slot * 40u + 0x38u + k * 4, (uint32_t)q[k]);
    }
    gcall(0x800740fcu, f_8002b240, obj + 0x18, obj + 0x140, obj + 0x13c, obj + 0x8c);
    mem_w32(obj + 0x148, mem_r32(obj + 0x13c));
    if (gpa_lg) rt_logf("grandpa: obj %08x room %d pose %.2f\n", obj, (int8_t)mem_r8(obj + 0x3b), u);
    memcpy(cpu.r, save, sizeof cpu.r);
}
void hooks_grandpa_state(StateIO *s) { ST(s, gpa_ticks); if (st_loading(s)) gpa_eyes = 0; }
#include "hub_actors.h"   /* Hub World characters (posed actors, their props, the kickball) */
void hooks_objmove_frame(void) {   /* debug RUGRATS_OBJMOVE (above) */
    static int init; static uint32_t o; static int32_t p[4]; static int n;
    if (!init) { init = 1; const char *e = getenv("RUGRATS_OBJMOVE"); if (e) n = sscanf(e, "%x,%d,%d,%d,%d", &o, &p[0], &p[1], &p[2], &p[3]); }
    if (n < 4 || mem_r32(0x800C5678u) != 1) return;
    for (int k = 0; k < 3; k++) mem_w32(o + 0x18 + k * 4, (uint32_t)p[k]);
    if (n >= 5) mem_w16(o + 0x26, (uint16_t)p[3]);
}
/* camera pair a/b: a cut when the eye jumps or turns a lot between two packets */
static int cut_is_cut(const uint8_t *a, const uint8_t *b) {
    int32_t qa[4], qb[4];
    q_unpack(cutp_r32(a, 0x10), cutp_r32(a, 0x14), qa); q_unpack(cutp_r32(b, 0x10), cutp_r32(b, 0x14), qb);
    double d = 0, la = 0, lb = 0;
    for (int i = 0; i < 4; i++) { d += (double)qa[i] * qb[i]; la += (double)qa[i] * qa[i]; lb += (double)qb[i] * qb[i]; }
    const double c = (la > 0 && lb > 0) ? fabs(d) / sqrt(la * lb) : 1.0;   /* cos(half angle) */
    int64_t dp = 0;
    for (int i = 0; i < 3; i++) { int64_t e = (int64_t)(int32_t)cutp_r32(b, 4 + i * 4) - (int32_t)cutp_r32(a, 4 + i * 4); dp += e * e; }
    if (cutsm_lg) rt_logf("cutsm cam frame %u->%u move %.0f turn %.2f deg\n", cutp_r32(a, 0) & 0xFFFF,
                          cutp_r32(b, 0) & 0xFFFF, sqrt((double)dp), 2 * acos(c > 1 ? 1 : c) * 57.29578);
    return dp > (int64_t)1500 * 1500 || c < 0.9659;   /* > 1500 units or > 30 degrees in one packet */
}
/* write camera / object / character transforms blended between packets A and B (t = 0: A, 1: B) */
static void cut_apply(const uint8_t *A, const uint8_t *B, double t) {
    const int ia = cut_ang_i, ib = cut_ang_b;
    const uint32_t sp0 = cpu.r[29], ra0 = cpu.r[31];
    uint32_t r2 = cpu.r[2], r3 = cpu.r[3], r4 = cpu.r[4], r5 = cpu.r[5], r6 = cpu.r[6], r7 = cpu.r[7];
    const uint32_t buf = (sp0 - 0x80u) & ~7u;
    cpu.r[29] = buf - 0x10u;
    /* camera: a blended header through the game's own camera setup */
    {
        int32_t qa[4], qb[4], q[4];
        q_unpack(cutp_r32(A, 0x10), cutp_r32(A, 0x14), qa); q_unpack(cutp_r32(B, 0x10), cutp_r32(B, 0x14), qb);
        q_blend(qa, qb, t, q);
        for (int i = 0; i < 3; i++)
            mem_w32(buf + 4 + i * 4, (uint32_t)lerp32((int32_t)cutp_r32(A, 4 + i * 4), (int32_t)cutp_r32(B, 4 + i * 4), t));
        const uint32_t w10 = cutp_r32(B, 0x10), w14 = cutp_r32(B, 0x14);
        mem_w32(buf + 0x10, (w10 & 0xFC000000u) | ((uint32_t)(q[1] & 0x1FFF) << 13) | (uint32_t)(q[0] & 0x1FFF));
        mem_w32(buf + 0x14, (w14 & 0xFC000000u) | ((uint32_t)(q[3] & 0x1FFF) << 13) | (uint32_t)(q[2] & 0x1FFF));
        gcall(0x80074108u, f_80073b08, buf, 0, 0, 0);
    }
    const uint32_t noA = cutp_r32(A, 0x10) >> 26, noB = cutp_r32(B, 0x10) >> 26;
    const uint32_t ncA = cutp_r32(A, 0x14) >> 26, ncB = cutp_r32(B, 0x14) >> 26;
    /* objects */
    for (uint32_t i = 0; i < noB; i++) {
        const uint8_t *rb = B + 0x18 + i * 0x18, *ra = NULL;
        const int16_t id = (int16_t)(cutp_r32(rb, 0x14) & 0xFFFF);
        for (uint32_t j = 0; j < noA; j++)
            if ((int16_t)(cutp_r32(A + 0x18 + j * 0x18, 0x14) & 0xFFFF) == id) { ra = A + 0x18 + j * 0x18; break; }
        int32_t qb[4], q[4], pos[3];
        q_unpack(cutp_r32(rb, 0), cutp_r32(rb, 4), qb);
        for (int k = 0; k < 3; k++) pos[k] = (int32_t)cutp_r32(rb, 8 + k * 4);
        if (ra) {
            int32_t qa[4], pa[3]; int64_t dp = 0;
            q_unpack(cutp_r32(ra, 0), cutp_r32(ra, 4), qa);
            for (int k = 0; k < 3; k++) { pa[k] = (int32_t)cutp_r32(ra, 8 + k * 4); dp += (int64_t)(pos[k] - pa[k]) * (pos[k] - pa[k]); }
            if (dp > (int64_t)2000 * 2000) ra = NULL;   /* teleported: snap */
            else { q_blend(qa, qb, t, q); for (int k = 0; k < 3; k++) pos[k] = lerp32(pa[k], pos[k], t); }
        }
        if (!ra) memcpy(q, qb, sizeof q);
        const uint32_t obj = gcall(0x80073c68u, f_800461f4, (uint32_t)(int32_t)id, 0, 0, 0);
        if (cutsm_lg > 3) rt_logf("cutsm obj id %x obj %08x pos %d %d %d q %d %d %d %d blend %d t %.2f\n", id, obj, pos[0], pos[1],
                                  pos[2], q[0], q[1], q[2], q[3], ra != NULL, t);
        if (!obj) continue;
        for (int k = 0; k < 4; k++) mem_w32(buf + 0x20 + k * 4, (uint32_t)q[k]);
        uint32_t qm = buf + 0x20;
        if (id == 0x87) {   /* as 80073c34: times the constant quaternion (0, 0x1000, 0, 0) */
            mem_w32(buf + 0x30, 0); mem_w32(buf + 0x34, 0x1000); mem_w32(buf + 0x38, 0); mem_w32(buf + 0x3c, 0);
            gcall(0x80073dbcu, f_8001f88c, buf + 0x20, buf + 0x30, buf + 0x40, 0);
            qm = buf + 0x40;
        }
        gcall(0x80073dc8u, f_8001f9fc, qm, obj + 4, 0, 0);
        { static int dbg = -1; if (dbg < 0) { const char *e = getenv("RUGRATS_CUTSMDBG"); dbg = e ? atoi(e) : 0; } if (dbg) pos[1] -= dbg; }
        for (int k = 0; k < 3; k++) mem_w32(obj + 0x18 + k * 4, (uint32_t)pos[k]);
        if ((uint16_t)(id - 0x1fe) < 2) {   /* as 80073c34: a companion object at the same place */
            mem_w16(obj + 0x24, 0x400);
            mem_w32(obj + 0x1c, mem_r32(obj + 0x1c) + 0x2000);
            const uint32_t o2 = gcall(0x80073e28u, f_800461f4, id == 0x1ff ? 0x259u : 0x25au, 0, 0, 0);
            if (o2) {
                gcall(0x80073e80u, f_8001f9fc, buf + 0x20, o2 + 4, 0, 0);
                const int c = id == 0x1ff ? 0 : 1;
                if (ia >= 0 && cuth_angv[ia][c] && cuth_angv[ib][c])
                    mem_w16(o2 + 0x24, (uint16_t)lerp32(cuth_ang[ia][c], cuth_ang[ib][c], t));
                for (int k = 0; k < 3; k++) mem_w32(o2 + 0x18 + k * 4, (uint32_t)pos[k]);
                gcall(0x80073ee4u, f_8004a34c, o2, 0, 0, 0);
            }
        }
        gcall(0x80073eecu, f_8004a34c, obj, 0, 0, 0);
    }
    /* characters: position + bones */
    uint32_t ob = 0x18 + noB * 0x18;
    for (uint32_t i = 0; i < ncB; i++) {
        const uint8_t *rb = B + ob, *ra = NULL;
        const uint32_t nbB = rb[0xe];
        ob += 0x10 + nbB * 8;
        const int16_t id = (int16_t)(cutp_r32(rb, 0xc) & 0xFFFF);
        uint32_t oa = 0x18 + noA * 0x18;
        for (uint32_t j = 0; j < ncA; j++) {
            const uint8_t *r = A + oa;
            if ((int16_t)(cutp_r32(r, 0xc) & 0xFFFF) == id) { ra = r; break; }
            oa += 0x10 + r[0xe] * 8u;
        }
        int32_t pos[3];
        for (int k = 0; k < 3; k++) pos[k] = (int32_t)cutp_r32(rb, k * 4);
        if (ra) {
            int64_t dp = 0; int32_t pa[3];
            for (int k = 0; k < 3; k++) { pa[k] = (int32_t)cutp_r32(ra, k * 4); dp += (int64_t)(pos[k] - pa[k]) * (pos[k] - pa[k]); }
            if (dp > (int64_t)2000 * 2000) ra = NULL;
            else for (int k = 0; k < 3; k++) pos[k] = lerp32(pa[k], pos[k], t);
        }
        const uint32_t obj = gcall(0x80073f94u, f_800461f4, (uint32_t)(int32_t)id, 0, 0, 0);
        if (!obj || mem_r8(obj + 0xa6) != 1) continue;
        const uint32_t skel = mem_r32(obj + 0x154);
        if (!skel) continue;
        mem_w16(obj + 0x24, 0); mem_w16(obj + 0x26, 0); mem_w16(obj + 0x28, 0);
        for (int k = 0; k < 3; k++) mem_w32(obj + 0x18 + k * 4, (uint32_t)pos[k]);
        gcall(0x80074030u, f_8004a218, obj, 0, 0, 0);
        const uint32_t nbA = ra ? ra[0xe] : 0;
        for (uint32_t b = 0; b < nbB; b++) {
            const uint8_t *bb = rb + 0x10 + b * 8, *ba = NULL;
            const uint32_t bi = cutp_r32(bb, 0) >> 26;
            for (uint32_t c = 0; c < nbA; c++) if ((cutp_r32(ra + 0x10 + c * 8, 0) >> 26) == bi) { ba = ra + 0x10 + c * 8; break; }
            const uint32_t slot = mem_r8(skel + 0x14 + bi);
            if (slot == 0xff) continue;
            int32_t qb[4], q[4];
            q_unpack(cutp_r32(bb, 0), cutp_r32(bb, 4), qb);
            if (ba) { int32_t qa[4]; q_unpack(cutp_r32(ba, 0), cutp_r32(ba, 4), qa); q_blend(qa, qb, t, q); }
            else memcpy(q, qb, sizeof q);
            const uint32_t at = skel + slot * 40u + 0x38u;
            if (cutsm_lg > 3) rt_logf("cutsm bone id %x obj %08x skel %08x bone %u slot %u at %08x q %d %d %d %d blend %d t %.2f\n",
                                      id, obj, skel, bi, slot, at, q[0], q[1], q[2], q[3], ba != NULL, t);
            for (int k = 0; k < 4; k++) mem_w32(at + k * 4, (uint32_t)q[k]);
        }
        gcall(0x800740fcu, f_8002b240, obj + 0x18, obj + 0x140, obj + 0x13c, obj + 0x8c);
        mem_w32(obj + 0x148, mem_r32(obj + 0x13c));
    }
    cpu.r[29] = sp0; cpu.r[31] = ra0;
    cpu.r[2] = r2; cpu.r[3] = r3; cpu.r[4] = r4; cpu.r[5] = r5; cpu.r[6] = r6; cpu.r[7] = r7;
}
/* The packets are authored at an even rate but arrive unevenly (1.6 - 2.8 vblanks apart in OPEN.BIN: sectors of
   other streams interleave). Fit an even frame clock to the last CUTA arrivals (period P from the window's first and
   last, base = the earliest arrival line) and show the frame position that trails it by the window's lateness spread
   + 1.1 frames, so the packet pair needed is nearly always in already. Blend the two copies around that position. */
static void cut_show(void) {
    if (cutp_n <= 0) return;
    const uint64_t now = cut_now64();
    double P = (double)CPU_HZ * 4 / 75;
    if (ca_n >= 2 && ca_f[ca_n - 1] > ca_f[0]) P = (double)(ca_t[ca_n - 1] - ca_t[0]) / (ca_f[ca_n - 1] - ca_f[0]);
    double base = 1e300, hi = -1e300;
    for (int i = 0; i < ca_n; i++) {
        const double o = (double)ca_t[i] - ca_f[i] * P;
        if (o < base) base = o;
        if (o > hi) hi = o;
    }
    const double lag = (hi - base) / P + 1.1;   /* one frame behind the latest line, plus the spread and 10% */
    const double sp = ((double)now - base) / P - lag;   /* display position in frames */
    int a = 0;
    while (a + 1 < cutp_n && cuth_f[a + 1] <= sp) a++;
    int b = a + 1 < cutp_n ? a + 1 : a;
    double t = 0;
    if (b != a) {
        if (sp <= cuth_f[a]) t = 0;
        else t = (sp - cuth_f[a]) / (cuth_f[b] - cuth_f[a]);
        if (t > 1) t = 1;
        if (cuth_cut[b]) t = 0;
    }
    if (cutsm_lg > 1) rt_logf("cutsm show f%u pos %.2f newest %d pair %d-%d t %.2f lag %.2f\n", present_count, sp,
                              cuth_f[cutp_n - 1], cuth_f[a], cuth_f[b], t, lag);
    cut_ang_i = a; cut_ang_b = b;
    cut_apply(cuth[a], cuth[b], t);
}
/* CD callback (stream sector ready): note when a packet became ready (gp+104 0 -> 1), for the blend timing */
int rt_hook_80019c88(void) {
    static int inside;
    if (inside) return 0;
    const uint32_t gp = cpu.r[28];
    const uint8_t was = mem_r8(gp + 104);
    inside = 1; f_80019c88(); inside = 0;
    if (!was && mem_r8(gp + 104)) cut_ready_cyc = cpu.cycles;
    return 1;
}
void f_8007412c(void);
int rt_hook_8007412c(void) {
    static int on = -1, pad = -1, inside;
    if (on < 0) on = getenv("RUGRATS_CUTLOG") != NULL;
    if (cutsm_lg < 0) { const char *e = getenv("RUGRATS_CUTSMLOG"); cutsm_lg = e ? atoi(e) : 0; }
    if (pad < 0) { const char *e = getenv("RUGRATS_CUTPAD"); pad = e ? atoi(e) != 0 : 1; }
    cut_last_vbl = hooks_frame(); cut_seen = 1;   /* cutscene_prop(): a streamed cutscene is running */
    if (inside) return 0;
    { void eggrival_release(void); eggrival_release(); }     /* Angelica in Egg Hunt: the ending gets her as the game left her */
    { void hooks_grandpa_cut(void); hooks_grandpa_cut(); }   /* Hub World Enhancements: Grandpa's eyes open again */
    { void hooks_gate_cut(void); hooks_gate_cut(); }         /* Hub World Enhancements: baby gate as on the disc */
    { void hubrooms_golf_cut(void); hubrooms_golf_cut(); }   /* Hub World Enhancements: golf bag on the bedside table */
    uint32_t gp = cpu.r[28];
    uint32_t cnt0 = mem_r16(gp + 3508);
    const int sm = cutsm_active();
    if (cnt0 == 0 || hooks_frame() - cutsm_last_vbl > 30) cutp_n = 0;   /* a new cutscene */
    cutsm_last_vbl = hooks_frame();
    if (sm && cutp_n > 0) {
        /* drop padding packets; no real packet ready: an extra pass with blended transforms, no wait */
        for (;;) {
            if (!mem_r8(gp + 104)) break;
            uint32_t p = mem_r32(gp + 96);
            if (!p || mem_r32(p) != 0 || mem_r32(p + 4) != 0) break;
            mem_w8(gp + 104, 0);
        }
        if (!mem_r8(gp + 104)) {
            /* undo this pass's fade-out step (loop top: s2 += 25 when fewer than 13 frames are left) */
            const int32_t cnt = (int16_t)mem_r16(gp + 0xdb4);
            if ((int32_t)cpu.r[20] - cnt < 13 && !(mem_r8(cpu.r[19] + 7) & 1)) {
                cpu.r[18] -= 0x19;
                mem_w16(0x800C3F2Cu, (int32_t)cpu.r[18] < 256 ? cpu.r[18] : 0xff);
            }
            cut_show();
            cpu.r[2] = 0;
            return 1;
        }
    } else if (!on && !pad && !sm) return 0;
    if (pad) {
        uint64_t budget = (uint64_t)CPU_HZ * 2, spent = 0;   /* at most 2 s of game time, then let the original run */
        unsigned dropped = 0;
        for (;;) {
            if (mem_r8(gp + 104)) {
                uint32_t p = mem_r32(gp + 96);
                if (!p || mem_r32(p) != 0 || mem_r32(p + 4) != 0) break;   /* a real packet: hand it over */
                mem_w8(gp + 104, 0);                                         /* padding sector: drop, wait on */
                dropped++;
                continue;
            }
            if (spent >= budget) break;
            uint32_t c0 = cpu.cycles;
            if ((int32_t)(cpu.next_event - cpu.cycles) > 0) cpu.cycles = cpu.next_event;
            else cpu.cycles += 64;
            rt_event();
            spent += (uint32_t)(cpu.cycles - c0);
        }
        if (on && dropped) rt_logf("cut: dropped %u padding packet(s) at frame %u vbl %u\n", dropped, cnt0, hooks_frame());
    }
    static uint8_t tmp[CUTP_MAX];
    uint32_t pk = mem_r8(gp + 104) ? mem_r32(gp + 96) : 0, pl = 0;
    { void hubrooms_golf_cam(uint32_t); hubrooms_golf_cam(pk); }   /* Hub World Enhancements: camera on the bag's top */
    if (sm && pk && mem_r32(pk) != 0xDDDDDDDDu && (pl = cutp_len(pk)) != 0)
        for (uint32_t i = 0; i < pl; i += 4) { const uint32_t w = mem_r32(pk + i); memcpy(tmp + i, &w, 4); }
    const uint32_t ra_in = cpu.r[31];
    if (sm && pl && cutp_n > 0)   /* true companion angles back before the packet's += 50 */
        for (int c = 0; c < 2; c++) if (cuth_angv[cutp_n - 1][c]) {
            const uint32_t o2 = gcall(0x80073e28u, f_800461f4, c ? 0x25au : 0x259u, 0, 0, 0);
            if (o2) mem_w16(o2 + 0x24, (uint16_t)cuth_ang[cutp_n - 1][c]);
        }
    cpu.r[31] = ra_in;
    inside = 1; f_8007412c(); inside = 0;
    if (sm && pl && cpu.r[2] == 0) {
        const uint32_t v = cpu.r[2];
        const uint64_t now = cut_now64();
        const uint64_t arr = (uint32_t)(cpu.cycles - cut_ready_cyc) < CPU_HZ / 4 ? now - (uint32_t)(cpu.cycles - cut_ready_cyc) : now;
        const int32_t f = (int32_t)(cutp_r32(tmp, 0) & 0xFFFF);
        if (cutp_n > 0 && f <= cuth_f[cutp_n - 1]) { cutp_n = 0; ca_n = 0; }   /* numbering restarted */
        if (cutp_n == CUTH) {
            memmove(cuth[0], cuth[1], sizeof cuth[0] * (CUTH - 1));
            memmove(cuth_f, cuth_f + 1, sizeof cuth_f[0] * (CUTH - 1)); memmove(cuth_cut, cuth_cut + 1, CUTH - 1);
            memmove(cuth_ang, cuth_ang + 1, sizeof cuth_ang[0] * (CUTH - 1)); memmove(cuth_angv, cuth_angv + 1, sizeof cuth_angv[0] * (CUTH - 1));
            cutp_n--;
        }
        memcpy(cuth[cutp_n], tmp, CUTP_MAX);
        cuth_f[cutp_n] = f;
        {   /* companion angles after this packet (only when the packet has their parent object) */
            const uint32_t no = cutp_r32(tmp, 0x10) >> 26;
            for (int c = 0; c < 2; c++) {
                cuth_angv[cutp_n][c] = 0;
                for (uint32_t i = 0; i < no; i++)
                    if ((cutp_r32(tmp + 0x18 + i * 0x18, 0x14) & 0xFFFF) == (c ? 0x1feu : 0x1ffu)) {
                        const uint32_t o2 = gcall(0x80073e28u, f_800461f4, c ? 0x25au : 0x259u, 0, 0, 0);
                        if (o2) { cuth_ang[cutp_n][c] = (int16_t)mem_r16(o2 + 0x24); cuth_angv[cutp_n][c] = 1; }
                        break;
                    }
            }
        }
        cuth_cut[cutp_n] = cutp_n == 0 || f - cuth_f[cutp_n - 1] > 4 || cut_is_cut(cuth[cutp_n - 1], cuth[cutp_n]);
        cutp_n++;
        if (cutp_n == 1) ca_n = 0;
        if (ca_n == CUTA) { memmove(ca_f, ca_f + 1, sizeof ca_f[0] * (CUTA - 1)); memmove(ca_t, ca_t + 1, sizeof ca_t[0] * (CUTA - 1)); ca_n--; }
        ca_f[ca_n] = f; ca_t[ca_n] = arr; ca_n++;
        if (cutsm_lg > 2) {   /* records: object ids + top bits, character ids + bone counts */
            char b[512]; int n = 0;
            const uint32_t no = cutp_r32(tmp, 0x10) >> 26, nc = cutp_r32(tmp, 0x14) >> 26;
            for (uint32_t i = 0; i < no && n < 400; i++) {
                const uint8_t *r = tmp + 0x18 + i * 0x18;
                n += snprintf(b + n, sizeof b - n, " o%x:%x/%x", cutp_r32(r, 0x14) & 0xFFFF, cutp_r32(r, 0) >> 26, cutp_r32(r, 4) >> 26);
            }
            uint32_t o = 0x18 + no * 0x18;
            for (uint32_t i = 0; i < nc && n < 400; i++) {
                n += snprintf(b + n, sizeof b - n, " c%x:%u/%x", cutp_r32(tmp + o, 0xc) & 0xFFFF, tmp[o + 0xe], cutp_r32(tmp + o, 0xc) >> 24);
                o += 0x10 + tmp[o + 0xe] * 8u;
            }
            rt_logf("cutsm recs %d:%s\n", f, b);
        }
        if (cutsm_lg && ca_n >= 2) rt_logf("cutsm pkt %d ivl %.2f vbl\n", f, (double)(ca_t[ca_n - 1] - ca_t[ca_n - 2]) * 60.0 / CPU_HZ);
        cut_show();
        cpu.r[2] = v;
    }
    if (!on) return 1;
    uint32_t p = mem_r32(gp + 3520) - 24, v0 = cpu.r[2];
    rt_logf("cut pkt %08x w0 %08x w1 %08x frame %u cnt %u -> %u ret %u vbl %u\n", p, mem_r32(p), mem_r32(p + 4),
            mem_r16(p), cnt0, mem_r16(gp + 3508), v0, hooks_frame());
    {   static uint32_t lasth; uint32_t h = mem_r32(gp + 100); if (cnt0 == 0 && h != lasth) { lasth = h;
            rt_logf("cut len gp+1376 %d gp+1384 %d gp+1380 %d hdr@%08x %08x %08x %08x\n", (int16_t)mem_r16(gp + 1376),
                    (int16_t)mem_r16(gp + 1384), mem_r32(gp + 1380), h, mem_r32(h), mem_r32(h + 4), mem_r32(h + 8)); } }
    cpu.r[2] = v0;
    return 1;
}
/* Step-down hop (2026-11-21, user: hub stairs, Tommy's step-down animation plays twice per step at high fps).
   Movement step 800645d8(obj) moves by dir * speed * ticks, probes the floor and, when its classifier 80064444 says
   "drop ahead" (case -> L_8006479c), sets state 4 (hop / fall, handler 8005f1b4). The check fires ~150 units before
   the step edge. At 30 fps that frame also carries Tommy 170 units, past the edge, and the hop drops onto the next
   step. At 144 fps he is only 34 units further, still over the upper step: the hop's collision (8005ee78 -> 80066014
   result 2) reports ground at once, state 10 (land, full landing animation), idle, walk, and a few frames later the
   real hop: two hop + land animations per step (60 fps: on some steps). Fix: the walk -> hop change is let through
   only once the consecutive frames where it fired add up to one 30 fps frame of game time (10 ticks, gp+156); before
   that the object stays in its state and walks on. At 30 fps (10 ticks per frame) the first frame passes: unchanged.
   The player's probe already runs with ticks raised to 10 (rt_hook_80064a34, ledge-hop loop fix), so it looks a 30 fps
   step ahead: the frame's real ticks come from the game's tick ring 0x800CE0B8[gp+154] (written by rt_hook_8001ce48).
   RUGRATS_HOPFIX=0 = original; RUGRATS_HOPLOG=1 logs held / passed hops. */
void f_800645d8(void);
int rt_hook_800645d8(void) {
    static int on = -1, lg, inside;
    static uint32_t h_obj[8], h_acc[8], h_stamp[8];
    if (on < 0) { const char *e = getenv("RUGRATS_HOPFIX"); on = e ? atoi(e) != 0 : 1; { const char *g = getenv("RUGRATS_HOPLOG"); lg = g ? atoi(g) : 0; } }
    if (inside || !on || !opt.fixed_timestep) return 0;
    const uint32_t obj = cpu.r[4];
    const uint8_t st0 = mem_r8(obj + 0x18c);
    inside = 1; f_800645d8(); inside = 0;
    const uint8_t st1 = mem_r8(obj + 0x18c);
    if (lg > 1 && obj == 0x800E2B48u) rt_logf("hopc f%u st %u->%u ticks %u x %d ra %08x\n", present_count, st0, st1,
                                         mem_r32(0x800C3E80u + 156), (int32_t)mem_r32(obj + 0x18), cpu.r[31]);
    int k = -1, fr = -1;
    for (int i = 0; i < 8; i++) { if (h_obj[i] == obj) k = i; if (fr < 0 && (!h_obj[i] || present_count - h_stamp[i] > 2)) fr = i; }
    if (st1 != 4 || st0 == 4) { if (k >= 0) h_obj[k] = 0; return 1; }   /* no hop started this frame */
    if (k < 0) { k = fr >= 0 ? fr : 0; h_obj[k] = obj; h_acc[k] = 0; }
    else if (present_count - h_stamp[k] > 1) h_acc[k] = 0;              /* not consecutive frames: start over */
    h_stamp[k] = present_count;
    h_acc[k] += mem_r32(0x800CE0B8u + (mem_r16(0x800C3E80u + 154) & 31) * 4);   /* real ticks (gp+156 is 10 here, 80064a34) */
    if (h_acc[k] >= 10) {
        if (lg) rt_logf("hop f%u obj %08x passed after %u ticks x %d\n", present_count, obj, h_acc[k], (int32_t)mem_r32(obj + 0x18));
        h_obj[k] = 0;
        return 1;
    }
    mem_w8(obj + 0x18c, st0);   /* held: keeps walking this frame */
    if (lg) rt_logf("hop f%u obj %08x held (%u ticks) x %d\n", present_count, obj, h_acc[k], (int32_t)mem_r32(obj + 0x18));
    return 1;
}
int rt_hook_8006f2fc(void) { sfx_log("f2fc"); return 0; }
int rt_hook_8006f3a4(void) { sfx_log("f3a4"); return 0; }
int rt_hook_8006f438(void) { sfx_log("f438"); return 0; }
/* Landing stomp (frame-rate bug): the player's land state (state 10, entry 8005b624) sets the per-frame callback
   obj+0x658 = 8005cba8, which in the Reptar 2010 level (0x800C5680 == 9) plays stomp sound 0x5d (ra 8005cbfc) plus a
   camera shake EVERY game frame of the landing (~0.4-0.8 s; each call keys on 2 voices). PCSX-Redux (2026-11-10,
   user's slot 3 save): this level runs ~8 game fps on a PS1 (a frame every ~7.5 vblanks), so a landing plays it 3
   times. The port played it 10x at 30 fps and 50x at 120 fps, piling up on the voices = extremely loud. Now at most
   one per 38 ticks (1/300 s; = 7.5 vblanks) of game time, the first frame of a landing always plays.
   RUGRATS_STOMPFIX=0 = original, 2 = first stomp of a landing only (debug); RUGRATS_STOMPGAP=<ticks>. */
int rt_hook_8006f644(void) {
    sfx_log("f644");
    static int on = -1, gap, acc;
    static uint32_t last_fc = 0xFFFFFFFFu;
    if (on < 0) {
        const char *e = getenv("RUGRATS_STOMPFIX"); on = e ? atoi(e) : 1;
        e = getenv("RUGRATS_STOMPGAP"); gap = e ? atoi(e) : 38; if (gap < 1) gap = 1;
    }
    {   /* debug: RUGRATS_SFXSKIP=<hex id>,... mutes those sound ids (this wrapper only) */
        static int nskip = -1; static unsigned skip[16];
        if (nskip < 0) { nskip = 0; const char *e = getenv("RUGRATS_SFXSKIP");
            while (e && *e && nskip < 16) { skip[nskip++] = (unsigned)strtoul(e, (char **)&e, 16); if (*e == ',') e++; else break; } }
        for (int i = 0; i < nskip; i++) if (cpu.r[4] == skip[i]) { cpu.r[2] = 0; return 1; }
    }
    /* db 0 (see db0_restore): its six egg throwers (type 611, 80052ed8) give their eggs landing sound 0x85; only the
       Training Level (db 16) gets 0xb1, the splat in its own bank. 0x85 (played by the egg through 80087884, obj+0x88)
       landed far below its note in the borrowed banks (DB21SFX: pitch 0x01e3, a 4 s low drone piling up to twice the
       hub's music level). While db 0's slots are in use the egg plays the Training Level's splat instead (user). */
    if (cpu.r[4] == 0x85) {
        uint32_t cd_db0_sheet_lba(void);
        if (mem_r32(FILE_SLOT(499)) == cd_db0_sheet_lba()) cpu.r[4] = 0xb1;
    }
    if (!on || cpu.r[4] != 0x5d || cpu.r[31] != 0x8005cbfcu) return 0;
    uint32_t fc = mem_r32(0x800C3F24u);              /* game frame counter, +1 per game frame */
    int ticks = (int32_t)mem_r32(0x800C3F1Cu);       /* gp+156: this frame's ticks of 1/300 s */
    if (fc != last_fc + 1 && fc != last_fc) acc = gap; /* new landing: play now */
    else if (fc != last_fc) acc += ticks;
    last_fc = fc;
    if (acc >= gap) {
        if (on == 2) acc = -1000000;
        else { acc -= gap; if (acc > gap) acc = gap; }
        return 0;
    }
    cpu.r[2] = 0;                                    /* skipped (return value unused at 8005cbfc) */
    return 1;
}
int rt_hook_80070064(void) { sfx_log("0064"); return 0; }
int rt_hook_8007013c(void) { sfx_log("013c"); return 0; }

/* ---- particle spawn (8008864c, a0 = descriptor) ----------------------------------------------------------
   Goose feathers on the shuffleboard (database 2, Grandpa's Teeth): the goose's emitter (call at 8005389c ->
   helper 80052b60 -> 8008864c, descriptor type 0x505) runs from a 1/30 s timer and spawns one feather per fire. The
   timer fires at most once per game frame, and the PS1 (PCSX-Redux, 2026-11-14) runs that scene at ~20.7 game fps
   (frames of 15 and 10 ticks), so it showed 20.7 feathers/s (~21 on screen); the port fired every 10 ticks at any
   frame rate = 30/s. Fix: spawn only once 14.5 ticks (1/20.7 s) of game time have built up since the last feather
   (the ticks the timer pass hands the callback); skipped calls return 0 (the helper ignores the result).
   RUGRATS_FEATHERS=0 = old 30/s, RUGRATS_PARTLOG=1 logs every particle spawn.
   Reptar's fire breath (Reptar 2010, 2026-11-23, user: "the particle effect for his fire looks broken"): the breath
   (ra 8005ce64) spawns one fire particle per game frame, each with an animated sprite (80086114 type 3 -> 8008a22c,
   sprite 0x1017) from a pool of 32. The PS1 runs that scene at ~9.8 game fps (PCSX-Redux replay of the user's save:
   8 spawns in 44 vsyncs, one per game frame), so a breath made ~8 particles; the port made one per drawn frame (64 at
   120 fps). Past 32 the sprite allocation fails, those particles keep empty texture fields and draw as quads with
   palette 0 / texture page 0 / uv 0 = the top-left screen pixels, added (semi mode 1) about 100-175 times = the
   white blob, plus the game's 150-packet cap left gaps. Fix: same game-time gate as the feathers, one fire particle
   per 300/9.8 ticks. RUGRATS_FIRERATE=0 = old (one per frame).
   Leaves / grass puffs while walking (2026-11-23, PCSX-Redux replay of the user's hub hedge save: 70 spawns in 300
   vsyncs, at most one per game frame at 30 fps; ra 80050c34): the port spawned one per drawn frame, ~4x the leaves at
   120 fps. Gate: at most one per 2 vblanks (hooks_frame, 1/30 s). RUGRATS_LEAFRATE=0 = old. */
static double fire_acc;
int rt_hook_8008864c(void) {
    static int lg = -1, on = -1, fon = -1;
    if (lg < 0) lg = getenv("RUGRATS_PARTLOG") != NULL;
    if (on < 0) { const char *e = getenv("RUGRATS_FEATHERS"); on = !(e && *e == '0'); }
    if (fon < 0) { const char *e = getenv("RUGRATS_FIRERATE"); fon = !(e && *e == '0'); }
    const uint32_t ticks = mem_r32(0x800C3E80u + 156);
    const int32_t db = (int32_t)mem_r32(0x800C5678u);
    int skip = 0;
    if (on && db == 2 && cpu.r[31] == 0x80052b90u && mem_r32(cpu.r[29] + 0x18u) == 0x800538a4u) {
        const double ref = 300.0 / 20.7;
        feather_acc += ticks > 40 ? 40 : ticks;
        if (feather_acc < ref) skip = 1;
        else { feather_acc -= ref; if (feather_acc > ref) feather_acc = 0; }   /* no bursts after a pause */
    }
    if (fon && cpu.r[31] == 0x8005ce64u) {   /* Reptar's fire breath */
        const double ref = 300.0 / 9.8;
        static uint32_t last;
        if (hooks_frame() - last > 30u) fire_acc = ref;                  /* new breath: its first particle at once */
        last = hooks_frame();
        fire_acc += ticks > 40 ? 40 : ticks;
        if (fire_acc < ref) skip = 1;
        else { fire_acc -= ref; if (fire_acc > ref) fire_acc = 0; }   /* no bursts */
    }
    if (cpu.r[31] == 0x80050c34u) {   /* hedge / grass leaves (footstep puff 80050b5c) */
        int hooks_leaf_drop(void);
        if (hooks_leaf_drop()) skip = 1;   /* db 12 without a leaf model (see "Hedge leaves" below) */
        static int lon = -1;
        static uint32_t leaf_last;
        if (lon < 0) { const char *e = getenv("RUGRATS_LEAFRATE"); lon = !(e && *e == '0'); }
        if (lon && !skip) {   /* at most one leaf per PS1 game frame (1/30 s = 2 vblanks), not one per drawn frame */
            const uint32_t now = hooks_frame();
            if (now - leaf_last < 2u) skip = 1; else leaf_last = now;
        }
    }
    if (lg) rt_logf("part f%u ra %08x up %08x desc %08x type %08x ticks %u db %d%s model %08x f10 %08x\n", present_count,
                    cpu.r[31], mem_r32(cpu.r[29] + 0x18u), cpu.r[4], mem_r32(cpu.r[4]), ticks, (int)db, skip ? " skip" : "",
                    mem_r32(cpu.r[4] + 0x50u), mem_r32(cpu.r[4] + 0x10u));
    if (skip) { cpu.r[2] = 0; return 1; }
    return 0;
}

/* ---- Ceiling fan off in Let There Be Light (2026-11-18, user) ------------------------------------------------------
   The level's story is a power cut, but the kitchen ceiling fan (obj 800eef6c in the user's save, model 94 = obj+0x96)
   kept turning. It is a generic spinning prop: timer callback 8004e2ac (obj+0x44, 1/30 s) adds the s16 speeds
   obj+0x2c/+0x2e/+0x30 (0x20 per vblank around y for the fan) x vblanks since the last call (VSync(-1) - obj+0x64) to the
   angles obj+0x24/+0x26/+0x28. Here, only in db 12 and only for model 94, the speeds are zeroed before the callback
   runs, so the blades keep their spawn angle. Every other level and every other spinning prop is untouched.
   Part of F1 Enhancements '"Let There Be Light" Fixes' (opt.light_fixes, ini [game] light_fixes, RUGRATS_LIGHTFIXES;
   this part alone: debug RUGRATS_FANSTILL=0). Switched back to Original
   while the level runs, the fan gets its speed back (the game's value seen before zeroing; 32 around y if this run
   never saw it, e.g. after loading a state saved with the fan stopped). Camera room 44 (power back on in the ending
   cutscene, 2026-11-23) counts as Original too; note the fan is not drawn or ticked there at all (checked to the end of
   the level), so this has no visible effect today. */
#define FAN_DB    12
#define FAN_MODEL 94u
static int spin_lg = -1;   /* debug: RUGRATS_FANLOG=1 logs each spinner call (db, obj, model, speeds, angles) */
static void fan_rule(uint32_t obj) {
    static int16_t spd[3] = {32, 0, 0};   /* the fan's own speeds (last seen non-zero) */
    if ((int32_t)mem_r32(0x800C5678u) == FAN_DB && (obj >> 24) == 0x80u && mem_r16(obj + 0x96) == FAN_MODEL) {
        const int moving = mem_r16(obj + 0x2c) | mem_r16(obj + 0x2e) | mem_r16(obj + 0x30);
        if (opt.light_fixes && opt.fan_still && mem_r8(0x800E00C0u) != 44) {   /* 44 = power back on, see Night Furniture */
            if (moving)
                for (int i = 0; i < 3; i++) spd[i] = (int16_t)mem_r16(obj + 0x2c + 2 * i);
            mem_w16(obj + 0x2c, 0); mem_w16(obj + 0x2e, 0); mem_w16(obj + 0x30, 0);
        } else if (!moving) {
            for (int i = 0; i < 3; i++) mem_w16(obj + 0x2c + 2 * i, (uint16_t)spd[i]);
        }
    }
}
int rt_hook_8004e2ac(void) {
    const uint32_t obj = cpu.r[4];
    if (spin_lg < 0) spin_lg = getenv("RUGRATS_FANLOG") != NULL;
    if (spin_lg)
        rt_logf("spin f%u db %d obj %08x model %u speed %d,%d,%d angle %u,%u,%u\n", present_count,
                (int)mem_r32(0x800C5678u), obj, mem_r16(obj + 0x96), (int16_t)mem_r16(obj + 0x2c),
                (int16_t)mem_r16(obj + 0x2e), (int16_t)mem_r16(obj + 0x30), mem_r16(obj + 0x24), mem_r16(obj + 0x26),
                mem_r16(obj + 0x28));
    fan_rule(obj);
    return 0;
}

/* ---- Spinning props keep spinning when seen from another room (2026-11-21, user: hub, walk away from the kitchen
   holding Down, the ceiling fan stops while still in view) -------------------------------------------------------
   The room system deactivates the objects of rooms the player has left: 80049e5c removes the object's timer
   (obj+0x9c) and clears obj+0 bit 0 (80049e18 sets both again). The spinner callback 8004e2ac lives on that timer,
   so the fan froze although the kitchen is still visible through the doorway (same on a PS1; more visible in
   widescreen). Here, whenever such an object is drawn (object draw 80031b84 / 8003205c) while inactive and its
   callback is the spinner, its angles get what the callback would have added: s16 speeds obj+0x2c/2e/30 x vblanks
   (counter 0x800BCB60 = VSync(-1)) since obj+0x64, and obj+0x64 is set to now, exactly like the callback, so when
   the timer comes back there is no jump. Only the spin part: not the sound / player-interaction branches or the
   obj+0x50 extra callback. All state is game RAM (save states need nothing new). The Let There Be Light still fan
   rule applies here too. RUGRATS_SPINFAR=0 = off. */
void hooks_spin_far(uint32_t obj) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_SPINFAR"); on = e ? atoi(e) != 0 : 1; }
    if (!on || (obj >> 24) != 0x80u || mem_r32(obj + 0x44) != 0x8004e2acu || (mem_r32(obj) & 1u)) return;
    fan_rule(obj);
    const uint32_t now = mem_r32(0x800BCB60u);
    const int32_t d = (int32_t)(now - mem_r32(obj + 0x64));
    if (d <= 0) return;
    for (int i = 0; i < 3; i++) {
        const int16_t s = (int16_t)mem_r16(obj + 0x2c + 2 * i);
        if (s) mem_w16(obj + 0x24 + 2 * i, (uint16_t)(mem_r16(obj + 0x24 + 2 * i) + s * d));
    }
    mem_w32(obj + 0x64, now);
    if (spin_lg < 0) spin_lg = getenv("RUGRATS_FANLOG") != NULL;
    if (spin_lg)
        rt_logf("spinfar f%u obj %08x model %u +%d vbl angle %u,%u,%u\n", present_count, obj, mem_r16(obj + 0x96), d,
                mem_r16(obj + 0x24), mem_r16(obj + 0x26), mem_r16(obj + 0x28));
}


/* ---- Banister gap (2026-12-03, user: Let There Be Light, top of the stairs, one face of the banister missing; same on a
   PS1). The stair rail model (db 12: model id 1271, flat faces 0x20; house db 1: id 129, gouraud faces 0x30; the same mesh
   is in many levels' MOD files on the disc) is a slanted rail + three balusters. Its outer side at the top post (plane
   x = -1297) is closed by faces 42 (5,38,12) and 46 (38,5,39), i.e. only from y -742 down; the rail end above it
   (vertices 4,5,12,13, y -837..-742) has no face, so the wall shows through a small rectangle at the top of the post.
   The face list has a spare: face 15 repeats face 4 (6,8,7). Fix (Minor Fixes, part opt.banister_cap, debug
   RUGRATS_BANISTER=0/1): faces 42 / 46 become (4,38,13) and (4,39,38) = the whole side x = -1297 from y -837 to 33
   (same plane and winding; vertices 5 / 12 then sit on its edges). Gouraud colours follow their vertices (4 takes 5's,
   13 takes 12's). Checked by the vertex positions and both faces' old (or new) indices; Original puts the old ones back.
   Called from the object draw hooks (80031b84 / 8003205c); the state lives in the model data itself (save states need
   nothing). */
/* Banister posts (Minor Fixes, 2026-12-03): in every house level with the stairs (db 1 10 12 13 18 22, same stairs and
   same four rail pieces at the same x / y) eight of the posts stop 1..55 units above the step under them (piece 865
   at the landing worst). Their bottom vertices (both sides) go down to 8 units into the step: step top under world x
   = -4608 + 512 * floor((x - 14336) / 1024) (-5120 left of 14336). Recognised by the piece's position and the
   post's exact original / fixed bottom, so it can be turned back off. Mirrorland (db 15, upside down) does not
   need it: its posts end inside the steps. Per post: world x of its two vertex columns, original and fixed bottom. */
static void banister_posts(uint32_t obj, uint32_t m) {
    static const struct { int32_t px, py; int16_t post[3][4]; } piece[3] = {
        { 15189, -5954, { { 13564, 13787, -5175, -5112 }, { 14584, 14807, -4656, -4600 }, { 15698, 15921, -4136, -4088 } } },
        { 21119, -2875, { { 19789, 20012, -2068, -2040 }, { 21853, 22077, -1027, -1016 }, { 0, 0, 0, 0 } } },
        { 18308, -4423, { { 16675, 16898, -3601, -3576 }, { 17695, 17918, -3082, -3064 }, { 18809, 19032, -2561, -2552 } } } };
    const int32_t px = (int32_t)mem_r32(obj + 0x18), py = (int32_t)mem_r32(obj + 0x1c);
    int k = 0;
    while (k < 3 && (piece[k].px != px || piece[k].py != py)) k++;
    if (k == 3) return;
    const uint32_t nv = mem_r32(m + 0x10) & 0xffffu, vp = mem_r32(m + 0x14);
    if (nv > 256 || (vp >> 24) != 0x80u) return;
    for (int p = 0; p < 3 && piece[k].post[p][0]; p++) {
        const int xa = piece[k].post[p][0] - px, xb = piece[k].post[p][1] - px;
        const int from = (opt.banister_cap ? piece[k].post[p][2] : piece[k].post[p][3]) - py;
        const int to = (opt.banister_cap ? piece[k].post[p][3] : piece[k].post[p][2]) - py;
        for (uint32_t i = 0; i < nv; i++) {
            const uint32_t v = vp + 8u * i;
            const int x = (int16_t)mem_r16(v);
            if ((x == xa || x == xb) && (int16_t)mem_r16(v + 2) == from) mem_w16(v + 2, (uint16_t)(int16_t)to);
        }
    }
}
/* Drawer top (Minor Fixes, 2026-12-03, user: "we can see the floor through the top of the kitchen drawer that sticks
   out"): the pulled-out kitchen drawer is a box (8 corners at +-544, +-131, +-579; front at z +579) with a textured
   front, two sides, a bottom and a back, but no top: from above the bottom faces away (culled) and the floor shows
   through. The back (z -579) sits inside the cabinet and is never seen, so its faces become the top (y -131, facing
   up; same colour). Bank 359 (db 10 12 13 15 18 20 21 22: one textured quad + four flat quads, the back = quad 3) and
   Let There Be Light's bank 1484 (two textured tris + eight flat tris, the back = tris 6 / 7). Recognised by the
   corners and the face indices; Original puts the back back. */
static void drawer_top(uint32_t m) {
    static const int16_t box[8][3] = { { 544, -131, -579 }, { 544, 131, -579 }, { 544, 131, 579 }, { 544, -131, 579 },
                                       { -544, 131, -579 }, { -544, 131, 579 }, { -544, -131, -579 }, { -544, -131, 579 } };
    if ((mem_r32(m + 0x10) & 0xffffu) != 8) return;
    const uint32_t vp = mem_r32(m + 0x14);
    if ((vp >> 24) != 0x80u) return;
    for (int i = 0; i < 8; i++)
        for (int j = 0; j < 3; j++) if ((int16_t)mem_r16(vp + 8u * (uint32_t)i + 2u * (uint32_t)j) != box[i][j]) return;
    uint32_t a = mem_r32(m + 0x1c);
    if ((a >> 24) != 0x80u) return;
    const uint32_t g0 = mem_r32(a);
    if (g0 == (0x2cu | 1u << 16)) {                     /* bank 359 */
        const uint32_t g1 = a + 4 + 24;
        if (mem_r32(g1) != (0x28u | 4u << 16)) return;
        const uint32_t f = g1 + 4 + 3 * 12 + 4;           /* quad 3: back (4,6,1,0) <-> top (6,7,0,3) */
        const uint32_t back = 0x00010604u, top = 0x03000706u, cur = mem_r32(f);
        if (cur == (opt.drawer_top ? back : top)) mem_w32(f, opt.drawer_top ? top : back);
    } else if (g0 == (0x24u | 2u << 16)) {              /* bank 1484 */
        const uint32_t g1 = a + 4 + 2 * 24;
        if (mem_r32(g1) != (0x20u | 8u << 16)) return;
        const uint32_t f6 = g1 + 4 + 6 * 12 + 4, f7 = g1 + 4 + 7 * 12 + 4;   /* (1,4,6) (1,6,0) <-> (0,6,7) (0,7,3) */
        const uint32_t b6 = 0x00060401u, b7 = 0x00000601u, t6 = 0x00070600u, t7 = 0x00030700u;
        const uint32_t c6 = mem_r32(f6), c7 = mem_r32(f7);
        if (opt.drawer_top && c6 == b6 && c7 == b7) { mem_w32(f6, t6); mem_w32(f7, t7); }
        else if (!opt.drawer_top && c6 == t6 && c7 == t7) { mem_w32(f6, b6); mem_w32(f7, b7); }
    }
}
void hooks_banister_obj(uint32_t obj) {
    if ((obj >> 24) != 0x80u) return;
    const uint32_t m = mem_r32(obj + 0x88);
    if ((m >> 24) != 0x80u) return;
    drawer_top(m);
    banister_posts(obj, m);
    const uint32_t nv = mem_r32(m + 0x10) & 0xffffu;
    if (nv != 40 && nv != 48) return;
    static const int16_t want[6][4] = {   /* vertex, x, y, z */
        { 4, -1297, -837, -127 }, { 5, -1297, -742, -127 }, { 12, -1297, -742, 123 },
        { 13, -1297, -837, 123 }, { 38, -1297, 33, 123 }, { 39, -1297, 33, -127 } };
    const uint32_t vp = mem_r32(m + 0x14);
    if ((vp >> 24) != 0x80u) return;
    for (int i = 0; i < 6; i++) {
        const uint32_t v = vp + 8u * (uint32_t)want[i][0];
        if ((int16_t)mem_r16(v) != want[i][1] || (int16_t)mem_r16(v + 2) != want[i][2] || (int16_t)mem_r16(v + 4) != want[i][3])
            return;
    }
    uint32_t a = mem_r32(m + 0x1c);
    for (int g = 0; g < 8 && (a >> 24) == 0x80u; g++) {
        const uint32_t t = mem_r32(a), typ = t & 0xff, cnt = t >> 16;
        unsigned size;
        switch (typ) {
        case 0x20: case 0x28: case 0x30: case 0x38: size = 12; break;
        case 0x24: case 0x2c: case 0x34: case 0x3c: size = 24; break;
        default: return;
        }
        if ((typ == 0x20 || typ == 0x30) && cnt == 69) {
            const uint32_t f42 = a + 4 + 42 * 12, f46 = a + 4 + 46 * 12;
            const uint32_t i42 = mem_r32(f42 + 4), i46 = mem_r32(f46 + 4);
            const int old = i42 == 0x000c2605u && i46 == 0x00270526u, fixed = i42 == 0x000d2604u && i46 == 0x00262704u;
            if (opt.banister_cap ? !old : !fixed) return;
            mem_w32(f42 + 4, opt.banister_cap ? 0x000d2604u : 0x000c2605u);
            mem_w32(f46 + 4, opt.banister_cap ? 0x00262704u : 0x00270526u);
            if (typ == 0x30) {   /* per-vertex colour indices: (38,5,39) b0 b1 b2 <-> (4,39,38) b1 b2 b0 */
                const uint32_t c = mem_r32(f46 + 8);
                const uint32_t b0 = c & 0xff, b1 = (c >> 8) & 0xff, b2 = (c >> 16) & 0xff, hi = c & 0xff000000u;
                mem_w32(f46 + 8, opt.banister_cap ? (hi | b1 | b2 << 8 | b0 << 16) : (hi | b2 | b0 << 8 | b1 << 16));
            }
            return;
        }
        a += 4 + cnt * size;
    }
}


/* ---- Night Furniture (2026-11-18, user) -------------------------------------------------------------------------
   Let There Be Light (db 12) gets its night look from dark palettes (CLUTs) in its own texture file (DB12A.RAW); room
   and prop polygons are drawn at neutral colour 0x808080. Some kitchen furniture textures kept daytime palettes on the
   disc (checked: VRAM == disc bytes, the game never darkens anything at run time; same on a PS1), so they glow next to
   the room. Part of '"Let There Be Light" Fixes' (opt.light_fixes; this part alone: debug RUGRATS_NIGHTFURN=0): the listed 16-colour CLUTs are darkened in VRAM while db 12 runs.
   - night_frame() (once per game frame, timer-pass hook): wanted = option && db 12. A listed CLUT not yet darkened gets
     its current VRAM colours saved (night_orig) and the darkened ones written (gpu_vram_patch = same syncing / hi-res /
     GPU marking as an upload); option switched off in db 12 -> the saved colours go back. Leaving db 12 only forgets
     the flags (the next level's uploads own VRAM then).
   - night_upload() (gpu.c, after every CPU->VRAM upload): an upload over a listed CLUT holds fresh disc colours ->
     flag cleared, darkened again by the next night_frame.
   - Save states hold the flags + saved colours ("hooks.night_*"); a state without them (older build) has untouched
     VRAM -> flags cleared on load.
   - Power back on (2026-11-23, user): the level's last cutscene (Triangle on Spike: fridge opens, then the power comes
     back) cuts to a lit copy of the kitchen = camera room 44 (first byte of the room queue 0x800E00C0; the dark kitchen
     is room 19, gameplay never uses 44, checked over 24 db 12 saves). From then on to the end of the level the room
     stays 44, and night_want() is 0 there: the CLUTs and model colours go back to their vanilla values, as if the
     option were Original. Debug: RUGRATS_NIGHTPOWER=0 = keep them dark.
   Debug: RUGRATS_NIGHTCLUT=<hex clut>[:<hex source clut>],... replaces the list, RUGRATS_NIGHTDBG=1 paints listed CLUTs red,
   RUGRATS_NIGHTLOG=1 logs uploads / applies. */
uint16_t gpu_px_get(int x, int y);
void gpu_px_put(int x, int y, uint16_t p);
void gpu_vram_patch(int x, int y, int w, int h, const uint16_t *px);
#define NIGHT_MAX 48
/* db 12's daytime-coloured kitchen furniture: {CLUT word (x/16 | y<<6), source CLUT word or 0}. With a source, the
   CLUT gets that CLUT's colours copied from VRAM (an identical-looking night version of the same texture elsewhere in the
   kitchen: same texel indices, checked); without one it is scaled by night_px(). Found by painting candidates red
   (RUGRATS_NIGHTDBG): 57dc centre drawer front <- 701d (the drawers above / below it and the drawer units on the far
   wall); 575c orange cabinet doors <- 6fdd (the counter doors); 579c stove front, 53dc fridge doors, 531d / 729c
   fridge side edges are scaled. Left alone on purpose: Tommy's flashlight (6b1d, 6add), Tommy's face (7fac), the SPIKE
   bowl (6b5d..7f9c group), the wall band (4cdd), HUD and pickups. The range hood is untextured (vertex colours). */
static const uint16_t night_default[][2] = {
    { 0x57dc, 0x701d }, { 0x575c, 0x6fdd }, { 0x579c, 0 }, { 0x53dc, 0 }, { 0x531d, 0 }, { 0x729c, 0 },
    { 0x6edd, 0 },   /* light teal door panel (room texture, lit by vertex colours) */
    { 0x6d1d, 0 },   /* Tommy's nightstand (model 944, textured only) */
    { 0x551d, 0 }, { 0x6d5d, 0 }, { 0x6d9d, 0 }, { 0x6ddd, 0 },   /* Reptar doll textures (model 1130) */
    /* fridge inside (2026-12-03): door inner panels / shelves 5cdd 521d 515d 511d 719c, bottles 54dd, milk 71dc */
    { 0x5cdd, 0 }, { 0x521d, 0 }, { 0x515d, 0 }, { 0x511d, 0 }, { 0x719c, 0 }, { 0x54dd, 0 }, { 0x71dc, 0 },
};
/* the fridge's light: these go back to vanilla as soon as the doors start to open in the ending cutscene (the light
   inside comes on), before the power comes back (night_fridge_open). 531d / 729c = the left compartment's inside. */
static int night_fridge_clut(uint16_t c) {
    switch (c) {
    case 0x5cdd: case 0x521d: case 0x515d: case 0x511d: case 0x719c: case 0x54dd: case 0x71dc: case 0x531d: case 0x729c:
        return 1;
    }
    return 0;
}
static uint16_t night_list[NIGHT_MAX], night_src[NIGHT_MAX];
static int night_n = -1, night_dbg, night_log, night_lastdb = -1;
static uint8_t night_dark[NIGHT_MAX];               /* 1 = this CLUT in VRAM holds our darkened colours */
static uint16_t night_orig[NIGHT_MAX][16];           /* its colours before darkening */
static void night_init(void) {
    if (night_n >= 0) return;
    night_n = 0;
    night_dbg = getenv("RUGRATS_NIGHTDBG") != NULL;
    night_log = getenv("RUGRATS_NIGHTLOG") != NULL;
    const char *e = getenv("RUGRATS_NIGHTCLUT");
    if (!e) {
        for (size_t i = 0; i < sizeof night_default / sizeof night_default[0] && night_n < NIGHT_MAX; i++)
            { night_list[night_n] = night_default[i][0]; night_src[night_n++] = night_default[i][1]; }
        return;
    }
    while (*e && night_n < NIGHT_MAX) {
        char *end; unsigned long v = strtoul(e, &end, 16), src = 0;   /* <clut>[:<source clut>],... */
        if (end == e) break;
        if (*end == ':') { e = end + 1; src = strtoul(e, &end, 16); }
        night_src[night_n] = (uint16_t)src;
        night_list[night_n++] = (uint16_t)v;
        e = *end ? end + 1 : end;
    }
}
static uint16_t night_px(uint16_t c) {
    if (!(c & 0x7fff)) return c;                        /* 0 = transparent (and black + STP): keep */
    if (night_dbg) return (uint16_t)((c & 0x8000) | 31);
    const int r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
    int nr = (r * 30 + 50) / 100, ng = (g * 30 + 50) / 100, nb = (b * 45 + 50) / 100;
    if (!(nr | ng | nb)) nb = 1;                         /* never turn an opaque colour into transparent 0 */
    return (uint16_t)((c & 0x8000) | nr | ng << 5 | nb << 10);
}
static void night_clut_xy(int k, int *x, int *y) { *x = (night_list[k] & 0x3f) * 16; *y = (night_list[k] >> 6) & 0x1ff; }
void night_upload(int x, int y, int w, int h) {
    night_init();
    if (night_log && w * h >= 256) rt_logf("night: upload db %d rect %d,%d %dx%d\n", (int)mem_r32(0x800C5678u), x, y, w, h);
    for (int k = 0; k < night_n; k++) {
        int cx, cy; night_clut_xy(k, &cx, &cy);
        if (night_dark[k] && cy >= y && cy < y + h && cx + 16 > x && cx < x + w) night_dark[k] = 0;
    }
}
/* Untextured props get their colours from the model, not a CLUT. Model header +0x10 = vertex count | colour count
   << 16, +0x18 = colour table (4 bytes each: R, G, B, code; gouraud faces 0x30 / 0x38 index it), +0x1c = face groups
   (word type | count << 16, 0xff ends): flat faces 0x20 (tri) / 0x28 (quad) are 12 bytes with their own colour word
   at +8 (R, G, B, code); textured faces (0x24 / 0x2c / 0x34 / 0x3c, 24 bytes) carry 0x808080 and are left alone.
   night_model_tab[]: model id + which colours to darken (NMF_TABLE = the colour table, NMF_FLAT = flat face colours).
   night_obj() (object draw hooks 80031b84 / 8003205c, a0 = object, model id obj+0x96, model obj+0x88) collects the
   colour word addresses of a listed model the first time it is drawn in db 12 and applies the option at once;
   night_models() runs in night_frame. Words that do not hold what we last wrote are fresh game data (level (re)load)
   -> saved and darkened again; Original writes the saved colours back if the words still hold ours. */
#define NMF_TABLE 1
#define NMF_FLAT  2
#define NMF_FRAME 4   /* tone of db 12's own mirror frame (house 5e5e5e -> R 11 G 11 B 2b) instead of night_px's */
/* part: a model with more than NM_COLS colour words takes several rows; row part p covers words p*NM_COLS.. */
/* sub: only tells two rows of one model apart in save states (a row added later for more of the model's words) */
static const struct { uint16_t id; uint8_t flags, part, sub; } night_model_tab[] = {
    { 81, NMF_TABLE },              /* bathroom trash can (teal, 2 table colours) */
    { 950, NMF_FLAT },              /* potted plant: pot + soil (flat faces; leaves textured, stem greens left) */
    { 951, NMF_FLAT },              /* potted plant, blue-grey pot + soil */
    { 527, NMF_TABLE | NMF_FLAT },  /* door knob (yellow) */
    { 949, NMF_FLAT },              /* potted plant, pink pot: pot, soil, flat leaves (stem table left) */
    { 132, NMF_FLAT },              /* coffee table (blue; used more than once in the house) */
    { 961, NMF_TABLE | NMF_FLAT },  /* garage cardboard box (olive) */
    { 962, NMF_TABLE | NMF_FLAT },  /* garage cardboard box, other shape */
    { 1271, NMF_FLAT },             /* stair handrail post (grey) */
    { 1130, NMF_TABLE | NMF_FLAT }, /* green Reptar doll on Tommy's nightstand */
    { 1092, NMF_FLAT },             /* Tommy's bed: sheets (flat blue / teal) */
    { 383, NMF_FLAT },              /* toy chest: its only flat faces are the purple toy on top */
    { 388, NMF_TABLE | NMF_FLAT },  /* small green lamp on the dresser */
    { 94, NMF_TABLE | NMF_FLAT },   /* kitchen ceiling fan: underside (orange light cover, grey) */
    { 964, NMF_FLAT },              /* golf clubs + bag (147 flat faces: two rows) */
    { 964, NMF_FLAT, 1 },
    { 263, NMF_TABLE },             /* trash can in front of the golf clubs (teal) */
    { 958, NMF_FLAT },              /* laundry: washer / dryer */
    { 959, NMF_FLAT },              /* laundry: washer / dryer */
    { 963, NMF_FLAT },              /* laundry: sink */
    { 960, NMF_FLAT },              /* laundry: bench */
    { 239, NMF_TABLE },             /* kitchen hood over the stove (grey) */
    { 138, NMF_TABLE },             /* living room floor lamp: stand + base */
    { 953, NMF_FLAT },              /* fireplace: inside of the opening */
    { 954, NMF_FLAT },              /* ball on the living room floor */
    { 134, NMF_TABLE },             /* side table: frame (drawer fronts are a dark texture) */
    { 61, NMF_TABLE },              /* upstairs bathroom shower curtain: orange rod + yellow rings (curtain textured) */
    { 129, NMF_FLAT },              /* stair banister pieces from the house (crbath.c stairs; flat night colours like 1271) */
    { 573, NMF_FLAT },
    { 574, NMF_FLAT },
    { 865, NMF_FLAT },
    { 213, NMF_FLAT },              /* kitchen cabinet doors: inside faces orange, edges brown (the fronts are CLUT 575c) */
    { 214, NMF_FLAT },
    { 65, NMF_FLAT | NMF_FRAME },   /* toilet: underside of the tank (2 grey faces; the rest is textured) */
    { 1081, NMF_FLAT | NMF_FRAME }, /* bathroom mirror: bottom edge (3 faces still the house's c8c8c8) */
    { 61, NMF_FLAT, 0, 1 },         /* shower curtain rings: one flat side each (own row: older states keep the table's) */
};
#define NM_N (sizeof night_model_tab / sizeof night_model_tab[0])
/* NM_ST / NM_COLS are part of the save-state layout ("hooks.nm3_*" = rows 0..31, "hooks.nm4_*" = rows 32..63 since
   2026-12-03; rows matched by model id): never change them, add new fields instead. Rows past NM_N stay empty. */
#define NM_ST 32
#define NM_MAX (2 * NM_ST)
#define NM_COLS 128
static uint32_t nm_ptr[NM_MAX], nm_addr[NM_MAX][NM_COLS], nm_orig[NM_MAX][NM_COLS], nm_wrote[NM_MAX][NM_COLS];
static uint8_t nm_n[NM_MAX], nm_dark[NM_MAX];
static uint32_t night_col(uint32_t c, unsigned flags) {   /* bytes R, G, B, code: same tone as night_px (or NMF_FRAME) */
    const uint32_t r = c & 0xff, g = (c >> 8) & 0xff, b = (c >> 16) & 0xff;
    if (flags & NMF_FRAME)
        return (c & 0xff000000u) | ((r * 18 + 50) / 100) | ((g * 18 + 50) / 100) << 8 | ((b * 46 + 50) / 100) << 16;
    return (c & 0xff000000u) | ((r * 30 + 50) / 100) | ((g * 30 + 50) / 100) << 8 | ((b * 45 + 50) / 100) << 16;
}
#define NM_ALL (NM_COLS * 4)   /* colour words collected per model, all parts */
_Static_assert(NM_N <= NM_MAX, "night_model_tab has more rows than the save-state layout (NM_MAX)");
#define NM_KEY(k) ((uint16_t)(night_model_tab[k].id | (night_model_tab[k].part | night_model_tab[k].sub) << 12))   /* state row key */
static unsigned night_collect_all(uint32_t m, unsigned flags, uint32_t *addr);
static unsigned night_collect(uint32_t m, unsigned flags, unsigned part, uint32_t *addr) {   /* this row's words */
    static uint32_t all[NM_ALL];
    const unsigned n = night_collect_all(m, flags, all), from = part * NM_COLS;
    if (n <= from) return 0;
    const unsigned c = n - from > NM_COLS ? NM_COLS : n - from;
    memcpy(addr, all + from, 4 * c);
    return c;
}
static unsigned night_collect_all(uint32_t m, unsigned flags, uint32_t *addr) {   /* colour word addresses, 0 = none */
    unsigned n = 0;

    if (flags & NMF_TABLE) {
        const uint32_t tab = mem_r32(m + 0x18), cnt = mem_r32(m + 0x10) >> 16;
        if ((tab >> 24) == 0x80u)
            for (uint32_t i = 0; i < cnt && n < NM_ALL; i++) addr[n++] = tab + 4 * i;
    }
    if (flags & NMF_FLAT) {
        uint32_t a = mem_r32(m + 0x1c);
        for (int g = 0; g < 32 && (a >> 24) == 0x80u; g++) {
            const uint32_t t = mem_r32(a), typ = t & 0xff, cnt = t >> 16;
            unsigned size;
            switch (typ) {
            case 0x20: case 0x28: case 0x30: case 0x38: size = 12; break;
            case 0x24: case 0x2c: case 0x34: case 0x3c: size = 24; break;
            default: size = 0;                                /* 0xff = end, anything else: stop */
            }
            if (!size || cnt > 1000) break;
            if (typ == 0x20 || typ == 0x28)
                for (uint32_t i = 0; i < cnt && n < NM_ALL; i++) addr[n++] = a + 4 + i * size + 8;
            a += 4 + cnt * size;
        }
    }
    return n;
}
/* option on and the power still out (camera room 44 = the lit kitchen of the ending cutscene, see above) */
static int night_want(void) {
    static int power = -1;
    if (power < 0) { const char *e = getenv("RUGRATS_NIGHTPOWER"); power = !(e && *e == '0'); }
    if (!(opt.light_fixes && opt.night_furn)) return 0;
    return !(power && mem_r8(0x800E00C0u) == 44);
}
/* fridge doors moving: the doors are tagged object 0x259 (tag list *(gp+0x2bc) s16, count gp+0x2c4, objects
   *(gp+0x2c0); same lookup as 800461f4; 0x25a is not in db 12's list), angle u16 at obj+0x24 = 0xfc00 while closed
   (checked: from the level start to cutscene frame 51); the ending cutscene's 80073c34 adds 50 per packet from there
   (0xfc00 -> 0x0400). Debug: RUGRATS_NIGHTFRIDGE=0 = keep the inside dark until the power comes back. */
static uint32_t tagged_obj(int tag) {
    const uint32_t gp = 0x800C3E80u;
    const int n = (int16_t)mem_r16(gp + 0x2c4u);
    const uint32_t tags = mem_r32(gp + 0x2bcu), objs = mem_r32(gp + 0x2c0u);
    if (n <= 0 || n > 4096 || (tags >> 24) != 0x80u || (objs >> 24) != 0x80u) return 0;
    for (int i = 0; i < n; i++)
        if ((int16_t)mem_r16(tags + 2u * i) == tag) { const uint32_t o = mem_r32(objs + 4u * i); return (o >> 24) == 0x80u ? o : 0; }
    return 0;
}
static int night_fridge_open(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_NIGHTFRIDGE"); on = !(e && *e == '0'); }
    if (!on || (int)mem_r32(0x800C5678u) != 12) return 0;
    const uint32_t o = tagged_obj(0x259);
    if (!o) return 0;
    const uint16_t a = mem_r16(o + 0x24u);
    if (night_log) {
        static uint16_t la = 0xfc00;
        if (a != la) { la = a; rt_logf("night: f%u fridge door angle %04x\n", present_count, a); }
    }
    return a != 0xfc00u;
}
static void night_model(unsigned k) {
    if (!nm_n[k]) return;
    if (!nm_addr[k][0]) {                 /* from an old state without addresses: collect them again */
        uint32_t a[NM_COLS];
        const unsigned n = night_collect(nm_ptr[k], night_model_tab[k].flags, night_model_tab[k].part, a);
        if (n < nm_n[k]) nm_n[k] = (uint8_t)n;
        memcpy(nm_addr[k], a, sizeof a);
        if (!nm_addr[k][0]) { nm_n[k] = 0; return; }
    }
    {   /* 2026-12-03: the words must still be this model's (a stale row wrote 12 bytes early into vertex tables) */
        uint32_t a[NM_COLS];
        const unsigned n = night_collect(nm_ptr[k], night_model_tab[k].flags, night_model_tab[k].part, a);
        if (n != nm_n[k] || memcmp(a, nm_addr[k], 4 * n)) {
            if (night_log) rt_logf("night: f%u model %u row dropped (model moved)\n", present_count, night_model_tab[k].id);
            nm_ptr[k] = 0; nm_n[k] = 0; nm_dark[k] = 0;
            return;
        }
    }
    const int want = night_want();
    int ours = 1;
    for (unsigned i = 0; i < nm_n[k]; i++) if (mem_r32(nm_addr[k][i]) != nm_wrote[k][i]) ours = 0;
    if (want && (!ours || !nm_dark[k])) {
        for (unsigned i = 0; i < nm_n[k]; i++) {
            if (!ours) nm_orig[k][i] = mem_r32(nm_addr[k][i]);
            nm_wrote[k][i] = night_dbg ? (nm_orig[k][i] & 0xff000000u) | 0xffu : night_col(nm_orig[k][i], night_model_tab[k].flags);
            mem_w32(nm_addr[k][i], nm_wrote[k][i]);
        }
        nm_dark[k] = 1;
        if (night_log) rt_logf("night: f%u model %u colours %u dark\n", present_count, night_model_tab[k].id, nm_n[k]);
    } else if (!want && nm_dark[k]) {
        if (ours)
            for (unsigned i = 0; i < nm_n[k]; i++) mem_w32(nm_addr[k][i], nm_orig[k][i]);
        nm_dark[k] = 0;
        if (night_log) rt_logf("night: f%u model %u %s\n", present_count, night_model_tab[k].id, ours ? "restored" : "reloaded");
    }
}
static void night_models(void) { for (unsigned k = 0; k < NM_N; k++) if (nm_ptr[k]) night_model(k); }
/* 2026-12-03 (user: a long dark sliver across the stairs): the rows hold the colour word addresses of the models as
   they were loaded. When DB12MOD.BIN (file 254) is read again (level restart, a state saved mid-load, an option that
   changes the served file: the banister pieces add 3 bank entries = 12 bytes), the models land elsewhere and
   night_frame would darken stale addresses, e.g. three vertex words of the golf-club trash can (263) 12 bytes before
   its colour table -> two vertices far away. So the rows are dropped; the draw hook collects them afresh. */
static void night_file(uint32_t id) {
    if (id != 243u + 12u - 1u) return;
    memset(nm_ptr, 0, sizeof nm_ptr); memset(nm_n, 0, sizeof nm_n); memset(nm_dark, 0, sizeof nm_dark);
    memset(nm_addr, 0, sizeof nm_addr); memset(nm_wrote, 0, sizeof nm_wrote);
}
static void night_frame(void);
/* debug: RUGRATS_OBJLOG=1 logs each drawn object once per level (obj, model id obj+0x96, prop id obj+150, position,
   rotation, model pointer) */
static void obj_draw_log(uint32_t obj) {
    static int lg = -1, lastdb = -1; static uint32_t so[512]; static int nso;
    if (lg < 0) lg = getenv("RUGRATS_OBJLOG") != NULL;
    if (!lg || (obj >> 24) != 0x80u) return;
    const int db = (int)mem_r32(0x800C5678u);
    if (db != lastdb) { lastdb = db; nso = 0; }
    for (int i = 0; i < nso; i++) if (so[i] == obj) return;
    if (nso >= 512) return;
    so[nso++] = obj;
    const uint32_t m = mem_r32(obj + 0x88);
    rt_logf("objlog: db %d obj %08x id %u prop %u pos %d %d %d rot %04x %04x %04x model %08x\n", db, obj,
            mem_r16(obj + 0x96), mem_r16(obj + 150), (int)mem_r32(obj + 0x18), (int)mem_r32(obj + 0x1c),
            (int)mem_r32(obj + 0x20), mem_r16(obj + 0x24), mem_r16(obj + 0x26), mem_r16(obj + 0x28), m);
}
/* ---- Couch in Let There Be Light (part of opt.light_fixes, 2026-12-03, user: its side is split into differently
   coloured pieces; the Chuckie's Glasses couch is smooth) -----------------------------------------------------------
   LTBL's family-room couch is its own model (id 1080, dark blue colour table of 35 shades) with the same 65-vertex mesh
   as the daytime couch (db 10 id 112, 72 teal shades), but its gouraud faces (group 0x30, 87 faces; word +8 = three
   colour-table indices) do not give a corner one shade across the faces around it: the indices are scrambled, so
   neighbouring triangles meet with different shades. 8 faces of the seat are flat (group 0x20, 0x33). Fix: each face
   gets the daytime couch's indices for the same corners, mapped to the nearest LTBL shade of the daytime blue x 0.54
   (the mean ratio; within 4 steps), and the flat faces the matching shade 0x25. Words are only changed while they
   hold the vanilla (or our) value, so it is stateless; off writes the vanilla words back. RUGRATS_COUCH=0/1 overrides. */
static const uint32_t couch_g[87][2] = {   /* { vanilla, smooth } colour-index word of each gouraud face, in order */
    { 0xcd020100u, 0xcd1f0609u },
    { 0xcd050403u, 0xcd0e0218u },
    { 0xcd000006u, 0xcd090918u },
    { 0xcd080807u, 0xcd09091cu },
    { 0xcd010a09u, 0xcd060e0bu },
    { 0xcd0a0b02u, 0xcd0e181fu },
    { 0xcd000009u, 0xcd09090bu },
    { 0xcd090006u, 0xcd0b0918u },
    { 0xcd010906u, 0xcd060b18u },
    { 0xcd020009u, 0xcd1f090bu },
    { 0xcd0a0209u, 0xcd0e1f0bu },
    { 0xcd0c0c0bu, 0xcd212118u },
    { 0xcd0b020bu, 0xcd181f18u },
    { 0xcd010c0du, 0xcd062117u },
    { 0xcd0e0d0cu, 0xcd021721u },
    { 0xcd100f0du, 0xcd012217u },
    { 0xcd051100u, 0xcd060f22u },
    { 0xcd040d12u, 0xcd1c1717u },
    { 0xcd0d0e10u, 0xcd170201u },
    { 0xcd051304u, 0xcd0e0102u },
    { 0xcd001305u, 0xcd220106u },
    { 0xcd050513u, 0xcd0e0601u },
    { 0xcd080507u, 0xcd09061cu },
    { 0xcd0d0401u, 0xcd171c06u },
    { 0xcd080708u, 0xcd091c09u },
    { 0xcd140807u, 0xcd17091cu },
    { 0xcd0b0c01u, 0xcd182106u },
    { 0xcd020b01u, 0xcd1f1806u },
    { 0xcd0b0e0cu, 0xcd180221u },
    { 0xcd0b0e0bu, 0xcd180218u },
    { 0xcd161615u, 0xcd00140au },
    { 0xcd0f1817u, 0xcd0a0011u },
    { 0xcd17190fu, 0xcd060221u },
    { 0xcd02090au, 0xcd020601u },
    { 0xcd030a09u, 0xcd210206u },
    { 0xcd19090fu, 0xcd022102u },
    { 0xcd091903u, 0xcd210601u },
    { 0xcd170417u, 0xcd1f101fu },
    { 0xcd0a171au, 0xcd1c1f14u },
    { 0xcd170917u, 0xcd1f141fu },
    { 0xcd04171au, 0xcd101f10u },
    { 0xcd0a031bu, 0xcd062112u },
    { 0xcd191b03u, 0xcd10051bu },
    { 0xcd021118u, 0xcd041b05u },
    { 0xcd091811u, 0xcd1b031cu },
    { 0xcd1b1917u, 0xcd031b14u },
    { 0xcd180917u, 0xcd180309u },
    { 0xcd090a09u, 0xcd031400u },
    { 0xcd11140au, 0xcd180221u },
    { 0xcd141409u, 0xcd021814u },
    { 0xcd0a090au, 0xcd210e02u },
    { 0xcd1b121cu, 0xcd0e2102u },
    { 0xcd180a1cu, 0xcd21020bu },
    { 0xcd1b1c0au, 0xcd020c21u },
    { 0xcd081e1du, 0xcd031600u },
    { 0xcd1c000au, 0xcd010016u },
    { 0xcd101e13u, 0xcd0c2121u },
    { 0xcd0f1817u, 0xcd211221u },
    { 0xcd17190fu, 0xcd0b1a0au },
    { 0xcd19090fu, 0xcd060b0bu },
    { 0xcd091914u, 0xcd030601u },
    { 0xcd0f0e18u, 0xcd0b0106u },
    { 0xcd0e0f09u, 0xcd210119u },
    { 0xcd17090cu, 0xcd062119u },
    { 0xcd191014u, 0xcd0a0b0bu },
    { 0xcd0e0a18u, 0xcd18210au },
    { 0xcd09180au, 0xcd0b0a21u },
    { 0xcd101917u, 0xcd040304u },
    { 0xcd180917u, 0xcd14141fu },
    { 0xcd09120cu, 0xcd081616u },
    { 0xcd091012u, 0xcd161608u },
    { 0xcd090a10u, 0xcd130a1au },
    { 0xcd12100au, 0xcd1c031cu },
    { 0xcd101212u, 0xcd0a1100u },
    { 0xcd1f1c12u, 0xcd110200u },
    { 0xcd200220u, 0xcd0f0602u },
    { 0xcd212012u, 0xcd040304u },
    { 0xcd171a17u, 0xcd1f101fu },
    { 0xcd091a17u, 0xcd14101fu },
    { 0xcd170f12u, 0xcd140014u },
    { 0xcd1b1712u, 0xcd010403u },
    { 0xcd22120cu, 0xcd040304u },
    { 0xcd222221u, 0xcd1c0318u },
    { 0xcd0c1220u, 0xcd081316u },
    { 0xcd200c20u, 0xcd1a1613u },
    { 0xcd041a17u, 0xcd10141fu },
    { 0xcd17171au, 0xcd1f1f14u }
};
static void ltbl_couch(uint32_t obj) {
    static int env = -2;
    if (env == -2) { const char *e = getenv("RUGRATS_COUCH"); env = e ? atoi(e) != 0 : -1; }
    if (mem_r16(obj + 0x96) != 1080) return;
    const uint32_t m = mem_r32(obj + 0x88);
    if ((m >> 24) != 0x80u || (mem_r32(m + 0x10) & 0xffffu) != 65) return;
    const int on = env >= 0 ? env : opt.light_fixes;
    uint32_t g = mem_r32(m + 0x1c);
    for (int n = 0; n < 8 && (g >> 24) == 0x80u; n++) {
        const uint32_t h = mem_r32(g), t = h & 0xff, c = h >> 16;
        const uint32_t sz = (t == 0x24 || t == 0x34) ? 6 : (t == 0x2c || t == 0x3c) ? 7 : 3;
        if (t == 0xff) break;
        if (t == 0x30 && c == 87)
            for (uint32_t f = 0; f < c; f++) {
                const uint32_t a = g + 4 + 4 * (f * sz + 2), w = mem_r32(a);
                if (on && w == couch_g[f][0]) mem_w32(a, couch_g[f][1]);
                else if (!on && w == couch_g[f][1]) mem_w32(a, couch_g[f][0]);
            }
        if (t == 0x20 && c == 8)
            for (uint32_t f = 0; f < c; f++) {
                const uint32_t a = g + 4 + 4 * (f * sz + 2), w = mem_r32(a);
                if (on && w == 0x20330000u) mem_w32(a, 0x20250000u);
                else if (!on && w == 0x20250000u) mem_w32(a, 0x20330000u);
            }
        g += 4 + 4 * sz * c;
    }
}
void hooks_night_obj(uint32_t obj) {
    obj_draw_log(obj);
    if ((obj >> 24) != 0x80u || (int)mem_r32(0x800C5678u) != 12) return;
    ltbl_couch(obj);
    {   /* debug: RUGRATS_NIGHTFIND=<hex GP0 colour word, e.g. 20164ab8> logs each model (once) whose flat faces or colour
           table hold it (bytes R G B code; the code byte is ignored) */
        static int init; static uint32_t want; static uint32_t seen[64]; static int ns;
        if (!init) { init = 1; const char *e = getenv("RUGRATS_NIGHTFIND"); want = e ? (uint32_t)strtoul(e, NULL, 16) & 0xffffffu : 0; }
        const uint32_t m = mem_r32(obj + 0x88);
        if (want && (m >> 24) == 0x80u) {
            int dup = 0;
            for (int i = 0; i < ns; i++) dup |= seen[i] == m;
            if (!dup && ns < 64) {
                seen[ns++] = m;
                uint32_t a[NM_ALL]; const unsigned n = night_collect_all(m, NMF_TABLE | NMF_FLAT, a);
                unsigned hits = 0;
                for (unsigned i = 0; i < n; i++) hits += (mem_r32(a[i]) & 0xffffffu) == want;
                if (hits)
                    rt_logf("night: find %06x: obj %08x id %u model %08x pos %d %d %d, %u of %u colour words\n", want, obj,
                            mem_r16(obj + 0x96), m, (int)mem_r32(obj + 0x18), (int)mem_r32(obj + 0x1c), (int)mem_r32(obj + 0x20), hits, n);
                if (hits) for (unsigned i = 0; i < n; i++) rt_logf("night: find   %08x = %08x\n", a[i], mem_r32(a[i]));
            }
        }
    }
    {   /* the timer pass (night_frame's usual caller) does not run in cutscenes: apply a power-on / off change here */
        static int last = -1;
        const int w = night_want() | night_fridge_open() << 1;
        if (w != last) {
            if (night_log) rt_logf("night: f%u want %d fridge open %d\n", present_count, w & 1, w >> 1);
            last = w; night_frame();
        }
    }
    const uint32_t id = mem_r16(obj + 0x96);
    for (unsigned k = 0; k < NM_N; k++) {
        if (id != night_model_tab[k].id) continue;
        const uint32_t m = mem_r32(obj + 0x88);
        if ((m >> 24) != 0x80u) return;
        if (m != nm_ptr[k]) {
            nm_ptr[k] = m; nm_dark[k] = 0;
            nm_n[k] = (uint8_t)night_collect(m, night_model_tab[k].flags, night_model_tab[k].part, nm_addr[k]);
            memset(nm_wrote[k], 0, sizeof nm_wrote[k]);
        }
        night_init();
        night_model(k);                  /* no return: a big model has more rows */
    }
}
static void night_frame(void) {
    night_init();
    const int db = (int)mem_r32(0x800C5678u);
    if (db != night_lastdb) {                             /* level change: VRAM belongs to the new level */
        if (night_lastdb == 12) { memset(night_dark, 0, sizeof night_dark); memset(nm_ptr, 0, sizeof nm_ptr); }
        night_lastdb = db;
    }
    if (db != 12) return;
    night_models();
    const int want_all = night_want(), fridge = want_all && night_fridge_open();
    for (int k = 0; k < night_n; k++) {
        const int want = want_all && !(fridge && night_fridge_clut(night_list[k]));
        if (want == night_dark[k]) continue;
        int cx, cy; night_clut_xy(k, &cx, &cy);
        uint16_t px[16];
        if (want) {
            const int sx = (night_src[k] & 0x3f) * 16, sy = (night_src[k] >> 6) & 0x1ff;
            for (int i = 0; i < 16; i++) {
                night_orig[k][i] = gpu_px_get(cx + i, cy);
                px[i] = night_src[k] && !night_dbg ? gpu_px_get(sx + i, sy) : night_px(night_orig[k][i]);
            }
        } else {
            memcpy(px, night_orig[k], sizeof px);
        }
        gpu_vram_patch(cx, cy, 16, 1, px);
        night_dark[k] = (uint8_t)want;
        if (night_log) rt_logf("night: f%u clut %04x (%d,%d) %s\n", present_count, night_list[k], cx, cy, want ? "dark" : "restored");
    }
}
/* one model row from a loaded state -> the row of night_model_tab with that id (addr NULL = collect again later) */
static void nm_take(uint16_t id, uint32_t ptr, const uint32_t *addr, const uint32_t *orig, const uint32_t *wrote,
                    unsigned n, unsigned dark) {
    if (!ptr || !n) return;
    for (unsigned k = 0; k < NM_N; k++) {
        if (NM_KEY(k) != id) continue;
        if (n > NM_COLS) n = NM_COLS;
        nm_ptr[k] = ptr; nm_n[k] = (uint8_t)n; nm_dark[k] = (uint8_t)dark;
        memset(nm_addr[k], 0, sizeof nm_addr[k]);
        if (addr) memcpy(nm_addr[k], addr, 4 * n);
        memcpy(nm_orig[k], orig, 4 * n); memcpy(nm_wrote[k], wrote, 4 * n);
        return;
    }
}
void hooks_night_state(StateIO *s) {
    night_init();
    /* CLUT part: rows follow night_list; "night_ids" (since 2026-11-19) lets a load match them by CLUT word */
    static uint16_t ids[NIGHT_MAX];
    static uint8_t dk[NIGHT_MAX];
    static uint16_t og[NIGHT_MAX][16];
    if (!st_loading(s)) {
        memset(ids, 0, sizeof ids);
        memcpy(ids, night_list, sizeof night_list);
        st_field(s, "night_ids", ids, sizeof ids);
        ST(s, night_dark); ST(s, night_orig); ST(s, night_lastdb);
    } else if (!st_has(s, "night_dark")) {               /* older state: VRAM as the game left it */
        memset(night_dark, 0, sizeof night_dark);
        night_lastdb = -1;
    } else if (!st_has(s, "night_ids")) {                /* first builds: same list order as now (only appended) */
        ST(s, night_dark); ST(s, night_orig); ST(s, night_lastdb);
    } else {
        memset(ids, 0, sizeof ids); memset(dk, 0, sizeof dk);
        st_field(s, "night_ids", ids, sizeof ids);
        st_field(s, "night_dark", dk, sizeof dk);
        st_field(s, "night_orig", og, sizeof og);
        ST(s, night_lastdb);
        memset(night_dark, 0, sizeof night_dark);
        for (int j = 0; j < NIGHT_MAX; j++)
            for (int k = 0; ids[j] && k < night_n; k++)
                if (night_list[k] == ids[j]) { night_dark[k] = dk[j]; memcpy(night_orig[k], og[j], sizeof og[j]); }
    }
    /* model part */
    static uint16_t mid[NM_MAX];
    if (!st_loading(s)) {
        memset(mid, 0, sizeof mid);
        for (unsigned k = 0; k < NM_N; k++) mid[k] = NM_KEY(k);
        for (int b = 0; b < 2; b++) {                    /* nm3 = rows 0..31, nm4 = rows 32..63 */
            const unsigned r = b * NM_ST;
            #define NMF(x) (b ? "nm4_" x : "nm3_" x)
            st_field(s, NMF("ids"), mid + r, NM_ST * sizeof mid[0]);
            st_field(s, NMF("ptr"), nm_ptr + r, NM_ST * sizeof nm_ptr[0]);
            st_field(s, NMF("addr"), nm_addr[r], NM_ST * sizeof nm_addr[0]);
            st_field(s, NMF("orig"), nm_orig[r], NM_ST * sizeof nm_orig[0]);
            st_field(s, NMF("wrote"), nm_wrote[r], NM_ST * sizeof nm_wrote[0]);
            st_field(s, NMF("n"), nm_n + r, NM_ST); st_field(s, NMF("dark"), nm_dark + r, NM_ST);
            #undef NMF
        }
        return;
    }
    memset(nm_ptr, 0, sizeof nm_ptr); memset(nm_n, 0, sizeof nm_n); memset(nm_dark, 0, sizeof nm_dark);
    memset(nm_addr, 0, sizeof nm_addr); memset(nm_wrote, 0, sizeof nm_wrote);
    static uint32_t p[NM_ST], a[NM_ST][NM_COLS], o[NM_ST][NM_COLS], w[NM_ST][NM_COLS];
    static uint8_t n[NM_ST], d[NM_ST];
    memset(p, 0, sizeof p); memset(n, 0, sizeof n); memset(d, 0, sizeof d);
    if (st_has(s, "nm3_ids")) {
        for (int b = 0; b < 2; b++) {
            #define NMF(x) (b ? "nm4_" x : "nm3_" x)
            if (b && !st_has(s, "nm4_ids")) break;
            memset(mid, 0, sizeof mid); memset(p, 0, sizeof p); memset(n, 0, sizeof n); memset(d, 0, sizeof d);
            st_field(s, NMF("ids"), mid, NM_ST * sizeof mid[0]); st_field(s, NMF("ptr"), p, sizeof p);
            st_field(s, NMF("addr"), a, sizeof a); st_field(s, NMF("orig"), o, sizeof o); st_field(s, NMF("wrote"), w, sizeof w);
            st_field(s, NMF("n"), n, sizeof n); st_field(s, NMF("dark"), d, sizeof d);
            #undef NMF
            for (unsigned j = 0; j < NM_ST; j++) nm_take(mid[j], p[j], a[j], o[j], w[j], n[j], d[j]);
        }
    } else if (st_has(s, "nm_addr")) {                   /* test builds 2026-11-19 (2): models 81 950 951 527, 64 */
        static const uint16_t id2[4] = { 81, 950, 951, 527 };
        uint32_t p2[4], (*a2)[64] = (uint32_t (*)[64])a, (*o2)[64] = (uint32_t (*)[64])o, (*w2)[64] = (uint32_t (*)[64])w;
        uint8_t n2[4], d2[4];
        memset(p2, 0, sizeof p2); memset(n2, 0, sizeof n2); memset(d2, 0, sizeof d2);
        st_field(s, "nm_ptr", p2, sizeof p2); st_field(s, "nm_addr", a2, 4 * 64 * 4);
        st_field(s, "nm_orig", o2, 4 * 64 * 4); st_field(s, "nm_wrote", w2, 4 * 64 * 4);
        st_field(s, "nm_n", n2, sizeof n2); st_field(s, "nm_dark", d2, sizeof d2);
        for (unsigned j = 0; j < 4; j++) nm_take(id2[j], p2[j], a2[j], o2[j], w2[j], n2[j], d2[j]);
    } else if (st_has(s, "nm_ptr")) {                    /* test build 2026-11-19 (1): model 81 only, 8 colours */
        uint32_t p1 = 0, o1[8], w1[8];
        uint8_t n1 = 0, d1 = 0;
        st_field(s, "nm_ptr", &p1, 4); st_field(s, "nm_orig", o1, sizeof o1); st_field(s, "nm_wrote", w1, sizeof w1);
        st_field(s, "nm_n", &n1, 1); st_field(s, "nm_dark", &d1, 1);
        nm_take(81, p1, NULL, o1, w1, n1 > 8 ? 8 : n1, d1);
    }
}
void hooks_night_frame(void) { night_frame(); }

/* ---- F1 Debug page: puzzle pieces and Reptar bars (2026-11-23, user) ---------------------------------------------
   Game progress block at 0x800C5678 (db) + ...:
   - 0x800C56BC s16: pieces earned (bit n = piece n, 0..11; count = popcount capped at 12, 80094b8c / 80091d00);
     0x800C56BE s16: pieces placed in the puzzle (80091d28). 80091d50 earns a random unearned piece.
   - 0x800C56C0 + 4*db: bars taken in level db (bit = that level's bar number; 80094a58 / 80091b40 on pickup, a taken
     bar does not come back); 0x800C5740 + 4*db: bars spent (80091c14 / 80091b90 mark taken bars spent, db 1..31).
     Bars on hand = popcount(taken[0..31]) - popcount(spent[0..31]) (80094a0c); 15 on hand + under 12 pieces = the
     next pickup spends 15 and earns a piece (80094924).
   Setting the bar count: fewer = spend unspent bars (spare dbs first), more = unspend spent bars, then add taken bits in
   db 8 (a leftover level, never played) and db 19 (unused); real levels never get bars marked taken, so no bar
   disappears from a level. Setting the piece count: fewer = drop unplaced pieces first (highest number first), then
   placed ones; more = add the lowest unearned pieces (unplaced, they show up in the puzzle screen like earned ones). */
#define PG_EARNED 0x800C56BCu
#define PG_PLACED 0x800C56BEu
#define PG_TAKEN  0x800C56C0u
#define PG_SPENT  0x800C5740u
static const int pg_spare[2] = { 8, 19 };
static int pg_pop(uint32_t v) { int n = 0; while (v) { n += v & 1u; v >>= 1; } return n; }
int hooks_dbg_pieces(void) { const int n = pg_pop(mem_r16(PG_EARNED) & 0xfffu); return n > 12 ? 12 : n; }
int hooks_dbg_bars(void) {
    int n = 0;
    for (int db = 0; db < 32; db++) n += pg_pop(mem_r32(PG_TAKEN + 4u * db)) - pg_pop(mem_r32(PG_SPENT + 4u * db));
    return n;
}
void hooks_dbg_set_pieces(int want) {
    if (want < 0) want = 0;
    if (want > 12) want = 12;
    uint32_t e = mem_r16(PG_EARNED) & 0xfffu, p = mem_r16(PG_PLACED) & 0xfffu;
    for (int pass = 0; pass < 2 && pg_pop(e) > want; pass++)          /* unplaced first, then placed */
        for (int b = 11; b >= 0 && pg_pop(e) > want; b--)
            if ((e >> b & 1u) && (pass || !(p >> b & 1u))) e &= ~(1u << b);
    for (int b = 0; b < 12 && pg_pop(e) < want; b++) e |= 1u << b;
    p &= e;
    mem_w16(PG_EARNED, (uint16_t)((mem_r16(PG_EARNED) & 0xf000u) | e));
    mem_w16(PG_PLACED, (uint16_t)((mem_r16(PG_PLACED) & 0xf000u) | p));
    rt_logf("debug: pieces %d (earned %03x placed %03x)\n", pg_pop(e), e, p);
    { void rla_casual(const char *); rla_casual("debug"); }
}
static int pg_is_spare(int db) { return db == pg_spare[0] || db == pg_spare[1]; }
void hooks_dbg_set_bars(int want) {
    if (want < 0) want = 0;
    { void rla_casual(const char *); rla_casual("debug"); }
    int have = hooks_dbg_bars();
    /* fewer: take back spare-db bars (clear taken bits that are not spent), then spend real ones */
    for (int i = 0; i < 2 && have > want; i++) {
        const uint32_t t = PG_TAKEN + 4u * pg_spare[i], s = PG_SPENT + 4u * pg_spare[i];
        for (int b = 31; b >= 0 && have > want; b--)
            if ((mem_r32(t) >> b & 1u) && !(mem_r32(s) >> b & 1u)) { mem_w32(t, mem_r32(t) & ~(1u << b)); have--; }
    }
    for (int db = 1; db < 32 && have > want; db++) {
        if (pg_is_spare(db)) continue;
        const uint32_t t = PG_TAKEN + 4u * db, s = PG_SPENT + 4u * db;
        for (int b = 0; b < 32 && have > want; b++)
            if ((mem_r32(t) >> b & 1u) && !(mem_r32(s) >> b & 1u)) { mem_w32(s, mem_r32(s) | 1u << b); have--; }
    }
    /* more: unspend real bars, then add bars in the spare dbs */
    for (int db = 1; db < 32 && have < want; db++) {
        const uint32_t t = PG_TAKEN + 4u * db, s = PG_SPENT + 4u * db;
        for (int b = 0; b < 32 && have < want; b++)
            if ((mem_r32(t) >> b & 1u) && (mem_r32(s) >> b & 1u)) { mem_w32(s, mem_r32(s) & ~(1u << b)); have++; }
    }
    for (int i = 0; i < 2 && have < want; i++) {
        const uint32_t t = PG_TAKEN + 4u * pg_spare[i], s = PG_SPENT + 4u * pg_spare[i];
        for (int b = 0; b < 32 && have < want; b++)
            if (!(mem_r32(t) >> b & 1u)) { mem_w32(t, mem_r32(t) | 1u << b); mem_w32(s, mem_r32(s) & ~(1u << b)); have++; }
    }
    rt_logf("debug: bars %d (wanted %d)\n", hooks_dbg_bars(), want);
}


/* Earning a piece (80091d50, from 80091e0c when 15 bars are held): picks random pieces 0..11 until one is not yet
   earned, EXCEPT when bit 0x200 of the progress word 0x800C56A8 is set (the final level's ending sets it, 8007b748:
   "game beaten"; also makes the hub TV go to the final level, 8004d3f0): then the first pick counts even if already
   earned. On the PS1 that only happens with all 12 earned. After the Debug page lowered the pieces on a finished save
   (user, 2026-11-23: 11 of 12, 14 bars), the 12th earn re-picked an owned piece: no new piece, nothing to place.
   Here, while fewer than 12 pieces are earned, the bit is hidden for that call (put back after), so a missing piece is
   always picked; with 12 (or the bit clear) the function runs untouched. */
static int earn_in;
void f_80091d50(void);
int rt_hook_80091d50(void) {
    const uint32_t fl = mem_r32(0x800C56A8u);
    if (earn_in || !(fl & 0x200u) || hooks_dbg_pieces() >= 12) return 0;
    const uint32_t before = mem_r16(0x800C56BCu);
    mem_w32(0x800C56A8u, fl & ~0x200u);
    earn_in = 1;
    f_80091d50();
    earn_in = 0;
    mem_w32(0x800C56A8u, mem_r32(0x800C56A8u) | 0x200u);
    rt_logf("puzzle: earned pieces %03x -> %03x (game-beaten flag hidden for the pick)\n", before,
            mem_r16(0x800C56BCu));
    return 1;
}

/* ---- Keep progress after the credits (part of opt.final_level, 2026-11-23, user) ----------------------------------
   The final level's ending (level script command 80077838) sets the credits byte 0x800C3E80 and ends the level loop
   with next db -1. The main loop (80018208) then, for next db -1, wipes the whole progress block inline
   (80018264..800182ac: +0x22/+0x23 bytes, flags +0x30 (0x200 = game beaten), +0x34 / +0x38 / +0x3c, +0x40 word,
   pieces earned / placed +0x44 / +0x46 (0x800C56BC / BE), bars taken +0x48 (0x800C56C0) and spent +0xC8 (0x800C5740),
   32 dbs each), plays the credits (8008b1e4 -> movie 6) at 8001854c, then runs the title front end 80030158(-1). When
   that starts a game without a memory-card load (0x800E3CA0 == 0) it also calls 80094cfc -> 80091a44 (new-game reset
   of +0x40..+0x147). The player lands in the hub with no pieces and no bars.
   Enhanced: at the level exit (hook 8006ee14, ra 80018210, next db -1 with the credits byte set) +0x34..+0x147 and the
   flag word +0x30 (all but 0x400; the first version kept only 0x200 and lost 0x10 = Medium/Hard entrances open) are
   copied; right after the inline wipe (8008a7ec called from ra 800182b8) they are put back; the 80094cfc reset that may follow on the title is skipped once (cleared when any level starts). Only the ending path:
   quitting to the title (no credits byte) and a later New Game still reset. */
#define KP_BASE 0x800C5678u
#define KP_FROM 0x34u
#define KP_TO   0x148u
static uint8_t kp_buf[KP_TO - KP_FROM];
static uint32_t kp_flags;
#define KP_FLAGS_NOT 0x400u   /* flag word bits not kept: 0x400 = pending piece award, read by the main loop right after */
static int kp_have, kp_title;
void hooks_keep_progress_snap(void) {
    kp_have = kp_title = 0;
    if (!mem_r8(0x800C3E80u)) return;                          /* not the ending (quit to title etc.) */
    if (!opt.final_level) { rt_logf("progress: ending, reset as original (Final Level Behavior = Default)\n"); return; }
    for (uint32_t i = 0; i < sizeof kp_buf; i++) kp_buf[i] = mem_r8(KP_BASE + KP_FROM + i);
    kp_flags = mem_r32(KP_BASE + 0x30u) & ~KP_FLAGS_NOT;
    kp_have = 1;
    rt_logf("progress: ending, keeping pieces %d / bars %d (Final Level Behavior = Enhanced)\n", hooks_dbg_pieces(),
            hooks_dbg_bars());
}
int rt_hook_8008a7ec(void) {
    if (!kp_have || cpu.r[31] != 0x800182b8u) return 0;
    kp_have = 0;
    for (uint32_t i = 0; i < sizeof kp_buf; i++) mem_w8(KP_BASE + KP_FROM + i, kp_buf[i]);
    mem_w32(KP_BASE + 0x30u, mem_r32(KP_BASE + 0x30u) | kp_flags);
    kp_title = 1;
    rt_logf("progress: restored after the ending's reset (pieces %d, bars %d)\n", hooks_dbg_pieces(), hooks_dbg_bars());
    return 0;                                                   /* the original still runs */
}
int rt_hook_80094cfc(void) {                                    /* title new-game reset right after the ending */
    if (!kp_title) return 0;
    kp_title = 0;
    rt_logf("progress: title new-game reset skipped after the credits (pieces %d, bars %d)\n", hooks_dbg_pieces(),
            hooks_dbg_bars());
    return 1;
}
void hooks_beaten_doors(void);
void hooks_keep_progress_level(void) { kp_title = 0; hooks_beaten_doors(); }
void hooks_beaten_doors(void) {   /* at each level start and on Triangle at an entrance (8004f78c) */
    /* Repair (2026-11-23, user: hub Toy Palace says "need more puzzle pieces" with all 12): flag 0x10 opens the hub
       entrances to db 3, 4 and 6 (8004f78c, else hint 0x2c8). The level-complete handler 80076d6c sets it when db 15 is
       finished; the ending's wipe clears it. Before the full flag word was kept, an Enhanced ending kept the pieces but
       lost 0x10, so those doors stayed shut. A beaten game (0x200) has had 0x10, so with all 12 pieces earned (= kept
       progress; a beaten file reset the original way has none) it is set again here. */
    const uint32_t f = mem_r32(KP_BASE + 0x30u);
    if (opt.final_level && (f & 0x200u) && !(f & 0x10u) && hooks_dbg_pieces() == 12) {
        mem_w32(KP_BASE + 0x30u, f | 0x10u);
        rt_logf("progress: game beaten but Medium/Hard entrances shut (flags %x): opened (Final Level Behavior = Enhanced)\n", f);
    }
}

/* ---- Hedge leaves in Let There Be Light (part of opt.light_fixes, 2026-11-23, user) ------------------------------
   Walking into a backyard hedge spawns leaf particles: 80050b5c looks up model 0x3f0 (80044b74, ra 80050b80) and spawns
   a particle with it (8008864c, ra 80050c34). The hub's model bank has 0x3f0 = the leaf (a 4-vertex quad, 2 textured
   faces, texture page 0x32 / CLUT 0x495d). db 12's bank has no 0x3f0; 80044b74's binary search then returns the bank's
   first model (offset 0), a 6-face box, so the hedge sheds boxes (game data; the same on a PS1). db 12's VRAM holds the
   leaf texels at the same place and the same 16 leaf colours under another CLUT (0x65dc in the user's save).
   Fix: while the hub runs, the leaf model (bytes up to the next model in the bank) and its 16 colours are copied (host
   side, in save states as "hooks.leaf_*"). In db 12 the leaf lookup returns a copy written to LEAF_ADDR (the last 4 KB of
   the port's 8 MB RAM; the packet ring is capped below it), pointers moved, the CLUT of each face set to the db 12 CLUT
   with the same colours, face colours given the night tone (night_col). If the hub was not seen yet this run (state
   loaded straight into db 12 from an older build) or no matching CLUT is found, the leaf particles are skipped instead.
   RUGRATS_HEDGELEAVES=0 = this part off; RUGRATS_PARTLOG also logs the leaf lookups. */
#define LEAF_ID   0x3f0u
#define LEAF_ADDR 0x807FF000u
#define LEAF_MAX  0x400u
static uint8_t leaf_src[LEAF_MAX];
static uint32_t leaf_len, leaf_from;
static uint16_t leaf_cols[16];
static int leaf_clut_run = -1;                 /* hooks_level_vbl of the db 12 run the CLUT was searched in */
static uint16_t leaf_clut;                     /* db 12 CLUT word with the leaf colours (0 = none) */
static int leaf_skip;                          /* the next leaf spawn (ra 80050c34) is dropped */
static int leaf_faces(const uint8_t *m, uint32_t len, uint32_t from, uint32_t *fo, unsigned *cnt) {
    uint32_t fl; memcpy(&fl, m + 0x1c, 4);
    if (fl < from || fl + 4 > from + len) return 0;
    const uint32_t o = fl - from;
    const unsigned n = (unsigned)(m[o + 2] | m[o + 3] << 8);
    if (n < 1 || n > 8 || o + 4 + n * 0x18u > len) return 0;
    *fo = o + 4; *cnt = n;
    return 1;
}
static uint32_t leaf_lookup(uint32_t id, uint32_t *len) {  /* 80044b74 without the not-found fallback; 0 = none */
    const uint32_t gp = 0x800C3E80u, base = mem_r32(gp + 0xcecu), tab = mem_r32(gp + 0x2acu);
    if (!base || !tab || mem_r16(tab + 2) != 0xc0deu) return 0;
    const int n = (int16_t)mem_r16(gp + 0x2b0u);
    uint32_t off = 0xffffffffu, next = 0xffffffffu;
    for (int i = 0; i < n; i++) { const uint32_t e = mem_r32(tab + 8 + 4u * i); if ((e >> 21) == id) off = e & 0x1fffff; }
    if (off == 0xffffffffu) return 0;
    for (int i = 0; i < n; i++) { const uint32_t o = mem_r32(tab + 8 + 4u * i) & 0x1fffff; if (o > off && o < next) next = o; }
    *len = next == 0xffffffffu ? 0 : next - off;
    return base + off;
}
void hooks_leaf_frame(void) {                  /* once per game frame: take the leaf from the hub */
    if (leaf_len || (int32_t)mem_r32(0x800C5678u) != 1) return;
    uint32_t len = 0;
    const uint32_t a = leaf_lookup(LEAF_ID, &len);
    if (!a || len < 0x20 || len > LEAF_MAX) return;
    uint8_t m[LEAF_MAX];
    for (uint32_t i = 0; i < len; i++) m[i] = mem_r8(a + i);
    uint32_t fo; unsigned cnt;
    if (!leaf_faces(m, len, a, &fo, &cnt)) return;
    const uint16_t clut = (uint16_t)(m[fo + 0xe] | m[fo + 0xf] << 8);
    for (int i = 0; i < 16; i++) leaf_cols[i] = gpu_px_get((clut & 0x3f) * 16 + i, (clut >> 6) & 0x1ff);
    memcpy(leaf_src, m, len); leaf_from = a; leaf_len = len;
    rt_logf("leaf: hub model %03x at %08x, %u bytes, %u faces, clut %04x\n", LEAF_ID, a, len, cnt, clut);
}
static uint16_t leaf_find_clut(void) {         /* a CLUT in VRAM with exactly the hub leaf's colours */
    for (int y = 0; y < 512; y++)
        for (int x = 0; x < 1024; x += 16) {
            int i = 0;
            while (i < 16 && gpu_px_get(x + i, y) == leaf_cols[i]) i++;
            if (i == 16) return (uint16_t)((y << 6) | (x >> 4));
        }
    return 0;
}
int rt_hook_80044b74(void) {
    if (cpu.r[4] != LEAF_ID || cpu.r[31] != 0x80050b80u || (int32_t)mem_r32(0x800C5678u) != 12 ||
        !opt.light_fixes || !opt.hedge_leaves) return 0;
    static int lg = -1;
    if (lg < 0) lg = getenv("RUGRATS_PARTLOG") != NULL;
    if (leaf_len && leaf_clut_run != (int)hooks_level_vbl) {
        leaf_clut_run = (int)hooks_level_vbl;
        leaf_clut = leaf_find_clut();
        rt_logf("leaf: db 12 clut with the leaf colours: %04x\n", leaf_clut);
    }
    uint32_t fo; unsigned cnt;
    if (!leaf_len || !leaf_clut || !leaf_faces(leaf_src, leaf_len, leaf_from, &fo, &cnt)) {
        leaf_skip = 1;
        if (lg) rt_logf("leaf: no leaf model (hub not seen / no clut): spawn dropped\n");
        return 0;                              /* the original runs; its particle is dropped in 8008864c */
    }
    uint8_t m[LEAF_MAX];
    memcpy(m, leaf_src, leaf_len);
    for (uint32_t i = 0; i + 4 <= leaf_len; i += 4) {      /* pointers into the model follow it */
        uint32_t w; memcpy(&w, m + i, 4);
        if (w >= leaf_from && w < leaf_from + leaf_len) { w = w - leaf_from + LEAF_ADDR; memcpy(m + i, &w, 4); }
    }
    for (unsigned k = 0; k < cnt; k++) {
        uint8_t *f = m + fo + k * 0x18u;
        f[0xe] = (uint8_t)leaf_clut; f[0xf] = (uint8_t)(leaf_clut >> 8);
        uint32_t c; memcpy(&c, f + 8, 4); c = night_col(c, 0); memcpy(f + 8, &c, 4);
    }
    for (uint32_t i = 0; i < leaf_len; i++) mem_w8(LEAF_ADDR + i, m[i]);
    if (lg) rt_logf("leaf: db 12 lookup -> copy at %08x (clut %04x)\n", LEAF_ADDR, leaf_clut);
    cpu.r[2] = LEAF_ADDR;
    return 1;
}
int hooks_leaf_drop(void) { const int d = leaf_skip; leaf_skip = 0; return d; }
void hooks_leaf_state(StateIO *s) {
    if (!st_loading(s)) {
        st_field(s, "leaf_src", leaf_src, sizeof leaf_src);
        ST(s, leaf_len); ST(s, leaf_from); ST(s, leaf_cols);
        return;
    }
    leaf_clut_run = -1;
    if (!st_has(s, "leaf_len")) return;        /* older state: keep what this run already took from the hub */
    st_field(s, "leaf_src", leaf_src, sizeof leaf_src);
    ST(s, leaf_len); ST(s, leaf_from); ST(s, leaf_cols);
}

/* ---- Kitchen doorway arch in Let There Be Light (part of opt.light_fixes, 2026-11-24, user) ----------------------
   The hub's kitchen -> hall doorway has an arch piece filling the top of the opening: a world object (model bank id
   0x17a in DATA/DB01/DB01MOD.BIN, object model number 205, 14 vertices, 6 quads + 6 triangles), placed at
   (29706, -3597, 4102) in room 27 (the hall), no rotation. db 12 uses the same house geometry (rooms 19 / 27 / 31 have
   the same boxes and chunks) but never spawns that object and its model bank has no copy, so the top of the doorway
   is open there (the clear colour shows through; the same on a PS1).
   Fix: the model record is read once from the user's disc (the game's file table 0x800B2C40, id 243 = DB01MOD.BIN:
   +0 c0de0001, +4 count, +8 count x (id << 21 | offset), records from 8 + 4 * count; record length = up to the next
   offset), offsets turned into pointers the way the game's loader does (+0 = 1, +0xc / +0x14 / +0x1c = record + offset,
   +0x18 = 0 when it equals the face list), copied to arch_tab's mesh address in the port's RAM extension (after the hedge leaf's
   4 KB slot), with a minimal object at its obj address (+0 flags 0, +4 identity matrix, +0x18 position, +0x3b room,
   +0x40 draw 80031b84, +0x88 model). The room draw 80033818(room, cam, rect) is hooked: in db 12, after the game drew
   room 27 (and its objects), the arch object is drawn with the same camera and rect through the normal object draw
   80031b84 (all of the port's depth / sort fixes apply; obj+0x60 = the game's frame stamp keeps it to one draw).
   Colours: every arch face samples entry 0 of a one-colour CLUT on texture page 0x33. The hub's room polygons use the
   same three CLUTs, and the same room polygons in db 12 (matched by texture page + coordinates, GP0 logs of the
   two newest user saves) use db 12's night versions, 36 rows higher: 55dd (frame, pale yellow f0f098) -> 4cdd,
   559d (kitchen side, green 88b048) -> 4c9d, 561d (hall side, pink d88070) -> 4d1d. The arch's faces get those
   CLUTs (ARCH_CLUT) and keep the neutral 0x808080 face colour, like db 12's room polygons. A face whose CLUT is not
   in the table, or a db 12 CLUT whose entry 0 is 0 (transparent: VRAM not as expected), skips the arch.
   Not drawn while the power is back on (night_want(): the ending cutscene's lit kitchen, room 44).
   Second arch (2026-12-22, user: "squares of the ceiling" missing): the passage kitchen -> laundry room (room 34) has
   the same kind of piece, object 416 = bank id 0x17d at 33291,-3591,17404. db 12 does list that object there, but its
   bank lacks the model too, so it has a dummy mesh and no draw function. Same colours, same treatment; turned 90 degrees.
   RUGRATS_KITCHENARCH=0 = this part off; RUGRATS_ARCHLOG=1 logs the load and the first draws. */
#define ARCH_N     2
#define ARCH_MAX   0x200u        /* both records are 464 bytes */
#define ARCH_FILE  243u          /* DATA/DB01/DB01MOD.BIN */
static const struct { uint32_t room, id, obj, mesh; uint16_t prop; uint8_t turned; int32_t pos[3]; } arch_tab[ARCH_N] = {
    { 27, 0x17a, 0x807FF400u, 0x807FF500u, 205, 0, { 29706, -3597, 4102 } },
    { 34, 0x17d, 0x807FFD00u, 0x807FF700u, 416, 1, { 33291, -3591, 17404 } },   /* turned: matrix rows (0,0,1) (0,1,0) (-1,0,0) */
};
static const uint16_t arch_clut[][2] = { { 0x55dd, 0x4cdd }, { 0x559d, 0x4c9d }, { 0x561d, 0x4d1d } };
static uint8_t arch_rec[ARCH_N][ARCH_MAX];
static uint32_t arch_len[ARCH_N];
static uint32_t arch_index[ARCH_N];
static int arch_state[ARCH_N];   /* 0 = not loaded yet, 1 = loaded, -1 = failed (never retried) */
static int arch_file_read(uint32_t lba, uint32_t size, uint32_t off, uint8_t *out, uint32_t n) {
    if (off + n > size) return 0;
    uint8_t sec[2352];
    for (uint32_t done = 0; done < n;) {
        const uint32_t pos = off + done, s = pos / 2048, in = pos % 2048;
        int hub_sector(uint32_t lba, uint8_t *out);   /* the slot may point at the merged house (hubrooms.c) */
        if (!hub_sector(lba + s, sec) && !cd_table_read(lba + s, sec)) return 0;
        uint32_t k = 2048 - in;
        if (k > n - done) k = n - done;
        memcpy(out + done, sec + 24 + in, k);   /* mode 2 form 1: 24 header bytes, 2048 data */
        done += k;
    }
    return 1;
}
static uint32_t arch_rd32(const uint8_t *p) { return (uint32_t)p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
/* one model record (bank id `id`) of a model bank file (file table id `file`) read from the user's disc into rec;
   *len = its bytes, *index = its place in offset order (the game loader's +4). 1 = ok. Also used by the Family
   Portrait below. Vertex count = low half of +0x10 (the high half counts the colour table). */
static int mod_rec_load(uint32_t file, uint32_t id, uint8_t *rec, uint32_t max, uint32_t *len_out, uint32_t *index,
                        const char *tag, int lg) {
    const uint32_t lba = mem_r32(FILE_SLOT(file)), size = mem_r32(FILE_SLOT(file) + 4);
    uint8_t hd[8];
    if (!size || !arch_file_read(lba, size, 0, hd, 8) || arch_rd32(hd) != 0xc0de0001u) {
        rt_logf("%s: model bank not readable (file id %u, lba %u, size %u)\n", tag, file, lba, size); return 0;
    }
    const uint32_t n = arch_rd32(hd + 4);
    if (n < 1 || n > 4096) return 0;
    uint8_t *tab = malloc(n * 4);
    if (!tab || !arch_file_read(lba, size, 8, tab, n * 4)) { free(tab); return 0; }
    uint32_t off = 0xffffffffu, next = 0xffffffffu, idx = 0;
    for (uint32_t i = 0; i < n; i++) { const uint32_t e = arch_rd32(tab + 4 * i); if ((e >> 21) == id) off = e & 0x1fffff; }
    if (off != 0xffffffffu)
        for (uint32_t i = 0; i < n; i++) {
            const uint32_t o = arch_rd32(tab + 4 * i) & 0x1fffff;
            if (o > off && o < next) next = o;
            if (o < off) idx++;                   /* the loader's +4 = the record's place in offset order */
        }
    free(tab);
    const uint32_t base = 8 + 4 * n;
    if (off == 0xffffffffu) { rt_logf("%s: model %03x not in the bank\n", tag, id); return 0; }
    if (next == 0xffffffffu) next = size - base;
    const uint32_t len = next - off;
    if (len < 0x40 || len > max || !arch_file_read(lba, size, base + off, rec, len)) {
        rt_logf("%s: model %03x record unusable (%u bytes)\n", tag, id, len); return 0;
    }
    const uint32_t nv = arch_rd32(rec + 0x10) & 0xffff, vo = arch_rd32(rec + 0x14), fo = arch_rd32(rec + 0x1c);
    if (nv < 3 || nv > 64 || vo + nv * 8 > len || fo + 4 > len) { rt_logf("%s: model %03x layout unexpected\n", tag, id); return 0; }
    *len_out = len; *index = idx;
    if (lg) rt_logf("%s: model %03x from the disc, %u bytes, %u vertices, bank index %u\n", tag, id, len, nv, idx);
    return 1;
}
static void arch_load(int n, int lg) {
    arch_state[n] = mod_rec_load(ARCH_FILE, arch_tab[n].id, arch_rec[n], ARCH_MAX, &arch_len[n], &arch_index[n], "arch", lg) ? 1 : -1;
}
/* write the model (pointers, night CLUTs) and the object to the RAM extension; 0 = can't (skip the arch) */
static int arch_write(int n, int lg) {
    const uint32_t obj = arch_tab[n].obj, mesh = arch_tab[n].mesh, len = arch_len[n];
    uint8_t m[ARCH_MAX];
    memcpy(m, arch_rec[n], len);
    uint32_t w;
    w = 1; memcpy(m, &w, 4);
    w = arch_index[n]; memcpy(m + 4, &w, 4);
    const uint32_t fo = arch_rd32(m + 0x1c);
    if (arch_rd32(m + 0x18) == fo) { w = 0; memcpy(m + 0x18, &w, 4); }
    else { w = mesh + arch_rd32(m + 0x18); memcpy(m + 0x18, &w, 4); }
    for (int k = 0xc; k <= 0x1c; k += 8) { w = mesh + arch_rd32(m + k); memcpy(m + k, &w, 4); }
    uint32_t a = fo;                                     /* face groups: type low 16, count high 16; 0xff ends */
    for (int g = 0; g < 16 && a + 4 <= len; g++) {
        const uint32_t hd = arch_rd32(m + a), type = hd & 0xffff, cnt = hd >> 16;
        a += 4;
        if (type == 0xff || !cnt) break;
        const uint32_t st = (type == 0x34 || type == 0x24 || type == 0x3c || type == 0x2c) ? 0x18 :
                            (type == 0x30 || type == 0x20 || type == 0x28 || type == 0x38) ? 0xc : 0;
        if (!st || a + cnt * st > len) { if (lg) rt_logf("arch: face group type %x unknown\n", type); return 0; }
        for (uint32_t k = 0; k < cnt; k++, a += st) {
            if (st != 0x18) continue;
            uint8_t *f = m + a;
            const uint16_t c = (uint16_t)(f[0xe] | f[0xf] << 8);
            uint16_t to = 0;
            for (size_t i = 0; i < sizeof arch_clut / sizeof arch_clut[0]; i++) if (arch_clut[i][0] == c) to = arch_clut[i][1];
            if (!to || !(gpu_px_get((to & 0x3f) * 16, (to >> 6) & 0x1ff) & 0x7fff)) {
                if (lg) rt_logf("arch: face clut %04x has no db 12 night colour (-> %04x): arch skipped\n", c, to);
                return 0;
            }
            f[0xe] = (uint8_t)to; f[0xf] = (uint8_t)(to >> 8);
        }
    }
    for (uint32_t i = 0; i < len; i++) mem_w8(mesh + i, m[i]);
    for (uint32_t i = 0; i < 0x100; i += 4) mem_w32(obj + i, 0);
    mem_w16(obj + 0x0c, 0x1000);
    if (arch_tab[n].turned) { mem_w16(obj + 0x08, 0x1000); mem_w16(obj + 0x10, 0xf000); }
    else { mem_w16(obj + 0x04, 0x1000); mem_w16(obj + 0x14, 0x1000); }
    for (int i = 0; i < 3; i++) mem_w32(obj + 0x18 + 4u * i, (uint32_t)arch_tab[n].pos[i]);
    mem_w8(obj + 0x3b, (uint8_t)arch_tab[n].room);
    mem_w32(obj + 0x40, 0x80031b84u);
    mem_w32(obj + 0x88, mesh);
    mem_w16(obj + 0x96, arch_tab[n].prop);
    if (lg) rt_logf("arch: object at %08x, model at %08x\n", obj, mesh);
    return 1;
}
/* ---- Family Portrait (part of Minor Fixes, 2026-12-06, user) -----------------------------------------------------
   The long family portrait (the family's faces on dark blue, in a brown frame) on the front room's east wall, left
   of the front door, is object 569 = DB21MOD.BIN (file id 263) model 0x37c: 16
   vertices, a brown frame (16 gouraud triangles, 8-colour table) and the picture (6 textured triangles, three 32 x 32
   panels on texture page 0x32: u 0x60 / 0x80 / 0xa0, v 0xa0..0xbf, CLUTs 4bde / 479e / 47de). Only Touchdown Tommy
   (db 21) and No More Cookies (db 20) spawn it (28660,-1504,-3047, room 16, turned to face -x: matrix rows
   (0,0,1) (0,1,0) (-1,0,0)); the hub and the other house levels have the same room box and the same bare wall.
   Here, in db 1 / 10 / 12 / 13 / 18 / 22: the record is read once from the user's disc, the picture (DB21A.RAW,
   file id 520: sheet halfwords x 152..175, rows 160..191) and its 3 palettes (x 480, rows 47 / 30 / 31) too. Per
   level the three panels and palettes go to VRAM spots (port_lv[]) that are zero in that level's sheet file and
   live VRAM and that no room texture entry or model face of the level's LEVEL / MOD files touches (checked offline,
   2026-12-06; the hub's also clear of the No More Cookies bowl, hubrooms.c), the faces' texture page / CLUT / uv
   are moved there, and the object is drawn after the front room the way the kitchen arch is (room found by its box,
   x 13312..28672, z -10240..-1024: room 16, multiplayer golf's room 2). Let There Be Light (power out) gets the
   palettes and frame colours in that level's own night tone (port_dark). The VRAM spots are checked every draw and
   written again when they do not hold the picture (level load, state load). Debug: RUGRATS_PORTRAIT=0/1 (host_win32.c)
   sets this part alone; RUGRATS_PORTRAITLOG=1 logs the load and the first draws. */
#define PORT_OBJ   0x807FF900u
#define PORT_MESH  0x807FFA00u
#define PORT_MAX   0x300u          /* the record is 560 bytes; 0x807FFD00 = the second arch's object */
#define PORT_MODF  263u          /* DATA/DB21/DB21MOD.BIN */
#define PORT_RAWF  520u          /* DATA/DB21/DB21A.RAW (576 x 256 halfwords, VRAM 0,256) */
#define PORT_ID    0x37cu
static const int32_t port_pos[3] = { 28660, -1504, -3047 };
static const uint16_t port_src_clut[3] = { 0x4bde, 0x479e, 0x47de };
static const struct { uint8_t db; uint16_t blk[3][2], pal[3][2]; } port_lv[] = {   /* panel u 0x60/0x80/0xa0; palettes as port_src_clut */
    {  1, { { 512, 444 }, { 520, 444 }, { 512, 476 } }, { { 528, 479 }, { 544, 479 }, { 528, 478 } } },
    { 10, { { 512, 266 }, { 520, 266 }, { 520, 298 } }, { { 528, 256 }, { 528, 257 }, { 528, 258 } } },
    { 12, { { 512, 448 }, { 416, 256 }, { 416, 288 } }, { { 512, 304 }, { 512, 305 }, { 512, 306 } } },
    { 13, { { 536, 320 }, { 536, 352 }, { 544, 256 } }, { { 560, 256 }, { 560, 257 }, { 560, 258 } } },
    { 18, { { 512, 293 }, { 520, 293 }, { 528, 256 } }, { { 528, 288 }, { 528, 289 }, { 528, 290 } } },
    { 22, { { 512, 256 }, { 512, 288 }, { 512, 320 } }, { { 528, 256 }, { 544, 256 }, { 560, 256 } } },
};
static uint8_t port_rec[PORT_MAX];
static uint32_t port_len, port_index;
static uint16_t port_px[3][32 * 8], port_pal[3][16];   /* the panels (8 halfwords x 32 rows each) and palettes */
static int port_state;           /* 0 = not loaded yet, 1 = loaded, -1 = failed (never retried) */
static int port_lg = -1;
static void port_load(void) {
    port_state = -1;
    if (!mod_rec_load(PORT_MODF, PORT_ID, port_rec, PORT_MAX, &port_len, &port_index, "portrait", port_lg)) return;
    const uint32_t lba = mem_r32(FILE_SLOT(PORT_RAWF)), size = mem_r32(FILE_SLOT(PORT_RAWF) + 4);
    if (size != 576u * 256u * 2u) { rt_logf("portrait: sheet file %u has %u bytes\n", PORT_RAWF, size); return; }
    uint8_t row[48];
    for (int y = 0; y < 32; y++) {
        if (!arch_file_read(lba, size, ((160u + (uint32_t)y) * 576u + 152u) * 2u, row, 48)) return;
        for (int p = 0; p < 3; p++)
            for (int x = 0; x < 8; x++) port_px[p][y * 8 + x] = (uint16_t)(row[(p * 8 + x) * 2] | row[(p * 8 + x) * 2 + 1] << 8);
    }
    for (int k = 0; k < 3; k++) {
        const uint32_t px = (port_src_clut[k] & 0x3fu) * 16u, py = ((port_src_clut[k] >> 6) & 0x1ffu) - 256u;
        if (!arch_file_read(lba, size, (py * 576u + px) * 2u, row, 32)) return;
        for (int i = 0; i < 16; i++) port_pal[k][i] = (uint16_t)(row[2 * i] | row[2 * i + 1] << 8);
    }
    port_state = 1;
}
/* Let There Be Light: the tone of db 12's own night palettes (its wall band etc. against the hub's day ones: (30,30,19)
   -> (3,0,11), (17,22,9) -> (2,0,5), (27,16,14) -> (3,0,8)): red / 10, green almost gone, blue from the brightness.
   Darker and bluer than night_px (the furniture fix), so the picture sits in the dark like the walls around it. */
static uint32_t port_dark(uint32_t r, uint32_t g, uint32_t b, uint32_t max) {
    uint32_t nr = (r * 10 + 50) / 100, ng = (g * 3 + 50) / 100, nb = ((r + g + b) * 14 + 50) / 100;
    if (nb > max) nb = max;
    if (!(nr | ng | nb)) nb = 1;
    return nr | ng << 8 | nb << 16;
}
static uint16_t port_night_px(uint16_t c) {
    if (!(c & 0x7fff)) return c;
    const uint32_t v = port_dark(c & 31, (c >> 5) & 31, (c >> 10) & 31, 31);
    return (uint16_t)((c & 0x8000) | (v & 31) | ((v >> 8) & 31) << 5 | ((v >> 16) & 31) << 10);
}
static uint32_t port_night_col(uint32_t c) { return (c & 0xff000000u) | port_dark(c & 0xff, (c >> 8) & 0xff, (c >> 16) & 0xff, 255); }
static int port_level(int db) {
    for (size_t i = 0; i < sizeof port_lv / sizeof port_lv[0]; i++) if (port_lv[i].db == db) return (int)i;
    return -1;
}
/* the picture in VRAM at this level's spots (night tone in db 12); write = 1 puts it there, 0 only compares */
static int port_vram(int li, int write) {
    const int night = port_lv[li].db == 12;
    uint16_t pal[16];
    int same = 1;
    for (int k = 0; k < 3; k++) {
        for (int i = 0; i < 16; i++) pal[i] = night ? port_night_px(port_pal[k][i]) : port_pal[k][i];
        const int x = port_lv[li].pal[k][0], y = port_lv[li].pal[k][1];
        for (int i = 0; i < 16 && same; i++) same = gpu_px_get(x + i, y) == pal[i];
        if (write) gpu_vram_patch(x, y, 16, 1, pal);
        const int bx = port_lv[li].blk[k][0], by = port_lv[li].blk[k][1];
        for (int j = 0; j < 32 && same; j++)
            for (int i = 0; i < 8 && same; i++) same = gpu_px_get(bx + i, by + j) == port_px[k][j * 8 + i];
        if (write) gpu_vram_patch(bx, by, 8, 32, port_px[k]);
    }
    return same;
}
/* the model (pointers, moved texture coordinates, night colours) and the object, written to the RAM extension */
static int port_write(int li) {
    uint8_t m[PORT_MAX];
    memcpy(m, port_rec, port_len);
    uint32_t w;
    w = 1; memcpy(m, &w, 4);
    w = port_index; memcpy(m + 4, &w, 4);
    const uint32_t fo = arch_rd32(m + 0x1c), co = arch_rd32(m + 0x18), nc = arch_rd32(m + 0x10) >> 16;
    if (co == fo) { w = 0; memcpy(m + 0x18, &w, 4); }
    else {
        if (co + nc * 4 > port_len) return 0;
        if (port_lv[li].db == 12)
            for (uint32_t i = 0; i < nc; i++) { w = port_night_col(arch_rd32(m + co + 4 * i)); memcpy(m + co + 4 * i, &w, 4); }
        w = PORT_MESH + co; memcpy(m + 0x18, &w, 4);
    }
    for (int k = 0xc; k <= 0x1c; k += 8) { w = PORT_MESH + arch_rd32(m + k); memcpy(m + k, &w, 4); }
    uint32_t a = fo;
    int moved = 0;
    for (int g = 0; g < 16 && a + 4 <= port_len; g++) {
        const uint32_t hd = arch_rd32(m + a), type = hd & 0xffff, cnt = hd >> 16;
        a += 4;
        if (type == 0xff || !cnt) break;
        const uint32_t st = (type == 0x34 || type == 0x24 || type == 0x3c || type == 0x2c) ? 0x18 :
                            (type == 0x30 || type == 0x20 || type == 0x28 || type == 0x38) ? 0xc : 0;
        if (!st || a + cnt * st > port_len) { rt_logf("portrait: face group type %x unknown\n", type); return 0; }
        for (uint32_t k = 0; k < cnt; k++, a += st) {
            if (st != 0x18) continue;
            uint8_t *t = m + a + 0xc;             /* u0 v0 clut u1 v1 tpage u2 v2 (u3 v3) */
            const int nuv = (type == 0x3c || type == 0x2c) ? 4 : 3;
            static const int uo[4] = { 0, 4, 8, 10 };
            int pk = -1, umin = 255;
            for (int i = 0; i < nuv; i++) if (t[uo[i]] < umin) umin = t[uo[i]];
            const uint16_t c = (uint16_t)(t[2] | t[3] << 8), tp = (uint16_t)(t[6] | t[7] << 8);
            if ((tp & 0x1ff) != 0x32 || umin < 0x60 || umin > 0xbf) { rt_logf("portrait: face texture %04x u %02x unexpected\n", tp, umin); return 0; }
            pk = (umin - 0x60) / 32;
            int ck = -1;
            for (int i = 0; i < 3; i++) if (port_src_clut[i] == c) ck = i;
            if (ck < 0) { rt_logf("portrait: face clut %04x unexpected\n", c); return 0; }
            const int bx = port_lv[li].blk[pk][0], by = port_lv[li].blk[pk][1];
            for (int i = 0; i < nuv; i++) {
                const int du = t[uo[i]] - (0x60 + 32 * pk), dv = t[uo[i] + 1] - 0xa0;
                if (du < 0 || du > 31 || dv < 0 || dv > 31) { rt_logf("portrait: face uv %02x %02x off its panel\n", t[uo[i]], t[uo[i] + 1]); return 0; }
                t[uo[i]] = (uint8_t)((bx & 63) * 4 + du);
                t[uo[i] + 1] = (uint8_t)((by & 255) + dv);
            }
            const uint16_t ntp = (uint16_t)((tp & ~0x1fu) | (unsigned)(bx >> 6) | (unsigned)(by >> 8) << 4);
            const uint16_t nclut = (uint16_t)(port_lv[li].pal[ck][1] << 6 | port_lv[li].pal[ck][0] >> 4);
            t[6] = (uint8_t)ntp; t[7] = (uint8_t)(ntp >> 8);
            t[2] = (uint8_t)nclut; t[3] = (uint8_t)(nclut >> 8);
            moved++;
        }
    }
    for (uint32_t i = 0; i < port_len; i++) mem_w8(PORT_MESH + i, m[i]);
    for (uint32_t i = 0; i < 0x100; i += 4) mem_w32(PORT_OBJ + i, 0);
    mem_w16(PORT_OBJ + 0x08, 0x1000); mem_w16(PORT_OBJ + 0x0c, 0x1000); mem_w16(PORT_OBJ + 0x10, 0xf000);   /* TT's object 569 */
    for (int i = 0; i < 3; i++) mem_w32(PORT_OBJ + 0x18 + 4u * i, (uint32_t)port_pos[i]);
    mem_w32(PORT_OBJ + 0x40, 0x80031b84u);
    mem_w32(PORT_OBJ + 0x88, PORT_MESH);
    mem_w16(PORT_OBJ + 0x96, 569);
    mem_w32(PORT_OBJ + 0xfc, 0x504f5200u | port_lv[li].db);   /* ours, for this db ("POR" + db) */
    if (port_lg) rt_logf("portrait: db %d model at %08x, %d textured faces moved\n", port_lv[li].db, PORT_MESH, moved);
    return moved > 0;
}
static int port_room(uint32_t room) {   /* the front room: by its box (room record +0x10 min x, +0x18 min z, +0x20 max x, +0x28 max z) */
    const uint32_t tbl = mem_r32(0x800C4A8Cu), n = mem_r32(0x800C4A9Cu);
    if ((tbl >> 24) != 0x80u || room >= n || n > 128) return 0;
    const uint32_t r = tbl + room * 0x70u;
    return (int32_t)mem_r32(r + 0x10) == 13312 && (int32_t)mem_r32(r + 0x18) == -10240 &&
           (int32_t)mem_r32(r + 0x20) == 28672 && (int32_t)mem_r32(r + 0x28) == -1024;
}
/* called with the room draw's arguments; 1 = the object should be drawn after this room */
static int port_want(uint32_t room) {
    if (port_lg < 0) port_lg = getenv("RUGRATS_PORTRAITLOG") != NULL;
    if (!opt.portrait) return 0;
    const int li = port_level((int32_t)mem_r32(0x800C5678u));
    if (li < 0 || !port_room(room)) return 0;
    if (port_state == 0) port_load();
    if (port_state != 1) return 0;
    if (mem_r32(PORT_OBJ + 0xfc) != (0x504f5200u | port_lv[li].db) || mem_r32(PORT_OBJ + 0x88) != PORT_MESH ||
        mem_r32(PORT_OBJ + 0x40) != 0x80031b84u || mem_r32(PORT_MESH) != 1)
        if (!port_write(li)) { port_state = -1; return 0; }
    if (!port_vram(li, 0)) {
        port_vram(li, 1);
        if (port_lg) rt_logf("portrait: picture written to VRAM for db %d\n", port_lv[li].db);
    }
    return 1;
}

void f_80033818(void);
void f_80031b84(void);
int rt_hook_80033818(void) {
    static int in, lg = -1, run[ARCH_N] = { -1, -1 }, ok[ARCH_N], draws[ARCH_N];
    if (in) return 0;
    if (port_want(cpu.r[4])) {
        static int pdraws;
        const uint32_t cam = cpu.r[5], rect = cpu.r[6];
        mem_w8(PORT_OBJ + 0x3b, (uint8_t)cpu.r[4]);      /* its room */
        in = 1;
        f_80033818();                                    /* the front room as the game draws it */
        cpu.r[4] = PORT_OBJ; cpu.r[5] = cam; cpu.r[6] = rect;
        f_80031b84();                                    /* + the portrait, like one of the room's objects */
        in = 0;
        if (port_lg && pdraws < 3) { pdraws++; rt_logf("portrait: drawn with the front room (frame stamp %08x)\n", mem_r32(PORT_OBJ + 0x60)); }
        return 1;
    }
    int n = 0;
    while (n < ARCH_N && cpu.r[4] != arch_tab[n].room) n++;
    if (n == ARCH_N || !opt.light_fixes || !opt.kitchen_arch || (int32_t)mem_r32(0x800C5678u) != 12)
        return 0;
    if (lg < 0) lg = getenv("RUGRATS_ARCHLOG") != NULL;
    if (mem_r8(0x800E00C0u) == 44) return 0;           /* power back on (ending cutscene's lit kitchen) */
    if (arch_state[n] == 0) arch_load(n, lg);
    if (arch_state[n] != 1) return 0;
    const uint32_t obj = arch_tab[n].obj, mesh = arch_tab[n].mesh;
    if (run[n] != (int)hooks_level_vbl) { run[n] = (int)hooks_level_vbl; ok[n] = -1; draws[n] = 0; }
    /* (re)write when this level run has not yet, or the extension no longer holds it (state load, other build) */
    if (ok[n] < 0 || mem_r32(obj + 0x88) != mesh || mem_r32(obj + 0x40) != 0x80031b84u || mem_r32(mesh) != 1)
        ok[n] = arch_write(n, lg);
    if (!ok[n]) return 0;
    const uint32_t cam = cpu.r[5], rect = cpu.r[6];
    in = 1;
    f_80033818();                                        /* the room as the game draws it */
    cpu.r[4] = obj; cpu.r[5] = cam; cpu.r[6] = rect;
    f_80031b84();                                        /* + the arch, like one of the room's objects */
    in = 0;
    if (lg && draws[n] < 3) { draws[n]++; rt_logf("arch: %d drawn with room %u (frame stamp %08x)\n", n, arch_tab[n].room, mem_r32(obj + 0x60)); }
    return 1;
}


/* ---- camera-space model drawer 800243c4 (a0 = model / list, a1 = params): debug RUGRATS_SKYLOG=1 logs each new caller */
void hooks_sky_rooms_log(void) {     /* RUGRATS_SKYLOG=1: once per level, every room's flags word (+0xc) and box */
    static int lg = -1, lastdb = -2;
    if (lg < 0) lg = getenv("RUGRATS_SKYLOG") != NULL;
    const int db = (int)mem_r32(0x800C5678u);
    if (!lg || db == lastdb) return;
    const uint32_t tbl = mem_r32(0x800C4A8Cu); const int n = (int)mem_r32(0x800C4A9Cu);
    if ((tbl >> 24) != 0x80u || n <= 0 || n > 128) return;
    lastdb = db;
    for (int i = 0; i < n; i++) {
        const uint32_t r = tbl + (uint32_t)i * 0x70u;
        rt_logf("sky: db %d room %2d flags %08x +0 %08x %08x %08x +10 %08x %08x %08x %08x\n", db, i, mem_r32(r + 0xc), mem_r32(r),
                mem_r32(r + 4), mem_r32(r + 8), mem_r32(r + 0x10), mem_r32(r + 0x14), mem_r32(r + 0x18), mem_r32(r + 0x1c));
    }
}
int rt_hook_800243c4(void) {
    static int lg = -1; static uint32_t seen[32]; static int ns;
    if (lg < 0) lg = getenv("RUGRATS_SKYLOG") != NULL;
    if (lg) {
        int dup = 0;
        for (int i = 0; i < ns; i++) dup |= seen[i] == cpu.r[31];
        if (!dup && ns < 32) {
            seen[ns++] = cpu.r[31];
            rt_logf("sky: 800243c4 from %08x a0 %08x a1 %08x a2 %08x db %d room %d\n", cpu.r[31], cpu.r[4], cpu.r[5], cpu.r[6],
                    (int)mem_r32(0x800C5678u), mem_r8(0x800E00C0u));
        }
    }
    return 0;
}

/* ---- Garage sky in Let There Be Light (part of opt.light_fixes, 2026-12-03, user) ---------------------------------
   The garage door's window panes are transparent texels (CLUT index 5+ = 0) in every house level. The game draws the
   sky (8001886c / 80018c38 / 80019038 -> 80088c80 + 80088e0c -> 800243c4) only when the camera's room has flag 0x10
   in its room record (table *(0x800C4A8C), 0x70 bytes per room, flags word +0xc). Chuckie's Glasses (db 10) sets it
   on the garage (room 18), so the sky shows through the panes; Let There Be Light (db 12) has the same room (same box)
   with flags 0, so the panes show the black clear colour. Fix: in db 12, room 18's flags get 0x10 while the option is
   on (and lose it while off: db 12's own value is 0, so this is stateless). The room is recognised by its box words
   (+0 = b600, fffffa00, 3400). Debug: RUGRATS_GARAGESKY=0/1 overrides this part; RUGRATS_SKYLOG=1 logs every room's
   flags once per level and each new caller of 800243c4. */
void hooks_garage_sky(void) {
    static int env = -2;
    if (env == -2) { const char *e = getenv("RUGRATS_GARAGESKY"); env = e ? atoi(e) != 0 : -1; }
    if ((int)mem_r32(0x800C5678u) != 12) return;
    const uint32_t tbl = mem_r32(0x800C4A8Cu); const int n = (int)mem_r32(0x800C4A9Cu);
    if ((tbl >> 24) != 0x80u || n <= 18 || n > 128) return;
    const uint32_t r = tbl + 18u * 0x70u;
    if (mem_r32(r) != 0xb600u || mem_r32(r + 4) != 0xfffffa00u || mem_r32(r + 8) != 0x3400u) return;
    const int want = env >= 0 ? env : opt.light_fixes;
    const uint32_t f = mem_r32(r + 0xc), nf = want ? (f | 0x10u) : (f & ~0x10u);
    if (nf != f) mem_w32(r + 0xc, nf);
}

/* ---- Flower Height (part of Minor Fixes, 2026-12-05, user: the LTBL backyard flowers float above the ground) -------
   The backyard flowers are prop id 29 (obj+150). The hub (db 1) places them at y 1074 (one at 1074 too), Cookie Race (db 13)
   at 1080 / 1138, but Let There Be Light (db 12) and the unused db 19 place the very same flowers at y 670 / 728: 404 too
   high (negative y is up), so the stems end in mid-air (also on a console). Fix: while the option is on, any id-29
   flower below y 1000 is lowered by 404 (670 -> 1074, 728 -> 1132); the changed objects are remembered so that turning
   the option off puts them back. Debug: RUGRATS_FLOWERS=0/1 overrides the option. */
void hooks_flowers(void) {
    static uint32_t done[64]; static int ndone = 0, lastdb = -1;
    const int db = (int)mem_r32(0x800C5678u);
    if (db != lastdb) { lastdb = db; ndone = 0; }
    const uint32_t tbl = mem_r32(0x800C4A8Cu);
    const int nrooms = (int)mem_r32(0x800C4A9Cu);
    if ((tbl >> 24) != 0x80u || nrooms <= 0 || nrooms > 128) return;
    if (opt.flower_fix) {
        for (int r = 0; r < nrooms; r++) {
            int g = 0;
            for (uint32_t nd = mem_r32(tbl + (uint32_t)r * 0x70 + 0x48); nd && g < 512; nd = mem_r32(nd + 4), g++) {
                const uint32_t o = mem_r32(nd + 8);
                if (!o || mem_r16(o + 150) != 29) continue;
                const int32_t y = (int32_t)mem_r32(o + 0x1c);
                if (y >= 1000 || y < 400 || ndone >= 64) continue;
                mem_w32(o + 0x1c, (uint32_t)(y + 404)); done[ndone++] = o;
            }
        }
    } else {
        for (int i = 0; i < ndone; i++) {
            const uint32_t o = done[i];
            if (mem_r16(o + 150) == 29) mem_w32(o + 0x1c, (uint32_t)((int32_t)mem_r32(o + 0x1c) - 404));
        }
        ndone = 0;
    }
}

/* ---- Kitchen lamp and wall cupboards in Egg Hunt (part of Egg Hunt Fixes, opt.egg_fixes, 2026-12-22, user) ---------------------------
   The lamp hanging over the kitchen table is prop 219 (obj+150, room 20). Egg Hunt (db 18) places the same model at the
   same x / z as the house (db 1), 17931 / 13696, but at y -2459 instead of -3473: 1014 lower (negative y is up). On: the
   house's height; off: the disc's. Matched by id + either height, so stateless (save states too).
   The same for the two wall cupboards beside the kitchen sink (props 222 / 223, room 19): 535 / 534 lower than in the
   house on the disc.
   Debug: RUGRATS_EGGLAMP=0/1 overrides the option. */
static void egg_lamp_frame(void) {
    static int env = -2;
    if (env == -2) { const char *e = getenv("RUGRATS_EGGLAMP"); env = e ? atoi(e) != 0 : -1; }
    if (mem_r32(0x800C5678u) != 18) return;
    const uint32_t tbl = mem_r32(0x800C4A8Cu);
    const int nrooms = (int)mem_r32(0x800C4A9Cu);
    if ((tbl >> 24) != 0x80u || nrooms <= 0 || nrooms > 128) return;
    const int want = env >= 0 ? env : opt.egg_fixes != 0;
    static const struct { int id; int32_t egg, house; } fix[] = { { 219, -2459, -3473 }, { 222, -2336, -2871 }, { 223, -2328, -2862 } };
    for (int r = 0; r < nrooms; r++) {
        int g = 0;
        for (uint32_t nd = mem_r32(tbl + (uint32_t)r * 0x70 + 0x48); nd && g < 512; nd = mem_r32(nd + 4), g++) {
            const uint32_t o = mem_r32(nd + 8);
            if (!o) continue;
            const int id = mem_r16(o + 150);
            for (unsigned k = 0; k < sizeof fix / sizeof fix[0]; k++)
                if (id == fix[k].id && (int32_t)mem_r32(o + 0x1c) == (want ? fix[k].egg : fix[k].house))
                    mem_w32(o + 0x1c, (uint32_t)(want ? fix[k].house : fix[k].egg));
        }
    }
}

/* ---- Dog house in Let There Be Light (part of opt.light_fixes, 2026-12-03, user: the fence clips through it) ------
   The backyard dog house is a prop (LP record type 1; LTBL object id 1070 = 0x42e, obj+150) with the same rotation and
   height in every house level, but LTBL (db 12) places it at 52043,-54,25662 where the house (db 1) has 50781,-54,26674
   (db 13: 51021,-54,26313): 1262 further along x and 1012 further along -z, into the corner, so the back fence really
   runs through its body (seen through the doorway; its back half sticks out behind the fence). A PS1 paints the whole
   dog house over the fence, but drawing it that way (no hi-res depth) still let the fence show from some angles
   (user). Fix: while the option is on, the prop is moved to the house's spot; off moves it back (matched by id + either
   position, so stateless). This uncovers a Reptar pickup (prop 0x343 at 52653,965,24417) it hid in the corner.
   Debug: RUGRATS_DOGHOUSE=0/1 overrides the option. */
void hooks_ltbl_doghouse(void) {
    static int env = -2;
    if (env == -2) { const char *e = getenv("RUGRATS_DOGHOUSE"); env = e ? atoi(e) != 0 : -1; }
    if ((int)mem_r32(0x800C5678u) != 12) return;
    const uint32_t tbl = mem_r32(0x800C4A8Cu);
    const int nrooms = (int)mem_r32(0x800C4A9Cu);
    if ((tbl >> 24) != 0x80u || nrooms <= 0 || nrooms > 128) return;
    const int want = env >= 0 ? env : opt.light_fixes;
    static const int32_t from[3] = { 52043, -54, 25662 }, to[3] = { 50781, -54, 26674 };
    const int32_t *dst = want ? to : from, *src = want ? from : to;
    for (int r = 0; r < nrooms; r++) {
        int g = 0;
        for (uint32_t nd = mem_r32(tbl + (uint32_t)r * 0x70 + 0x48); nd && g < 512; nd = mem_r32(nd + 4), g++) {
            const uint32_t o = mem_r32(nd + 8);
            if (!o || mem_r16(o + 150) != 0x42e) continue;
            const int32_t x = (int32_t)mem_r32(o + 0x18), y = (int32_t)mem_r32(o + 0x1c), z = (int32_t)mem_r32(o + 0x20);
            if (x == dst[0] && y == dst[1] && z == dst[2]) return;
            if (x != src[0] || y != src[1] || z != src[2]) continue;
            for (int k = 0; k < 3; k++) mem_w32(o + 0x18 + 4u * k, (uint32_t)dst[k]);
            return;
        }
    }
}
