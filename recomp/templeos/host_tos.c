/* TempleOS host for the Rugrats recomp: picture (640 x 480, 16 colours), keys, start-up. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "hw.h"
#include "plat.h"
#include "savestate.h"
#include "host_common.h"
#include "tos.h"

#define PW 640
#define PH 480
static uint8_t rgb[PH][PW][3], pix[PH][PW];
static float pal[16][3];
static int pal_on, ncol = 16;   /* ncol: 10 while the F1 menu is open, it has the other six for itself */

static float dist(const uint8_t *q, const float *p) {
    float a = q[0] - p[0], b = q[1] - p[1], c = q[2] - p[2];
    return 3 * a * a + 6 * b * b + c * c;
}
/* 16 colours by k-means on every 8th pixel; starts from the last frame's colours, so they glide instead of jump */
static void palette(int rounds) {
    if (!pal_on) {   /* first frame: each new colour = the pixel farthest from the ones chosen so far */
        pal_on = 1;
        for (int k = 1; k < ncol; k++) {
            float best = -1; int bx = 0, by = 0;
            for (int y = 4; y < PH; y += 8) for (int x = 4; x < PW; x += 8) {
                float dm = 1e9f;
                for (int j = 0; j < k; j++) { float d = dist(rgb[y][x], pal[j]); if (d < dm) dm = d; }
                if (dm > best) { best = dm; bx = x; by = y; }
            }
            for (int c = 0; c < 3; c++) pal[k][c] = rgb[by][bx][c];
        }
    }
    while (rounds--) {
        float s[16][3], far = 1500; int n[16], fx = -1, fy = 0;   /* far, fx, fy: the worst matched pixel */
        memset(s, 0, sizeof s); memset(n, 0, sizeof n);
        for (int y = 4; y < PH; y += 8) for (int x = 4; x < PW; x += 8) {
            float dm = 1e9f; int m = 0;
            for (int j = 0; j < ncol; j++) { float d = dist(rgb[y][x], pal[j]); if (d < dm) { dm = d; m = j; } }
            for (int c = 0; c < 3; c++) s[m][c] += rgb[y][x][c];
            n[m]++;
            if (dm > far) { far = dm; fx = x; fy = y; }
        }
        for (int j = 0; j < ncol; j++) if (n[j]) for (int c = 0; c < 3; c++) pal[j][c] += (s[j][c] / n[j] - pal[j][c]) * .5f;
        /* a colour (nearly) nothing uses, left over from the last scene: give it to the worst matched pixel */
        if (fx >= 0) for (int j = 0; j < ncol; j++) if (n[j] < 3) { for (int c = 0; c < 3; c++) pal[j][c] = rgb[fy][fx][c]; break; }
    }
}

static const uint8_t bayer[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };
int frame_no;
void card_flush(int now);   /* libc_tos.c */
void snd_init(void);        /* sound_tos.c */
int snd_low(void);
void snd_poll(void);
void menu_init(void), menu_open(void), menu_draw(uint8_t *pix);   /* menu_tos.c */
int menu_key(uint32_t pressed);
static int quit_req;
static uint32_t pad_now, pressed, blocked;

/* rgb -> pix with the current colours (ordered dither), then the picture and its colours to the screen */
static void quantise(void) {
    int p[16][3];
    for (int j = 0; j < 16; j++) for (int c = 0; c < 3; c++) p[j][c] = (int)(pal[j][c] + .5f);
    for (int y = 0; y < PH; y++) for (int x = 0; x < PW; x++) {
        int d = bayer[y & 3][x & 3] * 3 - 22, dm = 1 << 30, m = 0;
        int r = rgb[y][x][0] + d, g = rgb[y][x][1] + d, b = rgb[y][x][2] + d;
        for (int j = 0; j < ncol; j++) {
            int a = r - p[j][0], e = g - p[j][1], f = b - p[j][2], q = 3 * a * a + 6 * e * e + f * f;
            if (q < dm) { dm = q; m = j; }
        }
        pix[y][x] = (uint8_t)m;
    }
}
static void show(int low) {   /* low: sound running low, do not wait for the screen */
    uint64_t cp[16];   /* CBGR48: blue in the low word */
    for (int j = 0; j < 16; j++) {
        uint64_t c[3];
        for (int i = 0; i < 3; i++) c[i] = (uint64_t)(int)(pal[j][i] + .5f) * 257;
        cp[j] = c[2] | c[1] << 16 | c[0] << 32;
    }
    HC(frame, pix, cp, (uint64_t)frame_no | (uint64_t)low << 32);
}
/* pressed: keys that went down (arrows also repeat while held). A key that closed the menu counts again only after it
   was let go (blocked) */
static void keys_read(void) {
    static uint32_t seen;
    const uint64_t k = HC(keys, 0, 0, 0);
    const uint32_t down = (uint32_t)k, ev = (uint32_t)(k >> 32), any = down | ev;
    pressed = ev & (~seen | 0xF0);
    seen = (seen | ev) & any;
    blocked &= any;
    pressed &= ~blocked;
    pad_now = down & ~blocked;
}
/* F1: the game stays where it is (no game code runs) until the menu closes */
static void menu_run(void) {
    static uint8_t back[PH][PW];
    static const uint8_t ui[6][3] = { { 18, 14, 30 }, { 46, 36, 80 }, { 122, 72, 230 }, { 150, 144, 176 }, { 222, 220, 234 }, { 255, 255, 255 } };
    for (int y = 0; y < PH; y++) for (int x = 0; x < PW; x++) for (int c = 0; c < 3; c++) rgb[y][x][c] = (uint8_t)(rgb[y][x][c] * 2 / 5);
    ncol = 10; pal_on = 0;
    palette(16);
    for (int j = 0; j < 6; j++) for (int c = 0; c < 3; c++) pal[10 + j][c] = ui[j][c];
    quantise();
    memcpy(back, pix, sizeof back);
    menu_open();
    int r;
    do {
        memcpy(pix, back, sizeof back);
        menu_draw(&pix[0][0]);
        show(0);
        snd_poll();
        card_flush(0);
        keys_read();
    } while ((r = menu_key(pressed)) > 0);
    if (r < 0) quit_req = 1;
    ncol = 16; pal_on = 0;   /* new colours for the game's picture */
    blocked = ~0u; pad_now = 0;
}

void host_present(void) {
    static uint32_t *fb; static size_t cap;
    int w = 0, h = 0;
    host_frame_rgb32(&fb, &cap, &w, &h);
    if (fb && w > 0 && h > 0)
        for (int y = 0; y < PH; y++) {
            const uint32_t *s = fb + (size_t)(y * h / PH) * w;
            for (int x = 0; x < PW; x++) {
                uint32_t c = s[x * w / PW];
                rgb[y][x][0] = (uint8_t)(c >> 16); rgb[y][x][1] = (uint8_t)(c >> 8); rgb[y][x][2] = (uint8_t)c;
            }
        }
    palette(pal_on ? 1 : 16);
    quantise();
    show(snd_low());
    card_flush(0);
    frame_no++;
    keys_read();
    if ((pad_now | pressed) & 0x10000) quit_req = 1;
    else if (pressed & 0x20000) menu_run();
    if (quit_req || (T.frames && (uint64_t)frame_no >= T.frames)) exit(0);
}
void host_init(void) {}
uint16_t host_pad_raw(int port) { return port ? 0xFFFF : (uint16_t)~pad_now; }
uint16_t host_pad_buttons(int port) { return host_pad_raw(port); }
void host_lstick(float *x, float *y) { *x = *y = 0; }
void host_rstick(float *x, float *y) {   /* J L I K, as on Windows */
    *x = (float)((int)(pad_now >> 19 & 1) - (int)(pad_now >> 18 & 1));
    *y = (float)((int)(pad_now >> 20 & 1) - (int)(pad_now >> 21 & 1));
}
int host_quit_requested(void) { return quit_req; }
void host_state_done(int l) { (void)l; }
void host_state(StateIO *s) { (void)s; }

extern const unsigned char game_exe[];
extern FILE *rt_log;
void present_start(void);
void rt_boot(void);
void mods_disc_init(void);
void tos_main(const TosTab *t) {
    T = *t;
    rt_log = stderr;
    int use_save = T.frames >> 32 != 0;   /* Rugrats(0,1): start from the save state on the CD */
    T.frames &= 0xFFFFFFFFu;
    volatile double two = 2.0;
    rt_logf("C code running: %d game functions, sqrt(2) = %.4f\n", rt_func_count, sqrt(two));
    ini_open("rugrats.ini"); config_load(); config_env();
    opt.seasonal = 1;   /* always Christmas here (user 2026-12-22): no ini key or menu row turns it off */
    menu_init();
    snprintf(opt.saves, sizeof opt.saves, "saves");
    snprintf(opt.disc, sizeof opt.disc, "disc.bin");
    mods_init(".", "rugrats.ini");
    host_init(); gpu_init(); gpu_set_scale(1); opt.internal = gpu_scale();
    dma_init(); spu_init(); cd_init(opt.disc);
    mods_disc_init();
    bios_init();
    snd_init();
    if (use_save && plat_exists("rugrats_slot1.state")) {   /* straight into a save state: rt_boot's setup, then the load */
        uint32_t taddr, tsize;
        memcpy(&taddr, game_exe + 24, 4); memcpy(&tsize, game_exe + 28, 4);
        memcpy(ram + (taddr & 0x1FFFFF), game_exe + 0x800, tsize);
        clk_mul = opt.overclock < 1 ? 1 : (uint32_t)opt.overclock;
        present_start();
        state_request(0, 1);
        state_boot(state_safe_point);
    } else rt_boot();
    rt_logf("game returned\n");
}
