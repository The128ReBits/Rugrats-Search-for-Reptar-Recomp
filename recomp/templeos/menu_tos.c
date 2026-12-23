/* The F1 menu of the TempleOS build: the rows of runtime/menu_items.h that do something here (no GPU renderer, no
   threads, fixed 30 fps, read-only save states), drawn with TempleOS's own font. The game is paused while it is open:
   host_present does not return (host_tos.c, menu_run). Changed settings are kept on the save disk. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hw.h"
#include "plat.h"
#include "savestate.h"
#include "host_common.h"
#include "tos.h"

int hooks_gameplay(void);
void hooks_level_request(int db);

/* what menu_items.h wants from a host; the rows that use most of it are not shown */
static int show_fps, state_slot = 1, is_open, quit, page_levels;
static const char *const rend_names[] = { "CPU", "GPU" };
static void ap_title(void) {}
static void ap_window(void) {}
static void ap_res(void) {}
static void show_vsync(int v, char *o, int n) { (void)v; snprintf(o, n, "-"); }
static void ac_resume(void) { is_open = 0; }
static void ac_levels(void);
static void ac_mods(void) {}
static void ac_binds(void) {}
static void ac_qsave(void) {}
static void ac_qload(void) {}
static void ac_quit(void) { quit = 1; is_open = 0; }
#define MENU_NO_WINDOW
#define MENU_NO_DISCORD
#include "menu_items.h"
#define MENU_N ((int)(sizeof menu_items / sizeof menu_items[0]))

static const int pages[] = { T_AUDIO, T_GAME, T_ENH, T_DEBUG };
#define PAGES 4
static int page, sel, top, rows[MENU_N], nrows, def[MENU_N];   /* sel 0 = the page names, 1.. = rows[sel - 1] */
static const char *note;

static int shown(const MenuItem *it) {
    static const int *const game[] = { &opt.dither, &opt.golf_aim, &opt.skip_intro, &opt.skip_scenes, &opt.rcam, &opt.rcam_invert };
    if (it->tab == T_AUDIO) return 1;
    if (it->tab == T_ENH) return it->val != &opt.seasonal;   /* always on in this build (tos_main) */
    if (it->tab == T_DEBUG) return it->val != &hooks_freecam;   /* needs L1 / R1 */
    if (it->tab == T_ACTIONS) return it->apply == ac_resume || it->apply == ac_quit;
    for (size_t i = 0; i < sizeof game / sizeof game[0]; i++) if (it->val == game[i]) return 1;
    return 0;
}
static void page_set(int p) {
    page = (p + PAGES) % PAGES;
    nrows = top = 0;
    for (int i = 0; i < MENU_N; i++)
        if (shown(&menu_items[i]) && (menu_items[i].tab == pages[page] || menu_items[i].tab == T_ACTIONS)) rows[nrows++] = i;
}

/* ---- settings on the save disk: two copies that take turns, as the memory card (libc_tos.c) ----
   One "section.key=value" line for each setting that differs from the build's own default. */
#define SET_BLKS 8
typedef struct { char magic[8]; uint64_t gen, sum; char text[SET_BLKS * 512 - 24]; } SetBuf;
static SetBuf sb;
static const int set_blk[2] = { 536, 544 };   /* from the partition start; the card copies end at 529 */
static uint64_t set_gen;
static char set_last[sizeof sb.text];         /* what the disk holds */
static uint64_t set_sum(void) {
    uint64_t h = 0xcbf29ce484222325u ^ sb.gen;
    for (size_t i = 0; i < sizeof sb.text; i++) h = (h ^ (uint8_t)sb.text[i]) * 0x100000001b3u;
    return h;
}
static void set_line(char *l) {
    char *eq = strchr(l, '=');
    if (!eq) return;
    *eq = 0;
    for (int i = 0; i < MENU_N; i++) {
        MenuItem *it = &menu_items[i];
        char k[64];
        if (!it->key || !shown(it)) continue;
        snprintf(k, sizeof k, "%s.%s", it->sec, it->key);
        if (strcmp(k, l)) continue;
        const int v = atoi(eq + 1);
        for (int j = 0; j < it->nvals; j++) if (it->vals[j] == v) { *it->val = v; if (it->apply) it->apply(); }
    }
}
static void set_load(void) {
    if (!T.sread) return;
    for (int i = 0; i < 2; i++) {
        if (!HC(sread, &sb, set_blk[i], SET_BLKS)) { rt_logf("save disk: can't read the settings\n"); return; }
        if (memcmp(sb.magic, "RUGSET01", 8) || sb.sum != set_sum() || sb.gen <= set_gen) continue;
        set_gen = sb.gen;
        memcpy(set_last, sb.text, sizeof set_last);
    }
    if (!set_gen) return;
    memcpy(sb.text, set_last, sizeof sb.text);
    sb.text[sizeof sb.text - 1] = 0;
    for (char *l = strtok(sb.text, "\n"); l; l = strtok(0, "\n")) set_line(l);
    rt_logf("save disk: settings loaded (%u)\n", (unsigned)set_gen);
}
/* 1 = on the disk */
static int set_save(void) {
    if (!T.swrite) return 0;
    memset(&sb, 0, sizeof sb);
    size_t n = 0;
    for (int i = 0; i < MENU_N; i++) {
        const MenuItem *it = &menu_items[i];
        if (it->key && shown(it) && *it->val != def[i] && n < sizeof sb.text - 80)
            n += (size_t)snprintf(sb.text + n, sizeof sb.text - n, "%s.%s=%d\n", it->sec, it->key, *it->val);
    }
    if (!memcmp(sb.text, set_last, sizeof set_last)) return 1;   /* nothing new */
    memcpy(sb.magic, "RUGSET01", 8);
    sb.gen = set_gen + 1; sb.sum = set_sum();
    if (!HC(swrite, &sb, set_blk[sb.gen & 1], SET_BLKS)) { rt_logf("save disk: WRITE ERROR, settings not saved\n"); return 0; }
    set_gen = sb.gen;
    memcpy(set_last, sb.text, sizeof set_last);
    rt_logf("save disk: settings written (%u)\n", (unsigned)set_gen);
    return 1;
}

/* after config_load: the values now are the defaults */
void menu_init(void) {
    for (int i = 0; i < MENU_N; i++) {
        MenuItem *it = &menu_items[i];
        if (it->val == &opt.dither) { it->tab = T_GAME; it->nvals = 2; }   /* no Video page; full colour is GPU only */
        if (it->apply == ac_quit) { it->label = "Quit to TempleOS"; it->hint = "Leave the game. In TempleOS, click the picture to play again."; }
        if (it->val) def[i] = *it->val;
    }
    set_load();
}

/* ---- keys ---- */
enum { K_UP = 0x10, K_RIGHT = 0x20, K_DOWN = 0x40, K_LEFT = 0x80, K_OK = 0x4008, K_BACK = 0x12000, K_F1 = 0x20000,
       K_PREV = 0x8000, K_NEXT = 0x1000 };
void menu_open(void) { is_open = 1; quit = page_levels = 0; note = 0; dbg_sync(); page_set(page); sel = 0; }
static void ac_levels(void) {
    page_levels = 1; sel = 1; top = 0; note = 0;
    for (int i = 0; i < LVL_N; i++) if (lvl_list[i].db == hooks_level) sel = i + 1;
}
static void levels_close(void) {
    page_levels = 0; note = 0; top = 0;
    for (int i = 0; i < nrows; i++) if (menu_items[rows[i]].apply == ac_levels) sel = i + 1;
}
static void step(MenuItem *it, int d) {
    int i = 0;
    while (i < it->nvals && it->vals[i] != *it->val) i++;
    i = i == it->nvals ? 0 : (i + d + it->nvals) % it->nvals;
    *it->val = it->vals[i];
    if (it->apply) it->apply();
}
/* k = keys pressed since the last call. Returns 1 open, 0 closed, -1 closed and quit the game */
int menu_key(uint32_t k) {
    const int n = page_levels ? LVL_N : nrows, first = page_levels ? 1 : 0;
    if (k) note = 0;
    if (k & K_F1) is_open = 0;
    else if (k & K_BACK) { if (page_levels) levels_close(); else is_open = 0; }
    else if (k & K_UP) sel = sel <= first ? n : sel - 1;
    else if (k & K_DOWN) sel = sel >= n ? first : sel + 1;
    else if (page_levels) {
        if (k & K_LEFT) sel = sel > 10 ? sel - 10 : 1;
        else if (k & K_RIGHT) sel = sel + 10 < n ? sel + 10 : n;
        else if (k & K_OK) {
            if (!hooks_gameplay()) note = "Start or load a game first (works during gameplay only).";
            else { hooks_level_request(lvl_list[sel - 1].db); is_open = 0; }
        }
    } else if (k & (K_PREV | K_NEXT)) { page_set(page + (k & K_NEXT ? 1 : -1)); sel = 0; }
    else if (!sel) {
        if (k & (K_LEFT | K_RIGHT)) page_set(page + (k & K_RIGHT ? 1 : -1));
        else if (k & K_OK) sel = 1;
    } else if (k & (K_LEFT | K_RIGHT | K_OK)) {
        MenuItem *it = &menu_items[rows[sel - 1]];
        if (it->kind == MI_CHOICE) step(it, k & K_LEFT ? -1 : 1);
        else if (k & K_OK) it->apply();
    }
    if (is_open) return 1;
    set_save();
    return quit ? -1 : 0;
}

/* ---- drawing: 640 x 480 colour numbers; the menu's own six colours are 10..15 (host_tos.c sets them) ---- */
enum { C_BG = 10, C_BAND, C_ACC, C_DIM, C_TEXT, C_WHITE };
enum { X0 = 32, X1 = 608, Y0 = 20, Y1 = 468, ROWS_Y = 76, ROW_H = 20, VIS = 13, HINT_Y = 346, COLS = 68 };
static uint8_t *px;
static void box(int x0, int y0, int x1, int y1, int c) { for (int y = y0; y < y1; y++) memset(px + y * 640 + x0, c, (size_t)(x1 - x0)); }
static void textn(int x, int y, const char *s, int n, int c) {   /* the 8x8 font, twice as high */
    for (; n-- > 0 && *s; s++, x += 8) {
        const uint64_t g = T.font[(uint8_t)*s];
        for (int r = 0; r < 16; r++) for (int b = 0; b < 8; b++) if (g >> (r / 2 * 8 + b) & 1) px[(y + r) * 640 + x + b] = (uint8_t)c;
    }
}
static void text(int x, int y, const char *s, int c) { textn(x, y, s, 80, c); }
static void wrap(int x, int y, const char *s, int lines, int c) {
    while (*s && lines--) {
        int n = (int)strlen(s);
        if (n > COLS) { n = COLS; while (n > 1 && s[n] != ' ') n--; }
        textn(x, y, s, n, c);
        for (s += n; *s == ' '; s++) ;
        y += 16;
    }
}
void menu_draw(uint8_t *pix) {
    px = pix;
    const int n = page_levels ? LVL_N : nrows;
    if (sel && sel - 1 < top) top = sel - 1;
    if (sel - 1 >= top + VIS) top = sel - VIS;
    if (!sel) top = 0;
    box(X0 - 2, Y0 - 2, X1 + 2, Y1 + 2, C_ACC);
    box(X0, Y0, X1, Y1, C_BG);
    box(X0, Y0, X1, Y0 + 24, C_BAND);
    text(X0 + 16, Y0 + 4, page_levels ? "Level Select" : "Rugrats options", C_WHITE);
    text(X1 - 16 - 8 * 6, Y0 + 4, "Paused", C_DIM);
    if (!page_levels)
        for (int i = 0, x = X0 + 16; i < PAGES; i++) {
            const char *s = tab_names[pages[i]];
            const int w = 8 * (int)strlen(s);
            if (i == page && !sel) box(x - 6, Y0 + 28, x + w + 6, Y0 + 50, C_ACC);
            text(x, Y0 + 31, s, i == page ? C_WHITE : C_DIM);
            if (i == page) box(x, Y0 + 48, x + w, Y0 + 50, C_ACC);
            x += w + 32;
        }
    for (int r = 0; r < VIS && top + r < n; r++) {
        const int i = top + r, on = i == sel - 1, y = ROWS_Y + r * ROW_H;
        if (on) box(X0 + 8, y, X1 - 8, y + ROW_H, C_ACC);
        const int c = on ? C_WHITE : C_TEXT;
        if (page_levels) { text(X0 + 16, y + 2, lvl_list[i].name, c); if (lvl_list[i].db == hooks_level) text(X1 - 16 - 8 * 4, y + 2, "here", c); continue; }
        const MenuItem *it = &menu_items[rows[i]];
        text(X0 + 16, y + 2, it->label, c);
        if (it->kind != MI_CHOICE) continue;
        char v[48], o[56];
        int j = 0;
        while (j < it->nvals && it->vals[j] != *it->val) j++;
        if (it->show) it->show(*it->val, v, sizeof v);
        else if (it->names && j < it->nvals) snprintf(v, sizeof v, "%s", it->names[j]);
        else snprintf(v, sizeof v, it->fmt ? it->fmt : "%d", *it->val);
        snprintf(o, sizeof o, on ? "< %s >" : "%s", v);
        text(X1 - 16 - 8 * ((int)strlen(o) + (on ? 0 : 2)), y + 2, o, c);
    }
    if (n > VIS) {   /* where the list is */
        const int h = VIS * ROW_H, b = h * VIS / n, y = ROWS_Y + (h - b) * top / (n - VIS);
        box(X1 - 5, ROWS_Y, X1 - 2, ROWS_Y + h, C_BAND);
        box(X1 - 5, y, X1 - 2, y + b, C_DIM);
    }
    box(X0 + 8, HINT_Y - 5, X1 - 8, HINT_Y - 4, C_BAND);
    const char *h = note ? note : page_levels ? "Jump to any level during gameplay. The level you leave is not saved."
        : sel ? menu_items[rows[sel - 1]].hint
        : T.swrite ? "Changes apply at once and are kept on the save disk when you close the menu."
        : "Changes apply at once. There is no save disk, so they are lost when you quit.";
    wrap(X0 + 16, HINT_Y, h, 6, C_TEXT);
    text(X0 + 16, Y1 - 20, page_levels ? "Arrows: choose   Enter: go   Esc: back   F1: close"
                                       : "Arrows: choose, change   A / S: page   Enter: pick   F1 / Esc: close", C_DIM);
}
