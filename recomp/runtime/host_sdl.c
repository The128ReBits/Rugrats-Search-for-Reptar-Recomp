/* SDL3 platform layer (build.py --host sdl): window, presentation, keyboard + gamepads, audio, frame pacing and the
   test mode, with no Windows calls, as the first step toward Linux / macOS / Android builds. host_win32.c stays the
   default Windows host. Not here yet (2026-12-13): the F1 menu and its Control Bindings editor, the on-screen fps
   counter and save messages (shown in the window title instead), the D3D11 renderer (builds with --sdlgpu have the
   SDL_GPU renderer, gpu_sdl.c, drawn straight to the window; others the CPU renderer only), the automatic frame-rate limiter, bench mode and most RUGRATS_* test scripts (RUGRATS_TEST, _INPUT, _SCRIPT, _STATE,
   _TESTBTN, _SHOTFROM and _PACED work). */
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include "sdl34.h"   /* SDL 3.4 names when built against older SDL3 headers (Linux) */
#include "ra.h"      /* RetroAchievements: login page, unlock toast */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "hw.h"
#include "savestate.h"
#include "host_common.h"
#include "plat.h"
#ifdef __ANDROID__
#include <dlfcn.h>
#include <unistd.h>
#endif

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
static int gdev_clamp = 1;   /* the device has depth clamping (gpu_sdl.c draws with depth clip off); Mali GPUs lack it */
void *host_gpu_device(void) { return gdev; }
int host_gpu_depth_clamp(void) { return gdev_clamp; }
/* the GPU device: renderer features only (no clip distance, indirect first instance or sampler anisotropy: unused,
   and each one SDL asks for makes it refuse GPUs without it); depth clamping when the GPU has it */
static SDL_GPUDevice *gpu_device(SDL_GPUShaderFormat sf, bool dbg, const char *name) {
    SDL_GPUDevice *d = NULL;
    for (int clamp = 1; clamp >= 0 && !d; clamp--) {
        SDL_PropertiesID p = SDL_CreateProperties();
        SDL_SetBooleanProperty(p, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_SPIRV_BOOLEAN, (sf & SDL_GPU_SHADERFORMAT_SPIRV) != 0);
        SDL_SetBooleanProperty(p, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_DXIL_BOOLEAN, (sf & SDL_GPU_SHADERFORMAT_DXIL) != 0);
        SDL_SetBooleanProperty(p, SDL_PROP_GPU_DEVICE_CREATE_DEBUGMODE_BOOLEAN, dbg);
        if (name) SDL_SetStringProperty(p, SDL_PROP_GPU_DEVICE_CREATE_NAME_STRING, name);
        SDL_SetBooleanProperty(p, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_CLIP_DISTANCE_BOOLEAN, false);
        SDL_SetBooleanProperty(p, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_INDIRECT_DRAW_FIRST_INSTANCE_BOOLEAN, false);
        SDL_SetBooleanProperty(p, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_ANISOTROPY_BOOLEAN, false);
        SDL_SetBooleanProperty(p, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_DEPTH_CLAMPING_BOOLEAN, clamp != 0);
        d = SDL_CreateGPUDeviceWithProperties(p);
        SDL_DestroyProperties(p);
        if (d) { gdev_clamp = clamp; if (!clamp) rt_logf("gpu: no depth clamping on this GPU: depth clamped per vertex\n"); }
    }
    return d;
}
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
   back on the next touch; off on the desktop) | 1 always (on the desktop the mouse acts as one finger) | 0 off |
   2 hidden (works as always, nothing drawn). Android: the gamepad button at the top right of the pause menu's main
   page cycles Off / On (-1) / Hidden and saves it. [input] touch_float = 1 (the stick button at the top left of that
   page; env RUGRATS_TOUCHFLOAT): the sticks are not drawn at rest and appear under the thumb wherever it lands.
   Left half: a floating stick (it centres where the thumb lands) that acts like a gamepad's left stick: host_lstick
   (the game's analog walk) + the d-pad bits. Right half off the buttons: a second floating stick = the right stick
   (host_rstick: the camera), its rest ring left of the face buttons. Right: the four face buttons (a thumb between
   two presses both).
   Top corners: L2 L1 / R2 R1. Bottom middle: SELECT START. Sizes scale with the window height (u). Buttons are
   bound straight to the PS1 buttons (not through [bindings]). */
enum { TF_MAX = 10 };
static struct { SDL_FingerID id; float x, y, x0, y0; int on, stick; } tfing[TF_MAX];   /* x, y in pixels */
static int touch_mode = -1, touch_float, pad_used, tw = 1280, th = 720;
typedef struct { int a; float x, y, w, h; int round; const char *label; } TouchBtn;   /* a = bind_def index */
enum { TB_N = 10 };
static TouchBtn tbtn[TB_N];
static float t_u, t_sx[3], t_sy[3], t_sr;   /* unit, stick rest centres ([1] left, [2] right) and radius */
static float sa_l, sa_t, sa_r = 1280, sa_b = 720;   /* safe area in pixels (outside: camera cutouts, rounded corners) */
static float t_cap;   /* largest unit in pixels (Android: about 3 inches, so tablets get phone-sized controls); 0 = none */

static int touch_visible(void) {   /* the pad takes touches (hidden mode: without being drawn) */
    if (touch_mode == 0) return 0;
    if (touch_mode == 1 || touch_mode == 2) return 1;
#ifdef __ANDROID__
    return !pad_used;
#else
    return 0;
#endif
}

/* everything sized by the unit u (the safe area's height, at most half its width and at most t_cap) and anchored to
   the safe area's corners and edges: any screen shape or size, cutouts left free */
static void touch_layout(void) {
    const float L = sa_l, T = sa_t, R = sa_r, B = sa_b, cx = (L + R) / 2;
    float u = B - T;
    if (u > (R - L) * 0.5f) u = (R - L) * 0.5f;
    if (t_cap > 0 && u > t_cap) u = t_cap;
    t_u = u;
    t_sr = 0.15f * u;
    t_sx[1] = L + 0.26f * u;
    t_sy[1] = B - 0.27f * u;
    t_sx[2] = R - 0.64f * u;
    t_sy[2] = B - 0.20f * u;
    float fx = R - 0.26f * u, fy = B - 0.30f * u, o = 0.12f * u, r = 0.068f * u;
    const float sw = 0.22f * u, sh = 0.085f * u, m = 0.03f * u;
    TouchBtn b[TB_N] = {   /* bind_def: 4 cross, 5 circle, 6 square, 7 triangle, 8 l1, 9 r1, 10 l2, 11 r2, 12 start, 13 select */
        { 7, fx, fy - o, r, r, 1, NULL }, { 4, fx, fy + o, r, r, 1, NULL },
        { 6, fx - o, fy, r, r, 1, NULL }, { 5, fx + o, fy, r, r, 1, NULL },
        { 10, L + m + sw / 2, T + m + sh / 2, sw / 2, sh / 2, 0, "L2" }, { 8, L + m + sw / 2, T + 2 * m + sh * 1.5f, sw / 2, sh / 2, 0, "L1" },
        { 11, R - m - sw / 2, T + m + sh / 2, sw / 2, sh / 2, 0, "R2" }, { 9, R - m - sw / 2, T + 2 * m + sh * 1.5f, sw / 2, sh / 2, 0, "R1" },
        { 13, cx - 0.13f * u, B - 0.06f * u, 0.10f * u, 0.035f * u, 0, "SELECT" },
        { 12, cx + 0.13f * u, B - 0.06f * u, 0.10f * u, 0.035f * u, 0, "START" },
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
/* Opened by the small MENU button at the top centre (touch pad shown), F1, Android back, or a gamepad's Guide / L3+R3.
   The game is paused while it is open (menu_loop: host_present does not return). Main page: Resume, Save state,
   Load state, the slot, Settings (and Quit on the desktop). Settings has the F1 menu's pages, built from the same
   rows (menu_items.h, shared with host_win32.c): each change applies at once and is written to rugrats.ini
   (ini_set; tests only with RUGRATS_MENU_SAVE, as on Windows). The Game/Input page leads to Mods and Control
   Bindings, the Debug page to Level Select. Touch: tap a row (on a setting: left third = previous value, else next);
   drag to scroll; the hint under the list explains the last row touched. Keys / d-pad: up / down, left / right
   change, Enter / Cross picks, Esc / Circle / F1 back. The mouse acts as a finger on the desktop. */
static int menu_open, menu_page, menu_tab, menu_sel = -1, menu_kb;   /* menu_kb: keys / d-pad in use (selection shown) */
static uint64_t menu_opened;
static float menu_scroll;
static struct { int down, moved; float x0, y0, s0; } mtouch;
enum { MP_MAIN, MP_TABS, MP_PAGE, MP_MODS, MP_BINDS, MP_LEVELS, MP_RA, MP_ACH };
#ifdef __ANDROID__
enum { MAIN_N = 5 };
#else
enum { MAIN_N = 6 };   /* + Quit */
#endif
static void say(const char *m);
static void update_title(void);
static void set_fullscreen(int on);
static void window_size(int *w, int *h);
static void menu_set_open(int on);
static void menu_go(int page);
int hooks_gameplay(void);
void hooks_level_request(int db);

/* host parts of the shared rows (menu_items.h lists them) */
static int want_fs;
static const char *const rend_names[] = { "CPU", "GPU" };
static void ap_window(void) {
#ifndef __ANDROID__
    if (!fullscreen) { int w, h; window_size(&w, &h); SDL_SetWindowSize(win, w, h); }
#endif
}
#ifndef __ANDROID__
static void ap_fs(void) { set_fullscreen(want_fs); opt.fullscreen = want_fs; }
#endif
static void ap_title(void) { update_title(); }
static void ap_res(void) { gpu_set_scale(opt.internal); opt.internal = gpu_scale(); }
static void show_vsync(int v, char *out, int n) {
    if (!v) snprintf(out, n, "Off");
    else if (display_hz > 0) snprintf(out, n, "On (%d Hz)", display_hz);
    else snprintf(out, n, "On");
}
static void ac_resume(void) { menu_set_open(0); }
static void ac_levels(void) { menu_go(MP_LEVELS); }
static void ac_mods(void) { menu_go(MP_MODS); }
static void ac_binds(void) { menu_go(MP_BINDS); }
static void ac_ra(void) { menu_go(MP_RA); }
static void ac_ach(void) { menu_go(MP_ACH); }
static void ac_qsave(void) { state_request(1, state_slot); menu_set_open(0); }
static void ac_qload(void) { state_request(0, state_slot); menu_set_open(0); }
static void ac_quit(void) { quit = 1; }
#ifdef __ANDROID__
#define MENU_NO_WINDOW
#define MENU_NO_DISCORD
#endif
#define MENU_WS_FILL   /* Widescreen: Off / 16:9 / Fill screen */
#define RA_LOGIN_PAGE  /* the RetroAchievements row leads to the login page (MP_RA) */
#include "menu_items.h"
#define MENU_N ((int)(sizeof menu_items / sizeof menu_items[0]))

static int menu_saves(void) { return !test_frames || getenv("RUGRATS_MENU_SAVE") != NULL; }   /* tests keep the ini */

/* one tab's rows (MP_PAGE) */
static int page_items[2 * MENU_N], page_n;   /* a page's rows: item index, or -1 - index for the heading row above it */
static void page_build(void) {
    page_n = 0;
    for (int i = 0; i < MENU_N; i++)
        if (menu_items[i].tab == menu_tab) {
            if (menu_items[i].section && page_n) page_items[page_n++] = -1 - i;   /* not above the first row: the title is */
            page_items[page_n++] = i;
        }
}
static int item_index(const MenuItem *it) {
    int i = 0;
    while (i < it->nvals && it->vals[i] != *it->val) i++;
    return i < it->nvals ? i : -1;
}
/* Renderer = GPU picked in a session started on the CPU renderer: there is no GPU device to switch to (made at
   start), so it is saved for the next launch and shown as "(restart)"; the CPU renderer goes on */
static int rend_next;
static void item_text(const MenuItem *it, char *o, int n) {
    if (it->val == &opt.renderer && rend_next) { snprintf(o, n, "%s (restart)", rend_names[1]); return; }
    int i = item_index(it);
    if (it->show) it->show(*it->val, o, n);
    else if (it->names && i >= 0) snprintf(o, n, "%s", it->names[i]);
    else snprintf(o, n, it->fmt ? it->fmt : "%d", *it->val);
}
static void item_step(MenuItem *it, int dir) {
    int old = *it->val, i = item_index(it);
    if (i < 0) {   /* a value from the ini that is not in the list: snap to the next listed one */
        i = 0;
        while (i < it->nvals - 1 && it->vals[i] < old) i++;
        if (dir > 0) dir = 0;
    }
    i = ((i + dir) % it->nvals + it->nvals) % it->nvals;
    *it->val = it->vals[i];
    int saved = *it->val;   /* what goes to the ini */
    if (it->val == &opt.renderer) {
        if (rend_next) { rend_next = 0; *it->val = old = 0; saved = 0; }   /* back to CPU: nothing to do */
        else if (*it->val && !gdev) {
            rend_next = 1;
            *it->val = old;
            say("The GPU renderer starts with the next launch");
        }
    }
    if (*it->val != old && it->apply) it->apply();
    if (it->key && menu_saves()) {
        char b[16];
        snprintf(b, sizeof b, "%d", saved);
        if (!ini_set(ini_path, it->sec, it->key, b)) rt_logf("menu: could not write %s\n", ini_path);
    }
}

/* Mods page: mods.c's list, a tap switches one (RAM patches apply at the next vblank); saved when the page closes */
static int mod_dirty;
/* Control Bindings page: one row per PS1 button with a key cell and a controller cell, then Reset. A tap on a cell
   waits for the key / button (any tap or Esc cancels); an action that had it gets this one's old one (swap). */
static const char *const pb_names[PB_N] = { "A / Cross", "B / Circle", "X / Square", "Y / Triangle", "LB / L1",
    "RB / R1", "LT / L2", "RT / R2", "Back / Share", "Start", "D-pad Up", "D-pad Down", "D-pad Left", "D-pad Right" };
static const char *const ba_names[BA_N] = { "Up", "Down", "Left", "Right", "Cross", "Circle", "Square", "Triangle",
    "L1", "R1", "L2", "R2", "Start", "Select" };
static int bnd_col, bnd_wait, bnd_dirty;   /* bnd_wait: 1 key, 2 controller button */
static const char *bnd_msg;
static int sc_to_vk(SDL_Scancode sc) {
    for (int vk = 1; vk < 255; vk++) if (vk_to_sc(vk) == sc) return vk;
    return 0;
}
static void bind_save(void) {
    if (!menu_saves()) return;
    for (int a = 0; a < BA_N; a++) {
        char k[32], v[16];
        snprintf(k, sizeof k, "key_%s", bind_def[a].ini);
        snprintf(v, sizeof v, "%d", sc_to_vk(bind_key[a]));
        ini_set(ini_path, "bindings", k, v);
        snprintf(k, sizeof k, "pad_%s", bind_def[a].ini);
        ini_set(ini_path, "bindings", k, pb_ini[bind_pad[a]]);
    }
}
static void bind_key_got(SDL_Scancode sc) {
    int vk = sc_to_vk(sc);
    if (!vk || vk == 'J' || vk == 'L' || vk == 'I' || vk == 'K') { bnd_msg = "That key can't be bound (J/L/I/K = camera). Try another."; return; }
    int a = menu_sel - 1;
    for (int o = 0; o < BA_N; o++) if (o != a && bind_key[o] == sc) bind_key[o] = bind_key[a];
    bind_key[a] = sc;
    bnd_wait = 0; bnd_dirty = 1; bnd_msg = NULL;
}
static void bind_pad_got(int pb) {
    int a = menu_sel - 1;
    for (int o = 0; o < BA_N; o++) if (o != a && bind_pad[o] == pb) bind_pad[o] = bind_pad[a];
    bind_pad[a] = pb;
    bnd_wait = 0; bnd_dirty = 1; bnd_msg = NULL;
}

/* Level Select page (lvl_list in menu_items.h) */
static const char *lvl_err;
static void ascii_fold(char *o, size_t n, const char *s);

/* RetroAchievements login page (MP_RA): user name and password typed with the system keyboard (SDL text input:
   Android's on-screen keyboard), Log in / Log out. The password lives here only until Log in (or leaving the
   page), then it is wiped; ra.c sends it to RetroAchievements and keeps the token it gets back. */
enum { RA_USER_MAX = 64, RA_PASS_MAX = 128 };
static char ra_in_user[RA_USER_MAX + 1], ra_in_pass[RA_PASS_MAX + 1];
static int ra_edit;   /* 0 none, 1 user name, 2 password */
static void ra_edit_start(int f) {   /* phone keyboard: no capitals, no autocorrect (a password is typed as is) */
    ra_edit = f;
    SDL_PropertiesID p = SDL_CreateProperties();
    SDL_SetNumberProperty(p, SDL_PROP_TEXTINPUT_TYPE_NUMBER, f == 1 ? SDL_TEXTINPUT_TYPE_TEXT_USERNAME : SDL_TEXTINPUT_TYPE_TEXT_PASSWORD_HIDDEN);
    SDL_SetNumberProperty(p, SDL_PROP_TEXTINPUT_CAPITALIZATION_NUMBER, SDL_CAPITALIZE_NONE);
    SDL_SetBooleanProperty(p, SDL_PROP_TEXTINPUT_AUTOCORRECT_BOOLEAN, false);
    SDL_StartTextInputWithProperties(win, p);
    SDL_DestroyProperties(p);
}
static void ra_field_text(int i, char *v, size_t n) {   /* a field's shown value: the user name, the password as stars */
    const char *cur = ra_edit == i && (SDL_GetTicks() / 500) % 2 ? "_" : "";
    if (i == 1) { snprintf(v, n, "%s%s", ra_in_user[0] || ra_edit == 1 ? ra_in_user : "(tap to type)", cur); return; }
    size_t k = strlen(ra_in_pass);
    if (k > 40) k = 40;
    if (k + 2 > n) k = n - 2;
    for (size_t j = 0; j < k; j++) v[j] = '*';
    v[k] = 0;
    if (!k && ra_edit != 2) snprintf(v, n, "(tap to type)");
    strcat(v, cur);
}
static void ra_edit_stop(int wipe) {
    if (ra_edit) SDL_StopTextInput(win);
    ra_edit = 0;
    if (wipe) SDL_memset(ra_in_pass, 0, sizeof ra_in_pass);
}
static void ra_text(const char *t) {   /* SDL_EVENT_TEXT_INPUT */
    char *f = ra_edit == 1 ? ra_in_user : ra_in_pass;
    size_t cap = ra_edit == 1 ? RA_USER_MAX : RA_PASS_MAX, n = strlen(f);
    for (; *t && n < cap; t++) if ((unsigned char)*t >= 32 && *t != 127) f[n++] = *t;
    f[n] = 0;
}
static void ra_backspace(void) {
    char *f = ra_edit == 1 ? ra_in_user : ra_in_pass;
    size_t n = strlen(f);
    while (n > 0 && ((unsigned char)f[n - 1] & 0xC0) == 0x80) n--;   /* a whole UTF-8 character */
    if (n > 0) n--;
    f[n] = 0;
}
static void ra_do_login(void) {
    ra_edit_stop(0);
    ra_login_password(ra_in_user, ra_in_pass);
    SDL_memset(ra_in_pass, 0, sizeof ra_in_pass);
}

static void menu_leave_page(void) {   /* saves what a page keeps until it closes */
    if (menu_page == MP_MODS && mod_dirty) { if (menu_saves()) mods_save(); mod_dirty = 0; update_title(); }
    if (menu_page == MP_BINDS && bnd_dirty) { bind_save(); bnd_dirty = 0; }
    bnd_wait = 0; bnd_msg = NULL; lvl_err = NULL;
    ra_edit_stop(1);
}
static void menu_go(int page) {
    menu_leave_page();
    menu_page = page;
    menu_scroll = 0;
    menu_sel = menu_kb ? 0 : -1;   /* keys / d-pad: the selection goes to the first row */
    if (page == MP_PAGE) page_build();
    if (page == MP_RA && !ra_in_user[0]) ra_user(ra_in_user, sizeof ra_in_user);
    if (test_frames) rt_logf("menu: page %d tab %d at frame %d\n", page, menu_tab, frame_no);
    if (page == MP_LEVELS && menu_sel >= 0)
        for (int i = 0; i < LVL_N; i++) if (lvl_list[i].db == hooks_level) menu_sel = 1 + i;
}
static void menu_back(void) {
    int p = menu_page, tab = menu_tab;
    if (p == MP_MAIN) { menu_set_open(0); return; }
    int sel = menu_sel;
    if (p == MP_TABS) menu_go(MP_MAIN);
    else if (p == MP_PAGE) menu_go(MP_TABS);
    else { menu_tab = p == MP_LEVELS ? T_DEBUG : T_GAME; menu_go(MP_PAGE); }
    if (menu_kb && sel >= 0) {   /* back on the row that led here */
        if (p == MP_TABS) menu_sel = 4;
        else if (p == MP_PAGE) menu_sel = 1 + tab;
        else for (int i = 0; i < page_n; i++)
            if (page_items[i] >= 0 && menu_items[page_items[i]].apply == (p == MP_MODS ? ac_mods : p == MP_BINDS ? ac_binds : p == MP_RA ? ac_ra : p == MP_ACH ? ac_ach : ac_levels)) menu_sel = 1 + i;
    }
}
static int menu_rows(void) {
    switch (menu_page) {
    case MP_MAIN: return MAIN_N;
    case MP_TABS: return 1 + T_COUNT;
    case MP_PAGE: return 1 + page_n;
    case MP_MODS: return 1 + mods_count();
    case MP_BINDS: return 1 + BA_N + 1;
    case MP_RA: return 5;
    case MP_ACH: { const RaAch *a; char h[8]; int k = ra_list(&a, h, sizeof h); return 1 + (k > 0 ? k : 0); }
    default: return 1 + LVL_N;
    }
}
static const char *menu_title(void) {
    switch (menu_page) {
    case MP_MAIN: return "Paused";
    case MP_TABS: return "Settings";
    case MP_PAGE: return tab_names[menu_tab];
    case MP_MODS: return "Mods";
    case MP_BINDS: return "Control Bindings";
    case MP_RA: return "RetroAchievements";
    case MP_ACH: {
        static char t[48];
        const RaAch *a;
        char h[8];
        int k = ra_list(&a, h, sizeof h), u = 0;
        for (int i = 0; i < k; i++) u += a[i].unlocked;
        if (k > 0) snprintf(t, sizeof t, "Achievements %d/%d", u, k);
        else snprintf(t, sizeof t, "Achievements");
        return t;
    }
    default: return "Level Select";
    }
}
/* the explanation under the list: the selected row's (else the page's) */
static const char *menu_hint(void) {
    static char b[600];
    int r = menu_sel;
    switch (menu_page) {
    case MP_MAIN: {
        static const char *const h[] = { "Back to the game.", "Save the game right here (during gameplay). Keyboard: F5.",
            "Go back to the save in this slot. Keyboard: F7.", "Slot for save / load state. Keyboard: F6 next slot.",
            "All the options of the F1 menu.", "Close Rugrats." };
        return r >= 0 && r < MAIN_N ? h[r] : "";
    }
    case MP_TABS: return "Changes apply at once and are saved to rugrats.ini.";
    case MP_PAGE: return r >= 1 && r <= page_n && page_items[r - 1] >= 0 ? menu_items[page_items[r - 1]].hint : "";
    case MP_MODS:
        if (!mods_count()) return "No mods installed. Add mods with the launcher, or put them in the mods folder (MODDING.md).";
        if (r < 1) return "Tap a mod to turn it on or off. Cheats and RAM patches take effect right away.";
        snprintf(b, sizeof b, "%s%s%s%s%s", mods_error(r - 1) ? mods_error(r - 1) : "", mods_error(r - 1) ? "   " : "",
                 mods_author(r - 1)[0] ? "by " : "", mods_author(r - 1), mods_author(r - 1)[0] ? "   " : "");
        snprintf(b + strlen(b), sizeof b - strlen(b), "%s", mods_desc(r - 1));
        return b;
    case MP_BINDS:
        if (bnd_msg) return bnd_msg;
        if (bnd_wait == 1) return "Press a key... (Esc or a tap cancels)";
        if (bnd_wait == 2) return "Press a controller button... (Guide / L3 / R3 or a tap cancels)";
        return "Tap a key or controller cell, then press the new key or button. An action that had it gets the old one.";
    case MP_ACH: {   /* the selected achievement's description, else the totals */
        const RaAch *a;
        char head[160];
        int k = ra_list(&a, head, sizeof head);
        if (k <= 0 || r < 1 || r > k) {
            snprintf(b, sizeof b, "%s%s", head, k == 0 ? "   This set has no achievements." :
                     k > 0 ? "   Tap an achievement (or select it) to read what it asks for." : "");
            return b;
        }
        const RaAch *x = &a[r - 1];
        char d[400];
        ascii_fold(d, sizeof d, x->desc);
        snprintf(b, sizeof b, "%s   %s%s", d, x->unlocked ? (x->when[0] ? "Earned " : "Earned") : x->progress[0] ? "Progress " : "Not earned yet",
                 x->unlocked ? x->when : x->progress);
        return b;
    }
    case MP_RA: {
        char st[96];
        ra_status(st, sizeof st);
        snprintf(b, sizeof b, "Status: %s.   %s", st,
                 ra_edit ? "Type, then Enter (or tap the row again) when done." :
                 r == 2 ? "Your password goes to RetroAchievements only and is never saved: the game keeps a login token." :
                 r == 4 ? "Log out: forgets the token and turns achievements off." :
                 "Casual mode only. Tap a field to type (your RetroAchievements account), then Log in.   "
                 "Powered by RetroAchievements (retroachievements.org)");
        return b;
    }
    default:
        return lvl_err ? lvl_err : "Jump to any level during gameplay. The level you leave is not saved.";
    }
}

/* panel and row geometry: title row, the list (rows rh high, scrolled), then the hint (HINT_LINES lines) */
enum { HINT_LINES = 5 };
static float hint_scale(float rh) { float s = SDL_roundf(rh * 0.22f / 8); return s < 1 ? 1 : s; }
static void menu_geom(float *px, float *py, float *pw, float *ph, float *rh, float *ly, float *lb) {
    float u = t_u > 0 ? t_u : (float)th;
    const float sw = sa_r - sa_l, sh = sa_b - sa_t;   /* centred in the safe area */
    *rh = 0.105f * u;
    *pw = sw * 0.92f < 1.3f * u ? sw * 0.92f : 1.3f * u;
    *px = sa_l + (sw - *pw) / 2;
    float hh = HINT_LINES * 10 * hint_scale(*rh) + *rh * 0.3f;
    float want = *rh * 1.3f + *rh * menu_rows() + hh;
    *ph = want < sh * 0.94f ? want : sh * 0.94f;
    *py = sa_t + (sh - *ph) / 2;
    *ly = *py + *rh * 1.2f;
    *lb = *py + *ph - hh;
}
static float menu_max_scroll(void) {
    float px, py, pw, ph, rh, ly, lb;
    menu_geom(&px, &py, &pw, &ph, &rh, &ly, &lb);
    float m = menu_rows() * rh - (lb - ly);
    return m > 0 ? m : 0;
}
/* Android, main page: the square gamepad button at the panel's top right (in the title row): cycles the on-screen
   controls Off -> On -> Hidden -> Off ([input] touch 0 / -1 / 2) */
#ifdef __ANDROID__
enum { TOUCH_TOGGLE = 1 };
#else
enum { TOUCH_TOGGLE = 0 };
#endif
static void touch_tog_geom(float *x, float *y, float *hs) {
    float px, py, pw, ph, rh, ly, lb;
    menu_geom(&px, &py, &pw, &ph, &rh, &ly, &lb);
    *hs = rh * 0.42f;
    *x = px + pw - rh * 0.3f - *hs;
    *y = py + rh * 0.6f;
}
static int touch_tog_hit(float x, float y) {
    if (!TOUCH_TOGGLE || menu_page != MP_MAIN) return 0;
    float bx, by, hs;
    touch_tog_geom(&bx, &by, &hs);
    return fabsf(x - bx) <= hs * 1.25f && fabsf(y - by) <= hs * 1.25f;
}
static void touch_cycle(void) {
    touch_mode = touch_mode == 0 ? -1 : touch_mode == 2 ? 0 : 2;   /* 1 (always) counts as On */
    pad_used = 0;
    if (menu_saves()) { char b[8]; snprintf(b, sizeof b, "%d", touch_mode); ini_set(ini_path, "input", "touch", b); }
    say(touch_mode == 0 ? "On-screen controls: Off" : touch_mode == 2 ? "On-screen controls: On, hidden" : "On-screen controls: On");
}
/* Android, main page: the square stick button at the panel's top left (opposite the gamepad button): sticks fixed
   (drawn at their rest place) <-> under the thumb ([input] touch_float 0 / 1) */
static void touch_float_geom(float *x, float *y, float *hs) {
    float px, py, pw, ph, rh, ly, lb;
    menu_geom(&px, &py, &pw, &ph, &rh, &ly, &lb);
    *hs = rh * 0.42f;
    *x = px + rh * 0.3f + *hs;
    *y = py + rh * 0.6f;
}
static int touch_float_hit(float x, float y) {
    if (!TOUCH_TOGGLE || menu_page != MP_MAIN) return 0;
    float bx, by, hs;
    touch_float_geom(&bx, &by, &hs);
    return fabsf(x - bx) <= hs * 1.25f && fabsf(y - by) <= hs * 1.25f;
}
static void touch_float_toggle(void) {
    touch_float = !touch_float;
    if (menu_saves()) ini_set(ini_path, "input", "touch_float", touch_float ? "1" : "0");
    say(touch_float ? "Sticks: appear under your thumb" : "Sticks: fixed place");
}
static void menu_set_open(int on) {
    if (on == menu_open) return;
    if (!on) menu_leave_page();
    menu_open = on;
    menu_page = MP_MAIN;
    menu_scroll = 0;
    mtouch.down = 0;
    for (int i = 0; i < TF_MAX; i++) tfing[i].on = 0;   /* nothing held from before / during the menu */
    if (on) { want_fs = fullscreen; dbg_sync(); menu_sel = -1; menu_kb = 0; menu_opened = SDL_GetTicks(); }
    else pad_block = 1;
}
static void slot_text(char *o, int n) { show_slot(state_slot, o, n); }

/* row r activated: d = -1 previous / +1 next value (settings), 0 = pick; x01 = where across the row (touch, 0..1;
   -1 = keys), for the bindings' two cells */
static void menu_do(int r, int d, float x01) {
    switch (menu_page) {
    case MP_MAIN:
        switch (r) {
        case 0: menu_set_open(0); break;
        case 1: if (!d) ac_qsave(); break;
        case 2:
            if (d) break;
            if (!state_slot_exists(state_slot)) { say("That slot is empty"); break; }
            ac_qload(); break;
        case 3: {
            state_slot = (state_slot - 1 + (d < 0 ? STATE_SLOTS - 1 : 1)) % STATE_SLOTS + 1;
            char b[8];
            snprintf(b, sizeof b, "%d", state_slot);
            if (menu_saves()) ini_set(ini_path, "game", "slot", b);
            break;
        }
        case 4: if (!d) menu_go(MP_TABS); break;
        case 5: if (!d) ac_quit(); break;
        }
        return;
    case MP_TABS:
        if (d) return;
        if (r == 0) { menu_back(); return; }
        menu_tab = r - 1;
        menu_go(MP_PAGE);
        return;
    default: break;
    }
    if (r == 0) { if (!d) menu_back(); return; }
    if (menu_page == MP_PAGE) {
        if (page_items[r - 1] < 0) return;   /* a heading */
        MenuItem *it = &menu_items[page_items[r - 1]];
        if (it->kind == MI_ACTION) { if (!d && it->apply) it->apply(); }
        else item_step(it, d ? d : 1);
    } else if (menu_page == MP_RA) {
        if (d) return;
        if (r == 1 || r == 2) { if (ra_edit == r) ra_edit_stop(0); else { ra_edit_stop(0); ra_edit_start(r); } }
        else if (r == 3) ra_do_login();
        else if (r == 4) { ra_edit_stop(1); ra_logout(); }
    } else if (menu_page == MP_ACH) {
        /* nothing to do: the row's description shows in the hint */
    } else if (menu_page == MP_MODS) {
        if (mods_toggle(r - 1)) { mod_dirty = 1; update_title(); }
    } else if (menu_page == MP_BINDS) {
        bnd_msg = NULL;
        if (bnd_wait) { bnd_wait = 0; return; }
        if (r == BA_N + 1) {
            if (d) return;
            for (int a = 0; a < BA_N; a++) { bind_key[a] = vk_to_sc(bind_def[a].vk); bind_pad[a] = bind_def[a].pad; }
            bnd_dirty = 1;
            bnd_msg = "All keys and buttons are back to the defaults.";
            return;
        }
        if (d) { bnd_col = d > 0; return; }
        if (x01 >= 0) { if (x01 < 0.34f) return; bnd_col = x01 >= 0.67f; }
        bnd_wait = bnd_col ? 2 : 1;
    } else {   /* levels */
        if (d) return;
        if (!hooks_gameplay()) { lvl_err = "Start or load a game first (works during gameplay only)."; return; }
        hooks_level_request(lvl_list[r - 1].db);
        char m[96];
        snprintf(m, sizeof m, "Going to %s", lvl_list[r - 1].name);
        say(m);
        menu_set_open(0);
    }
}
/* a finger (or the mouse) in the menu: 0 down, 1 move, 2 up */
static void menu_touch(int what, float x, float y) {
    float px, py, pw, ph, rh, ly, lb;
    menu_geom(&px, &py, &pw, &ph, &rh, &ly, &lb);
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
    if (menu_page == MP_BINDS && bnd_wait) { bnd_wait = 0; return; }   /* a tap cancels the wait */
    if (touch_tog_hit(x, y)) { touch_cycle(); return; }
    if (touch_float_hit(x, y)) { touch_float_toggle(); return; }
    if (x < px || x > px + pw || y < py || y > py + ph) { menu_back(); return; }   /* outside the panel */
    if (y < ly || y >= lb) return;
    int r = (int)((y - ly + menu_scroll) / rh);
    if (r < 0 || r >= menu_rows()) return;
    menu_sel = r;   /* touch: the row's hint shows, no highlight (menu_kb 0) */
    menu_kb = 0;
    int choice = (menu_page == MP_MAIN && r == 3) ||
                 (menu_page == MP_PAGE && r > 0 && page_items[r - 1] >= 0 && menu_items[page_items[r - 1]].kind == MI_CHOICE);
    menu_do(r, choice ? (x < px + pw / 3 ? -1 : 1) : 0, (x - px) / pw);
}
/* keys and the d-pad: 0 up, 1 down, 2 left, 3 right, 4 pick, 5 back */
static void menu_nav(int k) {
    int n = menu_rows();
    if (menu_page == MP_BINDS && bnd_wait) { if (k == 5) bnd_wait = 0; return; }
    if (!menu_kb || menu_sel < 0 || menu_sel >= n) { menu_kb = 1; if (menu_sel < 0 || menu_sel >= n) menu_sel = 0; if (k != 5) k = -1; }   /* first key: show the selection */
    else if (k == 0 || k == 1) {   /* headings are not rows to stop on */
        do menu_sel = (menu_sel + (k ? 1 : n - 1)) % n;
        while (menu_page == MP_PAGE && menu_sel > 0 && page_items[menu_sel - 1] < 0);
    }
    if (k == 2 || k == 3) {
        int choice = (menu_page == MP_MAIN && menu_sel == 3) || menu_page == MP_BINDS ||
                     (menu_page == MP_PAGE && menu_sel > 0 && page_items[menu_sel - 1] >= 0 &&
                      menu_items[page_items[menu_sel - 1]].kind == MI_CHOICE);
        if (choice) menu_do(menu_sel, k == 2 ? -1 : 1, -1);
    }
    if (k == 4) menu_do(menu_sel, 0, -1);
    if (k == 5) menu_back();
    if (menu_open && menu_sel >= 0) {   /* keep the selection in view */
        float px, py, pw, ph, rh, ly, lb;
        menu_geom(&px, &py, &pw, &ph, &rh, &ly, &lb);
        float top = menu_sel * rh, view = lb - ly;
        if (top < menu_scroll) menu_scroll = top;
        if (top + rh > menu_scroll + view) menu_scroll = top + rh - view;
    }
}
/* a controller button while the bindings wait for one (SDL button -> PB_*); -1 = not one we bind */
static int pb_from_sdl(int b) {
    switch (b) {
    case SDL_GAMEPAD_BUTTON_SOUTH: return PB_CROSS;      case SDL_GAMEPAD_BUTTON_EAST: return PB_CIRCLE;
    case SDL_GAMEPAD_BUTTON_WEST: return PB_SQUARE;      case SDL_GAMEPAD_BUTTON_NORTH: return PB_TRIANGLE;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return PB_L1; case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return PB_R1;
    case SDL_GAMEPAD_BUTTON_BACK: return PB_SELECT;      case SDL_GAMEPAD_BUTTON_START: return PB_START;
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return PB_UP;       case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return PB_DOWN;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return PB_LEFT;   case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return PB_RIGHT;
    }
    return -1;
}

/* the MENU button (top centre) */
static void menu_btn(float *x, float *y, float *hw, float *hh) {
    *x = (sa_l + sa_r) / 2; *y = sa_t + 0.055f * t_u; *hw = 0.075f * t_u; *hh = 0.035f * t_u;
}

static void touch_event(const SDL_Event *e) {
    const SDL_TouchFingerEvent *f = &e->tfinger;
    float x = f->x * tw, y = f->y * th;
    if (menu_open) {   /* the menu takes touches even with the pad off (its gamepad button turns it back on) */
        menu_touch(e->type == SDL_EVENT_FINGER_DOWN ? 0 : e->type == SDL_EVENT_FINGER_MOTION ? 1 : 2, x, y);
        return;
    }
    if (touch_mode == 0) return;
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
        if (s && !touch_float) {   /* near the rest place: centre there (a tap on the drawn stick is not a push) */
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
static void text_c(SDL_Renderer *r, float x, float y, float s, int align, const char *str, Uint8 cr, Uint8 cg, Uint8 cb, Uint8 a);
static void text(SDL_Renderer *r, float x, float y, float s, int align, const char *str, Uint8 a) {
    text_c(r, x, y, s, align, str, 255, 255, 255, a);
}
/* RetroAchievements text is UTF-8; the debug font has ASCII only: accents dropped (e acute -> e), dashes and quotes
   made plain, anything else '?' */
static void ascii_fold(char *o, size_t n, const char *s) {
    static const char lat1[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";   /* U+00C0..U+00FF */
    size_t k = 0;
    while (*s && k + 1 < n) {
        unsigned char c = (unsigned char)*s;
        uint32_t u;
        int len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
        if (len == 1) u = c;
        else {
            u = c & (0x3F >> (len - 1));
            for (int i = 1; i < len; i++) {
                if (((unsigned char)s[i] & 0xC0) != 0x80) { len = i; u = '?'; break; }
                u = u << 6 | ((unsigned char)s[i] & 0x3F);
            }
        }
        s += len;
        char ch = u < 0x80 ? (char)u : u >= 0xC0 && u <= 0xFF ? lat1[u - 0xC0] : (u >= 0x2010 && u <= 0x2015) ? '-' :
                  (u == 0x2018 || u == 0x2019) ? '\'' : (u == 0x201C || u == 0x201D) ? '"' : u == 0x2026 ? '.' : u == 0xA0 ? ' ' : '?';
        o[k++] = ch;
    }
    o[k] = 0;
}
static void text_c(SDL_Renderer *r, float x, float y, float s, int align, const char *str, Uint8 cr, Uint8 cg, Uint8 cb, Uint8 a) {
    float w = 8.0f * s * (float)strlen(str);
    x -= align < 0 ? 0 : align == 0 ? w / 2 : w;
    SDL_SetRenderScale(r, s, s);
    if (text_clip.w) {
        SDL_Rect c = { (int)(text_clip.x / s), (int)(text_clip.y / s), (int)(text_clip.w / s) + 1, (int)(text_clip.h / s) + 1 };
        SDL_SetRenderClipRect(r, &c);
    }
    SDL_SetRenderDrawColor(r, cr, cg, cb, a);
    SDL_RenderDebugText(r, x / s, y / s - 4, str);
    SDL_SetRenderScale(r, 1, 1);
    if (text_clip.w) SDL_SetRenderClipRect(r, &text_clip);
}
static float text_scale(float px) {   /* font scale for text about px pixels high */
    float s = SDL_roundf(px / 8);
    return s < 1 ? 1 : s;
}

/* hint text wrapped into at most HINT_LINES lines of w characters ("..." when it does not fit) */
static void hint_draw(SDL_Renderer *r, const char *h, float x, float y, float s, int w) {
    char line[256];
    for (int ln = 0; ln < HINT_LINES && *h; ln++) {
        while (*h == ' ') h++;
        int n = (int)strlen(h);
        if (n > w) {
            n = w;
            while (n > 0 && h[n] != ' ') n--;
            if (n == 0) n = w;
        }
        if (n > (int)sizeof line - 4) n = (int)sizeof line - 4;
        memcpy(line, h, n);
        line[n] = 0;
        if (ln == HINT_LINES - 1 && h[n]) { if (n > w - 3) line[w - 3] = 0; strcat(line, "..."); }
        text(r, x, y + ln * 10 * s + 5 * s, s, -1, line, 190);
        h += n;
    }
}

static const char *toast_text(void);
static uint64_t msg_said;   /* when say() last ran */
static SDL_Texture *ach_badge(SDL_Renderer *r, const RaAch *x);
static void fit_text(char *out, size_t n, const char *s, int chars);
static void menu_draw(SDL_Renderer *r) {
    float px, py, pw, ph, rh, ly, lb;
    menu_geom(&px, &py, &pw, &ph, &rh, &ly, &lb);
    const SDL_FColor dim = { 0, 0, 0, 0.6f }, panel = { 0.07f, 0.06f, 0.11f, 0.94f },
                     edge = { 0.545f, 0.361f, 0.965f, 1 }, row = { 1, 1, 1, 0.06f }, sel = { 0.545f, 0.361f, 0.965f, 0.45f },
                     cell = { 1, 1, 1, 0.1f }, wait = { 0.545f, 0.361f, 0.965f, 0.8f };
    tvn = 0;
    tv_rect(tw / 2.0f, th / 2.0f, tw / 2.0f, th / 2.0f, dim);
    tv_rect(px + pw / 2, py + ph / 2, pw / 2, ph / 2, panel);
    float lw = t_u * 0.006f < 2 ? 2 : t_u * 0.006f;
    tv_line(px, py, px + pw, py, lw, edge);
    tv_line(px + pw, py, px + pw, py + ph, lw, edge);
    tv_line(px + pw, py + ph, px, py + ph, lw, edge);
    tv_line(px, py + ph, px, py, lw, edge);
    tv_line(px + rh * 0.3f, lb + rh * 0.05f, px + pw - rh * 0.3f, lb + rh * 0.05f, 1, row);   /* hint divider */
    if (TOUCH_TOGGLE && menu_page == MP_MAIN) {   /* on-screen controls button: a gamepad; On bright on the accent,
                                                     Hidden dim, Off crossed out; opaque so the parts can overlap */
        float bx, by, hs;
        touch_tog_geom(&bx, &by, &hs);
        int m = touch_mode == 0 ? 0 : touch_mode == 2 ? 2 : 1;
        const SDL_FColor on_bg = { 0.545f, 0.361f, 0.965f, 0.55f }, cut = { 0.07f, 0.06f, 0.11f, 1 },
                         ic = { m == 1 ? 1 : m == 2 ? 0.36f : 0.6f, m == 1 ? 1 : m == 2 ? 0.34f : 0.58f, m == 1 ? 1 : m == 2 ? 0.42f : 0.66f, 1 }, slash = { 1, 0.45f, 0.5f, 0.95f };
        tv_rect(bx, by, hs, hs, m == 1 ? on_bg : row);
        tv_line(bx - hs, by - hs, bx + hs, by - hs, 1, edge);
        tv_line(bx + hs, by - hs, bx + hs, by + hs, 1, edge);
        tv_line(bx + hs, by + hs, bx - hs, by + hs, 1, edge);
        tv_line(bx - hs, by + hs, bx - hs, by - hs, 1, edge);
        float iw = hs * 0.72f, ih = hs * 0.3f;   /* the pad: a bar and two round grips, d-pad left, two buttons right */
        tv_rect(bx, by - ih * 0.2f, iw * 0.62f, ih * 0.8f, ic);
        tv_disc(bx - iw * 0.6f, by + ih * 0.1f, ih * 1.05f, ic);
        tv_disc(bx + iw * 0.6f, by + ih * 0.1f, ih * 1.05f, ic);
        float dx = bx - iw * 0.6f, dy = by + ih * 0.05f, a = ih * 0.55f, t = ih * 0.17f;
        tv_rect(dx, dy, a, t, cut);
        tv_rect(dx, dy, t, a, cut);
        tv_disc(bx + iw * 0.42f, dy + ih * 0.22f, ih * 0.2f, cut);
        tv_disc(bx + iw * 0.78f, dy - ih * 0.22f, ih * 0.2f, cut);
        if (m == 0) tv_line(bx - hs * 0.7f, by + hs * 0.7f, bx + hs * 0.7f, by - hs * 0.7f, hs * 0.12f, slash);
    }
    if (TOUCH_TOGGLE && menu_page == MP_MAIN) {   /* stick button: a stick base + knob with four arrows out; on = bright
                                                     on the accent, off = dim */
        float bx, by, hs;
        touch_float_geom(&bx, &by, &hs);
        const SDL_FColor on_bg = { 0.545f, 0.361f, 0.965f, 0.55f },
                         ic = { touch_float ? 1 : 0.6f, touch_float ? 1 : 0.58f, touch_float ? 1 : 0.66f, 1 };
        tv_rect(bx, by, hs, hs, touch_float ? on_bg : row);
        tv_line(bx - hs, by - hs, bx + hs, by - hs, 1, edge);
        tv_line(bx + hs, by - hs, bx + hs, by + hs, 1, edge);
        tv_line(bx + hs, by + hs, bx - hs, by + hs, 1, edge);
        tv_line(bx - hs, by + hs, bx - hs, by - hs, 1, edge);
        float rr = hs * 0.46f, w = hs * 0.09f < 1 ? 1 : hs * 0.09f;
        tv_ring(bx, by, rr, w, ic);
        tv_disc(bx, by, rr * 0.42f, ic);
        for (int k = 0; k < 4; k++) {   /* arrow heads just outside the ring */
            float ux = k == 0 ? 1 : k == 1 ? -1 : 0, uy = k == 2 ? 1 : k == 3 ? -1 : 0, vx = -uy, vy = ux;
            float a = hs * 0.86f, b = hs * 0.64f, c = hs * 0.14f;
            tv_tri(bx + ux * a, by + uy * a, bx + ux * b + vx * c, by + uy * b + vy * c, bx + ux * b - vx * c, by + uy * b - vy * c, ic);
        }
    }
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    SDL_RenderGeometry(r, NULL, tv, tvn, NULL, 0);
    float ts = text_scale(rh * 0.34f), hs = text_scale(rh * 0.5f), pad = rh * 0.3f;
    text(r, px + pw / 2, py + rh * 0.6f, hs, 0, menu_title(), 255);
    SDL_Rect clip = { (int)px, (int)ly - 1, (int)pw, (int)(lb - ly) + 2 };
    SDL_SetRenderClipRect(r, &clip);
    text_clip = clip;
    const int n = menu_rows();
    const float c1 = px + pw * 0.34f, c2 = px + pw * 0.67f, g = rh * 0.08f;   /* bindings cells */
    tvn = 0;
    for (int i = 0; i < n; i++) {
        float y = ly + i * rh - menu_scroll;
        if (y + rh < ly || y > lb) continue;
        if (menu_page == MP_PAGE && i > 0 && page_items[i - 1] < 0) {   /* heading: a thin accent rule, no row */
            tv_line(px + pad, y + rh * 0.78f, px + pw - pad, y + rh * 0.78f, 1, edge);
            continue;
        }
        tv_rect(px + pw / 2, y + rh / 2, pw / 2 - pad / 2, rh / 2 - rh * 0.06f, menu_kb && i == menu_sel ? sel : row);
        if (menu_page == MP_BINDS && i >= 1 && i <= BA_N)
            for (int c = 0; c < 2; c++) {
                float a = c ? c2 + g : c1, b = c ? px + pw - pad : c2 - g;
                int on = i == menu_sel && bnd_col == c && (menu_kb || bnd_wait);
                tv_rect((a + b) / 2, y + rh / 2, (b - a) / 2, rh / 2 - rh * 0.14f, on && bnd_wait ? wait : cell);
            }
    }
    SDL_RenderGeometry(r, NULL, tv, tvn, NULL, 0);
    for (int i = 0; i < n; i++) {
        float y = ly + i * rh - menu_scroll + rh / 2;
        if (y + rh < ly || y - rh > lb) continue;
        char v[96] = "", lab[96];
        const char *label = lab;
        int arrows = 0;
        lab[0] = 0;
        if (i == 0 && menu_page != MP_MAIN) label = "<  Back";
        else switch (menu_page) {
        case MP_MAIN: {
            static const char *const mainl[] = { "Resume", "Save state", "Load state", "Slot", "Settings  >", "Quit game" };
            label = mainl[i];
            if (i == 3) { slot_text(v, sizeof v); arrows = 1; }
            break;
        }
        case MP_TABS: snprintf(lab, sizeof lab, "%s  >", tab_names[i - 1]); break;
        case MP_PAGE: {
            if (page_items[i - 1] < 0) {   /* heading text in the accent colour, over its rule */
                text_c(r, px + pad, y, text_scale(rh * 0.28f), -1, menu_items[-1 - page_items[i - 1]].section,
                       0xC4, 0xB5, 0xFD, 255);
                label = "";
                break;
            }
            const MenuItem *it = &menu_items[page_items[i - 1]];
            label = it->label;
            if (it->kind == MI_CHOICE) { item_text(it, v, sizeof v); arrows = 1; }
            break;
        }
        case MP_MODS:
            label = mods_name(i - 1);
            snprintf(v, sizeof v, "%s", mods_error(i - 1) ? "Error" : mods_enabled(i - 1) ? "On" : "Off");
            break;
        case MP_BINDS:
            if (i == BA_N + 1) { label = "Reset to defaults"; break; }
            label = ba_names[i - 1];
            for (int c = 0; c < 2; c++) {
                char b[64];
                int on = i == menu_sel && bnd_col == c && bnd_wait;
                if (on) snprintf(b, sizeof b, "%s", c ? "Press..." : "Press...");
                else if (c) snprintf(b, sizeof b, "%s", pad_text(pb_names[bind_pad[i - 1]]));
                else snprintf(b, sizeof b, "%s", SDL_GetScancodeName(bind_key[i - 1]));
                float a = c ? c2 + g : c1, e = c ? px + pw - pad : c2 - g;
                float cs = ts, w = 8 * cs * (float)strlen(b);
                while (cs > 1 && w > e - a - g) { cs -= 1; w = 8 * cs * (float)strlen(b); }   /* shrink to fit the cell */
                text(r, (a + e) / 2, y, cs, 0, b, 220);
            }
            break;
        case MP_RA: {
            static const char *const ral[] = { "", "User name", "Password", "Log in", "Log out" };
            label = ral[i];
            if (i == 1 || i == 2) ra_field_text(i, v, sizeof v);
            else if (i == 4) {
                char nm[64];
                if (ra_user(nm, sizeof nm)) snprintf(v, sizeof v, "%s", nm);
            }
            break;
        }
        case MP_ACH: {
            const RaAch *a;
            char h[8];
            int k = ra_list(&a, h, sizeof h);
            if (i > k) { label = ""; break; }
            const RaAch *x = &a[i - 1];
            char t[90];
            ascii_fold(t, sizeof t, x->title);
            snprintf(lab, sizeof lab, "%s", t);
            if (x->unlocked) snprintf(v, sizeof v, "%u pt%s", x->points, x->points == 1 ? "" : "s");   /* the date: in the hint (room for titles) */
            else if (x->progress[0]) snprintf(v, sizeof v, "%s  %u pt%s", x->progress, x->points, x->points == 1 ? "" : "s");
            else snprintf(v, sizeof v, "%u pt%s", x->points, x->points == 1 ? "" : "s");
            break;
        }
        default:
            label = lvl_list[i - 1].name;
            if (lvl_list[i - 1].db == hooks_level) snprintf(v, sizeof v, "current");
            break;
        }
        char b[120] = "";
        if (v[0]) snprintf(b, sizeof b, arrows ? "< %s >" : "%s", v);
        /* label left, value right; when both do not fit, the label gets a smaller font first, then the value */
        float ls = ts, vs = ts, room = pw - 2 * pad - (b[0] ? pad : 0);
        if (menu_page == MP_BINDS) room = c1 - px - pad;
        else room -= 8 * vs * (float)strlen(b);
        while (ls > 1 && ls > ts - 1 && 8 * ls * (float)strlen(label) > room) ls -= 1;   /* the label: one size down */
        while (b[0] && vs > 1 && 8 * ls * (float)strlen(label) + 8 * vs * (float)strlen(b) > pw - 3 * pad) vs -= 1;
        while (ls > 1 && 8 * ls * (float)strlen(label) + (b[0] ? 8 * vs * (float)strlen(b) + pad : 0) > pw - 2 * pad) ls -= 1;
        int earned = 1;
        if (menu_page == MP_ACH && i > 0) {   /* badge at the row's left; not earned: dimmer text */
            const RaAch *a;
            char h[8];
            int k = ra_list(&a, h, sizeof h);
            if (i <= k) {
                earned = a[i - 1].unlocked;
                float bs = rh * 0.78f;
                SDL_FRect d = { px + pad, y - bs / 2, bs, bs };
                SDL_Texture *t = ach_badge(r, &a[i - 1]);
                if (t) SDL_RenderTexture(r, t, NULL, &d);
                else {
                    SDL_SetRenderDrawColor(r, earned ? 0x5B : 0x3A, earned ? 0x3A : 0x34, earned ? 0x9E : 0x4A, 255);
                    SDL_RenderFillRect(r, &d);
                }
                /* one size for every row (ts, a step smaller on narrow screens); a long title gets "..." */
                float as = ts, tx = px + pad + bs + pad * 0.6f, right = px + pw - pad;
                while (as > 1 && 8 * as * (float)(strlen(b) + 12) > right - tx) as -= 1;
                char tt[96];
                fit_text(tt, sizeof tt, label, (int)((right - tx - 8 * as * (float)strlen(b) - pad) / (8 * as)));
                text(r, tx, y, as, -1, tt, earned ? 255 : 150);
                if (b[0]) text(r, right, y, as, 1, b, earned ? 210 : 140);
                continue;
            }
        }
        text(r, px + pad, y, ls, -1, label, 255);
        if (b[0]) text(r, px + pw - pad, y, vs, 1, b, 210);
    }
    text_clip.w = 0;
    SDL_SetRenderClipRect(r, NULL);
    if (menu_max_scroll() > 0) {   /* scroll position: a thin bar at the right edge of the list */
        float tot = n * rh, view = lb - ly, b0 = ly + view * menu_scroll / tot, b1 = ly + view * (menu_scroll + view) / tot;
        SDL_FRect bar = { px + pw - pad * 0.45f, b0, 3, b1 - b0 };
        SDL_SetRenderDrawColor(r, 200, 190, 230, 160);
        SDL_RenderFillRect(r, &bar);
    }
    float s = hint_scale(rh);
    const char *h = toast_text() && msg_said > menu_opened ? toast_text() : menu_hint();   /* a message from the menu */
    hint_draw(r, h, px + pad, lb + rh * 0.2f, s, (int)((pw - 2 * pad) / (8 * s)));
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
}

static int fps_shown;
static void pad_draw(SDL_Renderer *r);
static int win_w(void);
static int win_h(void);

/* everything drawn over the picture: the pause menu, else the touch pad + MENU button; messages and the fps */
/* achievement list badges: textures made from the PNGs as they arrive, kept by badge key until the renderer goes */
static SDL_Texture *ach_badge(SDL_Renderer *r, const RaAch *x) {
    enum { N = 256 };
    static unsigned keys[N];
    static SDL_Texture *tex[N];
    static int n;
    for (int i = 0; i < n; i++) if (keys[i] == x->key) return tex[i];
    if (!x->png || n >= N) return NULL;
    SDL_IOStream *io = SDL_IOFromConstMem(x->png, x->png_len);
    SDL_Surface *sf = io ? SDL_LoadPNG_IO(io, true) : NULL;
    SDL_Texture *t = NULL;
    if (sf) { t = SDL_CreateTextureFromSurface(r, sf); SDL_DestroySurface(sf); }
    keys[n] = x->key; tex[n] = t; n++;   /* a failed one stays NULL: the plain tile */
    return t;
}

/* RetroAchievements unlock toast (ra.c ra_toast: queue, timing, chime): a panel at the bottom centre of the safe
   area with the badge (PNG from RA, decoded with SDL_LoadPNG_IO: SDL 3.4; older SDL draws a purple tile), the
   points line, the title and the description in the debug font. Slides up / down; hidden while the menu is open. */
static void fit_text(char *out, size_t n, const char *s, int chars) {   /* "..." when longer than chars */
    if (chars < 4) chars = 4;
    if ((int)strlen(s) <= chars) { snprintf(out, n, "%s", s); return; }
    snprintf(out, n, "%.*s...", chars - 3, s);
}
static void ra_toast_draw(SDL_Renderer *r) {
    static unsigned serial;
    static SDL_Texture *badge;
    RaToast v;
    if (!ra_toast(&v, menu_open)) return;
    if (v.serial != serial) {
        serial = v.serial;
        if (badge) { SDL_DestroyTexture(badge); badge = NULL; }
        if (v.png) {
            SDL_IOStream *io = SDL_IOFromConstMem(v.png, v.png_len);
            SDL_Surface *sf = io ? SDL_LoadPNG_IO(io, true) : NULL;
            if (sf) { badge = SDL_CreateTextureFromSurface(r, sf); SDL_DestroySurface(sf); }
        }
    }
    const float sw = sa_r - sa_l, sh = sa_b - sa_t;
    float H = sh / 7 < 64 ? 64 : sh / 7, pad = H / 8, B = H - 2 * pad, margin = sh / 60 < 8 ? 8 : sh / 60;
    float st = text_scale(H * 0.2f), ss = text_scale(H * 0.13f);
    float maxw = sw * 0.9f - B - 3 * pad;
    int ct = (int)(maxw / (8 * st)), cs = (int)(maxw / (8 * ss));
    char head[128], title[160], desc[200], f1[160], f2[200];
    ascii_fold(f1, sizeof f1, v.title);
    ascii_fold(f2, sizeof f2, v.desc);
    fit_text(head, sizeof head, v.head, cs);
    fit_text(title, sizeof title, f1, ct);
    fit_text(desc, sizeof desc, f2, cs);
    float tw = 8 * st * (float)strlen(title), w2 = 8 * ss * (float)(strlen(head) > strlen(desc) ? strlen(head) : strlen(desc));
    if (w2 > tw) tw = w2;
    if (tw < H * 2) tw = H * 2;
    float w = pad + B + pad + tw + pad;
    float x = (sa_l + sa_r) / 2 - w / 2, y = sa_b - H - margin + v.slide * (H + 2 * margin);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    SDL_FRect bg = { x, y, w, H };
    SDL_SetRenderDrawColor(r, 0x20, 0x20, 0x20, 240);
    SDL_RenderFillRect(r, &bg);
    float bw = H / 40 < 2 ? 2 : H / 40;   /* purple border like the menu */
    SDL_SetRenderDrawColor(r, 0x8B, 0x5C, 0xF6, 255);
    SDL_FRect e[4] = { { x, y, w, bw }, { x, y + H - bw, w, bw }, { x, y, bw, H }, { x + w - bw, y, bw, H } };
    SDL_RenderFillRects(r, e, 4);
    SDL_FRect bd = { x + pad, y + pad, B, B };
    if (badge) SDL_RenderTexture(r, badge, NULL, &bd);
    else { SDL_SetRenderDrawColor(r, 0x5B, 0x3A, 0x9E, 255); SDL_RenderFillRect(r, &bd); }
    float tx = x + pad + B + pad;
    text_c(r, tx, y + H * 0.24f, ss, -1, head, 0xC4, 0xB5, 0xFD, 255);
    text_c(r, tx, y + H * 0.5f, st, -1, title, 255, 255, 255, 255);
    text_c(r, tx, y + H * 0.76f, ss, -1, desc, 0xC8, 0xC8, 0xC8, 255);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
}

/* the login page while a phone keyboard is up: it covers the lower half, so the field being typed is shown again in a
   strip at the top of the screen */
static void ra_edit_strip(SDL_Renderer *r) {
    if (!menu_open || menu_page != MP_RA || !ra_edit || !SDL_HasScreenKeyboardSupport()) return;
    const float sw = sa_r - sa_l, sh = sa_b - sa_t, H = sh * 0.22f;
    char v[96];
    ra_field_text(ra_edit, v, sizeof v);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    SDL_FRect bg = { sa_l, sa_t, sw, H };
    SDL_SetRenderDrawColor(r, 0x14, 0x12, 0x1C, 250);
    SDL_RenderFillRect(r, &bg);
    SDL_FRect line = { sa_l, sa_t + H - 3, sw, 3 };
    SDL_SetRenderDrawColor(r, 0x8B, 0x5C, 0xF6, 255);
    SDL_RenderFillRect(r, &line);
    float s1 = text_scale(H * 0.16f), s2 = text_scale(H * 0.26f);
    text_c(r, sa_l + sw * 0.05f, sa_t + H * 0.3f, s1, -1, ra_edit == 1 ? "RetroAchievements user name" : "RetroAchievements password",
           0xC4, 0xB5, 0xFD, 255);
    text(r, sa_l + sw * 0.05f, sa_t + H * 0.66f, s2, -1, v, 255);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
}

static void touch_draw(SDL_Renderer *r, int cw, int ch) {
    {   /* size, safe area (window units -> pixels) and the size cap: re-laid out when any of them changes */
        static int ww0 = -1; static SDL_Rect s0; static float c0 = -1;
        SDL_Rect s = { 0, 0, 0, 0 };
        int ww = win_w(), wh = win_h();
        if (!SDL_GetWindowSafeArea(win, &s) || s.w <= 0 || s.h <= 0) s = (SDL_Rect){ 0, 0, ww, wh };
        float cap = 0;
#ifdef __ANDROID__
        float cs = SDL_GetDisplayContentScale(SDL_GetDisplayForWindow(win));   /* Android: dpi / 160 */
        if (cs > 0) cap = 3.0f * 160 * cs * cw / (float)ww;
#endif
        if (cw != tw || ch != th || ww != ww0 || memcmp(&s, &s0, sizeof s) || cap != c0) {
            tw = cw; th = ch; ww0 = ww; s0 = s; c0 = cap; t_cap = cap;
            const float kx = cw / (float)ww, ky = ch / (float)wh;
            sa_l = s.x * kx; sa_t = s.y * ky; sa_r = (s.x + s.w) * kx; sa_b = (s.y + s.h) * ky;
            touch_layout();
        }
    }
    if (menu_open) menu_draw(r);
    else if (touch_visible() && touch_mode != 2) pad_draw(r);
    ra_toast_draw(r);
    ra_edit_strip(r);
    if (!menu_open && !touch_visible()) return;   /* desktop without touch: messages and fps stay in the title */
    float ts = text_scale(t_u * 0.032f);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    const char *m = menu_open ? NULL : toast_text();   /* the menu shows its own in the hint area */
    if (m) {
        SDL_FRect bg = { (sa_l + sa_r) / 2 - 8 * ts * (strlen(m) + 2) / 2, menu_open ? sa_b - 22 * ts : sa_t + t_u * 0.13f,
                         8 * ts * (strlen(m) + 2), 16 * ts };   /* under the menu panel while it is open */
        SDL_SetRenderDrawColor(r, 0, 0, 0, 170);
        SDL_RenderFillRect(r, &bg);
        text(r, (sa_l + sa_r) / 2, bg.y + bg.h / 2, ts, 0, m, 255);
    }
    if (show_fps && !menu_open) {
        char b[16];
        snprintf(b, sizeof b, "%d fps", fps_shown);
        text(r, (sa_l + sa_r) / 2 + 0.12f * t_u, sa_t + 0.055f * t_u, ts, -1, b, 200);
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
        int held_s = 0;
        for (int i = 0; i < TF_MAX; i++)
            if (tfing[i].on && tfing[i].stick == s) {
                held_s = 1;
                bx = tfing[i].x0; by = tfing[i].y0;
                float dx = tfing[i].x - bx, dy = tfing[i].y - by, m = sqrtf(dx * dx + dy * dy);
                if (m > t_sr) { dx *= t_sr / m; dy *= t_sr / m; }
                kx = bx + dx; ky = by + dy;
                break;
            }
        if (touch_float && !held_s) continue;   /* under-thumb sticks: nothing at rest */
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
    msg_said = SDL_GetTicks();
    msg_until = msg_said + 3000;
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
    const char *e = test_frames ? getenv("RUGRATS_WINSIZE") : NULL;   /* test: WxH, other screen shapes (Fill screen) */
    int ew, eh;
    if (e && sscanf(e, "%dx%d", &ew, &eh) == 2 && ew > 0 && eh > 0) { *w = ew; *h = eh; }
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
    if (menu_open && menu_page == MP_BINDS && bnd_wait) {   /* the bindings page waits for a key */
        if (c == SDLK_ESCAPE || bnd_wait == 2) bnd_wait = c == SDLK_ESCAPE ? 0 : bnd_wait;
        else bind_key_got(k->scancode);
        return;
    }
    if (menu_open && menu_page == MP_RA && ra_edit) {   /* typing on the login page */
        if (c == SDLK_BACKSPACE) ra_backspace();
        else if (c == SDLK_RETURN || c == SDLK_KP_ENTER || c == SDLK_TAB) {
            if (ra_edit == 1) { ra_edit_stop(0); ra_edit_start(2); menu_sel = 2; }
            else if (c == SDLK_TAB) ra_edit_stop(0);
            else { menu_sel = 3; ra_do_login(); }
        } else if (c == SDLK_ESCAPE || c == SDLK_AC_BACK || c == SDLK_F1) ra_edit_stop(0);
        return;
    }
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
        static const int rates[] = { 60, 75, 100, 120, 144, 150, 165, 240 };
        const int n = (int)(sizeof rates / sizeof *rates);
        int i = 0;
        while (i < n && rates[i] != opt.fps) i++;
        opt.fps = rates[(i + 1) % n];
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
        case SDL_EVENT_TEXT_INPUT: if (menu_open && menu_page == MP_RA && ra_edit) ra_text(e.text.text); break;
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
        case SDL_EVENT_GAMEPAD_AXIS_MOTION:   /* L2 / R2 are axes: bindable while the bindings page waits */
            if (menu_open && menu_page == MP_BINDS && bnd_wait == 2 && e.gaxis.value > 12900 &&
                (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || e.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER))
                bind_pad_got(e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER ? PB_L2 : PB_R2);
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN: {
            SDL_Gamepad *g = SDL_GetGamepadFromID(e.gbutton.which);
            int b = e.gbutton.button;
            if (menu_open && menu_page == MP_BINDS && bnd_wait) {   /* the bindings page waits for a button */
                if (b == SDL_GAMEPAD_BUTTON_GUIDE || b == SDL_GAMEPAD_BUTTON_LEFT_STICK || b == SDL_GAMEPAD_BUTTON_RIGHT_STICK) bnd_wait = 0;
                else if (bnd_wait == 2 && pb_from_sdl(b) >= 0) bind_pad_got(pb_from_sdl(b));
                break;
            }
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
    SDL_WindowFlags wf = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
#ifdef __ANDROID__
    wf |= SDL_WINDOW_FULLSCREEN;   /* immersive: status and navigation bars hidden while the game runs (a swipe shows them) */
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");   /* else SDL lets a full screen window turn */
#endif
    win = SDL_CreateWindow("Rugrats: Search for Reptar (native, SDL)", cw, ch, wf);
    if (!win) rt_fatal("SDL window: %s\n", SDL_GetError());
#ifdef PLAT_SDLGPU
    if (opt.renderer && SDL_GetVersion() < SDL_VERSIONNUM(3, 4, 0)) {   /* gpu_sdl.c shows its frames through SDL 3.4's
                             GPU-texture wrapping; an older system SDL (Linux builds link 3.2) would show nothing */
        rt_logf("gpu: SDL %d.%d is older than 3.4, using the CPU renderer\n", SDL_VERSIONNUM_MAJOR(SDL_GetVersion()),
                SDL_VERSIONNUM_MINOR(SDL_GetVersion()));
        opt.renderer = 0;
    }
    if (opt.renderer) {   /* shaders (gpu_sdl.hlsl): SPIR-V = Vulkan, DXIL = D3D12 (Windows builds). Vulkan first (SDL alone
                             would take D3D12 on Windows), then whatever SDL finds; RUGRATS_GPUDRIVER=vulkan /
                             direct3d12 asks for one; RUGRATS_GPUDEBUG=1 = validation layers */
        SDL_GPUShaderFormat sf = SDL_GPU_SHADERFORMAT_SPIRV;
#ifdef SDLGPU_DXIL
        sf |= SDL_GPU_SHADERFORMAT_DXIL;
#endif
        const char *drv = getenv("RUGRATS_GPUDRIVER");
        const bool dbg = getenv("RUGRATS_GPUDEBUG") != NULL;
        gdev = gpu_device(sf, dbg, drv && *drv ? drv : "vulkan");
        if (!gdev && !(drv && *drv)) gdev = gpu_device(sf, dbg, NULL);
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

/* the letterboxed picture rect in a cw x ch window; widescreen=2 (Fill screen) takes the window's own shape, kept
   between 4:3 and 21:9 (wider shows what the game never staged at the edges), and sets the GTE squeeze to match */
void gte_set_aspect(double a);
static SDL_FRect frame_dst(int cw, int ch) {
    double ws = 16.0 / 9.0;
    if (opt.widescreen == 2 && cw > 0 && ch > 0) {
        ws = (double)cw / ch;
        ws = ws < 4.0 / 3.0 ? 4.0 / 3.0 : ws > 21.0 / 9.0 ? 21.0 / 9.0 : ws;
    }
    gte_set_aspect(ws);
    double aspect = opt.widescreen && !frame_43() ? ws : 4.0 / 3.0;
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
    ra_idle();   /* ra.c: network replies while paused */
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
        static float tin[32][6]; static int ntin = -1, tst[32];
        if (ntin < 0) {
            ntin = 0;
            const char *e = getenv("RUGRATS_TOUCHIN");
            int used = 0;
            while (e && *e && ntin < 32 && sscanf(e, "%f:%f:%f:%f:%f:%f%n", &tin[ntin][0], &tin[ntin][1], &tin[ntin][2],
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
        /* RUGRATS_KEYIN=<frame>:k<key name>;<frame>:t<text>;...: scripted keys (SDL key names: Return, Down, F1)
           and typed text (the login page's fields), same frame count as RUGRATS_TOUCHIN */
        static char kin[2048]; static int kpos = -1;
        if (kpos < 0) { const char *e = getenv("RUGRATS_KEYIN"); snprintf(kin, sizeof kin, "%s", e ? e : ""); kpos = 0; }
        while (kin[kpos]) {
            int fr = 0, used = 0;
            if (sscanf(kin + kpos, "%d:%n", &fr, &used) != 1 || !used) { kin[kpos] = 0; break; }
            if (frame_no < fr) break;
            char item[256];
            const char *b = kin + kpos + used, *semi = strchr(b, ';');
            size_t n = semi ? (size_t)(semi - b) : strlen(b);
            snprintf(item, sizeof item, "%.*s", (int)(n < 255 ? n : 255), b);
            kpos = (int)(b - kin + n + (semi ? 1 : 0));
            if (item[0] == 't') { if (menu_open && menu_page == MP_RA && ra_edit) ra_text(item + 1); }
            else if (item[0] == 'k') {
                SDL_KeyboardEvent k;
                SDL_zero(k);
                k.key = SDL_GetKeyFromName(item + 1);
                k.scancode = SDL_GetScancodeFromKey(k.key, NULL);
                if (k.key != SDLK_UNKNOWN) { rt_logf("keyin: %s at frame %d\n", item + 1, frame_no); on_key(&k); }
                else rt_logf("keyin: unknown key %s\n", item + 1);
            }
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

/* Android performance hints (ADPF, Android 13+, looked up at run time): each frame reports how long the game thread
   worked (game + show, not the pacing sleep) against the frame time, so the system clocks the CPU for it. Without
   them the Pixel 7 Pro kept the game thread on a middle core at ~700 MHz and gameplay ran at ~17 fps. */
#ifdef __ANDROID__
typedef struct APerformanceHintManager APerformanceHintManager;
typedef struct APerformanceHintSession APerformanceHintSession;
static APerformanceHintSession *(*ph_create)(APerformanceHintManager *, const int32_t *, size_t, int64_t);
static int (*ph_report)(APerformanceHintSession *, int64_t);
static int (*ph_target)(APerformanceHintSession *, int64_t);
static APerformanceHintSession *ph_sess;
static int64_t ph_ns;
static void perf_hint(int64_t work_ns) {
    static int tried;
    const int64_t target = 1000000000LL / (PRESENT_FPS > 0 ? PRESENT_FPS : 60);
    if (!tried) {
        tried = 1;
        if (getenv("RUGRATS_NOHINT")) return;
        void *h = dlopen("libandroid.so", RTLD_NOW);
        APerformanceHintManager *(*gm)(void) = h ? (APerformanceHintManager *(*)(void))dlsym(h, "APerformanceHint_getManager") : NULL;
        if (h) {
            ph_create = (APerformanceHintSession *(*)(APerformanceHintManager *, const int32_t *, size_t, int64_t))dlsym(h, "APerformanceHint_createSession");
            ph_report = (int (*)(APerformanceHintSession *, int64_t))dlsym(h, "APerformanceHint_reportActualWorkDuration");
            ph_target = (int (*)(APerformanceHintSession *, int64_t))dlsym(h, "APerformanceHint_updateTargetWorkDuration");
        }
        APerformanceHintManager *m = gm && ph_create && ph_report ? gm() : NULL;
        int32_t tid = (int32_t)gettid();
        if (m) ph_sess = ph_create(m, &tid, 1, target);
        ph_ns = target;
        rt_logf("perf: Android performance hints %s\n", ph_sess ? "on" : "not available");
    }
    if (!ph_sess) return;
    if (target != ph_ns && ph_target) { ph_target(ph_sess, target); ph_ns = target; }
    if (work_ns > 0) ph_report(ph_sess, work_ns);
}
#endif

void host_present(void) {
    pump();
    if (quit) { rt_logf("quit\n"); exit(0); }
    if (menu_open) menu_loop();
    if (quit) { rt_logf("quit\n"); exit(0); }
    int sync = want_vsync();
    if (sync != vsync_on) { SDL_SetRenderVSync(ren, sync ? 1 : 0); vsync_on = sync; }
    /* RUGRATS_PROF=1 (debug): every 120 frames, average and worst ms of game work (guest code, software raster, since
       the last frame ended), show (GPU draws, overlay, present: waits for the display with VSync) and pacing sleep */
    static int prof = -1;
    static uint64_t p_end, p_show0, p_sum[3], p_max[3];
    static int p_n;
    if (prof < 0) prof = getenv("RUGRATS_PROF") != NULL;
    static uint64_t w_start;   /* this frame's work began when the last pacing sleep ended */
    uint64_t p0 = prof ? SDL_GetTicksNS() : 0;
    if (prof && p_end) { uint64_t d = p0 - p_end; p_sum[0] += d; if (d > p_max[0]) p_max[0] = d; }
    show();
#ifdef __ANDROID__
    {   /* the present may wait for the display (VSync): still counted, the hint wants the whole frame's busy time */
        uint64_t now = SDL_GetTicksNS();
        perf_hint(w_start ? (int64_t)(now - w_start) : 0);
    }
#endif
    if (prof) { uint64_t d = SDL_GetTicksNS() - p0; p_sum[1] += d; if (d > p_max[1]) p_max[1] = d; p_show0 = SDL_GetTicksNS(); }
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
        /* the present waited for the display, unless it didn't (minimized, or a driver that forces VSync off): then the
           clock is the floor, at most 2 frames ahead (vsync_floor in host_win32.c) */
        static uint64_t due;
        const uint64_t per = pf * 1001 / ((uint64_t)PRESENT_FPS * 1000);
        last_frame = SDL_GetPerformanceCounter();
        due += per - per / 32;
        if (due < last_frame) due = last_frame;
        while (due > last_frame + 2 * per) {
            uint64_t left_ns = (due - 2 * per - last_frame) * 1000000000ull / pf;
            if (left_ns > 2000000) SDL_DelayNS(left_ns - 1500000);
            last_frame = SDL_GetPerformanceCounter();
        }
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
    w_start = SDL_GetTicksNS();
    if (prof) {
        p_end = w_start;
        uint64_t d = p_end - p_show0; p_sum[2] += d; if (d > p_max[2]) p_max[2] = d;
        if (++p_n == 120) {
            unsigned fl = 0, pa = 0, co = 0, dn = 0;
#ifdef PLAT_SDLGPU
            extern unsigned gsdl_n_flush, gsdl_n_pass, gsdl_n_copy, gsdl_n_down;
            fl = gsdl_n_flush; pa = gsdl_n_pass; co = gsdl_n_copy; dn = gsdl_n_down;
            gsdl_n_flush = gsdl_n_pass = gsdl_n_copy = gsdl_n_down = 0;
#endif
            rt_logf("prof: f%d game %.2f (max %.1f) show %.2f (max %.1f) wait %.2f ms, vsync %d, %d fps target; per frame "
                    "%.1f flushes %.1f passes %.1f copies %.2f downloads\n", frame_no,
                    p_sum[0] / 120e6, p_max[0] / 1e6, p_sum[1] / 120e6, p_max[1] / 1e6, p_sum[2] / 120e6, sync, PRESENT_FPS,
                    fl / 120.0, pa / 120.0, co / 120.0, dn / 120.0);
            p_n = 0; memset(p_sum, 0, sizeof p_sum); memset(p_max, 0, sizeof p_max);
        }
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
    touch_float = ini_int("input", "touch_float", 0) != 0;
    { const char *e = getenv("RUGRATS_TOUCHFLOAT"); if (e) touch_float = atoi(e) != 0; }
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
    rt_log = log_open(base_dir, SEP);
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
        return RT_EXIT_NO_DISC;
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
    ra_start(ini_path);   /* ra.c: RetroAchievements (casual), off unless enabled */
    { void rla_start(void); rla_start(); }   /* rla.c: Recomp Achievements, only under RecompLauncher */
    rt_boot();
    return 0;
}
