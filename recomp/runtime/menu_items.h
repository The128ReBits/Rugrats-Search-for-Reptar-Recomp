/* Options menu rows, shared by host_win32.c (the F1 menu) and host_sdl.c (the pause menu's Settings pages), so both
   offer the same settings with the same labels, values, ini keys and hints. Not an ordinary header: a host includes it
   once, where the table belongs, after defining what the rows call that differs per host:
     int want_fs, show_fps, state_slot; const char *const rend_names[2];
     void ap_window(void), ap_fs(void), ap_title(void), ap_res(void), show_vsync(int, char *, int);
     void ac_resume(void), ac_levels(void), ac_mods(void), ac_binds(void), ac_qsave(void), ac_qload(void), ac_quit(void);
   MENU_NO_WINDOW leaves out Window size and Fullscreen, MENU_NO_DISCORD the Discord row (Android).
   To add a setting, add a row to menu_items[]. lvl_list[] is the Level Select list (Debug page). */
enum { MI_CHOICE, MI_ACTION };
typedef struct {
    const char *label;
    int kind;
    int *val;                       /* MI_CHOICE: the setting */
    const int *vals; int nvals;     /* allowed values, ascending */
    const char *const *names;       /* text per value, or NULL to use fmt / show */
    const char *fmt;                /* printf format for the value */
    void (*show)(int v, char *out, int n);
    const char *sec, *key;          /* ini location, NULL = not saved */
    void (*apply)(void);            /* called after a change (or the action for MI_ACTION) */
    const char *hint;
    int tab;                        /* page (T_*); T_ACTIONS rows show under every page */
    const char *section;            /* non-NULL: a sub-heading row with this text is drawn above the row */
    int tight;                      /* MI_ACTION: right under the row above (no empty row before it) */
} MenuItem;
#include "plat.h"
#ifdef PLAT_D3D11   /* light and colours exist in this renderer only */
#define PICTURE_T T_LIGHT, T_COLOUR,
#define PICTURE_TAB "Light", "Colour",
#else
#define PICTURE_T
#define PICTURE_TAB
#endif
#ifndef RT_OVERLAYS
enum { T_DISPLAY, T_VIDEO, PICTURE_T T_AUDIO, T_GAME, T_ENH, T_DEBUG, T_COUNT, T_ACTIONS = T_COUNT };
static const char *const tab_names[T_COUNT] = { "Display", "Video", PICTURE_TAB "Audio", "Game/Input", "Enhancements", "Debug" };
#else   /* another game on this engine (overlay.h): no rows about this game's own fixes and levels */
enum { T_DISPLAY, T_VIDEO, PICTURE_T T_AUDIO, T_GAME, T_COUNT, T_ACTIONS = T_COUNT, T_DEBUG = T_GAME };
static const char *const tab_names[T_COUNT] = { "Display", "Video", PICTURE_TAB "Audio", "Game/Input" };
#endif
static const char *const off_on[] = { "Off", "On" };
#ifndef RT_OVERLAYS
static const char *const skip_names[] = { "Triangle", "Triangle, X, Start" };
#else
static const char *const pad2_names[] = { "2nd Xbox pad", "Keyboard", "Xbox pad" };
#endif
static const char *const finallevel_names[] = { "Default", "Enhanced" };
static const char *const shotwalk_names[] = { "Original", "Fixed" };
static const char *const fplimbs_names[] = { "Hidden", "Shown" };
static const char *const subpx_names[] = { "Off", "Near only", "On" };
static const char *const filt_names[] = { "Sharp", "Smooth" };
static const char *const aa_names[] = { "Off", "Downsample", "Downsample + FXAA" };
static const int v_aa[] = { 0, 1, 2 };
static const char *const aniso_names[] = { "Off", "2x", "4x", "8x", "16x" };
static const int v_aniso[] = { 1, 2, 4, 8, 16 };
#ifdef PLAT_D3D11
static const char *const light_names[] = { "Off", "Soft", "Strong", "Very strong" };
static const char *const range_names[] = { "Near", "Medium", "Far" };
static const char *const quality_names[] = { "Low", "Medium", "High" };
static const char *const bounce_names[] = { "Off", "Low", "Medium", "High" };
static const char *const reflect_names[] = { "Off", "Soft", "Waxed", "Mirror" };
static const char *const outline_names[] = { "Off", "Thin", "Thick" };
static const char *const look_names[] = { "Original", "Vivid", "Cinema", "Soft", "Night", "Black and white", "Old tape" };
static const char *const screen_names[] = { "Plain", "Scanlines", "CRT", "Curved CRT" };
static const int v_n[] = { 0, 1, 2, 3, 4, 5, 6 };
static const int v_pct[] = { 50, 60, 70, 80, 85, 90, 95, 100, 105, 110, 115, 120, 130, 140, 150 };
static const int v_sat[] = { 0, 25, 50, 70, 80, 90, 100, 110, 120, 130, 150, 175, 200 };
static const int v_temp[] = { -50, -40, -30, -20, -10, 0, 10, 20, 30, 40, 50 };
static void show_temp(int v, char *out, int n) {
    if (v) snprintf(out, n, "%s %d", v < 0 ? "Cold" : "Warm", abs(v)); else snprintf(out, n, "Neutral");
}
#endif
static const char *const msaa_names[] = { "Off", "2x", "4x", "8x" };
static const int v_msaa[] = { 1, 2, 4, 8 };
static const char *const rcam_names[] = { "Off", "On", "On, auto-center" };
static const char *const rcam_inv_names[] = { "Normal", "Inverted" };
static const int v_rcam[] = { 0, 1, 2 };
static const char *const chatter_names[] = { "Original", "Less often", "Rarely", "Off" };
static const int v_chatter[] = { 0, 1, 2, 3 };
static const char *const viewext_names[] = { "Off", "Short", "Medium", "Full" };
static const char *const barsnd_names[] = { "Chime + roar", "Chime only", "Off" };
static const char *const dither_names[] = { "Original", "Off", "Off + full colour" };
static const int v_dither[] = { 1, 0, 2 };   /* ini values: 1 original, 0 off, 2 off + full colour */
static const int v_barsnd[] = { 1, 0, 2 };   /* ini values: 1 original, 0 chime only (old "roar off"), 2 none */
static const int v_golf[] = { 0, 25, 50, 75, 100, 150, 200 };
static void show_golf(int v, char *out, int n) {
    if (v <= 0) snprintf(out, n, "Uncorrected");
    else if (v == 100) snprintf(out, n, "100%% (PS1)");
    else snprintf(out, n, "%d%%", v);
}
static const int v_bool[] = { 0, 1 };
#ifdef RT_OVERLAYS
static const int v_pad2[] = { 0, 1, 2 };
#endif
#ifdef RA_ENABLED   /* ra.c: builds with rcheevos */
void ra_apply(void);
void ra_status(char *out, int n);
static void show_ra(int v, char *out, int n) { (void)v; ra_status(out, n); }
#endif
static const int v_ws[] = { WS_OFF, WS_16_9, WS_21_9, WS_FILL };
static const char *const ws_names[] = { "Off", "16:9", "21:9", "Fill screen" };
static const int v_scale[] = { 1, 2, 3, 4, 5, 6 };
static const int v_fps[] = { 60, 75, 100, 120, 144, 150, 165, 240 };
static const int v_vol[] = { 0, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100 };
static const int v_oc[] = { 1, 2, 3, 4, 6, 8 };
static const int v_res[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9 };

#ifndef MENU_NO_WINDOW
static void show_scale(int v, char *out, int n) {
    snprintf(out, n, "%dx  (%d x %d)", v, window_width(240 * v), 240 * v);
}
#endif
#ifdef __ANDROID__
static void ap_renderfix(void) { opt.depthfix = opt.dupfix = opt.render_fixes; opt.objsort = opt.render_fixes && opt.objsort_row; }   /* Renderer Fixes, Fix model sort glitches */
#else
static void ap_renderfix(void) { opt.depthfix = opt.dupfix = opt.objsort = opt.render_fixes; }   /* Renderer Fixes */
#endif
static void ap_minorfix(void) { opt.npc_turn = opt.chair_cushion = opt.banister_cap = opt.bath_ceiling = opt.drawer_top = opt.flower_fix = opt.portrait = opt.garage_opener = opt.toy_land = opt.minor_fixes; }              /* Minor Fixes */
static void show_res(int v, char *out, int n) {
    const char *tag = v == 9 ? "4K" : v == 6 ? "1440p" : v == 4 ? "~1080p" : NULL;   /* short: must fit the value box */
    if (tag) snprintf(out, n, "%dx  (%s)", v, tag);
    else snprintf(out, n, "%dx  (%d x %d)", v, 320 * v, 240 * v);
}
static void ap_texdump(void) { void tex_set_dump(int); tex_set_dump(opt.tex_dump); }
static const int v_slot[] = { 1, 2, 3, 4 };
static void show_slot(int v, char *out, int n) { snprintf(out, n, "%d%s", v, state_slot_exists(v) ? "  (used)" : "  (empty)"); }
/* Debug page: puzzle pieces / Reptar bars, read from game RAM when the menu opens, written on change (hooks.c
   hooks_dbg_*). Only once a level has run (hooks_level >= 1): before that the progress block is not the player's. */
extern int hooks_level;
int hooks_dbg_pieces(void), hooks_dbg_bars(void);
void hooks_dbg_set_pieces(int n), hooks_dbg_set_bars(int n);
static int dbg_pieces, dbg_bars;
extern int hooks_freecam;   /* Debug Freecam (hooks.c), not saved */
static int v_pieces[13], v_bars[100];
static int dbg_ingame(void) { return hooks_level >= 1; }
static void dbg_sync(void) {
    for (int i = 0; i < 13; i++) v_pieces[i] = i;
    for (int i = 0; i < 100; i++) v_bars[i] = i;
    dbg_pieces = dbg_ingame() ? hooks_dbg_pieces() : 0;
    dbg_bars = dbg_ingame() ? hooks_dbg_bars() : 0;
    if (dbg_bars > 99) dbg_bars = 99;
}
static void ap_pieces(void) { if (dbg_ingame()) hooks_dbg_set_pieces(dbg_pieces); dbg_sync(); }
static void ap_bars(void) { if (dbg_ingame()) hooks_dbg_set_bars(dbg_bars); dbg_sync(); }
static void show_pieces(int v, char *out, int n) {
    if (!dbg_ingame()) snprintf(out, n, "In game only"); else snprintf(out, n, "%d of 12", v);
}
static void show_bars(int v, char *out, int n) {
    if (!dbg_ingame()) snprintf(out, n, "In game only"); else snprintf(out, n, "%d", v);
}

static MenuItem menu_items[] = {
#ifndef MENU_NO_WINDOW
    { "Window size", MI_CHOICE, &opt.scale, v_scale, 6, NULL, NULL, show_scale, "video", "scale", ap_window,
      "Window size in windowed mode (multiple of the PS1's 320x240).", T_DISPLAY },
#endif
#ifndef MENU_NO_WINDOW
    { "Fullscreen", MI_CHOICE, &want_fs, v_bool, 2, off_on, NULL, NULL, "video", "fullscreen", ap_fs,
      "Borderless fullscreen. Also F11 or Alt+Enter.", T_DISPLAY },
#endif
    { "Widescreen", MI_CHOICE, &opt.widescreen, v_ws, 4, ws_names, NULL, NULL, "video", "widescreen", ap_window,
      "A wider view of the 3D world, not a stretched one. Fill screen matches the screen's shape, up to 21:9. "
      "Stretch 2D picks how menus, HUD and text are shown (Off looks best at 21:9).", T_DISPLAY },
    { "Stretch 2D", MI_CHOICE, &opt.stretch2d, v_bool, 2, off_on, NULL, NULL, "video", "stretch2d", NULL,
      "On: menus, HUD and text fill the wide screen (stretched). Off: they keep their original 4:3 shape, centred (GPU renderer).", T_DISPLAY },
    { "Frame rate", MI_CHOICE, &opt.fps, v_fps, 8, NULL, "%d fps", NULL, "video", "fps", ap_title,
      "Gameplay frame rate. 60, 75, 100 and 150 give perfectly even motion.", T_DISPLAY },
    { "VSync", MI_CHOICE, &opt.vsync, v_bool, 2, NULL, NULL, show_vsync, "video", "vsync", NULL,
      "On: no tearing; locks to the display when it runs at the frame rate. Off: lowest lag, G-Sync/FreeSync.", T_DISPLAY },
    { "Internal resolution", MI_CHOICE, &opt.internal, v_res, 9, NULL, NULL, show_res, "video", "internal", ap_res,
      "Sharper 3D and 2D. 4x is about 1080p, 6x 1440p, 9x 4K (2160 lines). Cheap on the GPU renderer; CPU renderer: above 4x needs a strong CPU.", T_VIDEO },
    { "Renderer", MI_CHOICE, &opt.renderer, v_bool, 2, rend_names, NULL, NULL, "video", "renderer", ap_res,
      "GPU: the graphics card draws the picture (fast at any resolution, 1x too). CPU: drawn on the processor (old path).", T_VIDEO },
    { "FPS counter", MI_CHOICE, &show_fps, v_bool, 2, off_on, NULL, NULL, "video", "fps_counter", NULL,
      "Shows the frames per second actually displayed, top-right. Keyboard: F3.", T_VIDEO },
    { "Filter", MI_CHOICE, &opt.smooth, v_bool, 2, filt_names, NULL, NULL, "video", "smooth", NULL,
      "Sharp keeps the original pixels. Smooth blurs them when scaled up.", T_VIDEO },
    { "Anti-aliasing", MI_CHOICE, &opt.aa, v_aa, 3, aa_names, NULL, NULL, "video", "aa", NULL,
      "Downsample: internal resolution above the window is averaged down (smooth edges; try 9x). FXAA also smooths edges (slight blur).", T_VIDEO },
    { "Anisotropic filtering", MI_CHOICE, &opt.aniso, v_aniso, 5, aniso_names, NULL, NULL, "video", "aniso", NULL,
      "Far and slanted floors and walls stop shimmering: squeezed textures are averaged. Close-up texels stay sharp. GPU renderer.", T_VIDEO },
    { "MSAA", MI_CHOICE, &opt.msaa, v_msaa, 4, msaa_names, NULL, NULL, "video", "msaa", ap_res,
      "Smooth polygon edges by multisampling (GPU renderer). Uses a lot of video memory at high internal resolution (4x at 9x: ~2 GB).", T_VIDEO },
    { "Dithering", MI_CHOICE, &opt.dither, v_dither, 3, dither_names, NULL, NULL, "video", "dither", NULL,
      "Removes the PS1's checkered dither pattern. Full colour also removes colour banding (GPU renderer).", T_VIDEO },
    { "Sub-pixel 3D", MI_CHOICE, &opt.subpixel, v_rcam, 3, subpx_names, NULL, NULL, "video", "subpixel", NULL,
      "Smooth 3D (no wobble). Near only: far scenery stays on whole pixels, so its seams stay shut. On: all. Off: original.", T_VIDEO },
    { "Frame overlap", MI_CHOICE, &opt.late_present, v_bool, 2, off_on, NULL, NULL, "video", "overlap", NULL,
      "On: at 2x-4x each frame is shown one frame later so the render threads keep working. More fps, +1 frame lag.", T_VIDEO,
      "Fixes" },
    { "Perspective textures", MI_CHOICE, &opt.perspective, v_bool, 2, off_on, NULL, NULL, "video", "perspective", NULL,
      "On: textures on walls and floors stay straight (no PS1 warping on big near walls). Needs Renderer Fixes. Off: original.", T_VIDEO },
#ifdef __ANDROID__
    { "Renderer Fixes", MI_CHOICE, &opt.render_fixes, v_bool, 2, off_on, NULL, NULL, "video", "render_fixes", ap_renderfix,
      "Objects stay hidden behind nearer walls; doubled faces no longer flicker (toy store stands); props right at the camera keep their faces up to the screen edge. Off: original.", T_VIDEO },
    { "Fix model sort glitches", MI_CHOICE, &opt.objsort_row, v_bool, 2, off_on, NULL, NULL, "video", "objsort", ap_renderfix,
      "A model's solid parts hide its parts behind them (toy store box tops). Needs Renderer Fixes. Slow on phones: expect a much lower frame rate. Off: original.", T_VIDEO },
#else
    { "Renderer Fixes", MI_CHOICE, &opt.render_fixes, v_bool, 2, off_on, NULL, NULL, "video", "render_fixes", ap_renderfix,
      "Objects stay hidden behind nearer walls; doubled faces no longer flicker (toy store stands); a model's solid parts hide its parts behind them (toy store box tops); props right at the camera keep their faces up to the screen edge. Off: original.", T_VIDEO },
#endif
#ifdef PLAT_D3D11
    { "Ambient occlusion", MI_CHOICE, &opt.ao, v_n, 4, light_names, NULL, NULL, "video", "ao", NULL,
      "Horizon-based shadows in corners and where things touch the floor or a wall. The original has none. Hold F2 to compare. GPU renderer, needs Renderer Fixes.", T_LIGHT },
    { "Occlusion reach", MI_CHOICE, &opt.ao_range, v_n, 3, range_names, NULL, NULL, "video", "ao_range", NULL,
      "How far from a corner or an object the ambient occlusion reaches.", T_LIGHT },
    { "Bounced light", MI_CHOICE, &opt.gi, v_n, 4, bounce_names, NULL, NULL, "video", "gi", NULL,
      "Coloured surfaces light up what is next to them: a red wall gives the floor a red touch. Only adds light.", T_LIGHT },
    { "Contact shadows", MI_CHOICE, &opt.shadows, v_n, 3, light_names, NULL, NULL, "video", "shadows", NULL,
      "Characters and furniture throw a short shadow, as from a lamp above.", T_LIGHT },
    { "Floor reflections", MI_CHOICE, &opt.reflect, v_n, 4, reflect_names, NULL, NULL, "video", "reflect", NULL,
      "Floors reflect what stands on them, more at a flat angle. Only what is in the picture can be reflected.", T_LIGHT },
    { "Glow", MI_CHOICE, &opt.bloom, v_n, 4, bounce_names, NULL, NULL, "video", "bloom", NULL,
      "Bright parts (lamps, windows, sky) glow into what is around them.", T_LIGHT },
    { "Outlines", MI_CHOICE, &opt.outline, v_n, 3, outline_names, NULL, NULL, "video", "outline", NULL,
      "Dark lines around characters and things, like the cartoon.", T_LIGHT },
    { "Depth of field", MI_CHOICE, &opt.dof, v_n, 4, bounce_names, NULL, NULL, "video", "dof", NULL,
      "Scenery far behind the player is out of focus.", T_LIGHT },
    { "Light quality", MI_CHOICE, &opt.light_quality, v_n, 3, quality_names, NULL, NULL, "video", "light_quality", NULL,
      "Samples and resolution of ambient occlusion, bounced light and shadows. Low is enough for a weak graphics card.", T_LIGHT },
    { "Look", MI_CHOICE, &opt.look, v_n, 7, look_names, NULL, NULL, "video", "look", NULL,
      "Changes all colours at once. Original: the colours of the disc. Hold F2 to compare.", T_COLOUR },
    { "Brightness", MI_CHOICE, &opt.brightness, v_pct, 15, NULL, "%d%%", NULL, "video", "brightness", NULL,
      "Overall brightness.", T_COLOUR },
    { "Contrast", MI_CHOICE, &opt.contrast, v_pct, 15, NULL, "%d%%", NULL, "video", "contrast", NULL,
      "Difference between dark and bright.", T_COLOUR },
    { "Saturation", MI_CHOICE, &opt.saturation, v_sat, 13, NULL, "%d%%", NULL, "video", "saturation", NULL,
      "How strong the colours are. 0 % is black and white.", T_COLOUR },
    { "Gamma", MI_CHOICE, &opt.gamma, v_pct, 15, NULL, "%d%%", NULL, "video", "gamma", NULL,
      "Brightness of the middle tones: higher shows more in dark levels.", T_COLOUR },
    { "Temperature", MI_CHOICE, &opt.temperature, v_temp, 11, NULL, NULL, show_temp, "video", "temperature", NULL,
      "Colder (blue) or warmer (orange) picture.", T_COLOUR },
    { "Sharpening", MI_CHOICE, &opt.sharpen, v_n, 4, bounce_names, NULL, NULL, "video", "sharpen", NULL,
      "Clearer edges and texture detail.", T_COLOUR },
    { "Dark corners", MI_CHOICE, &opt.vignette, v_n, 3, light_names, NULL, NULL, "video", "vignette", NULL,
      "The corners of the picture get darker.", T_COLOUR },
    { "Film grain", MI_CHOICE, &opt.grain, v_n, 3, light_names, NULL, NULL, "video", "grain", NULL,
      "Fine moving grain, as on film.", T_COLOUR },
    { "Screen", MI_CHOICE, &opt.screen, v_n, 4, screen_names, NULL, NULL, "video", "screen", NULL,
      "Scanlines or an old television. Best at a high internal resolution and in fullscreen.", T_COLOUR },
#endif
    { "Volume", MI_CHOICE, &opt.volume, v_vol, 11, NULL, "%d%%", NULL, "audio", "volume", NULL,
      "Master volume.", T_AUDIO, "Audio" },
    { "Music", MI_CHOICE, &opt.vol_music, v_vol, 11, NULL, "%d%%", NULL, "audio", "music", NULL,
      "Background music.", T_AUDIO },
    { "Sound effects", MI_CHOICE, &opt.vol_sfx, v_vol, 11, NULL, "%d%%", NULL, "audio", "sfx", NULL,
      "Effects and ambient sounds.", T_AUDIO },
    { "Dialogue", MI_CHOICE, &opt.vol_voice, v_vol, 11, NULL, "%d%%", NULL, "audio", "dialogue", NULL,
      "Spoken lines in play and in-game cutscenes. Movies follow only the master volume.", T_AUDIO },
    { "Clean Sound", MI_CHOICE, &opt.clean, v_bool, 2, off_on, NULL, NULL, "audio", "clean", NULL,
      "On: music and effects keep their treble and loud moments don't distort. Off: muffled, as the PS1 plays them.", T_AUDIO },
#ifndef RT_OVERLAYS
    { "Chatter Frequency", MI_CHOICE, &opt.chatter, v_chatter, 4, chatter_names, NULL, NULL, "audio", "chatter", NULL,
      "How often the babies say random lines while you play. Cutscenes are not affected.", T_AUDIO,
      "Fixes/Enhancements" },
    { "Restored Lines", MI_CHOICE, &opt.voice_restore, v_bool, 2, off_on, NULL, NULL, "audio", "voice_restore", NULL,
      "On: lines the game recorded but never plays come back: in random chatter (unheard first, then repeating), the deli clerks in the pie gallery, Phil's trike target landing.", T_AUDIO },
    { "Unused Hub Lines", MI_CHOICE, &opt.voice_hub, v_bool, 2, off_on, NULL, NULL, "audio", "voice_hub", NULL,
      "On: in the house between levels, Tommy now and then says one of his unused lines (needs Restored Lines On).", T_AUDIO },
    { "Golf Reactions", MI_CHOICE, &opt.voice_golf, v_bool, 2, off_on, NULL, NULL, "audio", "voice_golf", NULL,
      "On: mini golf babies react to hole in one, birdie, bogey and over par, and sometimes while the ball rolls. Off: original.", T_AUDIO },
    { "Reptar Bar Sound", MI_CHOICE, &opt.bar_roar, v_barsnd, 3, barsnd_names, NULL, NULL, "audio", "bar_roar", NULL,
      "The sound when you pick up a Reptar bar: the original chime and roar, the chime alone, or nothing.", T_AUDIO },
#endif
    { "Note Fade-out", MI_CHOICE, &opt.note_fade, v_bool, 2, off_on, NULL, NULL, "audio", "note_fade", NULL,
      "On: music notes the game cuts off instantly fade out over a few milliseconds instead (removes the clicks).", T_AUDIO },
#if defined(RT_OVERLAYS) && defined(PLAT_D3D11)
    { "Smooth Motion", MI_CHOICE, &opt.motion, v_bool, 2, off_on, NULL, NULL, "video", "smooth_motion", NULL,
      "On: the pictures between the game's own 20 to 30 a second are drawn too, so everything moves smoothly. Same speed, no delay. Off: original.", T_VIDEO },
#endif
#ifndef RT_OVERLAYS
    { "Cutscene Music", MI_CHOICE, &opt.cine_music, v_bool, 2, shotwalk_names, NULL, NULL, "audio", "cine_music", NULL,
      "Fixed: when one cutscene follows another (end of Chuckie's Glasses), the level music stops as it should. "
      "Original: the level music keeps playing under the cutscene's own music.", T_AUDIO },
    { "Extended View Distance", MI_CHOICE, &opt.view_ext, v_chatter, 4, viewext_names, NULL, NULL, "video", "view_ext", NULL,
      "Hedge maze and Reptar 2010: how far rooms seen over walls are drawn. Lower = fewer polygons, faster; "
      "far parts can then be missing. Off: original.", T_ENH },
    { "Smooth Cutscenes", MI_CHOICE, &opt.cut_smooth, v_bool, 2, off_on, NULL, NULL, "video", "cut_smooth", NULL,
      "On: in-engine cutscenes run at your frame rate (motion blended between the disc's 18.75 steps per second; the picture is ~1/20 s behind the sound). Off: original 18.75 fps.", T_ENH },
    { "First Person Camera", MI_CHOICE, &opt.first_person, v_bool, 2, off_on, NULL, NULL, "input", "first_person", NULL,
      "On: the camera sits at the player's eye level; the right stick (J L I K) looks around and turns the player, "
      "so a throw goes where you look; a held toy shows in the corner; looking down shows the body. Cutscenes and the game's fixed cameras keep "
      "the normal view.", T_ENH },
    { "First Person Limbs", MI_CHOICE, &opt.fp_limbs, v_bool, 2, fplimbs_names, NULL, NULL, "input", "fp_limbs", NULL,
      "First Person Camera only. Hidden: looking down shows the torso and diaper, no arms or legs. "
      "Shown: the arms and legs are drawn too (the head always stays hidden). Cutscenes always show the whole body.", T_ENH },
    { "Override Camera", MI_CHOICE, &opt.rcam_override, v_bool, 2, off_on, NULL, NULL, "input", "rcam_override", NULL,
      "On: the right-stick camera also works in levels where it is normally off (Touchdown Tommy).", T_ENH },
    { "Wall Bonk", MI_CHOICE, &opt.wall_bonk, v_bool, 2, off_on, NULL, NULL, "game", "wall_bonk", NULL,
      "On: walking into a wall bonks (sound, short loss of control). Off: you just stop at the wall.", T_ENH },
    { "Walk After Shooting", MI_CHOICE, &opt.shot_walk, v_bool, 2, shotwalk_names, NULL, NULL, "game", "shot_walk", NULL,
      "Fixed: after firing while walking (Angelica's laser), the walk animation goes back to normal speed. "
      "Original: it keeps playing at double speed until you stop.", T_ENH },
    { "Circus Jump Carryover", MI_CHOICE, &opt.circus_jump, v_bool, 2, shotwalk_names, NULL, NULL, "game", "circus_jump", NULL,
      "Fixed: the extra-long jump from Circus Angelicus stays in that level. Original: after playing Circus Angelicus, "
      "jumps in every other level go much further until the game is restarted.", T_ENH },
    { "\"Let There Be Light\" Fixes", MI_CHOICE, &opt.light_fixes, v_bool, 2, shotwalk_names, NULL, NULL, "game", "light_fixes", NULL,
      "Fixed: the power is out, so the kitchen ceiling fan stands still and various objects that kept their daytime "
      "colours get night colours; hedges shed leaves instead of stray markers; the stair banister is whole as "
      "in the house; the garage windows show the night sky. Original: as on the disc.", T_ENH },
    { "Cookie Race Fixes", MI_CHOICE, &opt.cookie_fixes, v_bool, 2, shotwalk_names, NULL, NULL, "game", "cookie_fixes", NULL,
      "Fixed: Cookie Race's bathroom looks like the house's: the toilet gets its texture, the sink cabinet is "
      "back and the trash can and rug are where they belong; the cookie bowl and tray sit on the kitchen table; the "
      "backyard cookie by Spike's doghouse sits on the race path. "
      "Applies when Cookie Race loads. Original: as on the disc.", T_ENH },
    { "Minor Fixes", MI_CHOICE, &opt.minor_fixes, v_bool, 2, shotwalk_names, NULL, NULL, "game", "minor_fixes", ap_minorfix,
      "Fixed: characters the game moves turn, not walk in place; no armchair flicker; banister without gap; "
      "no beige bathroom ceiling patch; kitchen drawer has a top; flowers on the ground; family portrait in "
      "the front room; garage door opener; thrown toys land on the floor, not in it. Original: as on the disc.", T_ENH },
    { "Hub World Enhancements", MI_CHOICE, &opt.hub_world, v_bool, 2, off_on, NULL, NULL, "game", "hub_world", NULL,
      "On: family room, garage and front door closet (golf bag); toy chest opens the Training "
      "Level; Grandpa naps, DiDi washes up, Stu types, Angelica eats cookies, twins fill a bucket, Chuckie and "
      "Susie kick a ball; replay bonus stages; alphabet block back; playpen gate works. Applies on house load. Off: original.",
      T_ENH },
    { "Seasonal Decorations", MI_CHOICE, &opt.seasonal, v_bool, 2, off_on, NULL, NULL, "game", "seasonal", NULL,
      "On: a Christmas tree with presents underneath stands in the house's living room. Applies when the house "
      "loads (enter and leave a level). Off: no decorations.", T_ENH },
    { "Egg Hunt Fixes", MI_CHOICE, &opt.egg_fixes, v_bool, 2, shotwalk_names, NULL, NULL, "game", "egg_fixes", NULL,
      "Fixed: the bulbs over the bathroom mirror get their texture (no green squares) and the living-room toys "
      "and alphabet block can be picked up as in the house. Applies when Egg Hunt starts. Original: as on the disc.", T_ENH },
    { "Angelica in Egg Hunt", MI_CHOICE, &opt.egg_angelica, v_bool, 2, off_on, NULL, NULL, "game", "egg_angelica", NULL,
      "On: Egg Hunt is a contest. Angelica runs around and takes eggs too (her count: top right). When all are "
      "gone or time is up, you win with more eggs than she has. Off: original, find all 35.", T_ENH },
    { "Minigolf Fixes", MI_CHOICE, &opt.golf_fixes, v_bool, 2, shotwalk_names, NULL, NULL, "game", "golf_fixes", NULL,
      "Fixed: in the mini golf cutscenes every baby's mouth moves when they talk or cheer (Chuckie joins in the group "
      "cheers); Cross jumps in the golf holes when standing or walking (not while lining up, hitting, or the ball is "
      "rolling). Original: as on the disc.", T_ENH },
    { "Disable Stage Timers", MI_CHOICE, &opt.no_timers, v_bool, 2, off_on, NULL, NULL, "game", "no_timers", NULL,
      "On: the countdown in Grandpa's Teeth, 7 Voyages of Cynthia, Mirrorland, Gold Rush and Egg Hunt stands still, "
      "so it never runs out; collecting everything still ends the round. Off: original.", T_ENH },
    { "Final Level Behavior", MI_CHOICE, &opt.final_level, v_bool, 2, finallevel_names, NULL, NULL, "game", "final_level", NULL,
      "Enhanced: after the last puzzle piece you stay in the level; the TV in the house (Triangle) starts Reptar 2010; "
      "after the credits you keep your pieces and bars. Default: straight on to the final level.", T_ENH },
    { "Real-time game step", MI_CHOICE, &opt.fixed_timestep, v_bool, 2, off_on, NULL, NULL, "video",
      "realtime_step", NULL, "Game time follows real time. Needed for correct speed above 60 fps.", T_GAME, "Game" },
#endif
    { "CPU overclock", MI_CHOICE, &opt.overclock, v_oc, 6, NULL, "%dx", NULL, "video", "overclock", NULL,
      "Virtual PS1 CPU speed. Takes effect after a restart.", T_GAME },
#ifndef RT_OVERLAYS
    { "Golf aim speed", MI_CHOICE, &opt.golf_aim, v_golf, 7, NULL, NULL, show_golf, "game", "golf_aim", NULL,
      "How fast left/right turns the aim in the golf holes, same at any frame rate. Uncorrected: faster at higher fps.", T_GAME },
#endif
    { "Skip intro", MI_CHOICE, &opt.skip_intro, v_bool, 2, off_on, NULL, NULL, "game", "skip_intro", NULL,
      "Boot straight to the title: skips the legal screen and logo movies. From the next start.", T_GAME },
#ifndef RT_OVERLAYS   /* the scenes of Search for Reptar */
    { "Skip scenes with", MI_CHOICE, &opt.skip_scenes, v_bool, 2, skip_names, NULL, NULL, "game", "skip_scenes", NULL,
      "The buttons that end a story scene. The original only takes Triangle.",
      T_GAME },
#endif
#ifndef MENU_NO_DISCORD
    { "Discord status", MI_CHOICE, &opt.discord, v_bool, 2, off_on, NULL, NULL, "discord", "enabled", NULL,
      "Shows the game and the current level in your Discord profile (Discord desktop app must be running).", T_GAME },
#endif
    { "Save slot", MI_CHOICE, &state_slot, v_slot, 4, NULL, NULL, show_slot, "game", "slot", NULL,
      "Slot for quick save / quick load. Keyboard: F6 next slot.", T_GAME },
    { "Dump textures", MI_CHOICE, &opt.tex_dump, v_bool, 2, off_on, NULL, NULL, "textures", "dump", ap_texdump,
      "For texture pack makers: every texture the game draws is saved once as a PNG named for packs, in "
      "textures_dump next to the game (GPU renderer). See MODDING.md.", T_GAME },
    { "Mods...", MI_ACTION, NULL, NULL, 0, NULL, NULL, NULL, NULL, NULL, ac_mods,  /* last of the Game section */
      "Turn installed mods on or off (cheats and RAM patches take effect right away). Add mods with the launcher.", T_GAME },
#ifdef RA_ENABLED   /* both hosts define RA_LOGIN_PAGE and ac_ra (SDL: a menu page, Windows: a small window) */
    { "RetroAchievements", MI_CHOICE, &opt.ra, v_bool, 2, NULL, NULL, show_ra, "retroachievements", "enabled", ra_apply,
      "Earn the RetroAchievements set (casual mode only). Shows your name and unlocked / total. Log in or out with "
      "RetroAchievements login below.", T_GAME, "RetroAchievements" },
    { "Achievements...", MI_ACTION, NULL, NULL, 0, NULL, NULL, NULL, NULL, NULL, ac_ach,
      "The RetroAchievements set: what you earned and what is left, with progress where an achievement counts "
      "something.", T_GAME, NULL, 1 },
    { "RetroAchievements login...", MI_ACTION, NULL, NULL, 0, NULL, NULL, NULL, NULL, NULL, ac_ra,
      "Log in to RetroAchievements with your user name and password (sent to RetroAchievements only, never saved: "
      "the game keeps a login token), or log out.", T_GAME, NULL, 1 },
#endif
#ifndef RT_OVERLAYS
    { "Analog Movement", MI_CHOICE, &opt.analog_move, v_bool, 2, off_on, NULL, NULL, "input", "analog_move", NULL,
      "On: the left stick moves in any direction, and a light push walks slower. Off: the left stick acts as the "
      "d-pad (8 directions, original).", T_GAME, "Input" },
    { "Right-stick camera", MI_CHOICE, &opt.rcam, v_rcam, 3, rcam_names, NULL, NULL, "input", "rstick_camera", NULL,
      "Right stick (or J/L/I/K) turns the camera around the player. Auto-center: drifts back behind when released.", T_GAME },
    { "Camera up/down", MI_CHOICE, &opt.rcam_invert, v_bool, 2, rcam_inv_names, NULL, NULL, "input", "rstick_invert", NULL,
      "Normal: stick up looks up. Inverted: stick up looks down.", T_GAME },
#endif
#ifdef RT_OVERLAYS
    { "Player 2", MI_CHOICE, &opt.pad2, v_pad2, 3, pad2_names, NULL, NULL, "input", "player2", NULL,
      "Who plays as player 2. 2nd Xbox pad: joins when it is connected. Keyboard: player 1 has the controller. "
      "Xbox pad: player 1 has a PlayStation pad or the keyboard.", T_GAME, "Input" },
#endif
    { "Control Bindings...", MI_ACTION, NULL, NULL, 0, NULL, NULL, NULL, NULL, NULL, ac_binds,  /* last on its page */
      "Choose the keyboard key and controller button for each PS1 button.", T_GAME },
#ifndef RT_OVERLAYS
    { "Puzzle pieces", MI_CHOICE, &dbg_pieces, v_pieces, 13, NULL, NULL, show_pieces, NULL, NULL, ap_pieces,
      "Pieces you have earned. Fewer: unplaced pieces go first. More: new pieces wait in the puzzle screen. 12 opens the "
      "final level. Changes your progress (saved with the next memory card save).", T_DEBUG },
    { "Reptar bars", MI_CHOICE, &dbg_bars, v_bars, 100, NULL, NULL, show_bars, NULL, NULL, ap_bars,
      "Bars you are holding. No bar disappears from a level. At 15 or more the next bar you pick up earns a puzzle "
      "piece (under 12 pieces).", T_DEBUG },
    { "Freecam", MI_CHOICE, &hooks_freecam, v_bool, 2, off_on, NULL, NULL, NULL, NULL, NULL,
      "Detach the camera and fly through the level (the player stands still). Move: d-pad / left stick, look: right "
      "stick or J L I K, up / down: R1 / L1, hold Cross: fast, Square: slow. Gameplay only.", T_DEBUG },
    { "Level Select...", MI_ACTION, NULL, NULL, 0, NULL, NULL, NULL, NULL, NULL, ac_levels,  /* last on its page */
      "Jump to any level (during gameplay). The current level is left as if through a door.", T_DEBUG },
#endif
    { "Quick save", MI_ACTION, NULL, NULL, 0, NULL, NULL, NULL, NULL, NULL, ac_qsave,
      "Save the game right here (during gameplay). Keyboard: F5.", T_ACTIONS },
    { "Quick load", MI_ACTION, NULL, NULL, 0, NULL, NULL, NULL, NULL, NULL, ac_qload,
      "Go back to the quick save in this slot. Keyboard: F7.", T_ACTIONS },
    { "Resume", MI_ACTION, NULL, NULL, 0, NULL, NULL, NULL, NULL, NULL, ac_resume, "Back to the game.", T_ACTIONS },
    { "Quit game", MI_ACTION, NULL, NULL, 0, NULL, NULL, NULL, NULL, NULL, ac_quit, "Close Rugrats.", T_ACTIONS },
};

/* Level Select (Debug page): every database the game can load, in menu order */
static const struct { int db; const char *name; } lvl_list[] = {
    { 1, "Pickles' Home (hub)" }, { 2, "Grandpa's Teeth" }, { 3, "Incident on Aisle 7" }, { 4, "7 Voyages of Cynthia" },
    { 5, "Visitors from Outer Space" }, { 6, "Toy Palace" }, { 7, "Reptar 2010" },
    { 8, "Ice Cream Mountain (cut level)" }, { 9, "The Mysterious Mr. Friend" },
    { 10, "Chuckie's Glasses" }, { 11, "Circus Angelicus" }, { 12, "Let There Be Light" }, { 13, "Cookie Race" },
    { 14, "The Return of Mr. Friend" }, { 15, "Mirrorland" }, { 16, "Training Level" }, { 17, "Gold Rush" },
    { 18, "Egg Hunt" }, { 19, "Be Bad (cut level)" }, { 20, "No More Cookies" }, { 21, "Touchdown Tommy" },
    { 22, "Unused House (cut level)" },
    /* golf dbs are not in hole order: hole = the game's own index (80057d50, also hooks.c golf_idx) + 1; the par
       table 0x800B7FFC read with it matches each hole's HUD. The name table's "Hole One".."Nine" is just db order. */
    { 23, "Golf: hole 5" }, { 24, "Golf: hole 3" }, { 25, "Golf: hole 1" }, { 26, "Golf: hole 7" },
    { 27, "Golf: hole 9" }, { 28, "Golf: hole 2" }, { 29, "Golf: hole 4" }, { 30, "Golf: hole 6" },
    { 31, "Golf: hole 8" },
    { 0, "Animation Testing Database (test level)" },
};
#define LVL_N ((int)(sizeof lvl_list / sizeof lvl_list[0]))
