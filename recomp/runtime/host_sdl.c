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

static uint16_t pad_held(int port) {
    uint16_t b = 0;
    if (port == 0) b |= (uint16_t)test_input();
    if (port == 0 && has_focus()) {
        const bool *ks = SDL_GetKeyboardState(NULL);
        for (int a = 0; a < BA_N; a++) if (ks[bind_key[a]]) b |= (uint16_t)(1 << bind_def[a].bit);
    }
    uint32_t p = pad_phys(port);
    for (int a = 0; a < BA_N; a++) if (p & (1u << bind_pad[a])) b |= (uint16_t)(1 << bind_def[a].bit);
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
    stick(SDL_GAMEPAD_AXIS_RIGHTX, SDL_GAMEPAD_AXIS_RIGHTY, &fx, &fy);
    *x = fx; *y = fy;
}

void host_lstick(float *x, float *y) {
    float fx = 0, fy = 0;
    *x = *y = 0;
    if (pad_block) return;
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

static void say(const char *m) {   /* short message in the window title for 3 s (no on-screen text yet) */
    snprintf(title_msg, sizeof title_msg, "%s", m);
    msg_until = SDL_GetTicks() + 3000;
}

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
    if (c == SDLK_F1) { say("F1 menu: not in the SDL build yet"); return; }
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

static void pump(void) {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        switch (e.type) {
        case SDL_EVENT_QUIT: quit = 1; break;
        case SDL_EVENT_KEY_DOWN: on_key(&e.key); break;
        case SDL_EVENT_GAMEPAD_ADDED: case SDL_EVENT_GAMEPAD_REMOVED: pads_refresh(); break;
        case SDL_EVENT_WINDOW_DISPLAY_CHANGED: case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED: query_hz(); break;
        case SDL_EVENT_WINDOW_FOCUS_LOST: pad_block = 1; break;   /* keys held while leaving must not stick */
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
    if (!tex) { SDL_RenderPresent(ren); return; }
    SDL_SetTextureScaleMode(tex, opt.smooth ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
    SDL_UpdateTexture(tex, NULL, fb, fb_w * 4);
    SDL_RenderTexture(ren, tex, NULL, &dst);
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

void host_present(void) {
    pump();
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
