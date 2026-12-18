/* RetroAchievements (ra.c, through the Recomp Achievements library's RetroAchievements part): what the hosts call.
   Without RA_ENABLED + RLA_ENABLED every function is an empty stub. */
#pragma once
#include <stddef.h>
#include <stdint.h>

void ra_start(const char *ini_path);   /* once at start-up: log in when [retroachievements] enabled=1 */
void ra_apply(void);                   /* the F1 row changed opt.ra */
void ra_status(char *out, int n);      /* F1 row text: "Off", "On - name, 3/24", ... */
void ra_idle(void);                    /* every presented frame: network replies while paused */

/* in-game login (SDL: the login page, Windows: the login window; the launcher can do it too): the password goes to
   RetroAchievements only and is never written anywhere; a good login keeps the token in retroachievements.json and
   writes [retroachievements] user + enabled=1 */
void ra_login_password(const char *user, const char *pass);
void ra_logout(void);
int ra_user(char *out, int n);         /* 1 = logged in (out = the name), else 0 (out = the ini's user name, if any) */

/* unlock toast, for hosts that draw it themselves (SDL). Call every presented frame; paused = a menu covers the
   picture (the toast hides and its clock stops). Returns 1 while one shows. */
typedef struct {
    const char *head, *title, *desc;   /* "Achievement unlocked - 5 points", title, description (UTF-8) */
    const void *png;                   /* the badge as a PNG file in memory (NULL: none yet / failed) */
    size_t png_len;
    unsigned serial;                   /* changes for every new toast (rebuild cached textures) */
    float slide;                       /* 0 = in place, 1 = fully below the bottom edge */
} RaToast;
int ra_toast(RaToast *t, int paused);

/* achievement list (F1 > Game/Input > Achievements...): earned first, then the rest. Pointers stay valid until the
   next ra_list call. Returns the count, or -1 when there is no list (off, not logged in, loading: head says why). */
typedef struct {
    const char *title, *desc;
    unsigned points;
    int unlocked;
    char when[16];          /* earned: "2026-12-18" (empty: the library's list has no dates) */
    char progress[24];      /* counting ones: "3/10" (else "") */
    float pct;              /* 0..100 for progress */
    const void *png;        /* badge: in colour when earned, grey when not; NULL while it loads or failed */
    size_t png_len;
    unsigned key;           /* badge identity (hosts cache their textures by it) */
} RaAch;
int ra_list(const RaAch **items, char *head, int n);
const uint32_t *ra_badge_bgra(unsigned key, int *w, int *h);   /* Windows host: the badge decoded (0xAARRGGBB) */
