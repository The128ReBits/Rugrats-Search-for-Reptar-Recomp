/* Host code shared by every platform layer: see host_common.h. Plain C, no OS calls. */
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include "hw.h"
#include "host_common.h"

/* ---- rugrats.ini ------------------------------------------------------ */
typedef struct { char *sec, *key, *val; } IniEnt;
static IniEnt *ini_e;
static int ini_n;
static char *ini_text;

static char *trim(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) *--e = 0;
    return s;
}

static int ieq(const char *a, const char *b) {
    for (; *a && *b; a++, b++) if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return *a == *b;
}

void ini_open(const char *path) {
    free(ini_text); free(ini_e);
    ini_text = NULL; ini_e = NULL; ini_n = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0) { fclose(f); return; }
    ini_text = malloc((size_t)sz + 1);
    if (!ini_text) { fclose(f); return; }
    size_t got = fread(ini_text, 1, (size_t)sz, f);
    fclose(f);
    ini_text[got] = 0;
    int lines = 1;
    for (char *p = ini_text; *p; p++) if (*p == '\n') lines++;
    ini_e = malloc(sizeof *ini_e * (size_t)lines);
    if (!ini_e) return;
    char *sec = NULL, *p = ini_text;
    if ((unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) p += 3; /* UTF-8 BOM */
    while (p && *p) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = 0;
        char *l = trim(p);
        if (*l == '[') {
            char *r = strchr(l, ']');
            if (r) { *r = 0; sec = trim(l + 1); }
        } else if (*l && *l != ';' && sec) {
            char *eq = strchr(l, '=');
            if (eq) {
                *eq = 0;
                ini_e[ini_n].sec = sec;
                ini_e[ini_n].key = trim(l);
                ini_e[ini_n].val = trim(eq + 1);
                ini_n++;
            }
        }
        p = nl ? nl + 1 : NULL;
    }
}

static const char *ini_find(const char *sec, const char *key) {
    for (int i = 0; i < ini_n; i++)
        if (ieq(ini_e[i].sec, sec) && ieq(ini_e[i].key, key)) return ini_e[i].val;
    return NULL;
}

int ini_int(const char *sec, const char *key, int def) {
    const char *v = ini_find(sec, key);
    if (!v || !*v) return def;
    int neg = *v == '-';
    if (*v == '-' || *v == '+') v++;
    unsigned long n = (v[0] == '0' && (v[1] == 'x' || v[1] == 'X')) ? strtoul(v + 2, NULL, 16)
           : isdigit((unsigned char)*v) ? strtoul(v, NULL, 10) : 0;
    return (int)(unsigned)(neg ? 0u - n : n);   /* wraps like Windows (4294967295 = -1) */
}

/* the light and colour options (hw.h): [video] key = value, or RUGRATS_<KEY> for tests; out of range = the default */
static const struct { const char *key; int *val, def, lo, hi; } picture_opts[] = {
    { "ao", &opt.ao, 0, 0, 3 }, { "ao_range", &opt.ao_range, 1, 0, 2 }, { "gi", &opt.gi, 0, 0, 3 },
    { "shadows", &opt.shadows, 0, 0, 2 }, { "reflect", &opt.reflect, 0, 0, 3 }, { "bloom", &opt.bloom, 0, 0, 3 },
    { "outline", &opt.outline, 0, 0, 2 }, { "dof", &opt.dof, 0, 0, 3 }, { "light_quality", &opt.light_quality, 1, 0, 2 },
    { "look", &opt.look, 0, 0, 6 }, { "brightness", &opt.brightness, 100, 50, 150 }, { "contrast", &opt.contrast, 100, 50, 150 },
    { "saturation", &opt.saturation, 100, 0, 200 }, { "gamma", &opt.gamma, 100, 50, 150 },
    { "temperature", &opt.temperature, 0, -50, 50 }, { "sharpen", &opt.sharpen, 0, 0, 3 },
    { "vignette", &opt.vignette, 0, 0, 2 }, { "grain", &opt.grain, 0, 0, 2 }, { "screen", &opt.screen, 0, 0, 3 } };
#define PICTURE_N (sizeof picture_opts / sizeof *picture_opts)
static void picture_options(int env) {
    for (size_t i = 0; i < PICTURE_N; i++) {
        int v;
        if (env) {
            char name[40] = "RUGRATS_";
            for (size_t k = 0; picture_opts[i].key[k]; k++) name[8 + k] = (char)(picture_opts[i].key[k] >= 'a' ? picture_opts[i].key[k] - 32 : picture_opts[i].key[k]);
            const char *e = getenv(name);
            if (!e) continue;
            v = atoi(e);
        } else v = ini_int("video", picture_opts[i].key, picture_opts[i].def);
        *picture_opts[i].val = v < picture_opts[i].lo || v > picture_opts[i].hi ? picture_opts[i].def : v;
    }
}
/* tests: RUGRATS_PICTURE="6000:ao=3,gi=0;6010:ao=0" sets these options at those frames (one run shows many) */
void picture_test(int frame) {
    static const char *p;
    static int read;
    if (!read) { read = 1; p = getenv("RUGRATS_PICTURE"); }
    while (p && *p && atoi(p) <= frame) {
        p = strchr(p, ':');
        while (p && *p && *p != ';') {
            char key[32]; int v;
            if (sscanf(++p, "%31[a-z_]=%d", key, &v) == 2)
                for (size_t i = 0; i < PICTURE_N; i++)
                    if (!strcmp(key, picture_opts[i].key) && v >= picture_opts[i].lo && v <= picture_opts[i].hi) *picture_opts[i].val = v;
            p += strcspn(p, ",;");
        }
        if (p && *p) p++;
    }
}

void ini_str(const char *sec, const char *key, const char *def, char *out, size_t n) {
    const char *v = ini_find(sec, key);
    if (!n) return;
    if (!v) v = def;
    size_t len = strlen(v);
    if (len >= 2 && (v[0] == '"' || v[0] == '\'') && v[len - 1] == v[0]) { v++; len -= 2; }
    if (len >= n) len = n - 1;
    memcpy(out, v, len);
    out[len] = 0;
}

int plat_replace_file(const char *from, const char *to);   /* plat.h */

int ini_set(const char *path, const char *sec, const char *key, const char *val) {
    char *src = NULL;
    size_t sz = 0;
    FILE *f = fopen(path, "rb");
    if (f) {
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (n > 0) {
            src = malloc((size_t)n + 1);
            if (!src) { fclose(f); return 0; }
            sz = fread(src, 1, (size_t)n, f);
        }
        fclose(f);
    }
    const char *nlstr = src && memchr(src, '\r', sz) ? "\r\n" : "\n";   /* keep the file's line ends */
    /* pass 1: where the key line is (rep_a..rep_b), else the end of the section's last entry (ins) */
    size_t rep_a = 0, rep_b = 0, ins = 0;
    int in_sec = 0, found = 0, have_sec = 0;
    for (size_t a = 0; a < sz && !found;) {
        size_t b = a;
        while (b < sz && src[b] != '\n') b++;
        size_t e = b < sz ? b + 1 : b;
        char line[512];
        size_t ln = b - a < sizeof line - 1 ? b - a : sizeof line - 1;
        memcpy(line, src + a, ln);
        line[ln] = 0;
        char *l = trim(line);
        if (*l == '[') {
            char *r = strchr(l, ']');
            if (r) { *r = 0; in_sec = ieq(trim(l + 1), sec); if (in_sec) { have_sec = 1; ins = e; } }
        } else if (in_sec && *l && *l != ';') {
            char *eq = strchr(l, '=');
            if (eq) {
                *eq = 0;
                if (ieq(trim(l), key)) { rep_a = a; rep_b = b; found = 1; }
            }
            ins = e;
        }
        a = e;
    }
    char tmp[1200];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *o = fopen(tmp, "wb");
    if (!o) { free(src); return 0; }
    if (found) {
        size_t cut = rep_b;
        if (cut > rep_a && src[cut - 1] == '\r') cut--;
        fwrite(src, 1, rep_a, o);
        fprintf(o, "%s=%s", key, val);
        fwrite(src + cut, 1, sz - cut, o);
    } else if (have_sec) {
        fwrite(src, 1, ins, o);
        if (ins > 0 && src[ins - 1] != '\n') fputs(nlstr, o);
        fprintf(o, "%s=%s%s", key, val, nlstr);
        fwrite(src + ins, 1, sz - ins, o);
    } else {
        if (sz) fwrite(src, 1, sz, o);
        if (sz && src[sz - 1] != '\n') fputs(nlstr, o);
        fprintf(o, "%s[%s]%s%s=%s%s", sz ? nlstr : "", sec, nlstr, key, val, nlstr);
    }
    int ok = fclose(o) == 0;
    free(src);
    return ok && plat_replace_file(tmp, path);
}

/* ---- options ------------------------------------------------------------ */
void config_load(void) {
    opt.volume = ini_int("audio", "volume", 100);
    opt.clean = ini_int("audio", "clean", 1) != 0;
    opt.vol_music = ini_int("audio", "music", 100);
    opt.vol_sfx = ini_int("audio", "sfx", 100);
    opt.vol_voice = ini_int("audio", "dialogue", 100);
    { int *vv[3] = { &opt.vol_music, &opt.vol_sfx, &opt.vol_voice };
      for (int i = 0; i < 3; i++) { if (*vv[i] < 0) *vv[i] = 0; if (*vv[i] > 100) *vv[i] = 100; } }
    opt.fullscreen = ini_int("video", "fullscreen", 0);
    opt.vsync = ini_int("video", "vsync", 1);
    opt.smooth = ini_int("video", "smooth", 0);
    opt.aa = ini_int("video", "aa", 1);   /* 0 off, 1 downsample (default), 2 + FXAA */
    if (opt.aa < 0 || opt.aa > 2) opt.aa = 1;
    opt.aniso = ini_int("video", "aniso", 16);   /* 1 off, 2 / 4 / 8 / 16 (default) */
    if (opt.aniso < 1 || opt.aniso > 16) opt.aniso = 16;
    picture_options(0);
    opt.msaa = ini_int("video", "msaa", 1);   /* 1 off (default), 2 / 4 / 8 */
    if (opt.msaa < 1 || opt.msaa > 8) opt.msaa = 1;
    opt.internal = ini_int("video", "internal", 2);
    opt.subpixel = ini_int("video", "subpixel", 1); /* 0 off, 1 near only (default), 2 on */
    if (opt.subpixel < 0 || opt.subpixel > 2) opt.subpixel = 1;
    opt.renderer = ini_int("video", "renderer", 1) != 0;
    opt.late_present = ini_int("video", "overlap", 0) != 0;
    opt.analog_move = ini_int("input", "analog_move", 1) != 0;
    opt.rcam = ini_int("input", "rstick_camera", 1);
    if (opt.rcam < 0 || opt.rcam > 2) opt.rcam = 1;
    opt.rcam_invert = ini_int("input", "rstick_invert", 0) != 0;
    opt.golf_aim = ini_int("game", "golf_aim", 100);
    opt.chatter = ini_int("audio", "chatter", 0);
    if (opt.chatter < 0 || opt.chatter > 3) opt.chatter = 0;
#ifdef RT_OVERLAYS
    opt.pad2 = ini_int("input", "player2", 0);
    if (opt.pad2 < 0 || opt.pad2 > 2) opt.pad2 = 0;
    opt.motion = ini_int("video", "smooth_motion", 1) != 0;
#endif
    opt.note_fade = ini_int("audio", "note_fade", 1) != 0;
    opt.cine_music = ini_int("audio", "cine_music", 1) != 0;
    opt.voice_restore = ini_int("audio", "voice_restore", 1) != 0;
    opt.voice_hub = ini_int("audio", "voice_hub", 1) != 0;
    opt.voice_golf = ini_int("audio", "voice_golf", 1) != 0;
#ifdef __ANDROID__
    opt.view_ext = ini_int("video", "view_ext", 0);   /* phones: default Off (user 2026-12-13) */
#else
    opt.view_ext = ini_int("video", "view_ext", 2);   /* default Medium (user 2026-11-18) */
#endif
    if (opt.view_ext < 0 || opt.view_ext > 3) opt.view_ext = 2;
    opt.bar_roar = ini_int("audio", "bar_roar", 1);
    if (opt.bar_roar < 0 || opt.bar_roar > 2) opt.bar_roar = 1;
    opt.wall_bonk = ini_int("game", "wall_bonk", 1) != 0;
    opt.shot_walk = ini_int("game", "shot_walk", 1) != 0;
    opt.circus_jump = ini_int("game", "circus_jump", 1) != 0;
    opt.cut_smooth = ini_int("video", "cut_smooth", 1) != 0;
    /* "Let There Be Light" Fixes; an ini from before the merge (2026-11-19) may only have the old Ceiling Fan key */
    opt.light_fixes = ini_int("game", "light_fixes", ini_int("game", "fan_still", 1)) != 0;
    opt.fan_still = opt.night_furn = opt.hedge_leaves = opt.kitchen_arch = opt.ltbl_stairs = 1;
    opt.final_level = ini_int("game", "final_level", 1) != 0;
    opt.hub_world = ini_int("game", "hub_world", 1) != 0;
    opt.seasonal = ini_int("game", "seasonal", 1) != 0;
    opt.cookie_fixes = ini_int("game", "cookie_fixes", 1) != 0;
    opt.egg_fixes = ini_int("game", "egg_fixes", 1) != 0;
    opt.egg_angelica = ini_int("game", "egg_angelica", 1) != 0;
    opt.golf_fixes = ini_int("game", "golf_fixes", 1) != 0;
    /* Minor Fixes (2026-12-02): Character Turning + Armchair Cushion; an ini from before has the two old keys */
    opt.minor_fixes = ini_int("game", "minor_fixes",
        ini_int("game", "npc_turn", 1) && ini_int("game", "chair_cushion", 1)) != 0;
    opt.npc_turn = opt.chair_cushion = opt.banister_cap = opt.bath_ceiling = opt.drawer_top = opt.flower_fix = opt.portrait = opt.garage_opener = opt.toy_land = opt.minor_fixes;
    opt.no_timers = ini_int("game", "no_timers", 0) != 0;
    opt.rcam_override = ini_int("input", "rcam_override", 0) != 0;
    opt.first_person = ini_int("input", "first_person", 0) != 0;
    opt.fp_limbs = ini_int("input", "fp_limbs", 0) != 0;
    if (opt.golf_aim < 0) opt.golf_aim = 0;
    if (opt.golf_aim > 400) opt.golf_aim = 400;
    opt.skip_intro = ini_int("game", "skip_intro", 0) != 0;
    opt.skip_scenes = ini_int("game", "skip_scenes", 1) != 0;
    opt.tex_dump = ini_int("textures", "dump", 0) != 0;
    opt.discord = ini_int("discord", "enabled", 1) != 0;
    opt.ra = ini_int("retroachievements", "enabled", 0) != 0;
    ini_str("discord", "client_id", "", opt.discord_id, sizeof opt.discord_id);
    ini_str("discord", "image", "", opt.discord_image, sizeof opt.discord_image);
    ini_str("game", "disc", "", opt.disc, sizeof opt.disc);
#ifdef __ANDROID__
    opt.widescreen = ini_int("video", "widescreen", 2);   /* phones: fill the screen (19.5:9 and such) */
#else
    opt.widescreen = ini_int("video", "widescreen", 1);
#endif
    opt.stretch2d = ini_int("video", "stretch2d", 1) != 0;
    opt.widecull = ini_int("video", "widecull", 1) != 0;
    {   /* Renderer Fixes (one row since 2026-11-26): an ini from before has the three parts as separate keys; off if any was off */
#ifdef __ANDROID__
        /* Android: the object sort part is its own row, off by default (too slow on phone GPUs, see hw.h objsort_row) */
        const int old3 = ini_int("video", "depthfix", 1) && ini_int("video", "dupfix", 1);
        opt.render_fixes = ini_int("video", "render_fixes", old3) != 0;
        opt.objsort_row = ini_int("video", "objsort", 0) != 0;
        opt.depthfix = opt.dupfix = opt.render_fixes;
        opt.objsort = opt.render_fixes && opt.objsort_row;
#else
        const int old3 = ini_int("video", "depthfix", 1) && ini_int("video", "dupfix", 1) && ini_int("video", "objsort", 1);
        opt.render_fixes = ini_int("video", "render_fixes", old3) != 0;
        opt.depthfix = opt.dupfix = opt.objsort = opt.render_fixes;
#endif
    }
    opt.perspective = ini_int("video", "perspective", 1) != 0;
    opt.dither = ini_int("video", "dither", 1);
    if (opt.dither < 0 || opt.dither > 2) opt.dither = 1;
    opt.scale = ini_int("video", "scale", 3);
    opt.fps = ini_int("video", "fps", 60);
    if (opt.fps < 30) opt.fps = 30;
    if (opt.fps > 360) opt.fps = 360;
    opt.overclock = ini_int("video", "overclock", 4);
    opt.fixed_timestep = ini_int("video", "realtime_step", 1);
    if (opt.scale < 1) opt.scale = 1;
}

int fs_ini = -1;
int pad_style;

const char *pad_text(const char *s) {
    static const char *const pairs[][3] = {
        { "LB / RB, L1 / R1", "LB / RB", "L1 / R1" }, { "A / Cross", "A", "Cross" }, { "B / Circle", "B", "Circle" }, { "X / Square", "X", "Square" },
        { "Y / Triangle", "Y", "Triangle" }, { "LB / L1", "LB", "L1" }, { "RB / R1", "RB", "R1" },
        { "LT / L2", "LT", "L2" }, { "RT / R2", "RT", "R2" }, { "Back / Share", "Back", "Share" },
        { "Start / Options", "Start", "Options" } };
    static char buf[4][512];
    static int next;
    if (!pad_style || !s) return s;
    char *o = buf[next++ & 3];
    size_t n = 0;
    while (*s && n < sizeof buf[0] - 1) {
        size_t k = 0;
        for (; k < sizeof pairs / sizeof pairs[0]; k++)
            if (!strncmp(s, pairs[k][0], strlen(pairs[k][0]))) break;
        if (k < sizeof pairs / sizeof pairs[0]) {
            const char *r = pairs[k][pad_style];
            while (*r && n < sizeof buf[0] - 1) o[n++] = *r++;
            s += strlen(pairs[k][0]);
        } else {
            o[n++] = *s++;
        }
    }
    o[n] = 0;
    return o;
}

FILE *log_open(const char *dir, const char *sep) {
    char p[3][1100];
    for (int i = 0; i < 3; i++)
        snprintf(p[i], sizeof p[i], i ? "%s%srugrats.%d.log" : "%s%srugrats.log", dir, sep, i);
    remove(p[2]);
    rename(p[1], p[2]);
    rename(p[0], p[1]);
    return fopen(p[0], "w");
}

void config_env(void) {
    const char *e;
    if ((e = getenv("RECOMPLAUNCHER_PAD"))) pad_style = !strcmp(e, "xbox") ? 1 : !strcmp(e, "playstation") ? 2 : 0;
    if ((e = getenv("RUGRATS_PADNAMES"))) pad_style = atoi(e);   /* test: 0 both, 1 Xbox, 2 PlayStation */
    if (pad_style < 0 || pad_style > 2) pad_style = 0;
    if ((e = getenv("RECOMPLAUNCHER_MODE")) && !strcmp(e, "bigpicture") && !opt.fullscreen) {
        fs_ini = 0;
        opt.fullscreen = 1;
        rt_logf("fullscreen: RecompLauncher Big Picture mode (the ini keeps fullscreen=0)\n");
    }
    if ((e = getenv("RUGRATS_FPS"))) opt.fps = atoi(e);
    if ((e = getenv("RUGRATS_OC"))) opt.overclock = atoi(e);
    if ((e = getenv("RUGRATS_STEP"))) opt.fixed_timestep = atoi(e);
    if ((e = getenv("RUGRATS_RES"))) opt.internal = atoi(e);
    if ((e = getenv("RUGRATS_SUBPX"))) { opt.subpixel = atoi(e); if (opt.subpixel < 0 || opt.subpixel > 2) opt.subpixel = 1; }
    if ((e = getenv("RUGRATS_RENDERER"))) opt.renderer = atoi(e) != 0;
    if ((e = getenv("RUGRATS_WIDECULL"))) opt.widecull = atoi(e) != 0;
    if ((e = getenv("RUGRATS_STRETCH2D"))) opt.stretch2d = atoi(e) != 0;
    if ((e = getenv("RUGRATS_RENDERFIXES"))) opt.render_fixes = opt.depthfix = opt.dupfix = opt.objsort = atoi(e) != 0;
#ifdef __ANDROID__
    if (e) opt.objsort = opt.render_fixes && opt.objsort_row;   /* the separate row still applies */
#endif
    if ((e = getenv("RUGRATS_DEPTHFIX"))) opt.depthfix = atoi(e) != 0;
    if ((e = getenv("RUGRATS_DUPFIX"))) opt.dupfix = atoi(e) != 0;
    if ((e = getenv("RUGRATS_OBJSORT"))) opt.objsort = atoi(e) != 0;
    if ((e = getenv("RUGRATS_PERSP"))) opt.perspective = atoi(e) != 0;
    if ((e = getenv("RUGRATS_MSAA"))) { opt.msaa = atoi(e); if (opt.msaa < 1 || opt.msaa > 8) opt.msaa = 1; }
    picture_options(1);
    if ((e = getenv("RUGRATS_ANISO"))) { opt.aniso = atoi(e); if (opt.aniso < 1 || opt.aniso > 16) opt.aniso = 1; }
    if ((e = getenv("RUGRATS_AA"))) { opt.aa = atoi(e); if (opt.aa < 0 || opt.aa > 2) opt.aa = 1; }
    if ((e = getenv("RUGRATS_DITHER"))) { opt.dither = atoi(e); if (opt.dither < 0 || opt.dither > 2) opt.dither = 1; }
    if ((e = getenv("RUGRATS_OVERLAP"))) opt.late_present = atoi(e) != 0;
    if ((e = getenv("RUGRATS_RCAM"))) opt.rcam = atoi(e);
    if ((e = getenv("RUGRATS_ANALOG"))) opt.analog_move = atoi(e) != 0;
    if ((e = getenv("RUGRATS_GOLFAIM"))) opt.golf_aim = atoi(e);
    if ((e = getenv("RUGRATS_CHATTER"))) opt.chatter = atoi(e) & 3;
    if ((e = getenv("RUGRATS_NOTEFADE"))) opt.note_fade = atoi(e) != 0;
    if ((e = getenv("RUGRATS_CINEMUSIC"))) opt.cine_music = atoi(e) != 0;
    if ((e = getenv("RUGRATS_RESTORE"))) opt.voice_restore = atoi(e) != 0;
    if ((e = getenv("RUGRATS_HUBLINES"))) opt.voice_hub = atoi(e) != 0;
    if ((e = getenv("RUGRATS_GOLFVOX"))) opt.voice_golf = atoi(e) != 0;
    if ((e = getenv("RUGRATS_VIEWEXT"))) opt.view_ext = atoi(e) & 3;
    if ((e = getenv("RUGRATS_BARROAR"))) { opt.bar_roar = atoi(e); if (opt.bar_roar < 0 || opt.bar_roar > 2) opt.bar_roar = 1; }
    if ((e = getenv("RUGRATS_RCAMOVR"))) opt.rcam_override = atoi(e) != 0;
    if ((e = getenv("RUGRATS_FIRSTPERSON"))) opt.first_person = atoi(e) != 0;
    if ((e = getenv("RUGRATS_FPLIMBS"))) opt.fp_limbs = atoi(e) != 0;
    if ((e = getenv("RUGRATS_WALLBONK"))) opt.wall_bonk = atoi(e) != 0;
    if ((e = getenv("RUGRATS_SHOTWALK"))) opt.shot_walk = atoi(e) != 0;
    if ((e = getenv("RUGRATS_GOLFFIXES"))) opt.golf_fixes = atoi(e) != 0;
    if ((e = getenv("RUGRATS_MINORFIXES"))) opt.npc_turn = opt.chair_cushion = opt.banister_cap = opt.bath_ceiling = opt.drawer_top = opt.flower_fix = opt.portrait = opt.garage_opener = opt.toy_land = opt.minor_fixes = atoi(e) != 0;
    if ((e = getenv("RUGRATS_NPCTURN"))) opt.npc_turn = atoi(e) != 0;      /* debug: one part alone */
    if ((e = getenv("RUGRATS_CIRCUSJUMP"))) opt.circus_jump = atoi(e) != 0;
    if ((e = getenv("RUGRATS_CLEAN"))) opt.clean = atoi(e) != 0;
    if ((e = getenv("RUGRATS_MOTION"))) opt.motion = atoi(e) != 0;
    if ((e = getenv("RUGRATS_CUTSMOOTHOPT"))) opt.cut_smooth = atoi(e) != 0;
    if ((e = getenv("RUGRATS_LIGHTFIXES"))) opt.light_fixes = atoi(e) != 0;
    if ((e = getenv("RUGRATS_CUSHION"))) opt.chair_cushion = atoi(e) != 0;
    if ((e = getenv("RUGRATS_BANISTER"))) opt.banister_cap = atoi(e) != 0;   /* debug: one part alone */
    if ((e = getenv("RUGRATS_DRAWERTOP"))) opt.drawer_top = atoi(e) != 0;   /* debug: one part alone */
    if ((e = getenv("RUGRATS_FLOWERS"))) opt.flower_fix = atoi(e) != 0;   /* debug: one part alone */
    if ((e = getenv("RUGRATS_PORTRAIT"))) opt.portrait = atoi(e) != 0;   /* debug: one part alone */
    if ((e = getenv("RUGRATS_GARAGE"))) opt.garage_opener = atoi(e) != 0;   /* debug: one part alone */
    if ((e = getenv("RUGRATS_TOYLAND"))) opt.toy_land = atoi(e) != 0;      /* debug: one part alone */
    if ((e = getenv("RUGRATS_FANSTILL"))) opt.fan_still = atoi(e) != 0;     /* debug: one part alone */
    if ((e = getenv("RUGRATS_NIGHTFURN"))) opt.night_furn = atoi(e) != 0;
    if ((e = getenv("RUGRATS_HEDGELEAVES"))) opt.hedge_leaves = atoi(e) != 0;
    if ((e = getenv("RUGRATS_KITCHENARCH"))) opt.kitchen_arch = atoi(e) != 0;
    if ((e = getenv("RUGRATS_LTBLSTAIRS"))) opt.ltbl_stairs = atoi(e) != 0;
    if ((e = getenv("RUGRATS_FINALLEVEL"))) opt.final_level = atoi(e) != 0;
    if ((e = getenv("RUGRATS_VOLS"))) sscanf(e, "%d,%d,%d", &opt.vol_music, &opt.vol_sfx, &opt.vol_voice); /* music,sfx,dialogue */
    if ((e = getenv("RUGRATS_SKIPINTRO"))) opt.skip_intro = atoi(e) != 0;
}

/* ---- frame ---------------------------------------------------------------- */
void gpu_display(int *x, int *y, int *w, int *h, int *is24, int *off);

/* The shape of the picture in a cw x ch window; the GTE squeeze is set to match, so the 3D world is wider, never
   stretched. Fill screen takes the window's own shape, kept between 4:3 and 21:9: wider still shows what the game
   never staged at the edges. The game can ask for less (hooks_max_aspect). */
void gte_set_aspect(double a);
double hooks_max_aspect(void);
double frame_aspect(int cw, int ch) {
    const double narrow = 4.0 / 3.0, wide = 21.0 / 9.0, most = hooks_max_aspect();
    double a = opt.widescreen == WS_OFF ? narrow : opt.widescreen == WS_21_9 ? wide : 16.0 / 9.0;
    if (opt.widescreen == WS_FILL && cw > 0 && ch > 0) a = (double)cw / ch;
    if (a > wide) a = wide;
    if (a > most) a = most;
    if (a < narrow) a = narrow;
    gte_set_aspect(a);
    return a;
}

/* width of a windowed picture ch lines high (Fill screen starts as 16:9; the window can then take any shape) */
int window_width(int ch) { return opt.widescreen == WS_21_9 ? ch * 21 / 9 : opt.widescreen ? ch * 16 / 9 : ch * 4 / 3; }

/* F9: widescreen off, and back to the shape it had */
void widescreen_toggle(void) {
    static int last = WS_16_9;
    if (opt.widescreen) { last = opt.widescreen; opt.widescreen = WS_OFF; }
    else opt.widescreen = last;
}

void host_frame_rgb32(uint32_t **fbp, size_t *cap, int *fb_w, int *fb_h) {
    int x, y, w, h, is24, off;
    gpu_display(&x, &y, &w, &h, &is24, &off);
    if (w > 640) w = 640;
    if (h > 512) h = 512;
    static uint32_t lut[32768];
    if (!lut[32767]) /* 15-bit BGR -> 0x00RRGGBB */
        for (int p = 0; p < 32768; p++)
            lut[p] = ((uint32_t)(p & 31) << 19) | ((uint32_t)((p >> 5) & 31) << 11) | ((uint32_t)((p >> 10) & 31) << 3);
    /* display off (e.g. between movies): a native-size black frame. Before 2026-11-07 this read the whole GPU picture
       back first (~50 ms at 9x) and cleared/uploaded a 9x-sized frame, which set off the auto frame-rate limiter and
       made the next movies judder at 84-114 fps. */
    if (off) {
        if ((size_t)w * h > *cap) { uint32_t *n = realloc(*fbp, (size_t)w * h * 4); if (!n) return; *fbp = n; *cap = (size_t)w * h; }
        *fb_w = w; *fb_h = h;
        memset(*fbp, 0, (size_t)w * h * 4);
        return;
    }
    int s = is24 ? 1 : gpu_scale(); /* 24-bit (movie) frames come from native VRAM */
    size_t need = (size_t)w * s * h * s;
    if (need > *cap) {
        uint32_t *n = realloc(*fbp, need * 4);
        if (!n) { s = 1; } else { *fbp = n; *cap = need; }
    }
    uint32_t *fb = *fbp;
    if (!is24 && (s > 1 || gpu_hw_on())) { /* the GPU renderer's target also at 1x (native VRAM is not kept) */
        int hw = 1024 * s, hh = 512 * s;
        *fb_w = w * s; *fb_h = h * s;
        if (gpu_read_rgb32(x * s, y * s, *fb_w, *fb_h, fb)) return;
        const uint16_t *hv = gpu_vram_hr();
        for (int yy = 0; yy < *fb_h; yy++) {
            uint32_t *d = fb + (size_t)yy * *fb_w;
            const uint16_t *src = hv + (size_t)((y * s + yy) % hh) * hw;
            int sx = x * s;
            if (sx + *fb_w <= hw) for (int xx = 0; xx < *fb_w; xx++) d[xx] = lut[src[sx + xx] & 0x7FFF];
            else for (int xx = 0; xx < *fb_w; xx++) d[xx] = lut[src[(sx + xx) % hw] & 0x7FFF];
        }
        return;
    }
    *fb_w = w; *fb_h = h;
    for (int yy = 0; yy < h; yy++) {
        uint32_t *d = fb + yy * w;
        int vy = (y + yy) & 511;
        if (!is24) {
            for (int xx = 0; xx < w; xx++) d[xx] = lut[vram[vy * 1024 + ((x + xx) & 1023)] & 0x7FFF];
        } else {
            const uint8_t *src = (const uint8_t *)&vram[vy * 1024];
            for (int xx = 0; xx < w; xx++) {
                int bo = (x * 2 + xx * 3) & 2047;
                uint32_t r = src[bo], gg = src[(bo + 1) & 2047], b = src[(bo + 2) & 2047];
                d[xx] = (r << 16) | (gg << 8) | b;
            }
        }
    }
}
