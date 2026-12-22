/* Host code shared by every platform layer (host_win32.c, host_sdl.c): rugrats.ini reading, the options it sets,
   RUGRATS_* option overrides, and the 15/24-bit -> 32-bit frame conversion. No OS calls in here. */
#pragma once
#include <stddef.h>
#include <stdio.h>
#include <stdint.h>

/* rugrats.ini, read once by ini_open (the file is not kept open). Same rules as Windows' GetPrivateProfile*:
   section and key names ignore case, the first matching key wins, a missing key gives the default, ini_int reads
   the leading number (sign and 0x hex allowed, an empty value gives the default, other text 0), ini_str strips one
   pair of quotes. recomp/runtime tests: checked against GetPrivateProfile* on real and odd ini files (2026-12-13). */
void ini_open(const char *path);
int ini_int(const char *sec, const char *key, int def);
void ini_str(const char *sec, const char *key, const char *def, char *out, size_t n);
/* writes key=value into [sec] of the ini file at path: the first matching key (case ignored) is replaced, else the
   key goes after the section's last entry, else a new section is appended; every other line stays as it was. Written
   to path.tmp, then renamed over the file. Does not change what ini_int / ini_str read until the next ini_open.
   1 = written. */
int ini_set(const char *path, const char *sec, const char *key, const char *val);

/* every opt.* field rugrats.ini sets (ini_open first); the host reads its own keys (bindings, slot, fps counter) */
void config_load(void);
/* RUGRATS_* environment overrides of opt.* (debug and tests), and RECOMPLAUNCHER_MODE=bigpicture (RecompLauncher's
   controller mode): fullscreen for this run. fs_ini is then 0 (the ini's value, which a menu that saves every row
   writes back instead of the forced 1); -1 when nothing was forced. */
void config_env(void);
extern int fs_ini;
/* controller button names on screen: 0 = both ("A / Cross", as before), 1 = Xbox ("A"), 2 = PlayStation ("Cross").
   Set from RECOMPLAUNCHER_PAD (xbox / playstation: the pad RecompLauncher sees) in config_env. */
extern int pad_style;
/* s with every "A / Cross"-style pair cut to the pad_style's name (s itself for style 0). The result lives in one of
   four static buffers, so it stays valid for a few calls. */
const char *pad_text(const char *s);

/* opens <dir><sep>rugrats.log for writing; the last two runs' logs are kept as rugrats.1.log and rugrats.2.log */
FILE *log_open(const char *dir, const char *sep);

/* the PS1 display area as 0x00RRGGBB into *fb (grown as needed): internal resolution for 15-bit frames, native for
   24-bit movie frames, a native-size black frame when the display is off */
void host_frame_rgb32(uint32_t **fb, size_t *cap, int *fb_w, int *fb_h);

/* widescreen: the shape of the picture in a cw x ch window, the width of a window ch lines high, F9 */
double frame_aspect(int cw, int ch);
int window_width(int ch);
void widescreen_toggle(void);
