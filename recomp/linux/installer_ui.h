/* The installer's window (included by installer.c). Mouse, keyboard or controller. Colours as launcher.py's.
   Letters: installer_font.h, made by tools/bake_font.py (make_linux.py runs it); without it, SDL's 8x8 debug font.
   Logo + name: installer_brand.h, from tools/brand.py (make_linux.py too); without it, plain text. */
#if __has_include("installer_font.h")
#include "installer_font.h"
#define FONT 1
#else
#define FONT 0
#endif
#if __has_include("installer_brand.h")
#include "installer_brand.h"
#define BRAND 1
#else
#define BRAND 0
#endif
#define W 960
#define TOP 52   /* everything below the title band is laid out from here */
#define H (TOP + 540)
#define BG 0x17151c
#define BAND 0x2a1c4c
#define ACC 0x7a48e6
#define SOFT 0xbda6ff
#define MUTED 0xaba5b8
#define ERR 0xff9aa8
#define FIELD 0x25222d
#define APP_NAME "Babygames: Rugrats Recomps"
static SDL_Window *win;
static SDL_Renderer *ren;
static char picked[PMAX], pick_err[200], note[PMAX + 100];
static SDL_AtomicInt pick_state;   /* 1 = a file was picked, 2 = no file dialog on this system */
enum { S_HOME, S_BUILD, S_BROWSE, S_REMOVE };
static int scr = S_HOME, focus, nbtn, activate, quit, click;
static float mx = -1, my = -1;

static void col(unsigned c) { SDL_SetRenderDrawColor(ren, (Uint8)(c >> 16), (Uint8)(c >> 8), (Uint8)c, 255); }
static void box(float x, float y, float w, float h, unsigned c) { SDL_FRect r = { x, y + TOP, w, h }; col(c); SDL_RenderFillRect(ren, &r); }
enum { SMALL, BODY, TITLE };
#if FONT
static SDL_Texture *ftex;
static short fpos[3][95][2];
#define FTEX 1024
static void font_init(void) {   /* all letters in one white texture, coverage in alpha */
    SDL_Surface *s = SDL_CreateSurface(FTEX, FTEX, SDL_PIXELFORMAT_RGBA32);
    int x = 1, y = 1, row = 0;
    if (!s) return;
    SDL_FillSurfaceRect(s, NULL, SDL_MapSurfaceRGBA(s, 255, 255, 255, 0));
    for (int f = 0; f < 3; f++) for (int c = 0; c < 95; c++) {
        int w = font_glyph[f][c].w, h = font_glyph[f][c].h;
        if (x + w + 2 > FTEX) { x = 1; y += row + 2; row = 0; }
        if (y + h + 2 > FTEX) break;
        for (int j = 0; j < h; j++) for (int i = 0; i < w; i++)
            ((Uint8 *)s->pixels)[(y + j) * s->pitch + (x + i) * 4 + 3] = font_px[font_glyph[f][c].off + (unsigned)(j * w + i)];
        fpos[f][c][0] = (short)x; fpos[f][c][1] = (short)y;
        x += w + 2;
        if (h > row) row = h;
    }
    ftex = SDL_CreateTextureFromSurface(ren, s);
    SDL_DestroySurface(s);
}
#endif
/* the first n characters of t: their width; drawn at x with the capitals' feet at y + (feet) when show is set */
static float text_n(float x, float y, int f, unsigned c, const char *t, size_t n, int show) {
#if FONT
    static const float feet[] = { 10, 17, 28 };
    float x0 = x;
    if (show) SDL_SetTextureColorMod(ftex, (Uint8)(c >> 16), (Uint8)(c >> 8), (Uint8)c);
    for (; n && *t; t++) {
        int g = (unsigned char)*t;
        if ((g & 0xc0) == 0x80) continue;   /* rest of a UTF-8 letter */
        n--;
        g = g < 32 || g > 126 ? '?' - 32 : g - 32;
        SDL_FRect a = { fpos[f][g][0], fpos[f][g][1], font_glyph[f][g].w, font_glyph[f][g].h };
        SDL_FRect b = { x + (float)font_glyph[f][g].x / 2, y + TOP + feet[f] - (float)font_glyph[f][g].y / 2, a.w / 2, a.h / 2 };
        if (show && a.w > 0) SDL_RenderTexture(ren, ftex, &a, &b);
        x += (float)font_glyph[f][g].adv / 2;
    }
    return x - x0;
#else
    char l[256];
    float s = (float)(f + 1);
    if (n > strlen(t)) n = strlen(t);
    if (n > sizeof l - 1) n = sizeof l - 1;
    memcpy(l, t, n);
    l[n] = 0;
    if (show) { SDL_SetRenderScale(ren, s, s); col(c); SDL_RenderDebugText(ren, x / s, (y + TOP) / s, l); SDL_SetRenderScale(ren, 1, 1); }
    return (float)n * 8 * s;
#endif
}
static void text(float x, float y, int f, unsigned c, const char *t) { text_n(x, y, f, c, t, 4096, 1); }
/* one line, shortened at the end to fit w */
static void text_fit(float x, float y, int f, unsigned c, const char *t, float w) {
    size_t n = strlen(t);
    if (text_n(0, 0, f, 0, t, n, 0) <= w) { text(x, y, f, c, t); return; }
    while (n && text_n(0, 0, f, 0, t, n, 0) > w - 24) n--;
    text(x + text_n(x, y, f, c, t, n, 1), y, f, c, "...");
}
/* word wrap; returns the y below the last line */
static float para(float x, float y, int f, float w, unsigned c, const char *t) {
    while (*t) {
        size_t end = strcspn(t, "\n"), k = 0;
        for (size_t i = 1; i <= end; i++)   /* k = the last word end that fits */
            if ((i == end || t[i] == ' ') && text_n(0, 0, f, 0, t, i, 0) <= w) k = i;
        if (!k) for (k = 1; k < end && text_n(0, 0, f, 0, t, k + 1, 0) <= w;) k++;   /* one long word (a path) */
        text_n(x, y, f, c, t, k, 1);
        y += f == BODY ? 27 : 18;
        t += k;
        while (*t == ' ') t++;
        if (*t == '\n') t++;
    }
    return y;
}
static int button(float x, float y, float w, const char *label, int main_btn) {
    int i = nbtn++, hot = mx >= x && mx < x + w && my >= y && my < y + 40;
    if (hot && click) focus = i;
    if (focus == i) { box(x - 4, y - 4, w + 8, 48, SOFT); box(x - 2, y - 2, w + 4, 44, BG); }
    box(x, y, w, 40, main_btn ? ACC : FIELD);
    text(x + (w - text_n(0, 0, BODY, 0, label, 99, 0)) / 2, y + 10, BODY, 0xffffff, label);
    return (hot && click) || (activate && focus == i);
}

static void SDLCALL on_pick(void *u, const char *const *files, int filter) {   /* may come from another thread */
    (void)u; (void)filter;
    if (!files) { snprintf(pick_err, sizeof pick_err, "%s", SDL_GetError()); SDL_SetAtomicInt(&pick_state, 2); return; }
    if (!files[0]) return;
    snprintf(picked, sizeof picked, "%s", files[0]);
    SDL_SetAtomicInt(&pick_state, 1);
}
static void pick(void) {
    static const SDL_DialogFileFilter f[] = { { "Disc image (.bin, .cue, .chd)", "bin;cue;chd;BIN;CUE;CHD" }, { "All files", "*" } };
    SDL_ShowOpenFileDialog(on_pick, NULL, win, f, 2, getenv("HOME"), false);
}
static void start_build(const char *disc) {
    snprintf(job_disc, sizeof job_disc, "%s", disc);
    memset(&st, 0, sizeof st);
    st.running = 1;
    logn = 0;
    note[0] = 0;
    SDL_SetAtomicInt(&cancel, 0);
    scr = S_BUILD;
    focus = 0;
    SDL_DetachThread(SDL_CreateThread(worker, "build", NULL));
}

/* ---- built-in file list: where there is no system file dialog (Steam's Game Mode) ---- */
static char bdir[PMAX], (*bent)[256];
static int bn, bsel;
static int SDLCALL bcmp_(const void *a, const void *b) {
    const char *x = a, *y = b;
    int dx = x[strlen(x) - 1] == '/', dy = y[strlen(y) - 1] == '/';
    return dx != dy ? dy - dx : strcasecmp(x, y);
}
static SDL_EnumerationResult SDLCALL bone(void *u, const char *dir, const char *name) {
    char p[PMAX];
    SDL_PathInfo i;
    (void)u;
    if (name[0] == '.' || strlen(name) > 250 || snprintf(p, sizeof p, "%s%s", dir, name) >= PMAX || !SDL_GetPathInfo(p, &i))
        return SDL_ENUM_CONTINUE;
    int d = i.type == SDL_PATHTYPE_DIRECTORY;
    if (!d && !has_ext(name, ".bin") && !has_ext(name, ".cue") && !has_ext(name, ".chd")) return SDL_ENUM_CONTINUE;
    bent = realloc(bent, sizeof *bent * (size_t)(bn + 1));
    snprintf(bent[bn++], sizeof *bent, "%s%s", name, d ? "/" : "");
    return SDL_ENUM_CONTINUE;
}
static void browse(const char *dir) {
    if (dir != bdir) snprintf(bdir, sizeof bdir, "%s", dir);
    bn = 1;
    bsel = 0;
    bent = realloc(bent, sizeof *bent);
    strcpy(bent[0], "../");
    SDL_EnumerateDirectory(bdir, bone, NULL);
    SDL_qsort(bent + 1, (size_t)(bn - 1), sizeof *bent, bcmp_);
    scr = S_BROWSE;
}
static void browse_open(void) {
    char p[PMAX];
    if (!bsel) {
        char *s = strrchr(bdir, '/');
        if (s) s[s == bdir] = 0;
        browse(bdir);
        return;
    }
    if (snprintf(p, sizeof p, "%s%s%s", bdir, strcmp(bdir, "/") ? "/" : "", bent[bsel]) >= PMAX) return;
    size_t n = strlen(p);
    if (p[n - 1] == '/') { p[n - 1] = 0; browse(p); }
    else start_build(p);
}

static void remove_game(void) {   /* only names we made; settings and saves stay */
    static const char *f[] = { "rugrats", "libSDL3.so.0", MARK, "rugrats.log", "rugrats.1.log", "rugrats.2.log", "disc/rugrats.bin" };
    char p[PMAX];
    for (size_t i = 0; i < sizeof f / sizeof *f; i++) remove(pj(p, game, f[i]));
    rmdir(pj(p, game, "disc"));
    snprintf(note, sizeof note, "Removed. Your settings and saves are still in %s", game);
}

static void go_home(void) { scr = S_HOME; focus = 0; }
static void draw_home(void) {
    char b[PMAX + 40], disc[PMAX];
    saved_disc(disc);
    int have = built(), cur = up_to_date(), dok = fsize(disc) >= 0;
    text(40, 58, TITLE, 0xffffff, !have ? "Build the game from your disc" : cur ? "Ready to play" : "Update ready");
    float y = para(40, 112, BODY, 760, MUTED, !have ?
        "This app has no game data in it. Pick your own disc image of the USA release (SLUS-00650: .bin, .cue or .chd), "
        "and the game is built from it on this PC." :
        cur ? "Every setting is in the game's own menu." :
        "This version has a newer game. Building it again keeps your saves and settings.");
    if (have && !dok) y = para(40, y + 14, BODY, 760, ERR, "Your disc image isn't where it was. Choose it again.");
    if (note[0]) para(40, y + 14, BODY, 760, SOFT, note);
    snprintf(b, sizeof b, "Game folder: %s", game);
    text_fit(40, 500, SMALL, MUTED, b, 880);
    if (!have) { if (button(40, 240, 400, "Choose disc image", 1)) pick(); return; }
    if (dok && button(40, 240, 400, cur ? "Play" : "Update", 1)) {
        if (!cur) { start_build(disc); return; }
        char *none[] = { "", NULL };
        SDL_Quit();
        exit(play(1, none));
    }
    if (button(dok ? 460 : 40, 240, 400, "Choose another disc", !dok)) pick();
    if (button(40, 296, 400, "Open game folder", 0)) { snprintf(b, sizeof b, "file://%s", game); SDL_OpenURL(b); }
    if (button(460, 296, 400, "Remove the game", 0)) { scr = S_REMOVE; focus = 1; }
}
static void draw_browse(void) {
    int top = bsel < 8 ? 0 : bsel - 8;
    text(40, 58, TITLE, 0xffffff, "Choose disc image");
    text_fit(40, 100, SMALL, MUTED, bdir, 880);
    text(40, 500, SMALL, MUTED, "Up / Down: choose    Enter / A: open    Esc / B: back");
    for (int i = top; i < bn && i < top + 16; i++) {
        float y = 124 + (float)(i - top) * 22;
        int hit = click && my >= y - 3 && my < y + 19;
        if (hit && bsel == i) { browse_open(); return; }
        if (hit) bsel = i;
        if (i == bsel) box(34, y - 3, 892, 22, ACC);
        text_fit(40, y - 2, BODY, 0xffffff, bent[i], 880);
    }
    if (activate) browse_open();
}
static void draw_build(void) {
    char s[160], e[600];
    int stopped = SDL_GetAtomicInt(&cancel);
    SDL_LockMutex(mu);
    strcpy(s, st.step);
    strcpy(e, st.err);
    float f = st.frac;
    int done = st.done, ok = st.ok, n = logn < 14 ? logn : 14;
    for (int i = 0; i < n; i++) { text_fit(40, 210 + (float)i * 16, SMALL, MUTED, logl[(logn - n + i) % 200], 880); }
    SDL_UnlockMutex(mu);
    if (done && ok) { go_home(); return; }
    text(40, 58, TITLE, 0xffffff, !done ? "Building the game" : stopped ? "Stopped" : "That didn't work");
    if (done && !stopped) para(40, 104, BODY, 760, ERR, e);
    else text(40, 112, BODY, MUTED, done ? "Nothing was changed." : s);
    box(40, 184, 880, 8, FIELD);
    box(40, 184, 880 * f, 8, ACC);
    if (!done) { if (button(40, 450, 400, stopped ? "Stopping..." : "Cancel", 0)) SDL_SetAtomicInt(&cancel, 1); return; }
    if (button(40, 450, 400, "Choose disc image", 1)) pick();
    if (button(460, 450, 400, "Back", 0)) go_home();
}
static void draw_band(void) {   /* the launcher's plum with the logo and name */
    box(0, -TOP, W, 72, BAND);
#if BRAND
    static SDL_Texture *t;
    static int tried;
    if (!tried) {
        SDL_Surface *s = SDL_LoadPNG_IO(SDL_IOFromConstMem(brand_png, sizeof brand_png), true);
        if (s) t = SDL_CreateTextureFromSurface(ren, s);
        SDL_DestroySurface(s);
        tried = 1;
    }
    SDL_FRect r = { 40, 12, 186, 48 };
    if (t) { SDL_RenderTexture(ren, t, NULL, &r); return; }
#endif
    text(40, 26 - TOP, BODY, 0xffffff, APP_NAME);
}
static void draw(void) {
    col(BG);
    SDL_RenderClear(ren);
    draw_band();
    text(40, 34, SMALL, SOFT, "Search for Reptar");
    nbtn = 0;
    if (scr == S_HOME) draw_home();
    else if (scr == S_BROWSE) draw_browse();
    else if (scr == S_BUILD) draw_build();
    else {
        text(40, 58, TITLE, 0xffffff, "Remove the game?");
        para(40, 112, BODY, 760, MUTED, "This deletes the built game and the disc copy this app made, if there is one. "
                                     "Your own disc image, saves and settings are kept.");
        if (button(40, 240, 400, "Remove", 0)) { remove_game(); go_home(); }
        else if (button(460, 240, 400, "Keep it", 1)) go_home();
    }
}

static int window(void) {
    SDL_SetAppMetadata(APP_NAME, NULL, "recomp.rugrats");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD) ||
        !SDL_CreateWindowAndRenderer(APP_NAME, W, H, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY, &win, &ren)) {
        fprintf(stderr, "no window: %s\n", SDL_GetError());
        return 1;
    }
    SDL_SetRenderVSync(ren, 1);
#if FONT
    font_init();
#endif
    SDL_SetRenderLogicalPresentation(ren, W, H, SDL_LOGICAL_PRESENTATION_LETTERBOX);
    /* tests: build this disc at once / open the built-in list / save the window every 40 frames into this folder /
       press these keys, one every 40 frames (n next, p previous, e enter, x escape, anything else waits) */
    const char *tdisc = getenv("RUGRATS_INSTALLER_DISC"), *tdir = getenv("RUGRATS_INSTALLER_BROWSE"), *shot = getenv("RUGRATS_INSTALLER_SHOT");
    const char *keys = getenv("RUGRATS_INSTALLER_KEYS");
    int frame = 0, tick = 0;
    if (tdisc) start_build(tdisc);
    if (tdir) browse(tdir);
    while (!quit) {
        SDL_Event e;
        int mv = 0;
        click = activate = 0;
        SDL_WaitEventTimeout(NULL, 50);
        if (keys && *keys && ++tick % 40 == 20) {
            char k = *keys++;
            SDL_zero(e);
            e.type = SDL_EVENT_KEY_DOWN;
            e.key.key = k == 'n' ? SDLK_DOWN : k == 'p' ? SDLK_UP : k == 'e' ? SDLK_RETURN : k == 'x' ? SDLK_ESCAPE : 0;
            SDL_PushEvent(&e);
        }
        while (SDL_PollEvent(&e)) {
            int back = 0;
            SDL_ConvertEventToRenderCoordinates(ren, &e);
            if (e.type == SDL_EVENT_QUIT) quit = 1;
            else if (e.type == SDL_EVENT_MOUSE_MOTION) { mx = e.motion.x; my = e.motion.y - TOP; }
            else if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == 1) { mx = e.button.x; my = e.button.y - TOP; click = 1; }
            else if (e.type == SDL_EVENT_MOUSE_WHEEL && scr == S_BROWSE) mv = e.wheel.y > 0 ? -1 : 1;
            else if (e.type == SDL_EVENT_DROP_FILE && !st.running) start_build(e.drop.data);
            else if (e.type == SDL_EVENT_GAMEPAD_ADDED) SDL_OpenGamepad(e.gdevice.which);
            else if (e.type == SDL_EVENT_KEY_DOWN) {
                SDL_Keycode k = e.key.key;
                if (k == SDLK_DOWN || k == SDLK_RIGHT || k == SDLK_TAB) mv = 1;
                else if (k == SDLK_UP || k == SDLK_LEFT) mv = -1;
                else if ((k == SDLK_RETURN || k == SDLK_SPACE || k == SDLK_KP_ENTER) && !e.key.repeat) activate = 1;
                else if (k == SDLK_ESCAPE) back = 1;
            } else if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
                int k = e.gbutton.button;
                if (k == SDL_GAMEPAD_BUTTON_DPAD_DOWN || k == SDL_GAMEPAD_BUTTON_DPAD_RIGHT) mv = 1;
                else if (k == SDL_GAMEPAD_BUTTON_DPAD_UP || k == SDL_GAMEPAD_BUTTON_DPAD_LEFT) mv = -1;
                else if (k == SDL_GAMEPAD_BUTTON_SOUTH) activate = 1;
                else if (k == SDL_GAMEPAD_BUTTON_EAST) back = 1;
            }
            if (back && (scr == S_BROWSE || scr == S_REMOVE)) go_home();
        }
        if (mv && scr == S_BROWSE) bsel = SDL_clamp(bsel + mv, 0, bn - 1);
        else if (mv && nbtn) focus = (focus + mv + nbtn) % nbtn;
        int ps = SDL_SetAtomicInt(&pick_state, 0);
        if (ps == 1 && !st.running) start_build(picked);
        if (ps == 2) {
            fprintf(stderr, "no file dialog (%s): using the built-in list\n", pick_err);
            browse(getenv("HOME") ? getenv("HOME") : "/");
        }
        draw();
        if (focus >= nbtn) focus = 0;
        if (shot && frame++ % 40 == 0) {
            char p[PMAX];
            SDL_Surface *s = SDL_RenderReadPixels(ren, NULL);
            snprintf(p, sizeof p, "%s/i%04d.bmp", shot, frame);
            if (s) { SDL_SaveBMP(s, p); SDL_DestroySurface(s); }
        }
        SDL_RenderPresent(ren);
    }
    if (st.running) {   /* closed while building: stop the compilers and let the worker drop its files */
        SDL_SetAtomicInt(&cancel, 1);
        for (int i = 0; i < 200 && st.running; i++) SDL_Delay(50);
    }
    SDL_Quit();
    return 0;
}
