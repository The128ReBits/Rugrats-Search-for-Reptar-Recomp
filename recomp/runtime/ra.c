/* RetroAchievements, casual (softcore) mode only, through rcheevos (RetroAchievements' own C library, MIT, vendored
   unmodified in recomp/vendor/rcheevos; build.py compiles it in and defines RA_ENABLED on the Windows host).

   RA's rules for recompilations (Dec 2026, forum topic 38675): casual mode only, never send hardcore unlocks; use the
   existing set for the original game as-is (Rugrats: Search for Reptar = game 826, found by hashing the user's
   disc); a clear, unique User-Agent.

   - Hardcore is switched off when the client is made and every request is checked before it is sent: one that asks
     for hardcore (h=1) is refused here and never reaches the server.
   - Memory: RA's PS1 map is 0x000000-0x1FFFFF main RAM (ram[], the same bytes the game sees) and 0x200000-0x2003FF
     the scratchpad (scratch[]). Our 6 MB extension at ram[0x200000..] is never shown to RA.
   - Achievements are checked once per 60 Hz vblank (hw.c vblank -> ra_vblank), whatever the frame rate, so frame
     counts in the set keep PS1 timing.
   - Network: a background thread does the HTTP (WinHTTP, a Windows system DLL); finished replies wait in a queue
     and their callbacks run on the game thread (ra_vblank / ra_idle), so rcheevos and the game never race.
   - Login: the launcher (Settings > Game/Input > RetroAchievements...) logs in and writes [retroachievements] user +
     token; the password is never stored. A hand-written password= also works once: after a good login it is erased
     and the token kept. Off unless [retroachievements] enabled=1 (opt.ra; F1 > Game/Input row, ra_apply / ra_status).
   - Save states keep the achievement progress (ra_state). */
#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "hw.h"
#include "savestate.h"
#include "host_common.h"

#if defined(RA_ENABLED) && defined(_WIN32)
#define COBJMACROS
#include <windows.h>
#include <winhttp.h>
#include "cpu.h"
#include "plat.h"
#include "rc_client.h"
#include "rc_consoles.h"

#define RA_AGENT "RugratsRecomp/1.0"
#define SEC "retroachievements"

static rc_client_t *client;
static char ini_file[1100];
static int used_password;
static uint32_t last_vblank_ms;

static void say(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(state_msg, sizeof state_msg, fmt, ap);
    va_end(ap);
    state_msg_time = plat_ms();
    rt_logf("ra: %s\n", state_msg);
}

/* ---- memory ---- */
static uint32_t RC_CCONV ra_read(uint32_t a, uint8_t *buf, uint32_t n, rc_client_t *c) {
    (void)c;
    uint32_t i = 0;
    for (; i < n; i++) {
        uint32_t x = a + i;
        if (x < 0x200000) buf[i] = ram[x];
        else if (x < 0x200400) buf[i] = scratch[x - 0x200000];
        else break;
    }
    return i;
}

/* ---- HTTP on a worker thread ---- */
typedef struct Req {
    struct Req *next;
    char *url, *post, *ctype;
    rc_client_server_callback_t cb;
    void *cb_data;
    int status;
    char *body;
    size_t body_len;
} Req;

static CRITICAL_SECTION q_lock;
static CONDITION_VARIABLE q_cv;
static Req *todo_head, *todo_tail, *done_head, *done_tail;
static HINTERNET session;
static wchar_t agent_w[256];

static char *dup_s(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *d = malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

static void push(Req **head, Req **tail, Req *r) {
    r->next = NULL;
    if (*tail) (*tail)->next = r; else *head = r;
    *tail = r;
}

static Req *pop(Req **head, Req **tail) {
    Req *r = *head;
    if (r) { *head = r->next; if (!*head) *tail = NULL; }
    return r;
}

/* one request, blocking (worker thread only). status = HTTP code, or RETRYABLE_CLIENT_ERROR when the network failed */
static void http_do(Req *r) {
    r->status = RC_API_SERVER_RESPONSE_RETRYABLE_CLIENT_ERROR;
    wchar_t url[2048];
    if (!MultiByteToWideChar(CP_UTF8, 0, r->url, -1, url, 2048)) return;
    URL_COMPONENTS uc;
    memset(&uc, 0, sizeof uc);
    uc.dwStructSize = sizeof uc;
    wchar_t host[256], path[2048];
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 2048;
    wchar_t extra[2048];
    uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = 2048;
    if (!WinHttpCrackUrl(url, 0, 0, &uc)) return;
    wchar_t full[4096];
    _snwprintf(full, 4096, L"%s%s", path, extra);
    full[4095] = 0;
    HINTERNET con = WinHttpConnect(session, host, uc.nPort, 0);
    if (!con) return;
    HINTERNET rq = WinHttpOpenRequest(con, r->post ? L"POST" : L"GET", full, NULL, WINHTTP_NO_REFERER,
                                      WINHTTP_DEFAULT_ACCEPT_TYPES, uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    if (rq) {
        wchar_t hdr[256] = L"";
        if (r->post) {
            wchar_t ct[128];
            MultiByteToWideChar(CP_UTF8, 0, r->ctype ? r->ctype : "application/x-www-form-urlencoded", -1, ct, 128);
            _snwprintf(hdr, 256, L"Content-Type: %s\r\n", ct);
            hdr[255] = 0;
        }
        DWORD plen = r->post ? (DWORD)strlen(r->post) : 0;
        if (WinHttpSendRequest(rq, hdr[0] ? hdr : WINHTTP_NO_ADDITIONAL_HEADERS, hdr[0] ? (DWORD)-1L : 0,
                               r->post ? r->post : WINHTTP_NO_REQUEST_DATA, plen, plen, 0) &&
            WinHttpReceiveResponse(rq, NULL)) {
            DWORD code = 0, sz = sizeof code;
            WinHttpQueryHeaders(rq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                                &code, &sz, WINHTTP_NO_HEADER_INDEX);
            size_t cap = 0, len = 0;
            char *body = NULL;
            int ok = 1;
            for (;;) {
                DWORD avail = 0, got = 0;
                if (!WinHttpQueryDataAvailable(rq, &avail)) { ok = 0; break; }
                if (!avail) break;
                if (len + avail + 1 > cap) {
                    size_t nc = (len + avail + 1) * 2;
                    char *nb = realloc(body, nc);
                    if (!nb) { ok = 0; break; }
                    body = nb; cap = nc;
                }
                if (!WinHttpReadData(rq, body + len, avail, &got)) { ok = 0; break; }
                len += got;
            }
            if (ok) {
                if (body) body[len] = 0;
                r->body = body; r->body_len = len;
                r->status = (int)code;
            } else {
                free(body);
            }
        }
        WinHttpCloseHandle(rq);
    }
    WinHttpCloseHandle(con);
}

static DWORD WINAPI http_thread(LPVOID p) {
    (void)p;
    for (;;) {
        EnterCriticalSection(&q_lock);
        while (!todo_head) SleepConditionVariableCS(&q_cv, &q_lock, INFINITE);
        Req *r = pop(&todo_head, &todo_tail);
        LeaveCriticalSection(&q_lock);
        http_do(r);
        EnterCriticalSection(&q_lock);
        push(&done_head, &done_tail, r);
        LeaveCriticalSection(&q_lock);
    }
    return 0;
}

/* 1 = the text holds the query parameter h=1 (a hardcore unlock or hardcore session) */
static int asks_hardcore(const char *s) {
    if (!s) return 0;
    for (const char *p = s; (p = strstr(p, "h=1")) != NULL; p++) {
        int start = p == s || p[-1] == '&' || p[-1] == '?';
        int end = p[3] == 0 || p[3] == '&';
        if (start && end) return 1;
    }
    return 0;
}

static void RC_CCONV server_call(const rc_api_request_t *rq, rc_client_server_callback_t cb, void *cb_data, rc_client_t *c) {
    (void)c;
    /* casual only: never send a hardcore flag, nor a leaderboard entry (RA ranks those in hardcore only) */
    if (asks_hardcore(rq->url) || asks_hardcore(rq->post_data) ||
        (rq->post_data && strstr(rq->post_data, "r=submitlbentry")) || (rq->url && strstr(rq->url, "r=submitlbentry"))) {
        rt_logf("ra: refused a hardcore request\n");
        rc_api_server_response_t resp = { "", 0, RC_API_SERVER_RESPONSE_CLIENT_ERROR };
        cb(&resp, cb_data);
        return;
    }
    Req *r = calloc(1, sizeof *r);
    if (!r) {
        rc_api_server_response_t resp = { "", 0, RC_API_SERVER_RESPONSE_RETRYABLE_CLIENT_ERROR };
        cb(&resp, cb_data);
        return;
    }
    r->url = dup_s(rq->url);
    r->post = dup_s(rq->post_data);
    r->ctype = dup_s(rq->content_type);
    r->cb = cb;
    r->cb_data = cb_data;
    EnterCriticalSection(&q_lock);
    push(&todo_head, &todo_tail, r);
    LeaveCriticalSection(&q_lock);
    WakeConditionVariable(&q_cv);
}

/* run the callbacks of finished requests (game thread) */
static void pump(void) {
    for (;;) {
        EnterCriticalSection(&q_lock);
        Req *r = pop(&done_head, &done_tail);
        LeaveCriticalSection(&q_lock);
        if (!r) return;
        rc_api_server_response_t resp;
        resp.body = r->body ? r->body : "";
        resp.body_length = r->body_len;
        resp.http_status_code = r->status;
        r->cb(&resp, r->cb_data);
        free(r->url); free(r->post); free(r->ctype); free(r->body); free(r);
    }
}

/* ---- unlock toast ----
   An unlock (or the whole set done) shows a panel at the bottom centre of the window: the achievement's badge,
   "Achievement unlocked - N points", its title and description. It slides up, stays 4.5 s, slides away; several in a
   row queue up. The chime (spu_chime: the chime half of the Reptar bar pickup sound, from the user's disc) plays as
   it appears. Badges are fetched from RA's image server when the game loads (only the ones still locked), kept in
   memory, decoded with WIC; a toast whose badge has not arrived waits up to 1.5 s for it, then shows a points tile.
   D3D11 presenter only (overlay slot 2); with GDI the plain top-left message is used. Paused while the F1 menu is
   open. ini [retroachievements] sound=0 keeps the toast silent. */
#include <wincodec.h>
#include "present_d3d11.h"
void spu_chime(void);
int spu_chime_load(void);

enum { BADGES = 256, TOASTS = 8, T_IN = 250, T_HOLD = 4500, T_OUT = 250, T_WAIT = 1500 };
typedef struct { uint32_t id; int state; uint32_t *px; int w, h; } Badge;   /* state 0 none, 1 fetching, 2 done */
static Badge badges[BADGES];
static int n_badges;
typedef struct { uint32_t badge; char head[96], title[160], desc[320]; uint32_t queued; } Toast;
static Toast tq[TOASTS];
static int tq_n;
static int toast_sound = 1;

static Badge *badge_of(uint32_t id) {
    for (int i = 0; i < n_badges; i++) if (badges[i].id == id) return &badges[i];
    return NULL;
}

static uint32_t *png_decode(const char *data, size_t len, int *w, int *h) {
    static IWICImagingFactory *wic;
    static int tried;
    if (!wic && !tried) {
        tried = 1;
        CoInitializeEx(NULL, COINIT_MULTITHREADED);   /* S_FALSE / RPC_E_CHANGED_MODE: COM is already up, fine */
        if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&wic)))
            wic = NULL;
    }
    if (!wic || !data || len < 8 || len > (4u << 20)) return NULL;
    IWICStream *st = NULL;
    IWICBitmapDecoder *dec = NULL;
    IWICBitmapFrameDecode *fr = NULL;
    IWICBitmapSource *cv = NULL;
    uint32_t *px = NULL;
    UINT uw = 0, uh = 0;
    if (SUCCEEDED(IWICImagingFactory_CreateStream(wic, &st)) &&
        SUCCEEDED(IWICStream_InitializeFromMemory(st, (BYTE *)data, (DWORD)len)) &&
        SUCCEEDED(IWICImagingFactory_CreateDecoderFromStream(wic, (IStream *)st, NULL, WICDecodeMetadataCacheOnDemand, &dec)) &&
        SUCCEEDED(IWICBitmapDecoder_GetFrame(dec, 0, &fr)) &&
        SUCCEEDED(WICConvertBitmapSource(&GUID_WICPixelFormat32bppBGRA, (IWICBitmapSource *)fr, &cv)) &&
        SUCCEEDED(IWICBitmapSource_GetSize(cv, &uw, &uh)) && uw && uh && uw <= 512 && uh <= 512 &&
        (px = malloc((size_t)uw * uh * 4)) != NULL) {
        if (FAILED(IWICBitmapSource_CopyPixels(cv, NULL, uw * 4, uw * uh * 4, (BYTE *)px))) { free(px); px = NULL; }
    }
    if (cv) IWICBitmapSource_Release(cv);
    if (fr) IWICBitmapFrameDecode_Release(fr);
    if (dec) IWICBitmapDecoder_Release(dec);
    if (st) IWICStream_Release(st);
    *w = (int)uw; *h = (int)uh;
    return px;
}

static void RC_CCONV badge_done(const rc_api_server_response_t *r, void *ud) {
    Badge *b = badge_of((uint32_t)(uintptr_t)ud);
    if (!b) return;
    b->state = 2;
    if (r->http_status_code == 200) b->px = png_decode(r->body, r->body_length, &b->w, &b->h);
    if (!b->px) rt_logf("ra: badge %u not loaded (http %d)\n", b->id, r->http_status_code);
}

/* fetch one badge picture (id 0 = the game's icon) */
static void badge_fetch(uint32_t id, const char *url) {
    if (!url || strncmp(url, "http", 4) || badge_of(id) || n_badges >= BADGES) return;
    Req *r = calloc(1, sizeof *r);
    if (!r) return;
    Badge *b = &badges[n_badges++];
    memset(b, 0, sizeof *b);
    b->id = id; b->state = 1;
    r->url = dup_s(url);
    r->cb = badge_done;
    r->cb_data = (void *)(uintptr_t)id;
    EnterCriticalSection(&q_lock);
    push(&todo_head, &todo_tail, r);
    LeaveCriticalSection(&q_lock);
    WakeConditionVariable(&q_cv);
}

/* after the game loads: the badges of the achievements still to earn, and the game's icon (set complete) */
static void badges_prefetch(void) {
    char url[512];
    rc_client_achievement_list_t *l = rc_client_create_achievement_list(client, RC_CLIENT_ACHIEVEMENT_CATEGORY_CORE,
                                                                        RC_CLIENT_ACHIEVEMENT_LIST_GROUPING_LOCK_STATE);
    int n = 0;
    if (l) {
        for (uint32_t i = 0; i < l->num_buckets; i++)
            for (uint32_t k = 0; k < l->buckets[i].num_achievements; k++) {
                const rc_client_achievement_t *a = l->buckets[i].achievements[k];
                if (a->unlocked) continue;
                if (rc_client_achievement_get_image_url(a, RC_CLIENT_ACHIEVEMENT_STATE_UNLOCKED, url, sizeof url) == RC_OK) {
                    badge_fetch(a->id, url);
                    n++;
                }
            }
        rc_client_destroy_achievement_list(l);
    }
    const rc_client_game_t *g = rc_client_get_game_info(client);
    if (g && rc_client_game_get_image_url(g, url, sizeof url) == RC_OK) badge_fetch(0, url);
    rt_logf("ra: fetching %d badges\n", n);
}

static void toast_push(uint32_t badge, const char *head, const char *title, const char *desc) {
    if (!d3d_ok()) {   /* GDI: no overlay, the plain message */
        say("%s: %s", head, title);
        return;
    }
    rt_logf("ra: %s: %s - %s\n", head, title, desc);
    if (tq_n == TOASTS) { memmove(tq, tq + 1, sizeof tq[0] * (TOASTS - 1)); tq_n--; }
    Toast *t = &tq[tq_n++];
    t->badge = badge;
    snprintf(t->head, sizeof t->head, "%s", head);
    snprintf(t->title, sizeof t->title, "%s", title ? title : "");
    snprintf(t->desc, sizeof t->desc, "%s", desc ? desc : "");
    t->queued = plat_ms();
}

static HFONT toast_font(HFONT *f, int *fh, int h, int weight) {
    if (*f && *fh == h) return *f;
    if (*f) DeleteObject(*f);
    *fh = h;
    *f = CreateFontA(-h, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                     CLEARTYPE_QUALITY, DEFAULT_PITCH, "Segoe UI");
    return *f;
}

static int utf8_to_w(const char *s, wchar_t *w, int n) {
    int k = MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    if (k <= 0) { w[0] = 0; return 0; }
    return k - 1;
}

/* draw toast t into a new image for a window ch pixels tall; returns its pixels (w x h, 0x00RRGGBB) */
static uint32_t *toast_draw(const Toast *t, int cw, int ch, int *ow, int *oh) {
    static HDC dc;
    static HBITMAP bmp;
    static HFONT f_head, f_title, f_desc;
    static int h_head, h_title, h_desc;
    uint32_t *px = NULL;
    int H = ch / 8 < 64 ? 64 : ch / 8, pad = H / 8, B = H - 2 * pad;
    if (!dc) dc = CreateCompatibleDC(NULL);
    wchar_t head[96], title[160], desc[320];
    int nh = utf8_to_w(t->head, head, 96), nt = utf8_to_w(t->title, title, 160), nd = utf8_to_w(t->desc, desc, 320);
    SIZE sh = { 0 }, st = { 0 }, sd = { 0 };
    SelectObject(dc, toast_font(&f_head, &h_head, H * 17 / 100, FW_SEMIBOLD));
    GetTextExtentPoint32W(dc, head, nh, &sh);
    SelectObject(dc, toast_font(&f_title, &h_title, H * 26 / 100, FW_BOLD));
    GetTextExtentPoint32W(dc, title, nt, &st);
    SelectObject(dc, toast_font(&f_desc, &h_desc, H * 18 / 100, FW_NORMAL));
    GetTextExtentPoint32W(dc, desc, nd, &sd);
    int tw = sh.cx > st.cx ? sh.cx : st.cx;
    if (sd.cx > tw) tw = sd.cx;
    int maxw = cw * 3 / 4 - B - 3 * pad;
    if (tw > maxw) tw = maxw;
    if (tw < H * 2) tw = H * 2;
    int w = pad + B + pad + tw + pad, h = H;
    if (bmp) DeleteObject(bmp);
    BITMAPINFO bi = { 0 };
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h; bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&px, NULL, 0);
    if (!bmp || !px) return NULL;
    SelectObject(dc, bmp);
    for (int i = 0; i < w * h; i++) px[i] = 0x202020;
    int bw = h / 40 < 2 ? 2 : h / 40;   /* purple border like the menu */
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if (x < bw || y < bw || x >= w - bw || y >= h - bw) px[y * w + x] = 0x8B5CF6;
    /* badge, scaled (nearest is fine: RA badges are 64 x 64) and blended over the panel */
    const Badge *b = badge_of(t->badge);
    if (b && b->px && b->w > 0 && b->h > 0) {
        for (int y = 0; y < B; y++)
            for (int x = 0; x < B; x++) {
                uint32_t c = b->px[(y * b->h / B) * b->w + x * b->w / B], a = c >> 24;
                uint32_t r = (((c >> 16) & 255) * a + 0x20 * (255 - a)) / 255, g = (((c >> 8) & 255) * a + 0x20 * (255 - a)) / 255,
                         bl = ((c & 255) * a + 0x20 * (255 - a)) / 255;
                px[(pad + y) * w + pad + x] = r << 16 | g << 8 | bl;
            }
    } else {   /* no badge: a purple tile */
        for (int y = 0; y < B; y++)
            for (int x = 0; x < B; x++) px[(pad + y) * w + pad + x] = 0x5B3A9E;
    }
    SetBkMode(dc, TRANSPARENT);
    int x0 = pad + B + pad;
    RECT r = { x0, pad, x0 + tw, h - pad };
    SelectObject(dc, f_head);
    SetTextColor(dc, RGB(0xC4, 0xB5, 0xFD));
    DrawTextW(dc, head, nh, &r, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    r.top += h_head * 5 / 4;
    SelectObject(dc, f_title);
    SetTextColor(dc, RGB(255, 255, 255));
    DrawTextW(dc, title, nt, &r, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    r.top += h_title * 5 / 4;
    SelectObject(dc, f_desc);
    SetTextColor(dc, RGB(0xC8, 0xC8, 0xC8));
    DrawTextW(dc, desc, nd, &r, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    GdiFlush();
    *ow = w; *oh = h;
    return px;
}

/* each presented frame (D3D11): show, slide and retire toasts. paused = the F1 menu is open */
void ra_toast_update(int cw, int ch, int paused) {
    static int on, shown_ch, shown_cw, img_h, dy_now = -1;
    static uint32_t t0, last;
    uint32_t now = plat_ms();
    if (paused) {   /* hidden; the clock stops */
        if (on) { t0 += now - last; d3d_overlay(2, NULL, 0, 0); shown_ch = 0; }
        last = now;
        return;
    }
    last = now;
    if (!on) {
        if (!tq_n) return;
        const Badge *b = badge_of(tq[0].badge);
        if (b && b->state == 1 && now - tq[0].queued < T_WAIT) return;   /* give the badge a moment */
        on = 1; t0 = now; shown_ch = 0; dy_now = -1;
        if (toast_sound) spu_chime();
    }
    uint32_t e = now - t0;
    if (e >= T_IN + T_HOLD + T_OUT) {
        on = 0;
        d3d_overlay(2, NULL, 0, 0);
        memmove(tq, tq + 1, sizeof tq[0] * (TOASTS - 1));
        tq_n--;
        return;
    }
    if (shown_ch != ch || shown_cw != cw) {
        int w, h;
        uint32_t *px = toast_draw(&tq[0], cw, ch, &w, &h);
        if (!px) return;
        d3d_overlay(2, px, w, h);
        shown_ch = ch; shown_cw = cw; img_h = h;
    }
    /* slide: from fully below the window edge to its place, and back (ease out / ease in) */
    int margin = ch / 60 > 16 ? ch / 60 : 16, away = img_h + margin * 2;
    float k = e < T_IN ? 1.0f - (float)e / T_IN : e < T_IN + T_HOLD ? 0.0f : (float)(e - T_IN - T_HOLD) / T_OUT;
    k = k * k;   /* in: ease out, out: ease in */
    int dy = (int)(away * k);
    if (dy != dy_now) { d3d_overlay_offset(2, dy); dy_now = dy; }
}

/* ---- events ---- */
static void RC_CCONV on_event(const rc_client_event_t *e, rc_client_t *c) {
    (void)c;
    switch (e->type) {
    case RC_CLIENT_EVENT_ACHIEVEMENT_TRIGGERED:
    {
        char head[96];
        snprintf(head, sizeof head, "Achievement unlocked - %u point%s", e->achievement->points, e->achievement->points == 1 ? "" : "s");
        toast_push(e->achievement->id, head, e->achievement->title, e->achievement->description);
        break;
    }
    case RC_CLIENT_EVENT_GAME_COMPLETED: {
        const rc_client_game_t *g = rc_client_get_game_info(client);
        rc_client_user_game_summary_t s;
        rc_client_get_user_game_summary(client, &s);
        char desc[96];
        snprintf(desc, sizeof desc, "All %u achievements earned (casual)", s.num_core_achievements);
        toast_push(0, "Set complete", g && g->title ? g->title : "Rugrats: Search for Reptar", desc);
        break;
    }
    case RC_CLIENT_EVENT_SERVER_ERROR:
        say("RetroAchievements: %s", e->server_error && e->server_error->error_message ? e->server_error->error_message : "server error");
        break;
    case RC_CLIENT_EVENT_DISCONNECTED:
        say("RetroAchievements: offline, unlocks will be sent later");
        break;
    case RC_CLIENT_EVENT_RECONNECTED:
        say("RetroAchievements: back online");
        break;
    case RC_CLIENT_EVENT_LEADERBOARD_STARTED:
    case RC_CLIENT_EVENT_LEADERBOARD_FAILED:
    case RC_CLIENT_EVENT_LEADERBOARD_SUBMITTED:
        if (e->leaderboard) rt_logf("ra: leaderboard event %u: %s\n", e->type, e->leaderboard->title);
        break;
    default:
        break;
    }
}

static void RC_CCONV on_log(const char *m, const rc_client_t *c) {
    (void)c;
    rt_logf("rcheevos: %s\n", m);
}

/* where the connection stands, for the F1 row (ra_status) */
enum { ST_NONE, ST_NOLOGIN, ST_LOGGING_IN, ST_LOGIN_FAILED, ST_LOADING, ST_UNKNOWN_GAME, ST_LOAD_FAILED, ST_READY };
static int ra_st;

static void RC_CCONV on_load(int result, const char *err, rc_client_t *c, void *ud) {
    (void)ud;
    if (result != RC_OK) {
        ra_st = result == RC_NO_GAME_LOADED ? ST_UNKNOWN_GAME : ST_LOAD_FAILED;
        if (result == RC_NO_GAME_LOADED) say("RetroAchievements: this disc is not known to RetroAchievements");
        else say("RetroAchievements: game load failed: %s", err ? err : rc_error_str(result));
        return;
    }
    ra_st = ST_READY;
    rc_client_user_game_summary_t s;
    rc_client_get_user_game_summary(c, &s);
    const rc_client_game_t *g = rc_client_get_game_info(c);
    rt_logf("ra: game %u \"%s\" hash %s\n", g ? g->id : 0, g && g->title ? g->title : "?", g && g->hash ? g->hash : "?");
    say("RetroAchievements (casual): %u of %u unlocked", s.num_unlocked_achievements, s.num_core_achievements);
    badges_prefetch();
    if (toast_sound) spu_chime_load();
}

static void RC_CCONV on_login(int result, const char *err, rc_client_t *c, void *ud) {
    (void)ud;
    if (result != RC_OK) {
        ra_st = ST_LOGIN_FAILED;
        say("RetroAchievements: login failed (%s). Log in again with the launcher", err ? err : rc_error_str(result));
        return;
    }
    const rc_client_user_t *u = rc_client_get_user_info(c);
    if (used_password && u && u->token) {   /* keep the token, forget the password */
        ini_set(ini_file, SEC, "token", u->token);
        ini_set(ini_file, SEC, "password", "");
    }
    used_password = 0;
    rt_logf("ra: logged in as %s\n", u && u->display_name ? u->display_name : "?");
    ra_st = ST_LOADING;
    rc_client_begin_identify_and_load_game(c, RC_CONSOLE_PLAYSTATION, opt.disc, NULL, 0, on_load, NULL);
}

static void make_agent(void) {
    char a[256], clause[64] = "";
    rc_client_get_user_agent_clause(client, clause, sizeof clause);
    OSVERSIONINFOW v = { sizeof v };
    typedef LONG (WINAPI *RtlGetVersionFn)(OSVERSIONINFOW *);
    RtlGetVersionFn rgv = (RtlGetVersionFn)(void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "RtlGetVersion");
    if (!rgv || rgv(&v) != 0) { v.dwMajorVersion = 10; v.dwMinorVersion = 0; v.dwBuildNumber = 0; }
    snprintf(a, sizeof a, RA_AGENT " (Windows NT %lu.%lu.%lu) %s", (unsigned long)v.dwMajorVersion,
             (unsigned long)v.dwMinorVersion, (unsigned long)v.dwBuildNumber, clause);
    MultiByteToWideChar(CP_UTF8, 0, a, -1, agent_w, 256);
    rt_logf("ra: user agent %s\n", a);
}

/* the client, the HTTP session and its thread, once */
static int ra_init(void) {
    if (client) return 1;
    rc_client_t *c = rc_client_create(ra_read, server_call);
    if (!c) return 0;
    client = c;
    rc_client_set_hardcore_enabled(client, 0);
    rc_client_set_unofficial_enabled(client, 0);
    rc_client_enable_logging(client, RC_CLIENT_LOG_LEVEL_INFO, on_log);
    rc_client_set_event_handler(client, on_event);
    const char *e = getenv("RUGRATS_RA_HOST");   /* tests: a local mock server */
    if (e) rc_client_set_host(client, e);
    make_agent();
    session = WinHttpOpen(agent_w, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session)   /* before Windows 8.1 */
        session = WinHttpOpen(agent_w, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) { rt_logf("ra: WinHttpOpen failed %lu\n", GetLastError()); rc_client_destroy(client); client = NULL; return 0; }
    WinHttpSetTimeouts(session, 10000, 10000, 30000, 30000);
    InitializeCriticalSection(&q_lock);
    InitializeConditionVariable(&q_cv);
    CreateThread(NULL, 0, http_thread, NULL, 0, NULL);
    return 1;
}

/* log in with what the ini holds (the launcher writes user + token; a hand-written password works once) */
static void ra_login(void) {
    char user[128], token[128], pass[256];
    ini_open(ini_file);
    ini_str(SEC, "user", "", user, sizeof user);
    ini_str(SEC, "token", "", token, sizeof token);
    ini_str(SEC, "password", "", pass, sizeof pass);
    if (!user[0] || (!token[0] && !pass[0])) {
        ra_st = ST_NOLOGIN;
        say("RetroAchievements: log in with the launcher (Settings > Game/Input)");
        return;
    }
    if (!ra_init()) return;
    ra_st = ST_LOGGING_IN;
    if (token[0]) {
        rc_client_begin_login_with_token(client, user, token, on_login, NULL);
    } else {
        used_password = 1;
        rc_client_begin_login_with_password(client, user, pass, on_login, NULL);
    }
    SecureZeroMemory(pass, sizeof pass);
}

void ra_start(const char *ini_path) {
    snprintf(ini_file, sizeof ini_file, "%s", ini_path);
    const char *e = getenv("RUGRATS_RA");   /* tests: 0 = off, 1 = on */
    if (e) opt.ra = atoi(e) != 0;
    ini_open(ini_file);
    toast_sound = ini_int(SEC, "sound", 1) != 0;
    if (opt.ra) ra_login();
}

/* F1 row changed opt.ra. Off: achievements are not checked (the login stays). On: log in if not done yet. */
void ra_apply(void) {
    if (!opt.ra) { say("RetroAchievements off"); return; }
    if (!client || ra_st == ST_NONE || ra_st == ST_NOLOGIN || ra_st == ST_LOGIN_FAILED) ra_login();
    else say("RetroAchievements on");
}

/* F1 row text */
void ra_status(char *out, int n) {
    if (!opt.ra) { snprintf(out, n, "Off"); return; }
    switch (ra_st) {
    case ST_LOGGING_IN: snprintf(out, n, "On - logging in..."); return;
    case ST_LOGIN_FAILED: snprintf(out, n, "On - login failed"); return;
    case ST_LOADING: snprintf(out, n, "On - loading..."); return;
    case ST_UNKNOWN_GAME: snprintf(out, n, "On - disc not known"); return;
    case ST_LOAD_FAILED: snprintf(out, n, "On - offline"); return;
    case ST_READY: {
        rc_client_user_game_summary_t s;
        rc_client_get_user_game_summary(client, &s);
        const rc_client_user_t *u = rc_client_get_user_info(client);
        snprintf(out, n, "On - %s, %u/%u", u && u->display_name ? u->display_name : "?", s.num_unlocked_achievements,
                 s.num_core_achievements);
        return;
    }
    default: snprintf(out, n, "On - not logged in"); return;
    }
}

void ra_vblank(void) {
    if (!client) return;
    last_vblank_ms = plat_ms();
    pump();
    if (opt.ra) rc_client_do_frame(client);
}

/* each presented frame: replies still arrive while the game is paused (F1 menu, loading) */
void ra_idle(void) {
    if (!client) return;
    pump();
    static uint32_t last_idle;
    uint32_t now = plat_ms();
    if (opt.ra && now - last_vblank_ms > 250 && now - last_idle > 250) {
        last_idle = now;
        rc_client_idle(client);
    }
}

void ra_state(StateIO *s) {
    st_prefix(s, "ra");
    uint32_t len = 0;
    uint8_t *buf = NULL;
    if (!st_loading(s)) {
        if (client && rc_client_is_game_loaded(client)) {
            len = (uint32_t)rc_client_progress_size(client);
            buf = len ? malloc(len) : NULL;
            if (!buf || rc_client_serialize_progress_sized(client, buf, len) != RC_OK) len = 0;
        }
        ST(s, len);
        if (len) ST_N(s, "progress", buf, len);
        if (client) rt_logf("ra: progress saved (%u bytes)\n", (unsigned)len);
        free(buf);
        return;
    }
    if (st_has(s, "len")) ST(s, len);
    if (len && st_has(s, "progress")) {
        buf = malloc(len);
        if (buf) ST_N(s, "progress", buf, len);
    }
    if (client && rc_client_is_game_loaded(client)) {
        int ok = buf && rc_client_deserialize_progress_sized(client, buf, len) == RC_OK;
        if (!ok) rc_client_reset(client);
        rt_logf("ra: progress %s\n", ok ? "restored" : "reset (state has none)");
    }
    free(buf);
}

#else   /* built without rcheevos, or not on Windows yet */
void ra_start(const char *ini_path) { (void)ini_path; }
void ra_apply(void) {}
void ra_status(char *out, int n) { snprintf(out, n, "Not in this build"); }
void ra_vblank(void) {}
void ra_idle(void) {}
void ra_toast_update(int cw, int ch, int paused) { (void)cw; (void)ch; (void)paused; }
void ra_state(StateIO *s) { (void)s; }
#endif
