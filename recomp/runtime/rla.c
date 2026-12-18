/* Recomp Achievements: RecompLauncher's own achievements (https://recomplauncher.com/achievements).

   Not RetroAchievements: that is ra.c, which works however the game is started and is not touched by this file.
   This one only does something when RecompLauncher started the game (it passes RL_SESSION): the library
   (recomp/vendor/rl_achievements, unmodified) connects to the launcher over a local pipe (a local socket on Linux),
   receives the game's list from it and checks the list's rules on PS1 memory once per vblank. The launcher shows
   the unlocks, keeps them and syncs them; nothing here talks to the internet or to an account. Started any other way,
   every call returns at once.

   Ranked or Casual: the launcher ranks an unlock only when nothing in the session made it easy. We tell it about a
   quick load ("save_state"), the Debug tools (Level Select, Freecam, setting pieces or bars: "debug"), mods with
   RAM writes or GameShark codes ("cheats"), and memory card reads (a save loaded). Settings that make the game easier
   (stage timers, ...) are listed in the list's "voids" by their ini key instead.

   Tests: RL_ACH_TEST=<list.json> (no launcher) writes every unlock to the console and rl_achievements_test.log;
   RL_ACH_TEST=1 the messages alone (see the library's docs/adding-it.md, Testing). */
#include <stdio.h>
#include <stdlib.h>
#include "hw.h"
#include "plat.h"

#ifdef RLA_ENABLED
#include "rl_achievements.h"
#include <string.h>

int mods_ram_live(void);   /* mods.c */
extern int hooks_freecam;  /* hooks.c */

static int started;

/* rcheevos' PS1 memory map, as ra.c's ra_read: 2 MB of RAM at 0, the 1 KB scratchpad at 0x200000. */
static uint32_t rla_read(uint32_t a, uint8_t *buf, uint32_t n, void *ud) {
    (void)ud;
    uint32_t i = 0;
    for (; i < n; i++) {
        uint32_t x = a + i;
        if (x < 0x200000) buf[i] = ram[x];
        else if (x < 0x200400) buf[i] = scratch[x - 0x200000];
        else break;
    }
    return i;
}

static void rla_stop(void) { rl_ach_shutdown(); }

void rla_start(void) {
    if (started) return;
    started = 1;
    rl_ach_set_info("rugrats-search-for-reptar-recomp", "1.0");
    int on = rl_ach_init("psx", rla_read, NULL);
    atexit(rla_stop);
    if (on) rt_logf("recomp achievements: connected to RecompLauncher\n");
    else if (getenv("RL_ACH_TEST")) rt_logf("recomp achievements: test mode (RL_ACH_TEST)\n");
}

/* Each reason is sent once: the launcher keeps the whole session Casual from the first one. */
void rla_casual(const char *why) {
    static char sent[8][16];
    if (!started) return;
    for (int i = 0; i < 8; i++) {
        if (!strcmp(sent[i], why)) return;
        if (!sent[i][0]) {
            snprintf(sent[i], sizeof sent[i], "%s", why);
            rl_ach_casual(why);
            rt_logf("recomp achievements: casual from now on (%s)\n", why);
            return;
        }
    }
}

/* Memory card reads come in bursts (a save is several reads): one message per second at most. */
void rla_save_loaded(void) {
    static uint32_t last;
    static int any;
    if (!started) return;
    uint32_t now = (uint32_t)plat_ms();
    if (any && now - last < 1000) return;
    any = 1;
    last = now;
    rl_ach_save_loaded();
}

void rla_vblank(void) {
    if (!started) return;
    if (hooks_freecam) rla_casual("debug");
    if (mods_ram_live()) rla_casual("cheats");
    rl_ach_frame();
}

#else   /* built without recomp/vendor/rl_achievements */
void rla_start(void) {}
void rla_casual(const char *why) { (void)why; }
void rla_save_loaded(void) {}
void rla_vblank(void) {}
#endif
