/* SDL3 platform layer (build.py --host sdl): window, presentation, keyboard + gamepads, audio, frame pacing and the
   test mode, with no Windows calls, as the first step toward Linux / macOS / Android builds. host_win32.c stays the
   default Windows host. Not here yet (2026-12-13): the F1 menu and its Control Bindings editor, the on-screen fps
   counter and save messages (shown in the window title instead), the D3D11 renderer (builds with --sdlgpu have the
   SDL_GPU renderer, gpu_sdl.c, drawn straight to the window; others the CPU renderer only), the automatic frame-rate limiter, bench mode and most RUGRATS_* test scripts (RUGRATS_TEST, _INPUT, _SCRIPT, _STATE,
   _TESTBTN, _SHOTFROM and _PACED work). */
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "hw.h"
#include "savestate.h"
#include "host_common.h"
#include "plat.h"

void rt_boot(void);
void mods_init(const char *exe_dir, const char *ini);
int mods_active(void);
int hooks_golf_holding(void);
int hooks_freecam_engaged(void);
uint32_t hooks_frame(void);

#ifdef _WIN32
#define SEP "\\"
#else
#define SEP "/"
#endif

#define STATE_SLOTS 4
static int state_slot = 1;   /* quick save / load slot (F6 cycles) */
int frame_no;
static SDL_Window *win;
static SDL_Renderer *ren;
static SDL_GPUDevice *gdev;   /* --sdlgpu with the GPU renderer on: the device the window's renderer and gpu_sdl.c share */
void *host_gpu_device(void) { return gdev; }
void *host_gpu_renderer(void) { return gdev ? ren : NULL; }
void gpu_display(int *x, int *y, int *w, int *h, int *is24, int *off);
const uint16_t *gpu_present_hr(int *x, int *y, int *w, int *h, int *late);
void hw_present(int sx, int sy, int w, int h, int dx, int dy, int dw, int dh, int smooth, int sync, int tear);
static int fb_fresh;   /* fb holds this frame (else host_frame_rgb32 before a test shot) */
static SDL_Texture *tex;
static int tex_w, tex_h;
static uint32_t *fb;
static size_t fb_cap;
static int fb_w = 320, fb_h = 240;
static int quit, fullscreen, pad_block, show_fps, display_hz, vsync_on = -1;
static char base_dir[1024], ini_path[1100];
static uint64_t pf, last_frame;

/* test mode: RUGRATS_TEST=<frames>,<every> -> unpaced, BMP shots in shots/ next to the exe, then exits */
static int test_frames, test_every, test_paced;
static double test_t60, test_load_t60 = -1;

/* ---- audio ---------------------------------------------------------------- */
static SDL_AudioStream *au;

static void audio_init(void) {
    SDL_AudioSpec spec = { SDL_AUDIO_S16, 2, 44100 };
    au = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    if (!au) { rt_logf("audio: %s\n", SDL_GetError()); return; }
    SDL_ResumeAudioStreamDevice(au);
}

static void audio_write(const int16_t *lr, int frames) {
    static int16_t buf[800 * 2];
    if (frames > 800) frames = 800;
    memcpy(buf, lr, (size_t)frames * 4);
    if (opt.volume < 100) {
        int v = opt.volume < 0 ? 0 : opt.volume;
        for (int i = 0; i < frames * 2; i++) buf[i] = (int16_t)(buf[i] * v / 100);
    }
    SDL_PutAudioStreamData(au, buf, frames * 4);
}

/* Same rate control as host_win32.c: keep ~AU_TARGET frames queued, resampling each chunk by up to +-0.5% (the game's
   sample clock and the device's never match exactly); after an underrun refill a little silence once. */
void host_audio_push(const int16_t *lr, int frames) {
    if (!au || frames <= 0) return;
    enum { AU_TARGET = 735 * 4 };
    int qf = SDL_GetAudioStreamQueued(au) / 4;
    static int started;
    static int16_t prev[2];
    static double rpos;
    if (started && qf == 0) {
        static const int16_t zero[735 * 2];
        for (int i = 0; i < 2; i++) audio_write(zero, 735);
        qf = 735 * 2;
    }
    started = 1;
    if (qf > AU_TARGET * 3) return;   /* far ahead (fast-forward): drop */
    double ratio = 1.0 + (double)(AU_TARGET - qf) / AU_TARGET * 0.005;
    if (ratio > 1.005) ratio = 1.005;
    if (ratio < 0.995) ratio = 0.995;
    static int16_t out[800 * 2];
    int n = 0;
    double step = 1.0 / ratio, x = rpos;
    while (x < frames && n < 800) {   /* linear interpolation over [prev, lr[0..frames-1]] */
        int i = (int)x;
        double f = x - i;
        const int16_t *a = i == 0 ? prev : &lr[(i - 1) * 2], *b = &lr[i * 2];
        out[n * 2] = (int16_t)(a[0] + (b[0] - a[0]) * f);
        out[n * 2 + 1] = (int16_t)(a[1] + (b[1] - a[1]) * f);
        n++;
        x += step;
    }
    rpos = x - frames;
    if (rpos < 0) rpos = 0;
    prev[0] = lr[(frames - 1) * 2];
    prev[1] = lr[(frames - 1) * 2 + 1];
    audio_write(out, n);
}

/* ---- input ---------------------------------------------------------------- */
/* Same actions, defaults and rugrats.ini [bindings] as host_win32.c. key_<action> holds a Windows virtual-key code
   (the F1 menu writes those), mapped to an SDL scancode here; pad_<action> a controller button name. */
enum { PB_CROSS, PB_CIRCLE, PB_SQUARE, PB_TRIANGLE, PB_L1, PB_R1, PB_L2, PB_R2, PB_SELECT, PB_START,
       PB_UP, PB_DOWN, PB_LEFT, PB_RIGHT, PB_N };
static const char *const pb_ini[PB_N] = { "cross", "circle", "square", "triangle", "l1", "r1", "l2", "r2",
    "select", "start", "up", "down", "left", "right" };
enum { BA_N = 14 };
static const struct { const char *ini; int bit, vk, pad; } bind_def[BA_N] = {
    { "up", 4, 0x26, PB_UP },        { "down", 6, 0x28, PB_DOWN },     { "left", 7, 0x25, PB_LEFT },
    { "right", 5, 0x27, PB_RIGHT },  { "cross", 14, 'Z', PB_CROSS },   { "circle", 13, 'X', PB_CIRCLE },
    { "square", 15, 'A', PB_SQUARE }, { "triangle", 12, 'S', PB_TRIANGLE }, { "l1", 10, 'Q', PB_L1 },
    { "r1", 11, 'E', PB_R1 },        { "l2", 8, '1', PB_L2 },          { "r2", 9, '3', PB_R2 },
    { "start", 3, 0x0D, PB_START },  { "select", 0, 0x08, PB_SELECT },
};
static SDL_Scancode bind_key[BA_N];
static int bind_pad[BA_N];

/* Windows virtual-key code -> SDL scancode (the keys the bindings editor can store); 0 = unknown */
static SDL_Scancode vk_to_sc(int vk) {
    if (vk >= 'A' && vk <= 'Z') return (SDL_Scancode)(SDL_SCANCODE_A + (vk - 'A'));
    if (vk >= '1' && vk <= '9') return (SDL_Scancode)(SDL_SCANCODE_1 + (vk - '1'));
    if (vk == '0') return SDL_SCANCODE_0;
    if (vk >= 0x61 && vk <= 0x69) return (SDL_Scancode)(SDL_SCANCODE_KP_1 + (vk - 0x61));   /* VK_NUMPAD1..9 */
    switch (vk) {
    case 0x60: return SDL_SCANCODE_KP_0;
    case 0x26: return SDL_SCANCODE_UP;       case 0x28: return SDL_SCANCODE_DOWN;
    case 0x25: return SDL_SCANCODE_LEFT;     case 0x27: return SDL_SCANCODE_RIGHT;
    case 0x0D: return SDL_SCANCODE_RETURN;   case 0x08: return SDL_SCANCODE_BACKSPACE;
    case 0x20: return SDL_SCANCODE_SPACE;    case 0x10: return SDL_SCANCODE_LSHIFT;
    case 0x11: return SDL_SCANCODE_LCTRL;    case 0x12: return SDL_SCANCODE_LALT;
    case 0x2D: return SDL_SCANCODE_INSERT;   case 0x2E: return SDL_SCANCODE_DELETE;
    case 0x24: return SDL_SCANCODE_HOME;     case 0x23: return SDL_SCANCODE_END;
    case 0x21: return SDL_SCANCODE_PAGEUP;   case 0x22: return SDL_SCANCODE_PAGEDOWN;
    case 0x14: return SDL_SCANCODE_CAPSLOCK; case 0x13: return SDL_SCANCODE_PAUSE;
    case 0xBA: return SDL_SCANCODE_SEMICOLON; case 0xBB: return SDL_SCANCODE_EQUALS;
    case 0xBC: return SDL_SCANCODE_COMMA;    case 0xBD: return SDL_SCANCODE_MINUS;
    case 0xBE: return SDL_SCANCODE_PERIOD;   case 0xBF: return SDL_SCANCODE_SLASH;
    case 0xC0: return SDL_SCANCODE_GRAVE;    case 0xDB: return SDL_SCANCODE_LEFTBRACKET;
    case 0xDC: return SDL_SCANCODE_BACKSLASH; case 0xDD: return SDL_SCANCODE_RIGHTBRACKET;
    case 0xDE: return SDL_SCANCODE_APOSTROPHE;
    }
    return SDL_SCANCODE_UNKNOWN;
}

static void bind_load(void) {
    for (int a = 0; a < BA_N; a++) {
        char k[32], v[32];
        bind_key[a] = vk_to_sc(bind_def[a].vk);
        bind_pad[a] = bind_def[a].pad;
        snprintf(k, sizeof k, "key_%s", bind_def[a].ini);
        SDL_Scancode sc = vk_to_sc(ini_int("bindings", k, bind_def[a].vk));
        if (sc != SDL_SCANCODE_UNKNOWN) bind_key[a] = sc;
        snprintf(k, sizeof k, "pad_%s", bind_def[a].ini);
        ini_str("bindings", k, "", v, sizeof v);
        for (int p = 0; p < PB_N; p++) if (!SDL_strcasecmp(v, pb_ini[p])) bind_pad[a] = p;
    }
    /* the editor swaps on conflicts, so a hand-edited file may bind one key twice: both actions then fire, as before */
}

static SDL_Gamepad *pads[2];

static void pads_refresh(void) {
    for (int i = 0; i < 2; i++) if (pads[i] && !SDL_GamepadConnected(pads[i])) { SDL_CloseGamepad(pads[i]); pads[i] = NULL; }
    int n = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&n);
    for (int k = 0; ids && k < n; k++) {
        int used = 0;
        for (int i = 0; i < 2; i++) if (pads[i] && SDL_GetGamepadID(pads[i]) == ids[k]) used = 1;
        for (int i = 0; i < 2 && !used; i++)
            if (!pads[i]) {
                pads[i] = SDL_OpenGamepad(ids[k]);
                if (pads[i]) rt_logf("pad %d: %s\n", i + 1, SDL_GetGamepadName(pads[i]));
                used = 1;
            }
    }
    SDL_free(ids);
}

/* physical controller inputs held (PB_* bits); the left stick also counts as the d-pad */
static uint32_t pad_phys(int port) {
    SDL_Gamepad *g = port >= 0 && port < 2 ? pads[port] : NULL;
    if (!g) return 0;
    uint32_t p = 0;
    static const struct { SDL_GamepadButton b; int pb; } m[] = {
        { SDL_GAMEPAD_BUTTON_SOUTH, PB_CROSS }, { SDL_GAMEPAD_BUTTON_EAST, PB_CIRCLE },
        { SDL_GAMEPAD_BUTTON_WEST, PB_SQUARE }, { SDL_GAMEPAD_BUTTON_NORTH, PB_TRIANGLE },
        { SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, PB_L1 }, { SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, PB_R1 },
        { SDL_GAMEPAD_BUTTON_BACK, PB_SELECT }, { SDL_GAMEPAD_BUTTON_START, PB_START },
        { SDL_GAMEPAD_BUTTON_DPAD_UP, PB_UP }, { SDL_GAMEPAD_BUTTON_DPAD_DOWN, PB_DOWN },
        { SDL_GAMEPAD_BUTTON_DPAD_LEFT, PB_LEFT }, { SDL_GAMEPAD_BUTTON_DPAD_RIGHT, PB_RIGHT },
    };
    for (int i = 0; i < (int)(sizeof m / sizeof m[0]); i++) if (SDL_GetGamepadButton(g, m[i].b)) p |= 1u << m[i].pb;
    if (SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 12900) p |= 1u << PB_L2;   /* 100/255 as XInput */
    if (SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 12900) p |= 1u << PB_R2;
    int lx = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTX), ly = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTY);
    if (ly < -16000) p |= 1u << PB_UP;     /* SDL: y grows downward */
    if (ly > 16000) p |= 1u << PB_DOWN;
    if (lx < -16000) p |= 1u << PB_LEFT;
    if (lx > 16000) p |= 1u << PB_RIGHT;
    return p;
}

static int test_input(void) {
    /* scripted presses so the test gets through menus/hints into gameplay, then walks (as host_win32.c) */
    if (!test_frames) return 0;
    int t = (int)test_t60;
    {   /* RUGRATS_INPUT=<t60>:<hex buttons>[:<frames held, default 6>],... replaces the default script */
        static int n = -1, given, at[256], len[256], btn[256], rel[256];
        if (n < 0) {
            n = 0;
            const char *e = getenv("RUGRATS_INPUT");
            given = e != NULL;
            while (e && *e && n < 256) {
                int a = 0, l = 6, used = 0;
                unsigned b = 0;
                rel[n] = *e == '+';
                if (rel[n]) e++;
                if (sscanf(e, "%d:%x%n", &a, &b, &used) < 2) break;
                e += used;
                if (*e == ':') { int u2 = 0; sscanf(e + 1, "%d%n", &l, &u2); e += 1 + u2; }
                at[n] = a; btn[n] = (int)b; len[n] = l; n++;
                if (*e == ',') e++;
            }
        }
        if (given) {
            int m = 0;
            for (int i = 0; i < n; i++) {
                if (rel[i] && test_load_t60 < 0) continue;
                const int a = at[i] + (rel[i] ? (int)test_load_t60 : 0);
                if (t >= a && t < a + len[i]) m |= btn[i];
            }
            return m;
        }
    }
    int f = t % 240, m = 0;
    static int start_until = -1, walk_after;
    if (start_until < 0) {
        const char *e = getenv("RUGRATS_SCRIPT");
        start_until = 2700; walk_after = 3000;
        if (e) sscanf(e, "%d,%d", &start_until, &walk_after);
    }
    if (f >= 200 && f < 210 && t < start_until) m |= 1 << 3;
    if (f >= 100 && f < 110) {
        const char *e = getenv("RUGRATS_TESTBTN");
        m |= e ? (int)strtol(e, 0, 16) : 1 << 14;
        if (t >= start_until) m &= ~(1 << 3);
    }
    if (t > walk_after && (t / 90) % 2) m |= 1 << 4;
    return m;
}

static int has_focus(void) { return win && SDL_GetKeyboardFocus() == win; }

/* ---- touch controls --------------------------------------------------------- */
/* On-screen pad for phones. rugrats.ini [input] touch = -1 auto (default: on Android, shown until a gamepad is used,
   back on the next touch; off on the desktop) | 1 always (on the desktop the mouse acts as one finger) | 0 off.
   Left half: a floating stick (it centres where the thumb lands) that acts like a gamepad's left stick: host_lstick
   (the game's analog walk) + the d-pad bits. Right half off the buttons: a second floating stick = the right stick
   (host_rstick: the camera), its rest ring left of the face buttons. Right: the four face buttons (a thumb between
   two presses both).
   Top corners: L2 L1 / R2 R1. Bottom middle: SELECT START. Sizes scale with the window height (u). Buttons are
   bound straight to the PS1 buttons (not through [bindings]). */
enum { TF_MAX = 10 };
static struct { SDL_FingerID id; float x, y, x0, y0; int on, stick; } tfing[TF_MAX];   /* x, y in pixels */
static int touch_mode = -1, pad_used, tw = 1280, th = 720;
typedef struct { int a; float x, y, w, h; int round; const char *label; } TouchBtn;   /* a = bind_def index */
enum { TB_N = 10 };
static TouchBtn tbtn[TB_N];
static float t_u, t_sx[3], t_sy[3], t_sr;   /* unit, stick rest centres ([1] left, [2] right) and radius */

static int touch_visible(void) {
    if (touch_mode == 0) return 0;
    if (touch_mode == 1) return 1;
#ifdef __ANDROID__
    return !pad_used;
#else
    return 0;
#endif
}

static void touch_layout(void) {
    float u = (float)th;
    if (u > tw * 0.5f) u = tw * 0.5f;
    t_u = u;
    t_sr = 0.15f * u;
    t_sx[1] = 0.26f * u;
    t_sy[1] = th - 0.27f * u;
    t_sx[2] = tw - 0.64f * u;
    t_sy[2] = th - 0.20f * u;
    float fx = tw - 0.26f * u, fy = th - 0.30f * u, o = 0.12f * u, r = 0.068f * u;
    const float sw = 0.22f * u, sh = 0.085f * u, m = 0.03f * u;
    TouchBtn b[TB_N] = {   /* bind_def: 4 cross, 5 circle, 6 square, 7 triangle, 8 l1, 9 r1, 10 l2, 11 r2, 12 start, 13 select */
        { 7, fx, fy - o, r, r, 1, NULL }, { 4, fx, fy + o, r, r, 1, NULL },
        { 6, fx - o, fy, r, r, 1, NULL }, { 5, fx + o, fy, r, r, 1, NULL },
        { 10, m + sw / 2, m + sh / 2, sw / 2, sh / 2, 0, "L2" }, { 8, m + sw / 2, 2 * m + sh * 1.5f, sw / 2, sh / 2, 0, "L1" },
        { 11, tw - m - sw / 2, m + sh / 2, sw / 2, sh / 2, 0, "R2" }, { 9, tw - m - sw / 2, 2 * m + sh * 1.5f, sw / 2, sh / 2, 0, "R1" },
        { 13, tw / 2.0f - 0.13f * u, th - 0.06f * u, 0.10f * u, 0.035f * u, 0, "SELECT" },
        { 12, tw / 2.0f + 0.13f * u, th - 0.06f * u, 0.10f * u, 0.035f * u, 0, "START" },
    };
    memcpy(tbtn, b, sizeof b);
}

static int touch_hit(const TouchBtn *b, float x, float y, float grow) {
    float dx = x - b->x, dy = y - b->y;
    if (b->round) return dx * dx + dy * dy <= (b->w * grow) * (b->w * grow);
    float g = (grow - 1) * t_u * 0.15f;
    return fabsf(dx) <= b->w + g && fabsf(dy) <= b->h + g;
}

/* ---- pause menu ---------------------------------------------------------------- */
/* Opened by the small MENU button at the top centre (touch pad shown), F1, or a gamepad's Guide / L3+R3. The game
   is paused while it is open (menu_loop: host_present does not return). Main page: Resume, Save state, Load state,
   the slot, Settings. Settings: the options that work live in this host, saved to rugrats.ini at once (ini_set).
   Touch: tap a row (on a setting: left third = previous value, else next); drag to scroll. Keys / d-pad: up / down,
   left / right change, Enter / Cross picks, Esc / Circle / F1 back. Mouse on the desktop like a finger. */
static int menu_open, menu_page, menu_sel = -1, int_pending;
static float menu_scroll;
static struct { int down, moved; float x0, y0, s0; } mtouch;
static const char *const m_off_on[] = { "Off", "On" };
static const char *const m_filt[] = { "Sharp", "Smooth" };
static const char *const m_aa[] = { "Off", "Downsample", "DS + FXAA" };   /* short: label + value share a row */
static const char *const m_aniso[] = { "Off", "2x", "4x", "8x", "16x" };
static const char *const m_dither[] = { "Original", "Off", "Full colour" };
static const char *const m_subpx[] = { "Off", "Near only", "On" };
static const char *const m_rcam[] = { "Off", "On", "Auto-center" };
static const char *const m_inv[] = { "Normal", "Inverted" };
static const int mv_bool[] = { 0, 1 }, mv_fps[] = { 60, 75, 100, 120, 144, 150, 240 },
                 mv_res[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9 }, mv_aa[] = { 0, 1, 2 }, mv_aniso[] = { 1, 2, 4, 8, 16 },
                 mv_dither[] = { 1, 0, 2 }, mv_three[] = { 0, 1, 2 },
                 mv_vol[] = { 0, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100 };
typedef struct {
    const char *label; int *val; const int *vals; int n; const char *const *names; const char *fmt;
    const char *sec, *key;
} MenuSet;
static MenuSet msets[] = {
    { "Widescreen", &opt.widescreen, mv_bool, 2, m_off_on, NULL, "video", "widescreen" },
    { "Stretch 2D", &opt.stretch2d, mv_bool, 2, m_off_on, NULL, "video", "stretch2d" },
    { "Frame rate", &opt.fps, mv_fps, 7, NULL, "%d fps", "video", "fps" },
    { "VSync", &opt.vsync, mv_bool, 2, m_off_on, NULL, "video", "vsync" },
    { "FPS counter", &show_fps, mv_bool, 2, m_off_on, NULL, "video", "fps_counter" },
    { "Resolution", &int_pending, mv_res, 9, NULL, "%dx", "video", "internal" },   /* after a restart */
    { "Filter", &opt.smooth, mv_bool, 2, m_filt, NULL, "video", "smooth" },
    { "Anti-aliasing", &opt.aa, mv_aa, 3, m_aa, NULL, "video", "aa" },
    { "Anisotropic filter", &opt.aniso, mv_aniso, 5, m_aniso, NULL, "video", "aniso" },
    { "Dithering", &opt.dither, mv_dither, 3, m_dither, NULL, "video", "dither" },
    { "Sub-pixel 3D", &opt.subpixel, mv_three, 3, m_subpx, NULL, "video", "subpixel" },
    { "Volume", &opt.volume, mv_vol, 11, NULL, "%d%%", "audio", "volume" },
    { "Music", &opt.vol_music, mv_vol, 11, NULL, "%d%%", "audio", "music" },
    { "Sound effects", &opt.vol_sfx, mv_vol, 11, NULL, "%d%%", "audio", "sfx" },
    { "Dialogue", &opt.vol_voice, mv_vol, 11, NULL, "%d%%", "audio", "dialogue" },
    { "Analog movement", &opt.analog_move, mv_bool, 2, m_off_on, NULL, "input", "analog_move" },
    { "Camera stick", &opt.rcam, mv_three, 3, m_rcam, NULL, "input", "rstick_camera" },
    { "Camera up/down", &opt.rcam_invert, mv_bool, 2, m_inv, NULL, "input", "rstick_invert" },
};
enum { MSET_N = (int)(sizeof msets / sizeof msets[0]), MAIN_N = 5 };
static void say(const char *m);
static int menu_rows(void) { return menu_page ? MSET_N + 1 : MAIN_N; }   /* settings: row 0 = Back */

/* panel and row geometry for the current window */
static void menu_geom(float *px, float *py, float *pw, float *ph, float *rh, float *ly) {
    float u = t_u > 0 ? t_u : (float)th;
    *rh = 0.105f * u;
    *pw = tw * 0.9f < 1.25f * u ? tw * 0.9f : 1.25f * u;
    *px = (tw - *pw) / 2;
    float want = *rh * (menu_rows() + 1.4f);
    *ph = want < th * 0.92f ? want : th * 0.92f;
    *py = (th - *ph) / 2;
    *ly = *py + *rh * 1.2f;   /* first row (under the title) */
}
static float menu_max_scroll(void) {
    float px, py, pw, ph, rh, ly;
    menu_geom(&px, &py, &pw, &ph, &rh, &ly);
    float m = menu_rows() * rh - (py + ph - ly - rh * 0.2f);
    return m > 0 ? m : 0;
}
static void menu_set_open(int on) {
    if (on == menu_open) return;
    menu_open = on;
    menu_page = 0;
    menu_scroll = 0;
    mtouch.down = 0;
    for (int i = 0; i < TF_MAX; i++) tfing[i].on = 0;   /* nothing held from before / during the menu */
    if (on) { int_pending = opt.internal; menu_sel = -1; }
    else pad_block = 1;
}
static void slot_text(char *o, int n) {
    snprintf(o, n, "%d  %s", state_slot, state_slot_exists(state_slot) ? "(used)" : "(empty)");
}
static void set_text(const MenuSet *m, char *o, int n) {
    int v = *m->val, k = 0;
    while (k < m->n - 1 && m->vals[k] != v) k++;
    if (m->names) snprintf(o, n, "%s", m->names[k]);
    else snprintf(o, n, m->fmt, v);
    if (m->val == &int_pending && v != opt.internal) snprintf(o + strlen(o), n - strlen(o), " (restart)");
}
static void set_step(MenuSet *m, int d) {
    int k = 0;
    while (k < m->n - 1 && m->vals[k] != *m->val) k++;
    k = (k + d + m->n) % m->n;
    *m->val = m->vals[k];
    char b[16];
    snprintf(b, sizeof b, "%d", *m->val);
    if (!ini_set(ini_path, m->sec, m->key, b)) rt_logf("menu: could not write %s\n", ini_path);
}
/* row r activated; d = -1 previous / +1 next value (choices), 0 = pick */
static void menu_do(int r, int d) {
    if (!menu_page) {
        switch (r) {
        case 0: menu_set_open(0); break;
        case 1: if (!d) { state_request(1, state_slot); menu_set_open(0); } break;
        case 2:
            if (d) break;
            if (!state_slot_exists(state_slot)) { say("That slot is empty"); break; }
            state_request(0, state_slot); menu_set_open(0); break;
        case 3: {
            state_slot = (state_slot - 1 + (d < 0 ? STATE_SLOTS - 1 : 1)) % STATE_SLOTS + 1;
            char b[8];
            snprintf(b, sizeof b, "%d", state_slot);
            ini_set(ini_path, "game", "slot", b);
            break;
        }
        case 4: if (!d) { menu_page = 1; menu_scroll = 0; menu_sel = menu_sel >= 0 ? 0 : -1; } break;
        }
        return;
    }
    if (r == 0) { if (!d) { menu_page = 0; menu_scroll = 0; menu_sel = menu_sel >= 0 ? 4 : -1; } return; }
    set_step(&msets[r - 1], d ? d : 1);
}
/* a finger (or the mouse) in the menu: 0 down, 1 move, 2 up */
static void menu_touch(int what, float x, float y) {
    float px, py, pw, ph, rh, ly;
    menu_geom(&px, &py, &pw, &ph, &rh, &ly);
    if (what == 0) { mtouch.down = 1; mtouch.moved = 0; mtouch.x0 = x; mtouch.y0 = y; mtouch.s0 = menu_scroll; return; }
    if (!mtouch.down) return;
    if (what == 1) {
        if (fabsf(y - mtouch.y0) > rh * 0.3f) mtouch.moved = 1;
        if (mtouch.moved) {
            menu_scroll = mtouch.s0 - (y - mtouch.y0);
            float m = menu_max_scroll();
            if (menu_scroll < 0) menu_scroll = 0;
            if (menu_scroll > m) menu_scroll = m;
        }
        return;
    }
    mtouch.down = 0;
    if (mtouch.moved) return;
    if (x < px || x > px + pw || y < py || y > py + ph) {   /* outside the panel: back / close */
        if (menu_page) menu_do(0, 0); else menu_set_open(0);
        return;
    }
    if (y < ly) return;
    int r = (int)((y - ly + menu_scroll) / rh);
    if (r < 0 || r >= menu_rows()) return;
    menu_sel = -1;
    int choice = (!menu_page && r == 3) || (menu_page && r > 0);
    menu_do(r, choice ? (x < px + pw / 3 ? -1 : 1) : 0);
}
/* keys and the d-pad: 0 up, 1 down, 2 left, 3 right, 4 pick, 5 back */
static void menu_nav(int k) {
    int n = menu_rows();
    if (menu_sel < 0) menu_sel = 0;
    else if (k == 0) menu_sel = (menu_sel + n - 1) % n;
    else if (k == 1) menu_sel = (menu_sel + 1) % n;
    if (k == 2 || k == 3) menu_do(menu_sel, k == 2 ? -1 : 1);
    if (k == 4) menu_do(menu_sel, 0);
    if (k == 5) { if (menu_page) menu_do(0, 0); else menu_set_open(0); }
    if (menu_open && menu_sel >= 0) {   /* keep the selection in view */
        float px, py, pw, ph, rh, ly;
        menu_geom(&px, &py, &pw, &ph, &rh, &ly);
        float top = menu_sel * rh, view = py + ph - ly - rh * 0.2f;
        if (top < menu_scroll) menu_scroll = top;
        if (top + rh > menu_scroll + view) menu_scroll = top + rh - view;
    }
}

/* the MENU button (top centre) */
static void menu_btn(float *x, float *y, float *hw, float *hh) {
    *x = tw / 2.0f; *y = 0.055f * t_u; *hw = 0.075f * t_u; *hh = 0.035f * t_u;
}

static void touch_event(const SDL_Event *e) {
    if (touch_mode == 0) return;
    const SDL_TouchFingerEvent *f = &e->tfinger;
    float x = f->x * tw, y = f->y * th;
    if (menu_open) {
        menu_touch(e->type == SDL_EVENT_FINGER_DOWN ? 0 : e->type == SDL_EVENT_FINGER_MOTION ? 1 : 2, x, y);
        return;
    }
    int i = 0;
    while (i < TF_MAX && !(tfing[i].on && tfing[i].id == f->fingerID)) i++;
    if (e->type == SDL_EVENT_FINGER_DOWN && touch_visible()) {
        float bx, by, bw, bh;
        menu_btn(&bx, &by, &bw, &bh);
        if (fabsf(x - bx) <= bw * 1.3f && fabsf(y - by) <= bh * 1.6f) { menu_set_open(1); return; }
    }
    if (e->type == SDL_EVENT_FINGER_DOWN) {
        pad_used = 0;
        if (i == TF_MAX) for (i = 0; i < TF_MAX && tfing[i].on; i++) {}
        if (i == TF_MAX) return;
        int on_btn = 0;
        for (int k = 0; k < TB_N; k++) if (touch_hit(&tbtn[k], x, y, 1.35f)) on_btn = 1;
        tfing[i].id = f->fingerID;
        tfing[i].on = 1;
        int s = on_btn ? 0 : x < tw * 0.5f ? 1 : 2;   /* 0 buttons, 1 left stick, 2 right stick */
        for (int k = 0; k < TF_MAX; k++) if (s && tfing[k].on && tfing[k].stick == s) s = 0;   /* one finger each */
        tfing[i].stick = s;
        tfing[i].x0 = x; tfing[i].y0 = y;
        if (s) {   /* near the rest place: centre there (a tap on the drawn stick is not a push) */
            float dx = x - t_sx[s], dy = y - t_sy[s];
            if (dx * dx + dy * dy <= t_sr * t_sr) { tfing[i].x0 = t_sx[s]; tfing[i].y0 = t_sy[s]; }
        }
    } else if (i == TF_MAX) {
        return;
    } else if (e->type != SDL_EVENT_FINGER_MOTION) {
        tfing[i].on = 0;
        return;
    }
    tfing[i].x = x; tfing[i].y = y;
}

/* stick s's push (1 left, 2 right), x right / y up, length <= 1 (0 with no finger on it) */
static void touch_stick(int s, float *sx, float *sy) {
    *sx = *sy = 0;
    if (!touch_visible()) return;
    for (int i = 0; i < TF_MAX; i++)
        if (tfing[i].on && tfing[i].stick == s) {
            float dx = (tfing[i].x - tfing[i].x0) / t_sr, dy = -(tfing[i].y - tfing[i].y0) / t_sr;
            float m = sqrtf(dx * dx + dy * dy);
            if (m < 0.15f) return;
            if (m > 1) { dx /= m; dy /= m; }
            *sx = dx; *sy = dy;
            return;
        }
}

static uint16_t touch_buttons(void) {
    if (!touch_visible()) return 0;
    uint16_t b = 0;
    for (int i = 0; i < TF_MAX; i++)
        if (tfing[i].on && !tfing[i].stick)
            for (int k = 0; k < TB_N; k++)
                if (touch_hit(&tbtn[k], tfing[i].x, tfing[i].y, 1.3f)) b |= (uint16_t)(1 << bind_def[tbtn[k].a].bit);
    float sx, sy;
    touch_stick(1, &sx, &sy);   /* the d-pad, as pad_phys does for a gamepad's left stick */
    if (sx > 0.4f) b |= 1 << 5;
    if (sx < -0.4f) b |= 1 << 7;
    if (sy > 0.4f) b |= 1 << 4;
    if (sy < -0.4f) b |= 1 << 6;
    return b;
}

/* drawing: one batch of triangles, then the labels in SDL's 8x8 debug font */
enum { TV_MAX = 6144 };
static SDL_Vertex tv[TV_MAX];
static int tvn;
static void tv_tri(float x0, float y0, float x1, float y1, float x2, float y2, SDL_FColor c) {
    if (tvn + 3 > TV_MAX) return;
    SDL_Vertex *v = &tv[tvn];
    v[0].position.x = x0; v[0].position.y = y0;
    v[1].position.x = x1; v[1].position.y = y1;
    v[2].position.x = x2; v[2].position.y = y2;
    for (int i = 0; i < 3; i++) { v[i].color = c; v[i].tex_coord.x = v[i].tex_coord.y = 0; }
    tvn += 3;
}
static void tv_line(float x0, float y0, float x1, float y1, float w, SDL_FColor c) {
    float dx = x1 - x0, dy = y1 - y0, m = sqrtf(dx * dx + dy * dy);
    if (m <= 0) return;
    float nx = -dy / m * w / 2, ny = dx / m * w / 2;
    tv_tri(x0 + nx, y0 + ny, x1 + nx, y1 + ny, x1 - nx, y1 - ny, c);
    tv_tri(x0 + nx, y0 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny, c);
}
static void tv_disc(float x, float y, float r, SDL_FColor c) {
    const int n = 32;
    for (int i = 0; i < n; i++) {
        float a0 = i * 6.2831853f / n, a1 = (i + 1) * 6.2831853f / n;
        tv_tri(x, y, x + r * cosf(a0), y + r * sinf(a0), x + r * cosf(a1), y + r * sinf(a1), c);
    }
}
static void tv_ring(float x, float y, float r, float w, SDL_FColor c) {
    const int n = 32;
    for (int i = 0; i < n; i++) {
        float a0 = i * 6.2831853f / n, a1 = (i + 1) * 6.2831853f / n;
        float c0 = cosf(a0), s0 = sinf(a0), c1 = cosf(a1), s1 = sinf(a1), ro = r + w / 2, ri = r - w / 2;
        tv_tri(x + ro * c0, y + ro * s0, x + ro * c1, y + ro * s1, x + ri * c1, y + ri * s1, c);
        tv_tri(x + ro * c0, y + ro * s0, x + ri * c1, y + ri * s1, x + ri * c0, y + ri * s0, c);
    }
}
static void tv_rect(float x, float y, float hw, float hh, SDL_FColor c) {
    tv_tri(x - hw, y - hh, x + hw, y - hh, x + hw, y + hh, c);
    tv_tri(x - hw, y - hh, x + hw, y + hh, x - hw, y + hh, c);
}

/* text in SDL's 8x8 debug font, s pixels per font pixel; align -1 left, 0 centre, 1 right of x; y = centre.
   text_clip (pixels, w = 0: none) limits it; SDL scales a clip rect with the render scale, so it is set here. */
static SDL_Rect text_clip;
static void text(SDL_Renderer *r, float x, float y, float s, int align, const char *str, Uint8 a) {
    float w = 8.0f * s * (float)strlen(str);
    x -= align < 0 ? 0 : align == 0 ? w / 2 : w;
    SDL_SetRenderScale(r, s, s);
    if (text_clip.w) {
        SDL_Rect c = { (int)(text_clip.x / s), (int)(text_clip.y / s), (int)(text_clip.w / s) + 1, (int)(text_clip.h / s) + 1 };
        SDL_SetRenderClipRect(r, &c);
    }
    SDL_SetRenderDrawColor(r, 255, 255, 255, a);
    SDL_RenderDebugText(r, x / s, y / s - 4, str);
    SDL_SetRenderScale(r, 1, 1);
    if (text_clip.w) SDL_SetRenderClipRect(r, &text_clip);
}
static float text_scale(float px) {   /* font scale for text about px pixels high */
    float s = SDL_roundf(px / 8);
    return s < 1 ? 1 : s;
}

static void menu_draw(SDL_Renderer *r) {
    float px, py, pw, ph, rh, ly;
    menu_geom(&px, &py, &pw, &ph, &rh, &ly);
    const SDL_FColor dim = { 0, 0, 0, 0.6f }, panel = { 0.07f, 0.06f, 0.11f, 0.94f },
                     edge = { 0.545f, 0.361f, 0.965f, 1 }, row = { 1, 1, 1, 0.06f }, sel = { 0.545f, 0.361f, 0.965f, 0.45f };
    tvn = 0;
    tv_rect(tw / 2.0f, th / 2.0f, tw / 2.0f, th / 2.0f, dim);
    tv_rect(px + pw / 2, py + ph / 2, pw / 2, ph / 2, panel);
    float lw = t_u * 0.006f < 2 ? 2 : t_u * 0.006f;
    tv_line(px, py, px + pw, py, lw, edge);
    tv_line(px + pw, py, px + pw, py + ph, lw, edge);
    tv_line(px + pw, py + ph, px, py + ph, lw, edge);
    tv_line(px, py + ph, px, py, lw, edge);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    SDL_RenderGeometry(r, NULL, tv, tvn, NULL, 0);
    float ts = text_scale(rh * 0.36f), hs = text_scale(rh * 0.5f), pad = rh * 0.35f;
    text(r, px + pw / 2, py + rh * 0.6f, hs, 0, menu_page ? "Settings" : "Paused", 255);
    SDL_Rect clip = { (int)px, (int)(ly - 1), (int)pw, (int)(py + ph - ly - rh * 0.2f) + 2 };
    SDL_SetRenderClipRect(r, &clip);
    text_clip = clip;
    tvn = 0;
    for (int i = 0; i < menu_rows(); i++) {
        float y = ly + i * rh - menu_scroll;
        if (y + rh < ly || y > py + ph) continue;
        tv_rect(px + pw / 2, y + rh / 2, pw / 2 - pad / 2, rh / 2 - rh * 0.06f, i == menu_sel ? sel : row);
    }
    SDL_RenderGeometry(r, NULL, tv, tvn, NULL, 0);
    for (int i = 0; i < menu_rows(); i++) {
        float y = ly + i * rh - menu_scroll + rh / 2;
        if (y + rh < ly || y - rh > py + ph) continue;
        char v[64] = "";
        const char *label;
        if (!menu_page) {
            static const char *const mainl[MAIN_N] = { "Resume", "Save state", "Load state", "Slot", "Settings  >" };
            label = mainl[i];
            if (i == 3) slot_text(v, sizeof v);
        } else if (i == 0) {
            label = "<  Back";
        } else {
            label = msets[i - 1].label;
            set_text(&msets[i - 1], v, sizeof v);
        }
        text(r, px + pad, y, ts, -1, label, 255);
        if (v[0]) {
            char b[80];
            snprintf(b, sizeof b, "< %s >", v);
            text(r, px + pw - pad, y, ts, 1, b, 210);
        }
    }
    text_clip.w = 0;
    SDL_SetRenderClipRect(r, NULL);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
}

static const char *toast_text(void);
static int fps_shown;
static void pad_draw(SDL_Renderer *r);

/* everything drawn over the picture: the pause menu, else the touch pad + MENU button; messages and the fps */
static void touch_draw(SDL_Renderer *r, int cw, int ch) {
    if (cw != tw || ch != th) { tw = cw; th = ch; touch_layout(); }
    if (menu_open) menu_draw(r);
    else if (touch_visible()) pad_draw(r);
    if (!menu_open && !touch_visible()) return;   /* desktop without touch: messages and fps stay in the title */
    float ts = text_scale(t_u * 0.032f);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    const char *m = toast_text();
    if (m) {
        SDL_FRect bg = { tw / 2.0f - 8 * ts * (strlen(m) + 2) / 2, menu_open ? th - 22 * ts : t_u * 0.13f,
                         8 * ts * (strlen(m) + 2), 16 * ts };   /* under the menu panel while it is open */
        SDL_SetRenderDrawColor(r, 0, 0, 0, 170);
        SDL_RenderFillRect(r, &bg);
        text(r, tw / 2.0f, bg.y + bg.h / 2, ts, 0, m, 255);
    }
    if (show_fps && !menu_open) {
        char b[16];
        snprintf(b, sizeof b, "%d fps", fps_shown);
        text(r, tw / 2.0f + 0.12f * t_u, 0.055f * t_u, ts, -1, b, 200);
    }
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
}

static void pad_draw(SDL_Renderer *r) {
    uint16_t held = touch_buttons();
    const SDL_FColor bg = { 1, 1, 1, 0.16f }, bgp = { 1, 1, 1, 0.38f }, fg = { 1, 1, 1, 0.55f };
    const SDL_FColor sym[4] = { { 0.45f, 1, 0.75f, 0.7f }, { 0.55f, 0.7f, 1, 0.7f },   /* triangle, cross */
                                { 1, 0.6f, 0.85f, 0.7f }, { 1, 0.45f, 0.45f, 0.7f } }; /* square, circle */
    const float lw = t_u * 0.012f;
    tvn = 0;
    for (int k = 0; k < TB_N; k++) {
        const TouchBtn *b = &tbtn[k];
        int on = (held >> bind_def[b->a].bit) & 1;
        if (b->round) {
            tv_disc(b->x, b->y, b->w, on ? bgp : bg);
            float s = b->w * 0.45f;
            SDL_FColor c = sym[k];
            if (k == 0) {
                float h = s * 0.87f;
                tv_line(b->x, b->y - s, b->x + h, b->y + s * 0.5f, lw, c);
                tv_line(b->x + h, b->y + s * 0.5f, b->x - h, b->y + s * 0.5f, lw, c);
                tv_line(b->x - h, b->y + s * 0.5f, b->x, b->y - s, lw, c);
            } else if (k == 1) {
                tv_line(b->x - s * 0.75f, b->y - s * 0.75f, b->x + s * 0.75f, b->y + s * 0.75f, lw, c);
                tv_line(b->x - s * 0.75f, b->y + s * 0.75f, b->x + s * 0.75f, b->y - s * 0.75f, lw, c);
            } else if (k == 2) {
                float q = s * 0.72f;
                tv_line(b->x - q, b->y - q, b->x + q, b->y - q, lw, c);
                tv_line(b->x + q, b->y - q, b->x + q, b->y + q, lw, c);
                tv_line(b->x + q, b->y + q, b->x - q, b->y + q, lw, c);
                tv_line(b->x - q, b->y + q, b->x - q, b->y - q, lw, c);
            } else {
                tv_ring(b->x, b->y, s * 0.8f, lw, c);
            }
        } else {
            tv_rect(b->x, b->y, b->w, b->h, on ? bgp : bg);
        }
    }
    for (int s = 1; s <= 2; s++) {   /* sticks: the base where it is held (else at rest), the knob at the thumb */
        float bx = t_sx[s], by = t_sy[s], kx = bx, ky = by;
        for (int i = 0; i < TF_MAX; i++)
            if (tfing[i].on && tfing[i].stick == s) {
                bx = tfing[i].x0; by = tfing[i].y0;
                float dx = tfing[i].x - bx, dy = tfing[i].y - by, m = sqrtf(dx * dx + dy * dy);
                if (m > t_sr) { dx *= t_sr / m; dy *= t_sr / m; }
                kx = bx + dx; ky = by + dy;
                break;
            }
        tv_disc(bx, by, t_sr, bg);
        tv_ring(bx, by, t_sr, lw, fg);
        tv_disc(kx, ky, t_sr * 0.45f, (kx != bx || ky != by) ? bgp : bg);
    }
    {   /* MENU button: three bars */
        float bx, by, bw, bh;
        menu_btn(&bx, &by, &bw, &bh);
        tv_rect(bx, by, bw, bh, bg);
        for (int k = -1; k <= 1; k++) tv_line(bx - bh * 0.7f, by + k * bh * 0.45f, bx + bh * 0.7f, by + k * bh * 0.45f, lw, fg);
    }
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    SDL_RenderGeometry(r, NULL, tv, tvn, NULL, 0);
    float s = SDL_roundf(t_u * 0.032f / 8);
    if (s < 1) s = 1;
    SDL_SetRenderScale(r, s, s);
    SDL_SetRenderDrawColor(r, 255, 255, 255, 150);
    for (int k = 0; k < TB_N; k++)
        if (tbtn[k].label) {
            float w = 8.0f * (float)strlen(tbtn[k].label);
            SDL_RenderDebugText(r, tbtn[k].x / s - w / 2, tbtn[k].y / s - 4, tbtn[k].label);
        }
    SDL_SetRenderScale(r, 1, 1);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
}

static uint16_t pad_held(int port) {
    uint16_t b = 0;
    if (port == 0) b |= (uint16_t)test_input();
    if (port == 0 && has_focus()) {
        const bool *ks = SDL_GetKeyboardState(NULL);
        for (int a = 0; a < BA_N; a++) if (ks[bind_key[a]]) b |= (uint16_t)(1 << bind_def[a].bit);
    }
    uint32_t p = pad_phys(port);
    for (int a = 0; a < BA_N; a++) if (p & (1u << bind_pad[a])) b |= (uint16_t)(1 << bind_def[a].bit);
    if (port == 0) {
        if (p) pad_used = 1;   /* touch = auto: a gamepad in use hides the on-screen pad until the next touch */
        b |= touch_buttons();
    }
    return b;
}

uint16_t host_pad_raw(int port) {
    uint16_t b = pad_held(port);
    if (pad_block && port == 0) b = 0;
    return (uint16_t)~b;
}

uint16_t host_pad_buttons(int port) {
    if (hooks_golf_holding()) return 0xFFFF;     /* Golf Reactions: hole end waits for the line, no input */
    uint16_t b = pad_held(port);
    if (pad_block && port == 0) {                /* buttons still held from before stay hidden until released */
        if (b) b = 0;
        else pad_block = 0;
    }
    if (port == 0 && hooks_freecam_engaged()) return 0xFFFF;
    return (uint16_t)~b;
}

/* stick of pad 0 (x right, y up, -1..1) with the radial dead zone host_win32.c uses */
static void stick(SDL_GamepadAxis ax, SDL_GamepadAxis ay, float *fx, float *fy) {
    float px = 0, py = 0;
    if (pads[0]) {
        px = SDL_GetGamepadAxis(pads[0], ax) / 32767.0f;
        py = -SDL_GetGamepadAxis(pads[0], ay) / 32767.0f;
    }
    float m = sqrtf(px * px + py * py);
    const float dz = 0.2f;
    if (m > dz) {
        float k = (m > 1 ? 1 : m);
        k = (k - dz) / (1 - dz) / m;
        *fx += px * k;
        *fy += py * k;
    }
    if (*fx > 1) *fx = 1;
    if (*fx < -1) *fx = -1;
    if (*fy > 1) *fy = 1;
    if (*fy < -1) *fy = -1;
}

void host_rstick(float *x, float *y) {
    float fx = 0, fy = 0;
    *x = *y = 0;
    if (pad_block) return;
    if (has_focus()) {   /* keys J/L (left/right) and I/K (up/down) */
        const bool *ks = SDL_GetKeyboardState(NULL);
        if (ks[SDL_SCANCODE_J]) fx -= 1;
        if (ks[SDL_SCANCODE_L]) fx += 1;
        if (ks[SDL_SCANCODE_I]) fy += 1;
        if (ks[SDL_SCANCODE_K]) fy -= 1;
    }
    {
        float tx, ty;
        touch_stick(2, &tx, &ty);
        fx += tx; fy += ty;
    }
    stick(SDL_GAMEPAD_AXIS_RIGHTX, SDL_GAMEPAD_AXIS_RIGHTY, &fx, &fy);
    *x = fx; *y = fy;
}

void host_lstick(float *x, float *y) {
    float fx = 0, fy = 0;
    *x = *y = 0;
    if (pad_block) return;
    touch_stick(1, &fx, &fy);
    stick(SDL_GAMEPAD_AXIS_LEFTX, SDL_GAMEPAD_AXIS_LEFTY, &fx, &fy);
    *x = fx; *y = fy;
}

int host_quit_requested(void) { return quit; }

/* ---- save states ---------------------------------------------------------- */
void host_state_done(int loaded) { (void)loaded; }
void host_state(StateIO *s) {   /* the scripted-input clock, so a load in a test replays the same input */
    st_prefix(s, "host");
    double t = test_t60;
    ST(s, t);
    if (st_loading(s) && test_frames) { test_t60 = t; test_load_t60 = t; }
}

/* ---- window --------------------------------------------------------------- */
static uint64_t msg_until, esc_until;
static char title_msg[128];

static void say(const char *m) {   /* short message for 3 s: window title; on screen with the touch pad / menu */
    snprintf(title_msg, sizeof title_msg, "%s", m);
    msg_until = SDL_GetTicks() + 3000;
}
static const char *toast_text(void) { return SDL_GetTicks() < msg_until && title_msg[0] ? title_msg : NULL; }

static void update_title(void) {
    static char last[256];
    static char seen_state[128];
    if (strcmp(state_msg, seen_state)) { snprintf(seen_state, sizeof seen_state, "%s", state_msg); if (state_msg[0]) say(state_msg); }
    char t[256], fps[32] = "", md[32] = "";
    if (show_fps) {
        static uint64_t t0; static uint32_t n0; static int shown;
        uint64_t now = SDL_GetTicks();
        if (now - t0 >= 1000) { shown = (int)((present_count - n0) * 1000 / (now - t0 ? now - t0 : 1)); t0 = now; n0 = present_count; }
        snprintf(fps, sizeof fps, " [%d fps]", shown);
        fps_shown = shown;
    }
    if (mods_active()) snprintf(md, sizeof md, " - %d mod%s", mods_active(), mods_active() == 1 ? "" : "s");
    snprintf(t, sizeof t, "Rugrats: Search for Reptar (native, SDL) - %d fps%s%s%s%s", opt.fps, md, fps,
             SDL_GetTicks() < msg_until ? " - " : "", SDL_GetTicks() < msg_until ? title_msg : "");
    if (strcmp(t, last)) { snprintf(last, sizeof last, "%s", t); SDL_SetWindowTitle(win, t); }
}

static void query_hz(void) {
    const SDL_DisplayMode *m = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(win));
    int hz = m ? (int)(m->refresh_rate + 0.5f) : 0;
    if (hz != display_hz) rt_logf("display: %d Hz\n", hz);
    display_hz = hz;
}

static void window_size(int *w, int *h) {
    *w = opt.widescreen ? 320 * opt.scale * 4 / 3 : 320 * opt.scale;
    *h = 240 * opt.scale;
}

static void set_fullscreen(int on) {
    fullscreen = on;
    SDL_SetWindowFullscreen(win, on);
    if (on) SDL_HideCursor(); else SDL_ShowCursor();
}

static void on_key(const SDL_KeyboardEvent *k) {
    if (k->repeat) return;
    SDL_Keycode c = k->key;
    if ((c == SDLK_RETURN && (k->mod & SDL_KMOD_ALT)) || c == SDLK_F11) { set_fullscreen(!fullscreen); return; }
    if (c == SDLK_F1) { menu_set_open(!menu_open); return; }
    if (menu_open) {
        if (c == SDLK_UP) menu_nav(0);
        else if (c == SDLK_DOWN) menu_nav(1);
        else if (c == SDLK_LEFT) menu_nav(2);
        else if (c == SDLK_RIGHT) menu_nav(3);
        else if (c == SDLK_RETURN || c == SDLK_SPACE || c == SDLK_KP_ENTER) menu_nav(4);
        else if (c == SDLK_ESCAPE || c == SDLK_BACKSPACE || c == SDLK_AC_BACK) menu_nav(5);
        return;
    }
    if (c == SDLK_AC_BACK) { menu_set_open(1); return; }   /* Android back button / gesture */
    if (c == SDLK_F3) { show_fps = !show_fps; return; }
    if (c == SDLK_F5) { state_request(1, state_slot); return; }
    if (c == SDLK_F7) { state_request(0, state_slot); return; }
    if (c == SDLK_F6) {
        char m[64];
        state_slot = state_slot % STATE_SLOTS + 1;
        snprintf(m, sizeof m, "Slot %d%s", state_slot, state_slot_exists(state_slot) ? "" : " (empty)");
        say(m);
        return;
    }
    if (c == SDLK_F9) { opt.widescreen = !opt.widescreen; return; }
    if (c == SDLK_F8) {   /* cycle frame rate; 60/75/100/150 give perfectly even motion */
        static const int rates[] = { 60, 75, 100, 120, 144, 150, 240 };
        int i = 0;
        while (i < 7 && rates[i] != opt.fps) i++;
        opt.fps = rates[(i + 1) % 7];
        return;
    }
    if (c == SDLK_ESCAPE) {   /* no Yes/No prompt yet: a second Esc within 2 s quits */
        if (SDL_GetTicks() < esc_until) quit = 1;
        else { esc_until = SDL_GetTicks() + 2000; say("Press Esc again to quit"); }
    }
}

static int win_w(void) { int w = 1, h = 1; SDL_GetWindowSize(win, &w, &h); return w > 0 ? w : 1; }
static int win_h(void) { int w = 1, h = 1; SDL_GetWindowSize(win, &w, &h); return h > 0 ? h : 1; }

static void pump(void) {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        switch (e.type) {
        case SDL_EVENT_QUIT: quit = 1; break;
        case SDL_EVENT_KEY_DOWN: on_key(&e.key); break;
        case SDL_EVENT_GAMEPAD_ADDED: case SDL_EVENT_GAMEPAD_REMOVED: pads_refresh(); break;
        case SDL_EVENT_WINDOW_DISPLAY_CHANGED: case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED: query_hz(); break;
        case SDL_EVENT_WINDOW_FOCUS_LOST: pad_block = 1; break;   /* keys held while leaving must not stick */
        case SDL_EVENT_FINGER_DOWN: case SDL_EVENT_FINGER_MOTION: case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED: touch_event(&e); break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP: case SDL_EVENT_MOUSE_MOTION:
            /* the menu by mouse (not mouse events SDL makes from touches, nor with touch=1, where the mouse
               already sends finger events) */
            if (menu_open && touch_mode != 1 && e.button.which != SDL_TOUCH_MOUSEID) {
                if (e.type == SDL_EVENT_MOUSE_MOTION) { if (e.motion.state & SDL_BUTTON_LMASK) menu_touch(1, e.motion.x * tw / (float)win_w(), e.motion.y * th / (float)win_h()); }
                else if (e.button.button == SDL_BUTTON_LEFT)
                    menu_touch(e.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? 0 : 2, e.button.x * tw / (float)win_w(), e.button.y * th / (float)win_h());
            }
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            if (menu_open) {
                menu_scroll -= e.wheel.y * t_u * 0.105f;
                if (menu_scroll < 0) menu_scroll = 0;
                if (menu_scroll > menu_max_scroll()) menu_scroll = menu_max_scroll();
            }
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN: {
            SDL_Gamepad *g = SDL_GetGamepadFromID(e.gbutton.which);
            int b = e.gbutton.button;
            if (b == SDL_GAMEPAD_BUTTON_GUIDE || ((b == SDL_GAMEPAD_BUTTON_LEFT_STICK || b == SDL_GAMEPAD_BUTTON_RIGHT_STICK) && g &&
                SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_LEFT_STICK) && SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_RIGHT_STICK))) {
                menu_set_open(!menu_open);
                break;
            }
            if (!menu_open) break;
            if (b == SDL_GAMEPAD_BUTTON_DPAD_UP) menu_nav(0);
            else if (b == SDL_GAMEPAD_BUTTON_DPAD_DOWN) menu_nav(1);
            else if (b == SDL_GAMEPAD_BUTTON_DPAD_LEFT) menu_nav(2);
            else if (b == SDL_GAMEPAD_BUTTON_DPAD_RIGHT) menu_nav(3);
            else if (b == SDL_GAMEPAD_BUTTON_SOUTH) menu_nav(4);
            else if (b == SDL_GAMEPAD_BUTTON_EAST || b == SDL_GAMEPAD_BUTTON_START) menu_nav(5);
            break;
        }
        default: break;
        }
    }
}

void host_init(void) {
    fb_cap = (size_t)640 * 480;
    fb = calloc(fb_cap, 4);
    int cw, ch;
    window_size(&cw, &ch);
    win = SDL_CreateWindow("Rugrats: Search for Reptar (native, SDL)", cw, ch, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!win) rt_fatal("SDL window: %s\n", SDL_GetError());
#ifdef PLAT_SDLGPU
    if (opt.renderer) {   /* shaders (gpu_sdl.hlsl): SPIR-V = Vulkan, DXIL = D3D12 (Windows builds). Vulkan first (SDL alone
                             would take D3D12 on Windows), then whatever SDL finds; RUGRATS_GPUDRIVER=vulkan /
                             direct3d12 asks for one; RUGRATS_GPUDEBUG=1 = validation layers */
        SDL_GPUShaderFormat sf = SDL_GPU_SHADERFORMAT_SPIRV;
#ifdef SDLGPU_DXIL
        sf |= SDL_GPU_SHADERFORMAT_DXIL;
#endif
        const char *drv = getenv("RUGRATS_GPUDRIVER");
        const bool dbg = getenv("RUGRATS_GPUDEBUG") != NULL;
        gdev = SDL_CreateGPUDevice(sf, dbg, drv && *drv ? drv : "vulkan");
        if (!gdev && !(drv && *drv)) gdev = SDL_CreateGPUDevice(sf, dbg, NULL);
        if (gdev) ren = SDL_CreateGPURenderer(gdev, win);
        if (!ren) {
            rt_logf("gpu: no SDL_GPU device (%s), using the CPU renderer\n", SDL_GetError());
            if (gdev) SDL_DestroyGPUDevice(gdev);
            gdev = NULL;
            opt.renderer = 0;
        }
    }
#endif
    if (!ren) ren = SDL_CreateRenderer(win, NULL);
    if (!ren) rt_fatal("SDL renderer: %s\n", SDL_GetError());
    rt_logf("present: SDL %d.%d.%d, renderer %s\n", SDL_VERSIONNUM_MAJOR(SDL_GetVersion()),
            SDL_VERSIONNUM_MINOR(SDL_GetVersion()), SDL_VERSIONNUM_MICRO(SDL_GetVersion()), SDL_GetRendererName(ren));
    query_hz();
    pads_refresh();
    if (opt.fullscreen) set_fullscreen(1);
    pf = SDL_GetPerformanceFrequency();
    last_frame = SDL_GetPerformanceCounter();
    audio_init();
}

/* VSync when the display refresh equals the frame rate (59/60 Hz counts as 60), else clock pacing (host_win32.c) */
static int want_vsync(void) {
    const bool *ks = SDL_GetKeyboardState(NULL);
    if (!opt.vsync || (has_focus() && ks[SDL_SCANCODE_TAB]) || (test_frames && !test_paced) || display_hz <= 0) return 0;
    return abs(display_hz - PRESENT_FPS) <= 1;
}

/* the letterboxed picture rect in a cw x ch window */
static SDL_FRect frame_dst(int cw, int ch) {
    double aspect = opt.widescreen && !frame_43() ? 16.0 / 9.0 : 4.0 / 3.0;
    float w = (float)cw, h = (float)(cw / aspect);
    if (h > ch) { h = (float)ch; w = (float)(ch * aspect); }
    SDL_FRect dst = { (cw - w) / 2, (ch - h) / 2, w, h };
    return dst;
}

/* debug: RUGRATS_SHOTWIN=1 (test mode) also saves what goes to the window as shots/wNNNNN.bmp, read back from the
   renderer before the present (checks the direct GPU path) */
static void win_shot(void) {
    static int on = -1;
    if (on < 0) on = getenv("RUGRATS_SHOTWIN") != NULL;
    if (!on || !test_frames || (frame_no + 1) % test_every) return;
    SDL_Surface *sf = SDL_RenderReadPixels(ren, NULL);
    if (!sf) return;
    char p[1200];
    snprintf(p, sizeof p, "%s" SEP "shots", base_dir);
    SDL_CreateDirectory(p);
    snprintf(p, sizeof p, "%s" SEP "shots" SEP "w%05d.bmp", base_dir, frame_no + 1);
    SDL_SaveBMP(sf, p);
    SDL_DestroySurface(sf);
}

static void show(void) {
    int cw = 0, ch = 0;
    SDL_GetCurrentRenderOutputSize(ren, &cw, &ch);
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
    SDL_RenderClear(ren);
    SDL_FRect dst = frame_dst(cw, ch);
    fb_fresh = 0;
    {   /* GPU renderer (gpu_sdl.c): its target goes to the window as is, no copy to the CPU (host_win32.c direct_frame) */
        int vx, vy, vw, vh, is24, off, late;
        gpu_display(&vx, &vy, &vw, &vh, &is24, &off);
        if (gdev && gpu_hw_on() && !is24 && !off) {
            if (vw > 640) vw = 640;
            if (vh > 480) vh = 480;
            if (!gpu_present_hr(&vx, &vy, &vw, &vh, &late)) {
                hw_present(vx, vy, vw, vh, (int)dst.x, (int)dst.y, (int)dst.w, (int)dst.h, opt.smooth | ((opt.aa & 3) << 1), 0, 0);
                touch_draw(ren, cw, ch);
                win_shot();
                SDL_RenderPresent(ren);
                return;
            }
        }
    }
    host_frame_rgb32(&fb, &fb_cap, &fb_w, &fb_h);
    fb_fresh = 1;
    if (!tex || tex_w != fb_w || tex_h != fb_h) {
        if (tex) SDL_DestroyTexture(tex);
        tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_XRGB8888, SDL_TEXTUREACCESS_STREAMING, fb_w, fb_h);
        tex_w = fb_w; tex_h = fb_h;
    }
    if (!tex) { touch_draw(ren, cw, ch); SDL_RenderPresent(ren); return; }
    SDL_SetTextureScaleMode(tex, opt.smooth ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
    SDL_UpdateTexture(tex, NULL, fb, fb_w * 4);
    SDL_RenderTexture(ren, tex, NULL, &dst);
    touch_draw(ren, cw, ch);
    win_shot();
    SDL_RenderPresent(ren);
}

static void write_bmp(const char *path) {
    if (!fb_fresh) { host_frame_rgb32(&fb, &fb_cap, &fb_w, &fb_h); fb_fresh = 1; }   /* direct GPU frame: read it back */
    SDL_Surface *s = SDL_CreateSurfaceFrom(fb_w, fb_h, SDL_PIXELFORMAT_XRGB8888, fb, fb_w * 4);
    if (!s) return;
    SDL_SaveBMP(s, path);
    SDL_DestroySurface(s);
}

static void touch_script(void) {   /* RUGRATS_TOUCHIN=<frame>:<x0>:<y0>:<x1>:<y1>:<frames held>,...: a scripted finger (window
                            0..1), down at x0 y0, moved to x1 y1 a frame later, lifted after the held frames (tests;
                            frames as the shot numbers count them, not the clock a state load restores) */
        static float tin[8][6]; static int ntin = -1, tst[8];
        if (ntin < 0) {
            ntin = 0;
            const char *e = getenv("RUGRATS_TOUCHIN");
            int used = 0;
            while (e && *e && ntin < 8 && sscanf(e, "%f:%f:%f:%f:%f:%f%n", &tin[ntin][0], &tin[ntin][1], &tin[ntin][2],
                                                  &tin[ntin][3], &tin[ntin][4], &tin[ntin][5], &used) == 6) {
                ntin++;
                e += used;
                if (*e == ',') e++;
            }
        }
        for (int i = 0; i < ntin; i++) {
            float *q = tin[i];
            int st = frame_no >= q[0] + q[5] ? 3 : frame_no >= q[0] + 1 ? 2 : frame_no >= q[0] ? 1 : 0;
            if (st <= tst[i]) continue;
            if (st == 3 && tst[i] < 2) st = tst[i] + 1;   /* down and move before the lift, one step a frame */
            SDL_Event ev;
            SDL_zero(ev);
            ev.type = st == 1 ? SDL_EVENT_FINGER_DOWN : st == 2 ? SDL_EVENT_FINGER_MOTION : SDL_EVENT_FINGER_UP;
            ev.tfinger.fingerID = 100 + i;
            ev.tfinger.x = st == 1 ? q[1] : q[3];
            ev.tfinger.y = st == 1 ? q[2] : q[4];
            touch_event(&ev);
            tst[i] = st;
        }
    }

/* the pause menu: the game stays where it is (no guest code runs) until the menu closes. In test mode each pass
   counts as a frame, so RUGRATS_TOUCHIN can tap through it and RUGRATS_SHOTWIN window shots show it. */
static void show(void);
static void menu_loop(void) {
    if (au) SDL_PauseAudioStreamDevice(au);
    while (menu_open && !quit) {
        show();
        pump();
        if (test_frames) {
            frame_no++;
            touch_script();   /* window shots (RUGRATS_SHOTWIN) come from show() */
            if (frame_no >= test_frames) { rt_logf("test done at frame %d (menu open)\n", frame_no); exit(0); }
        } else {
            SDL_Delay(16);
        }
    }
    if (au) SDL_ResumeAudioStreamDevice(au);
    last_frame = SDL_GetPerformanceCounter();
}

void host_present(void) {
    pump();
    if (quit) { rt_logf("quit\n"); exit(0); }
    if (menu_open) menu_loop();
    if (quit) { rt_logf("quit\n"); exit(0); }
    int sync = want_vsync();
    if (sync != vsync_on) { SDL_SetRenderVSync(ren, sync ? 1 : 0); vsync_on = sync; }
    show();
    update_title();
    frame_no++;
    test_t60 += 60.0 / PRESENT_FPS;
    if (test_frames) {   /* RUGRATS_STATE=save<slot>@<t60>,load<slot>@<t60>,...: scripted quick saves/loads (tests) */
        static char ops[16][8]; static int at[16], slot[16], nops = -1;
        if (nops < 0) {
            nops = 0;
            const char *e = getenv("RUGRATS_STATE");
            while (e && *e && nops < 16) {
                char op[8] = ""; int sl = 1, t = 0, used = 0;
                if (sscanf(e, "%4[a-z]%d@%d%n", op, &sl, &t, &used) < 3 || !used) break;
                snprintf(ops[nops], sizeof ops[nops], "%s", op); slot[nops] = sl; at[nops] = t; nops++;
                e += used;
                if (*e == ',') e++;
            }
        }
        for (int i = 0; i < nops; i++)
            if (at[i] >= 0 && test_t60 >= at[i]) {
                rt_logf("test: %s slot %d at test frame %.0f\n", ops[i], slot[i], test_t60);
                state_request(!strcmp(ops[i], "save"), slot[i]);
                at[i] = -1;
            }
    }
    if (test_frames) touch_script();
    if (test_frames) {
        static int shot_from = -1;   /* RUGRATS_SHOTFROM=<frame>: no shots before that frame */
        if (shot_from < 0) { const char *e = getenv("RUGRATS_SHOTFROM"); shot_from = e ? atoi(e) : 0; }
        if (frame_no % test_every == 0 && frame_no >= shot_from) {
            char p[1200];
            snprintf(p, sizeof p, "%s" SEP "shots", base_dir);
            SDL_CreateDirectory(p);
            snprintf(p, sizeof p, "%s" SEP "shots" SEP "f%05d.bmp", base_dir, frame_no);
            write_bmp(p);
            if (getenv("RUGRATS_SHOTHR")) {   /* debug: the whole hi-res VRAM too (hNNNNN.bmp, 15-bit, native size) */
                const uint16_t *hv = gpu_vram_hr();
                const int s = gpu_scale(), hw = 1024 * s;
                SDL_Surface *o = SDL_CreateSurface(1024, 512, SDL_PIXELFORMAT_XRGB8888);
                if (o && hv) {
                    for (int y = 0; y < 512; y++)
                        for (int x = 0; x < 1024; x++) {
                            uint16_t px = hv[(size_t)y * s * hw + (size_t)x * s];
                            ((uint32_t *)((uint8_t *)o->pixels + y * o->pitch))[x] =
                                ((px & 31u) << 19) | (((px >> 5) & 31u) << 11) | (((px >> 10) & 31u) << 3);
                        }
                    snprintf(p, sizeof p, "%s" SEP "shots" SEP "h%05d.bmp", base_dir, frame_no);
                    SDL_SaveBMP(o, p);
                }
                if (o) SDL_DestroySurface(o);
            }
        }
        if (frame_no >= test_frames) { rt_logf("test done at frame %d\n", frame_no); exit(0); }
        if (!test_paced) return;
    }
    /* pace to opt.fps (NTSC 59.94 Hz scaled the same way) unless fast-forward (Tab held) or VSync paced it */
    const bool *ks = SDL_GetKeyboardState(NULL);
    if (sync) {
        last_frame = SDL_GetPerformanceCounter();
    } else if (!(has_focus() && ks[SDL_SCANCODE_TAB])) {
        uint64_t target = last_frame + pf * 1001 / ((uint64_t)PRESENT_FPS * 1000), now;
        for (;;) {
            now = SDL_GetPerformanceCounter();
            if (now >= target) break;
            uint64_t left_ns = (target - now) * 1000000000ull / pf;
            if (left_ns > 2000000) SDL_DelayNS(left_ns - 1500000);   /* sleep most of it, spin the rest */
        }
        if (now - target > pf / 10) last_frame = now;   /* fell behind: resync */
        else last_frame = target;
    } else {
        last_frame = SDL_GetPerformanceCounter();
    }
}

/* ---- entry ---------------------------------------------------------------- */
static void load_config(void) {
    snprintf(ini_path, sizeof ini_path, "%s" SEP "rugrats.ini", base_dir);
    ini_open(ini_path);
    config_load();
    show_fps = ini_int("video", "fps_counter", 0) != 0;
    bind_load();
    touch_mode = ini_int("input", "touch", -1);
    { const char *e = getenv("RUGRATS_TOUCH"); if (e) touch_mode = atoi(e); }
#ifndef __ANDROID__
    if (touch_mode == 1) SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "1");   /* the mouse as a finger (testing) */
#endif
    touch_layout();
    state_slot = ini_int("game", "slot", 1);
    if (state_slot < 1 || state_slot > STATE_SLOTS) state_slot = 1;
    snprintf(opt.saves, sizeof opt.saves, "%s" SEP "saves", base_dir);
    SDL_CreateDirectory(opt.saves);
}

int main(int argc, char **argv) {
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD)) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
#ifdef __ANDROID__
    /* Android: SDL's base path is "./" (= "/", not writable). The app's own external folder
       (Android/data/<package>/files) needs no permission and is reachable over USB: rugrats.ini, the disc, saves,
       mods and the log live there; internal storage if there is no external one. */
    const char *bp = SDL_GetAndroidExternalStoragePath();
    if (!bp) bp = SDL_GetAndroidInternalStoragePath();
    if (bp) SDL_CreateDirectory(bp);
#else
    const char *bp = SDL_GetBasePath();   /* ends with a separator */
#endif
    snprintf(base_dir, sizeof base_dir, "%s", bp ? bp : "." SEP);
    size_t bl = strlen(base_dir);
    if (bl > 1 && (base_dir[bl - 1] == '/' || base_dir[bl - 1] == '\\')) base_dir[bl - 1] = 0;
    plat_set_app_dir(base_dir);   /* texture dump folder etc. (Android has no exe folder) */
    char logp[1100];
    snprintf(logp, sizeof logp, "%s" SEP "rugrats.log", base_dir);
    rt_log = fopen(logp, "w");
    load_config();
    mods_init(base_dir, ini_path);
    config_env();
    {
        const char *t = getenv("RUGRATS_TEST");
        if (t && sscanf(t, "%d,%d", &test_frames, &test_every) >= 1 && test_every <= 0) test_every = 60;
        test_paced = getenv("RUGRATS_PACED") != NULL;
    }
#ifndef PLAT_SDLGPU
    if (opt.renderer) { rt_logf("gpu: this build has no GPU renderer, using the CPU renderer (build.py --sdlgpu)\n"); opt.renderer = 0; }
#endif
    if (argc > 1) snprintf(opt.disc, sizeof opt.disc, "%s", argv[1]);
#ifdef __ANDROID__
    if (!opt.disc[0]) {   /* no disc= yet: the first .bin copied into the app folder */
        int n = 0;
        char **g = SDL_GlobDirectory(base_dir, "*.bin", SDL_GLOB_CASEINSENSITIVE, &n);
        if (g && n > 0) snprintf(opt.disc, sizeof opt.disc, "%s" SEP "%s", base_dir, g[0]);
        SDL_free(g);
        if (opt.disc[0]) rt_logf("disc: %s (found in the app folder)\n", opt.disc);
    }
#endif
    if (!opt.disc[0]) {
#ifdef __ANDROID__
        char m[1300];
        snprintf(m, sizeof m, "Copy your Rugrats (USA) .bin file into %s, then start the game again.", base_dir);
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Rugrats", m, NULL);
#else
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Rugrats", "Set disc= in rugrats.ini to your Rugrats (USA) .bin file.", NULL);
#endif
        return 1;
    }
    host_init();
    gpu_init();
    gpu_set_scale(opt.internal);
    opt.internal = gpu_scale();
    dma_init();
    spu_init();
    cd_init(opt.disc);
    { void mods_disc_init(void); mods_disc_init(); }
    { void mods_tex_init(int); mods_tex_init(opt.tex_dump); }
    bios_init();
    { void discord_start(void); discord_start(); }   /* a stub off Windows */
    rt_boot();
    return 0;
}
