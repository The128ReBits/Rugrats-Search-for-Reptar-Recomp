/* RetroAchievements, casual (softcore) mode only, through the RetroAchievements part of the Recomp Achievements
   library (recomp/vendor/rl_achievements: rl_ra.c, built with RL_ACH_WITH_RA; it runs rcheevos, RetroAchievements'
   own C library, recomp/vendor/rcheevos). Both are vendored unmodified; build.py and the Android installer compile
   them in and define RA_ENABLED + RLA_ENABLED. It works however the game is started, with or without RecompLauncher,
   and never goes through the launcher: RetroAchievements unlocks are not Recomp Achievements (rla.c).

   RA's rules for recompilations (Dec 2026, forum topic 38675): casual mode only, never send hardcore unlocks; use the
   existing set for the original game as-is (Rugrats: Search for Reptar = game 826, found by hashing the user's
   disc); a clear, unique User-Agent ("RugratsRecomp/1.0 (<system>) rl_achievements/<v> rcheevos/<v>", made by the
   library from our name and version).

   - The library has no way to turn hardcore on. Every request still goes through ra_http here, which refuses one
     that asks for hardcore (h=1) or a leaderboard entry: it never reaches the server.
   - Memory: the reader rl_ach_init got (rla.c): RA's PS1 map, 0x000000-0x1FFFFF main RAM (ram[], the same bytes the
     game sees) and 0x200000-0x2003FF the scratchpad (scratch[]). Our 6 MB extension at ram[0x200000..] is never
     shown to RA.
   - Achievements are checked once per 60 Hz vblank (hw.c vblank -> rla_vblank -> rl_ach_frame, which runs both
     systems), whatever the frame rate, so frame counts in the set keep PS1 timing. Mods with RAM writes or
     GameShark codes hold the checks (rl_ra_hold), as the library asks: the rules expect the original game.
   - Network: our own background thread does the HTTP (rl_ra_set_http), with what each system has: WinHTTP on Windows,
     the system's libcurl on Linux (loaded at run time: without it achievements stay off and the F1 row says so),
     Java's HttpURLConnection on Android (JNI; the APK asks for the INTERNET permission). Finished replies wait in a
     queue and are handed back on the game thread (ra_vblank / ra_idle), so rcheevos and the game never race.
   - Login: in the game, F1 > Game/Input > RetroAchievements login... (ra_login_password: the Windows host's login
     window, the SDL host's menu page), so RecompLauncher players can sign in too; our launcher can also do it
     (Settings > Game/Input > RetroAchievements..., writing the same file). The library keeps the sign-in in
     retroachievements.json next to rugrats.ini (user name + token, never the password); rugrats.ini keeps
     [retroachievements] user (for display) and enabled. A token left in rugrats.ini by an older build is moved
     there at start. A hand-written password= also works once: after a good login it is erased.
     Off unless [retroachievements] enabled=1 (opt.ra; F1 > Game/Input row, ra_apply / ra_status).
   - Save states keep the achievement progress (ra_state).
   - Unlocks show a toast with the chime (see "unlock toast" below). */
#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "hw.h"
#include "savestate.h"
#include "host_common.h"
#include "ra.h"

#if defined(RA_ENABLED) && defined(RLA_ENABLED)
#if defined(_WIN32)
#define COBJMACROS
#include <windows.h>
#include <winhttp.h>
#endif
#ifdef RA_SDL_HOST   /* host_sdl.c: SDL's threads (on Android they come attached to Java) */
#include <SDL3/SDL.h>
#endif
#if !defined(_WIN32)
#include <dlfcn.h>
#endif
#ifdef __ANDROID__
#include <jni.h>
#endif
#include "cpu.h"
#include "plat.h"
#include "rl_retroachievements.h"

#define RA_NAME "RugratsRecomp"   /* the User-Agent's product name (letters, digits, . _ - only) */
#define RA_VERSION "1.0"
#define SEC "retroachievements"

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

/* ---- HTTP requests: a queue for the worker thread, a queue of answers for the game thread ---- */
typedef struct Req {
    struct Req *next;
    char *url, *post, *ctype;
    rl_ra_http_done_fn done;   /* called on the game thread (pump), the same shape as rl_ra.c's */
    void *ud;
    char *ua;                  /* User-Agent: the library's, rl_ra_user_agent() */
    int status;
    char *body;
    size_t body_len;
} Req;

static Req *todo_head, *todo_tail, *done_head, *done_tail;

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

/* growing reply buffer */
typedef struct { char *p; size_t len, cap; int bad; } Buf;
static void buf_add(Buf *b, const void *d, size_t n) {
    if (b->bad || !n) return;
    if (b->len + n + 1 > b->cap) {
        size_t nc = (b->len + n + 1) * 2;
        char *np = realloc(b->p, nc);
        if (!np) { b->bad = 1; return; }
        b->p = np; b->cap = nc;
    }
    memcpy(b->p + b->len, d, n);
    b->len += n;
    b->p[b->len] = 0;
}
static void req_done(Req *r, int code, Buf *b) {   /* worker: a reply arrived (code = HTTP status) */
    if (b->bad) { free(b->p); return; }
    r->body = b->p; r->body_len = b->len;
    r->status = code;
}

/* -- locks and the worker thread -- */
#ifdef RA_SDL_HOST
static SDL_Mutex *q_mx;
static SDL_Condition *q_cv;
static void q_lock(void) { SDL_LockMutex(q_mx); }
static void q_unlock(void) { SDL_UnlockMutex(q_mx); }
static void q_wait(void) { SDL_WaitCondition(q_cv, q_mx); }
static void q_wake(void) { SDL_SignalCondition(q_cv); }
#else
static CRITICAL_SECTION q_cs;
static CONDITION_VARIABLE q_cvw;
static void q_lock(void) { EnterCriticalSection(&q_cs); }
static void q_unlock(void) { LeaveCriticalSection(&q_cs); }
static void q_wait(void) { SleepConditionVariableCS(&q_cvw, &q_cs, INFINITE); }
static void q_wake(void) { WakeConditionVariable(&q_cvw); }
#endif

static void http_do(Req *r);

static void http_loop(void) {
    for (;;) {
        q_lock();
        while (!todo_head) q_wait();
        Req *r = pop(&todo_head, &todo_tail);
        q_unlock();
        r->status = -1;   /* could not connect */
        http_do(r);
        q_lock();
        push(&done_head, &done_tail, r);
        q_unlock();
    }
}
#ifdef RA_SDL_HOST
static int SDLCALL http_thread(void *p) { (void)p; http_loop(); return 0; }
static int thread_start(void) {
    q_mx = SDL_CreateMutex();
    q_cv = SDL_CreateCondition();
    if (!q_mx || !q_cv) return 0;
    SDL_Thread *t = SDL_CreateThread(http_thread, "ra-http", NULL);
    if (!t) return 0;
    SDL_DetachThread(t);
    return 1;
}
#else
static DWORD WINAPI http_thread(LPVOID p) { (void)p; http_loop(); return 0; }
static int thread_start(void) {
    InitializeCriticalSection(&q_cs);
    InitializeConditionVariable(&q_cvw);
    HANDLE h = CreateThread(NULL, 0, http_thread, NULL, 0, NULL);
    if (!h) return 0;
    CloseHandle(h);
    return 1;
}
#endif

/* -- one request, blocking (worker thread only): http_init once, then http_do per request -- */
#if defined(_WIN32)   /* WinHTTP, a Windows system DLL */
static HINTERNET session;

static int http_init(void) { return 1; }

/* the session carries the User-Agent, so it opens with the first request (worker thread) */
static int session_open(const char *ua) {
    wchar_t agent_w[320];
    MultiByteToWideChar(CP_UTF8, 0, ua ? ua : "RugratsRecomp/1.0", -1, agent_w, 320);
    session = WinHttpOpen(agent_w, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session)   /* before Windows 8.1 */
        session = WinHttpOpen(agent_w, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) { rt_logf("ra: WinHttpOpen failed %lu\n", GetLastError()); return 0; }
    WinHttpSetTimeouts(session, 10000, 10000, 30000, 30000);
    return 1;
}

static void http_do(Req *r) {
    wchar_t url[2048];
    if (!session && !session_open(r->ua)) return;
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
            Buf b = { 0 };
            char chunk[16384];
            for (;;) {
                DWORD avail = 0, got = 0;
                if (!WinHttpQueryDataAvailable(rq, &avail)) { b.bad = 1; break; }
                if (!avail) break;
                if (avail > sizeof chunk) avail = sizeof chunk;
                if (!WinHttpReadData(rq, chunk, avail, &got)) { b.bad = 1; break; }
                buf_add(&b, chunk, got);
            }
            req_done(r, (int)code, &b);
        }
        WinHttpCloseHandle(rq);
    }
    WinHttpCloseHandle(con);
}

#elif defined(__ANDROID__)   /* java.net.HttpURLConnection through JNI (SDL's threads are attached to the VM) */
#define JX(env) ((*(env))->ExceptionCheck(env) ? ((*(env))->ExceptionClear(env), 1) : 0)
static int http_init(void) { return 1; }

static void http_do(Req *r) {
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    if (!env || (*env)->PushLocalFrame(env, 64) < 0) return;
    jobject con = NULL;
    jmethodID h_disc = NULL;
    jclass cu = (*env)->FindClass(env, "java/net/URL");
    jclass ch = (*env)->FindClass(env, "java/net/HttpURLConnection");
    jclass co = (*env)->FindClass(env, "java/io/OutputStream");
    jclass ci = (*env)->FindClass(env, "java/io/InputStream");
    if (JX(env) || !cu || !ch || !co || !ci) goto out;
    jmethodID u_init = (*env)->GetMethodID(env, cu, "<init>", "(Ljava/lang/String;)V");
    jmethodID u_open = (*env)->GetMethodID(env, cu, "openConnection", "()Ljava/net/URLConnection;");
    jmethodID h_ct = (*env)->GetMethodID(env, ch, "setConnectTimeout", "(I)V");
    jmethodID h_rt = (*env)->GetMethodID(env, ch, "setReadTimeout", "(I)V");
    jmethodID h_prop = (*env)->GetMethodID(env, ch, "setRequestProperty", "(Ljava/lang/String;Ljava/lang/String;)V");
    jmethodID h_meth = (*env)->GetMethodID(env, ch, "setRequestMethod", "(Ljava/lang/String;)V");
    jmethodID h_out = (*env)->GetMethodID(env, ch, "setDoOutput", "(Z)V");
    jmethodID h_os = (*env)->GetMethodID(env, ch, "getOutputStream", "()Ljava/io/OutputStream;");
    jmethodID h_code = (*env)->GetMethodID(env, ch, "getResponseCode", "()I");
    jmethodID h_is = (*env)->GetMethodID(env, ch, "getInputStream", "()Ljava/io/InputStream;");
    jmethodID h_es = (*env)->GetMethodID(env, ch, "getErrorStream", "()Ljava/io/InputStream;");
    h_disc = (*env)->GetMethodID(env, ch, "disconnect", "()V");
    jmethodID o_write = (*env)->GetMethodID(env, co, "write", "([B)V");
    jmethodID o_close = (*env)->GetMethodID(env, co, "close", "()V");
    jmethodID i_read = (*env)->GetMethodID(env, ci, "read", "([B)I");
    jmethodID i_close = (*env)->GetMethodID(env, ci, "close", "()V");
    if (JX(env)) goto out;
    jobject url = (*env)->NewObject(env, cu, u_init, (*env)->NewStringUTF(env, r->url));
    if (JX(env) || !url) goto out;
    con = (*env)->CallObjectMethod(env, url, u_open);
    if (JX(env) || !con) { con = NULL; goto out; }
    (*env)->CallVoidMethod(env, con, h_ct, (jint)10000);
    (*env)->CallVoidMethod(env, con, h_rt, (jint)30000);
    (*env)->CallVoidMethod(env, con, h_prop, (*env)->NewStringUTF(env, "User-Agent"), (*env)->NewStringUTF(env, r->ua ? r->ua : ""));
    if (JX(env)) goto out;
    if (r->post) {
        jsize n = (jsize)strlen(r->post);
        (*env)->CallVoidMethod(env, con, h_meth, (*env)->NewStringUTF(env, "POST"));
        (*env)->CallVoidMethod(env, con, h_out, JNI_TRUE);
        (*env)->CallVoidMethod(env, con, h_prop, (*env)->NewStringUTF(env, "Content-Type"),
                               (*env)->NewStringUTF(env, r->ctype ? r->ctype : "application/x-www-form-urlencoded"));
        if (JX(env)) goto out;
        jbyteArray body = (*env)->NewByteArray(env, n);
        if (!body) goto out;
        (*env)->SetByteArrayRegion(env, body, 0, n, (const jbyte *)r->post);
        jobject os = (*env)->CallObjectMethod(env, con, h_os);
        if (JX(env) || !os) goto out;
        (*env)->CallVoidMethod(env, os, o_write, body);
        (*env)->CallVoidMethod(env, os, o_close);
        if (JX(env)) goto out;
    }
    {
        jint code = (*env)->CallIntMethod(env, con, h_code);
        if (JX(env)) goto out;
        jobject is = (*env)->CallObjectMethod(env, con, code >= 400 ? h_es : h_is);
        if (JX(env)) goto out;
        Buf b = { 0 };
        if (is) {
            static jbyte tmp[16384];   /* the worker thread only */
            jbyteArray chunk = (*env)->NewByteArray(env, (jsize)sizeof tmp);
            if (!chunk) b.bad = 1;
            while (chunk) {
                jint got = (*env)->CallIntMethod(env, is, i_read, chunk);
                if (JX(env)) { b.bad = 1; break; }
                if (got < 0) break;
                (*env)->GetByteArrayRegion(env, chunk, 0, got, tmp);
                buf_add(&b, tmp, (size_t)got);
            }
            (*env)->CallVoidMethod(env, is, i_close);
            JX(env);
        }
        req_done(r, (int)code, &b);
    }
out:
    JX(env);
    if (con && h_disc) { (*env)->CallVoidMethod(env, con, h_disc); JX(env); }
    (*env)->PopLocalFrame(env, NULL);
}

#else   /* Linux: the system's libcurl, loaded at run time (no build dependency; desktop distros ship it) */
typedef void CURL;
struct curl_slist;
static CURL *(*c_init)(void);
static int (*c_setopt)(CURL *, int, ...);
static int (*c_perform)(CURL *);
static int (*c_getinfo)(CURL *, int, ...);
static void (*c_cleanup)(CURL *);
static struct curl_slist *(*c_append)(struct curl_slist *, const char *);
static void (*c_slfree)(struct curl_slist *);
enum { C_WRITEDATA = 10001, C_URL = 10002, C_POSTFIELDS = 10015, C_USERAGENT = 10018, C_HTTPHEADER = 10023,
       C_WRITEFUNCTION = 20011, C_TIMEOUT = 13, C_FOLLOW = 52, C_POSTSIZE = 60, C_CONNTIMEOUT = 78, C_NOSIGNAL = 99,
       C_INFO_CODE = 0x200002 };   /* curl.h's CURLOPT_* / CURLINFO_RESPONSE_CODE values (stable ABI) */

static int http_init(void) {
    static const char *const names[] = { "libcurl.so.4", "libcurl-gnutls.so.4", "libcurl-nss.so.4", "libcurl.so" };
    void *so = NULL;
    for (int i = 0; i < 4 && !so; i++) so = dlopen(names[i], RTLD_NOW | RTLD_LOCAL);
    if (!so) { rt_logf("ra: libcurl not found (%s)\n", dlerror()); return 0; }
    int (*global)(long) = (int (*)(long))dlsym(so, "curl_global_init");
    c_init = (CURL *(*)(void))dlsym(so, "curl_easy_init");
    c_setopt = (int (*)(CURL *, int, ...))dlsym(so, "curl_easy_setopt");
    c_perform = (int (*)(CURL *))dlsym(so, "curl_easy_perform");
    c_getinfo = (int (*)(CURL *, int, ...))dlsym(so, "curl_easy_getinfo");
    c_cleanup = (void (*)(CURL *))dlsym(so, "curl_easy_cleanup");
    c_append = (struct curl_slist *(*)(struct curl_slist *, const char *))dlsym(so, "curl_slist_append");
    c_slfree = (void (*)(struct curl_slist *))dlsym(so, "curl_slist_free_all");
    if (!global || !c_init || !c_setopt || !c_perform || !c_getinfo || !c_cleanup || !c_append || !c_slfree) {
        rt_logf("ra: libcurl lacks a function\n");
        return 0;
    }
    global(3);   /* CURL_GLOBAL_DEFAULT, once, before the worker thread starts */
    return 1;
}

static size_t curl_write(char *p, size_t sz, size_t n, void *ud) { buf_add((Buf *)ud, p, sz * n); return sz * n; }

static void http_do(Req *r) {
    CURL *h = c_init();
    if (!h) return;
    Buf b = { 0 };
    struct curl_slist *hdr = NULL;
    c_setopt(h, C_URL, r->url);
    c_setopt(h, C_USERAGENT, r->ua ? r->ua : "");
    c_setopt(h, C_NOSIGNAL, 1L);
    c_setopt(h, C_CONNTIMEOUT, 10L);
    c_setopt(h, C_TIMEOUT, 30L);
    c_setopt(h, C_FOLLOW, 1L);
    c_setopt(h, C_WRITEFUNCTION, curl_write);
    c_setopt(h, C_WRITEDATA, &b);
    if (r->post) {
        char ct[160];
        snprintf(ct, sizeof ct, "Content-Type: %s", r->ctype ? r->ctype : "application/x-www-form-urlencoded");
        hdr = c_append(NULL, ct);
        c_setopt(h, C_HTTPHEADER, hdr);
        c_setopt(h, C_POSTFIELDS, r->post);
        c_setopt(h, C_POSTSIZE, (long)strlen(r->post));
    }
    long code = 0;
    if (c_perform(h) == 0 && c_getinfo(h, C_INFO_CODE, &code) == 0 && code > 0) req_done(r, (int)code, &b);
    else free(b.p);
    if (hdr) c_slfree(hdr);
    c_cleanup(h);
}
#endif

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

static void enqueue(Req *r) {
    q_lock();
    push(&todo_head, &todo_tail, r);
    q_unlock();
    q_wake();
}

static Req *req_new(const char *url, const char *post, const char *ctype, const char *ua, rl_ra_http_done_fn done, void *ud) {
    Req *r = calloc(1, sizeof *r);
    if (!r) return NULL;
    r->url = dup_s(url);
    r->post = dup_s(post);
    r->ctype = dup_s(ctype);
    r->ua = dup_s(ua);
    r->done = done;
    r->ud = ud;
    return r;
}

/* the library's requests (rl_ra_set_http): any thread may call done, ours calls it on the game thread (pump) */
static void ra_http(const char *url, const char *post, const char *ctype, const char *ua, rl_ra_http_done_fn done,
                    void *token, void *ud) {
    (void)ud;
    /* casual only: never send a hardcore flag, nor a leaderboard entry (RA ranks those in hardcore only). The library
       never asks for either; this stays as a second lock. */
    if (asks_hardcore(url) || asks_hardcore(post) || (post && strstr(post, "r=submitlbentry")) ||
        (url && strstr(url, "r=submitlbentry"))) {
        rt_logf("ra: refused a hardcore request\n");
        done(token, 403, "", 0);
        return;
    }
    Req *r = req_new(url, post, ctype, ua, done, token);
    if (!r) { done(token, -1, "", 0); return; }
    enqueue(r);
}

/* run the callbacks of finished requests (game thread) */
static void pump(void) {
    for (;;) {
        q_lock();
        Req *r = pop(&done_head, &done_tail);
        q_unlock();
        if (!r) return;
        r->done(r->ud, r->status, r->body ? r->body : "", r->body ? r->body_len : 0);
        free(r->url); free(r->post); free(r->ctype); free(r->ua); free(r->body); free(r);
    }
}

/* ---- unlock toast ----
   An unlock (or the whole set done) shows a panel at the bottom centre of the window: the achievement's badge,
   "Achievement unlocked - N points", its title and description. It slides up, stays 4.5 s, slides away; several in a
   row queue up. The chime (spu_chime: the chime half of the Reptar bar pickup sound, from the user's disc) plays as
   it appears. Badges are fetched from RA's image server when the game loads (only the ones still locked) and kept
   in memory as PNG files; a toast whose badge has not arrived waits up to 1.5 s for it, then shows a plain tile.
   Paused and hidden while the menu is open. ini [retroachievements] sound=0 keeps the toast silent.
   Drawing: ra_toast_update below on the Windows host (GDI picture in D3D11 overlay slot 2; with GDI presentation
   the plain top-left message instead), host_sdl.c on the SDL host (ra_toast). */
void spu_chime(void);
int spu_chime_load(void);

enum { BADGES = 512, TOASTS = 8, T_IN = 250, T_HOLD = 4500, T_OUT = 250, T_WAIT = 1500 };
typedef struct {
    uint32_t id;        /* key: achievement id * 2 (+1 = the grey "locked" picture); 0 = the game's icon */
    int state;          /* 1 fetching, 2 done */
    char *png;          /* the PNG file (NULL: failed) */
    size_t png_len;
#ifndef RA_SDL_HOST
    uint32_t *px;       /* decoded (Windows host, WIC), 0xAARRGGBB */
    int w, h, decoded;
#endif
} Badge;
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

static void badge_done(void *ud, int status, const char *body, size_t len) {
    Badge *b = badge_of((uint32_t)(uintptr_t)ud);
    if (!b) return;
    b->state = 2;
    if (status == 200 && len > 8 && !memcmp(body, "\x89PNG", 4) && (b->png = malloc(len)) != NULL) {
        memcpy(b->png, body, len);
        b->png_len = len;
    } else {
        rt_logf("ra: badge %u not loaded (http %d)\n", b->id, status);
    }
}

/* fetch one badge picture (id 0 = the game's icon) */
static void badge_fetch(uint32_t id, const char *url) {
    if (!url || strncmp(url, "http", 4) || badge_of(id) || n_badges >= BADGES) return;
    Req *r = req_new(url, NULL, NULL, rl_ra_user_agent(), badge_done, (void *)(uintptr_t)id);
    if (!r) return;
    Badge *b = &badges[n_badges++];
    memset(b, 0, sizeof *b);
    b->id = id; b->state = 1;
    enqueue(r);
}

/* where things stand, for the F1 row and the list: the library's rl_ra_status, plus what only the notices tell */
enum { ST_NONE, ST_NOLOGIN, ST_LOGIN_FAILED, ST_LOAD_FAILED, ST_NO_NET };
static int ra_st;
static int ra_on;   /* rl_ra_enable ran (opt.ra on); off = rl_ra_shutdown */
static int ra_held = -1;   /* what rl_ra_hold was told (-1: not yet; the library forgets it when it stops) */

/* "12/30" -> 40 */
static float progress_pct(const char *p) {
    unsigned a = 0, b = 0;
    if (!p || sscanf(p, "%u/%u", &a, &b) != 2 || !b) return 0;
    return a >= b ? 100.0f : 100.0f * (float)a / (float)b;
}

/* the colour picture of a locked achievement: RetroAchievements' badge address without "_lock" */
static int unlocked_url(const char *url, char *out, size_t n) {
    const char *p = url ? strstr(url, "_lock.png") : NULL;
    if (!p || (size_t)(p - url) + 5 >= n) return 0;
    snprintf(out, n, "%.*s.png", (int)(p - url), url);
    return 1;
}

/* ---- achievement list ----
   A copy of the library's list for the menus, rebuilt at most twice a second while a menu asks for it (its strings
   only live during the call). Each badge is fetched the first time the list shows it: the colour picture of each
   earned achievement and the grey one of each still locked (memory only, like the toast badges). The unlock date is
   not part of the library's list, so it stays empty. */
typedef struct { RaAch a; char *title, *desc; uint32_t id; char url[300]; } AchCopy;
static AchCopy *ac;
static RaAch *al_items;
static int al_n, al_cap, al_build;
static unsigned sum_un, sum_all, sum_pts_un, sum_pts;
static uint32_t al_time;

static void list_add(const rl_ra_achievement_t *x, void *ud) {
    (void)ud;
    if (al_build == al_cap) {
        int nc = al_cap ? al_cap * 2 : 64;
        AchCopy *n = realloc(ac, sizeof *ac * nc);
        if (!n) return;
        ac = n; al_cap = nc;
    }
    AchCopy *c = &ac[al_build++];
    memset(c, 0, sizeof *c);
    c->title = dup_s(x->title);
    c->desc = dup_s(x->description);
    c->id = x->id;
    snprintf(c->url, sizeof c->url, "%s", x->image_url);
    c->a.points = x->points;
    c->a.unlocked = x->unlocked != 0;
    if (!c->a.unlocked && x->progress[0]) {
        snprintf(c->a.progress, sizeof c->a.progress, "%s", x->progress);
        c->a.pct = progress_pct(x->progress);
    }
    c->a.key = x->id * 2 + (c->a.unlocked ? 0 : 1);
}

static void list_free(void) {
    for (int i = 0; i < al_build; i++) { free(ac[i].title); free(ac[i].desc); }
    al_build = 0;
}

/* rebuild the copy (at most every 500 ms); 0 = no set running */
static int list_refresh(int force) {
    uint32_t now = plat_ms();
    if (rl_ra_status() != RL_RA_ACTIVE) return 0;
    if (!force && al_items && now - al_time <= 500) return 1;
    al_time = now;
    list_free();
    rl_ra_list(list_add, NULL);
    RaAch *it = realloc(al_items, sizeof *it * (al_build ? al_build : 1));
    if (!it) return al_items != NULL;
    al_items = it;
    int k = 0;
    sum_un = sum_all = sum_pts_un = sum_pts = 0;
    for (int pass = 0; pass < 2; pass++)   /* earned first */
        for (int i = 0; i < al_build; i++) {
            AchCopy *c = &ac[i];
            if (c->a.unlocked != (pass == 0)) continue;
            c->a.title = c->title ? c->title : "";
            c->a.desc = c->desc ? c->desc : "";
            al_items[k++] = c->a;
            sum_all++; sum_pts += c->a.points;
            if (c->a.unlocked) { sum_un++; sum_pts_un += c->a.points; }
        }
    al_n = k;
    return 1;
}

int ra_list(const RaAch **items, char *head, int n) {
    *items = NULL;
    if (!opt.ra) { snprintf(head, n, "RetroAchievements is off. Turn it on in Settings > Game/Input > RetroAchievements."); return -1; }
    int st = ra_on ? rl_ra_status() : RL_RA_OFF;
    if (st != RL_RA_ACTIVE) {
        if (ra_st == ST_NO_NET) snprintf(head, n, "RetroAchievements needs a network connection (%s).",
#if !defined(_WIN32) && !defined(__ANDROID__)
                                         "install your system's curl package"
#else
                                         "no network"
#endif
                                         );
        else if (st == RL_RA_SIGNED_OUT || st == RL_RA_OFF) snprintf(head, n, "Not logged in to RetroAchievements.");
        else snprintf(head, n, "Achievements are not loaded (%s).",
                      st == RL_RA_NO_GAME ? "disc not known" : ra_st == ST_LOAD_FAILED ? "offline" : "loading...");
        return -1;
    }
    list_refresh(0);
    for (int i = 0; i < al_n; i++) {   /* badges: fetched the first time they show, arrive while the menu is open */
        const AchCopy *c = NULL;
        for (int j = 0; j < al_build; j++) if (ac[j].a.key == al_items[i].key) { c = &ac[j]; break; }
        if (c && !badge_of(c->a.key)) badge_fetch(c->a.key, c->url);
        const Badge *b = badge_of(al_items[i].key);
        al_items[i].png = b && b->png ? b->png : NULL;
        al_items[i].png_len = b && b->png ? b->png_len : 0;
    }
    snprintf(head, n, "%u of %u unlocked, %u of %u points (casual). " RL_RA_CREDIT, sum_un, sum_all, sum_pts_un, sum_pts);
    *items = al_items;
    return al_n;
}

#ifndef RA_SDL_HOST
#include "present_d3d11.h"
#endif
static void toast_push(uint32_t badge, const char *head, const char *title, const char *desc) {
#ifndef RA_SDL_HOST
    if (!d3d_ok()) {   /* GDI presentation: no overlay, the plain message */
        say("%s: %s", head, title);
        return;
    }
#endif
    rt_logf("ra: %s: %s - %s\n", head, title, desc);
    if (tq_n == TOASTS) { memmove(tq, tq + 1, sizeof tq[0] * (TOASTS - 1)); tq_n--; }
    Toast *t = &tq[tq_n++];
    t->badge = badge;
    snprintf(t->head, sizeof t->head, "%s", head);
    snprintf(t->title, sizeof t->title, "%s", title ? title : "");
    snprintf(t->desc, sizeof t->desc, "%s", desc ? desc : "");
    t->queued = plat_ms();
}

/* the toast clock: show, slide and retire toasts (every presented frame) */
int ra_toast(RaToast *v, int paused) {
    static int on;
    static uint32_t t0, last;
    static unsigned serial;
    uint32_t now = plat_ms();
    if (paused) {   /* hidden; the clock stops */
        if (on) t0 += now - last;
        last = now;
        return 0;
    }
    last = now;
    if (!on) {
        if (!tq_n) return 0;
        const Badge *b = badge_of(tq[0].badge);
        if (b && b->state == 1 && now - tq[0].queued < T_WAIT) return 0;   /* give the badge a moment */
        on = 1; t0 = now; serial++;
        if (toast_sound) spu_chime();
    }
    uint32_t e = now - t0;
    if (e >= T_IN + T_HOLD + T_OUT) {
        on = 0;
        memmove(tq, tq + 1, sizeof tq[0] * (TOASTS - 1));
        tq_n--;
        return 0;
    }
    /* slide: from fully below the window edge to its place, and back */
    float k = e < T_IN ? 1.0f - (float)e / T_IN : e < T_IN + T_HOLD ? 0.0f : (float)(e - T_IN - T_HOLD) / T_OUT;
    const Toast *t = &tq[0];
    const Badge *b = badge_of(t->badge);
    v->head = t->head; v->title = t->title; v->desc = t->desc;
    v->png = b && b->png ? b->png : NULL;
    v->png_len = b && b->png ? b->png_len : 0;
    v->serial = serial;
    v->slide = k * k;   /* in: ease out, out: ease in */
    return 1;
}

#ifndef RA_SDL_HOST   /* Windows host: the toast as a GDI picture in the D3D11 presenter's overlay slot 2 */
#include <wincodec.h>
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

const uint32_t *ra_badge_bgra(unsigned key, int *w, int *h) {
    Badge *b = badge_of(key);
    if (b && b->png && !b->decoded) { b->decoded = 1; b->px = png_decode(b->png, b->png_len, &b->w, &b->h); }
    if (!b || !b->px || b->w <= 0 || b->h <= 0) return NULL;
    *w = b->w; *h = b->h;
    return b->px;
}

/* draw toast t into a new image for a cw x ch window; returns its pixels (w x h, 0x00RRGGBB) */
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
    Badge *b = badge_of(t->badge);
    if (b && b->png && !b->decoded) { b->decoded = 1; b->px = png_decode(b->png, b->png_len, &b->w, &b->h); }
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

/* each presented frame (D3D11): paused = the F1 menu is open */
void ra_toast_update(int cw, int ch, int paused) {
    static int visible, shown_cw, shown_ch, img_h, dy_now = -1;
    static unsigned shown_serial;
    RaToast v;
    if (!ra_toast(&v, paused)) {
        if (visible) { d3d_overlay(2, NULL, 0, 0); visible = 0; }
        return;
    }
    if (!visible || v.serial != shown_serial || shown_cw != cw || shown_ch != ch) {
        int w, h;
        uint32_t *px = toast_draw(&tq[0], cw, ch, &w, &h);
        if (!px) return;
        d3d_overlay(2, px, w, h);
        visible = 1; shown_serial = v.serial; shown_cw = cw; shown_ch = ch; img_h = h; dy_now = -1;
    }
    int margin = ch / 60 > 16 ? ch / 60 : 16;
    int dy = (int)((img_h + margin * 2) * v.slide);
    if (dy != dy_now) { d3d_overlay_offset(2, dy); dy_now = dy; }
}
#endif

/* ---- the library's notices (game thread, from rl_ach_frame / rl_ra_idle) ---- */
#ifdef RA_SDL_HOST
#define LOGIN_HINT "log in from the menu (Settings > Game/Input > RetroAchievements login)"
#else
#define LOGIN_HINT "log in with the launcher (Settings > Game/Input)"
#endif

/* after the set loads: the colour badges of the achievements still to earn (the toasts need them), and the game's
   icon (set complete) */
static void prefetch_one(const rl_ra_achievement_t *x, void *ud) {
    char url[300];
    if (!x->unlocked && unlocked_url(x->image_url, url, sizeof url)) { badge_fetch(x->id * 2, url); (*(int *)ud)++; }
}

static void on_notice(const rl_ra_notice_t *e, void *ud) {
    (void)ud;
    switch (e->kind) {
    case RL_RA_NOTICE_SIGNED_IN:
        ra_st = ST_NONE;
        rt_logf("ra: logged in as %s\n", rl_ra_user());
        if (rl_ra_user()[0]) ini_set(ini_file, SEC, "user", rl_ra_user());
        if (used_password) {   /* the token is in retroachievements.json now; forget the password */
            ini_set(ini_file, SEC, "password", "");
            ini_set(ini_file, SEC, "enabled", "1");
        }
        used_password = 0;
        break;
    case RL_RA_NOTICE_SIGN_IN_FAILED:
        ra_st = ST_LOGIN_FAILED;
        used_password = 0;
        say("RetroAchievements: login failed (%s)", e->text);
        break;
    case RL_RA_NOTICE_SIGN_IN_AGAIN:
        ra_st = ST_LOGIN_FAILED;
        say("RetroAchievements: the saved login stopped working, " LOGIN_HINT);
        break;
    case RL_RA_NOTICE_GAME_READY: {
        ra_st = ST_NONE;
        rt_logf("ra: game %u \"%s\"\n", (unsigned)e->id, e->title);
        say("RetroAchievements: %s", e->text);
        badge_fetch(0, e->image_url);
        int n = 0;
        rl_ra_list(prefetch_one, &n);
        rt_logf("ra: fetching %d badges\n", n);
        if (toast_sound) spu_chime_load();
        list_refresh(1);
        break;
    }
    case RL_RA_NOTICE_GAME_NOT_FOUND:
        say("RetroAchievements: this disc is not known to RetroAchievements");
        break;
    case RL_RA_NOTICE_UNLOCK: {
        char head[96];
        badge_fetch(e->id * 2, e->image_url);
        snprintf(head, sizeof head, "Achievement unlocked - %u point%s", (unsigned)e->points, e->points == 1 ? "" : "s");
        toast_push(e->id * 2, head, e->title, e->text);
        al_time = 0;   /* the list and the F1 row count it */
        break;
    }
    case RL_RA_NOTICE_COMPLETED: {
        char desc[96];
        list_refresh(1);
        snprintf(desc, sizeof desc, "All %u achievements earned (casual)", sum_all);
        toast_push(0, "Set complete", rl_ra_game_title()[0] ? rl_ra_game_title() : "Rugrats: Search for Reptar", desc);
        break;
    }
    case RL_RA_NOTICE_SERVER_ERROR:
        if (rl_ra_status() == RL_RA_SIGNED_IN) ra_st = ST_LOAD_FAILED;   /* the game lookup failed: tried again later */
        say("RetroAchievements: %s", e->text);
        break;
    case RL_RA_NOTICE_DISCONNECTED:
        say("RetroAchievements: offline, unlocks will be sent later");
        break;
    case RL_RA_NOTICE_RECONNECTED:
        say("RetroAchievements: back online");
        break;
    default:   /* progress and challenge indicators: not shown (as before) */
        break;
    }
}

static void on_log(const char *m, void *ud) { (void)ud; rt_logf("rcheevos: %s\n", m); }

/* ---- the sign-in file ----
   The library keeps the sign-in in <game folder>/retroachievements.json ({"user", "token"}). Its folder as UTF-8: the
   Windows host has an ANSI path, the SDL hosts a UTF-8 one. */
static void data_dir(char *out, size_t n) {
    snprintf(out, n, "%s", ini_file);
    char *s = strrchr(out, '/'), *b = strrchr(out, '\\');
    if (b > s) s = b;
    if (s) *s = 0; else snprintf(out, n, ".");
#if defined(_WIN32) && !defined(RA_SDL_HOST)
    wchar_t w[1100];
    char u[1600];
    if (MultiByteToWideChar(CP_ACP, 0, out, -1, w, 1100) && WideCharToMultiByte(CP_UTF8, 0, w, -1, u, sizeof u, NULL, NULL))
        snprintf(out, n, "%s", u);
#endif
}

static void json_str(FILE *f, const char *s) {
    fputc('"', f);
    for (; *s; s++) {
        if (*s == '"' || *s == '\\') fputc('\\', f);
        if ((unsigned char)*s >= 0x20) fputc(*s, f);
    }
    fputc('"', f);
}

/* rugrats.ini of an older build (or the launcher) has [retroachievements] token=: move it to the library's file */
static void move_ini_token(void) {
    char user[128], token[128], path[1200];
    ini_open(ini_file);
    ini_str(SEC, "user", "", user, sizeof user);
    ini_str(SEC, "token", "", token, sizeof token);
    if (!user[0] || !token[0]) return;
    snprintf(path, sizeof path, "%s", ini_file);
    char *s = strrchr(path, '/'), *b = strrchr(path, '\\');
    if (b > s) s = b;
    snprintf(s ? s + 1 : path, sizeof path - (size_t)(s ? s + 1 - path : 0), "retroachievements.json");
    FILE *f = fopen(path, "wb");   /* the ANSI path, as the ini's */
    if (!f) { rt_logf("ra: could not write %s\n", path); return; }
    fputs("{\n\t\"user\":\t", f); json_str(f, user); fputs(",\n\t\"token\":\t", f); json_str(f, token); fputs("\n}\n", f);
    fclose(f);
    ini_set(ini_file, SEC, "token", "");
    rt_logf("ra: login moved from rugrats.ini to retroachievements.json\n");
}

/* turn the library's RetroAchievements on: sign in with the saved token, then find the game by the disc */
static int ra_turn_on(void) {
    static int net_tried, net_ok;
    if (ra_on) return 1;
    if (!net_tried) { net_tried = 1; net_ok = http_init() && thread_start(); }
    if (!net_ok) {
        ra_st = ST_NO_NET;
#if !defined(_WIN32) && !defined(__ANDROID__)
        say("RetroAchievements: needs libcurl (install your system's curl package)");
#else
        say("RetroAchievements: no network");
#endif
        return 0;
    }
    if (!rl_ra_enable(RA_NAME, RA_VERSION)) { say("RetroAchievements: could not start"); return 0; }
    ra_on = 1;
    ra_held = -1;
    ra_st = ST_NONE;
    rt_logf("ra: user agent %s\n", rl_ra_user_agent());
    rl_ra_load_game_file(opt.disc);
    return 1;
}

static void ra_turn_off(void) {
    if (!ra_on) return;
    rl_ra_shutdown();   /* the sign-in file stays */
    ra_on = 0;
    al_n = 0; al_time = 0; list_free();
}

void ra_start(const char *ini_path) {
    void rla_start(void);
    char dir[1200], user[128], pass[256];
    snprintf(ini_file, sizeof ini_file, "%s", ini_path);
    rla_start();   /* rl_ach_init: the console and the memory reader, shared with Recomp Achievements */
    const char *e = getenv("RUGRATS_RA");   /* tests: 0 = off, 1 = on */
    if (e) opt.ra = atoi(e) != 0;
    e = getenv("RUGRATS_RA_HOST");          /* tests: a local mock server */
    if (e) { rt_logf("ra: test host %s\n", e); rl_ra_set_host(e); }
    ini_open(ini_file);
    toast_sound = ini_int(SEC, "sound", 1) != 0;
    rl_ra_on_notice(on_notice, NULL);
    rl_ra_on_log(on_log, NULL);
    rl_ra_set_http(ra_http, NULL);
    move_ini_token();
    data_dir(dir, sizeof dir);
    rl_ra_set_data_dir(dir);
    if (!opt.ra || !ra_turn_on()) return;
    ini_open(ini_file);
    ini_str(SEC, "user", "", user, sizeof user);
    ini_str(SEC, "password", "", pass, sizeof pass);
    if (rl_ra_status() == RL_RA_SIGNED_OUT) {
        if (user[0] && pass[0]) { used_password = 1; rl_ra_login(user, pass); }
        else { ra_st = ST_NOLOGIN; say("RetroAchievements: " LOGIN_HINT); }
    }
    memset(pass, 0, sizeof pass);
}

/* in-game login (SDL host's menu page): a fresh password login; the library keeps the token when it succeeds */
void ra_login_password(const char *user, const char *pass) {
    if (!user[0] || !pass[0]) { say("RetroAchievements: enter your user name and password"); return; }
    opt.ra = 1;
    if (!ra_turn_on()) return;
    used_password = 1;
    ra_st = ST_NONE;
    rt_logf("ra: logging in as %s\n", user);
    rl_ra_login(user, pass);
}

void ra_logout(void) {
    if (ra_on) rl_ra_logout();   /* forgets retroachievements.json */
    else {
        char path[1200];
        snprintf(path, sizeof path, "%s", ini_file);
        char *s = strrchr(path, '/'), *b = strrchr(path, '\\');
        if (b > s) s = b;
        snprintf(s ? s + 1 : path, sizeof path - (size_t)(s ? s + 1 - path : 0), "retroachievements.json");
        remove(path);
    }
    ra_turn_off();
    ini_set(ini_file, SEC, "token", "");
    ini_set(ini_file, SEC, "password", "");
    ini_set(ini_file, SEC, "enabled", "0");
    opt.ra = 0;
    ra_st = ST_NOLOGIN;
    say("RetroAchievements: logged out");
}

int ra_user(char *out, int n) {
    const char *u = ra_on ? rl_ra_user() : "";
    if (u[0]) { snprintf(out, n, "%s", u); return 1; }
    ini_open(ini_file);
    ini_str(SEC, "user", "", out, (size_t)n);
    return 0;
}

/* F1 row changed opt.ra. Off: RetroAchievements stops (the login stays). On: it starts again and logs in. */
void ra_apply(void) {
    if (!opt.ra) { ra_turn_off(); say("RetroAchievements off"); return; }
    if (ra_turn_on()) {
        if (rl_ra_status() == RL_RA_SIGNED_OUT) { ra_st = ST_NOLOGIN; say("RetroAchievements: " LOGIN_HINT); }
        else say("RetroAchievements on");
    }
}

/* F1 row text */
void ra_status(char *out, int n) {
    if (!opt.ra) { snprintf(out, n, "Off"); return; }
    if (ra_st == ST_NO_NET) {
#if !defined(_WIN32) && !defined(__ANDROID__)
        snprintf(out, n, "On - needs libcurl");
#else
        snprintf(out, n, "On - no network");
#endif
        return;
    }
    switch (ra_on ? rl_ra_status() : RL_RA_OFF) {
    case RL_RA_SIGNING_IN: snprintf(out, n, "On - logging in..."); return;
    case RL_RA_SIGNED_IN: snprintf(out, n, ra_st == ST_LOAD_FAILED ? "On - offline" : "On - loading..."); return;
    case RL_RA_LOADING: snprintf(out, n, "On - loading..."); return;
    case RL_RA_NO_GAME: snprintf(out, n, "On - disc not known"); return;
    case RL_RA_ACTIVE:
        list_refresh(0);
        snprintf(out, n, "On - %s, %u/%u", rl_ra_user()[0] ? rl_ra_user() : "?", sum_un, sum_all);
        return;
    default: snprintf(out, n, ra_st == ST_LOGIN_FAILED ? "On - login failed" : "On - not logged in"); return;
    }
}

/* each 60 Hz vblank, before rla_vblank's rl_ach_frame (which checks the rules): hand over finished requests */
void ra_vblank(void) {
    int mods_ram_live(void);
    if (!ra_on) return;
    last_vblank_ms = plat_ms();
    pump();
    int hold = mods_ram_live();   /* the rules expect the original game */
    if (hold != ra_held) {
        rl_ra_hold(hold);
        if (ra_held >= 0 || hold) rt_logf("ra: %s\n", hold ? "held (a mod with RAM codes is on)" : "checking again");
        ra_held = hold;
    }
}

/* each presented frame: replies still arrive while the game is paused (F1 menu, loading) */
void ra_idle(void) {
    if (!ra_on) return;
    pump();
    static uint32_t last_idle;
    uint32_t now = plat_ms();
    if (now - last_vblank_ms > 250 && now - last_idle > 250) {
        last_idle = now;
        rl_ra_idle();
    }
}

void ra_state(StateIO *s) {
    st_prefix(s, "ra");
    uint32_t len = 0;
    uint8_t *buf = NULL;
    int active = ra_on && rl_ra_status() == RL_RA_ACTIVE;
    if (!st_loading(s)) {
        if (active) {
            len = (uint32_t)rl_ra_state_size();
            buf = len ? malloc(len) : NULL;
            if (!buf || !rl_ra_state_save(buf, len)) len = 0;
        }
        ST(s, len);
        if (len) ST_N(s, "progress", buf, len);
        if (ra_on) rt_logf("ra: progress saved (%u bytes)\n", (unsigned)len);
        free(buf);
        return;
    }
    if (st_has(s, "len")) ST(s, len);
    if (len && st_has(s, "progress")) {
        buf = malloc(len);
        if (buf) ST_N(s, "progress", buf, len);
    }
    if (active) {
        int ok = buf && rl_ra_state_load(buf, len);
        if (!ok) rl_ra_reset();
        rt_logf("ra: progress %s\n", ok ? "restored" : "reset (state has none)");
    }
    free(buf);
}

#else   /* built without rcheevos or the Recomp Achievements library */
void ra_start(const char *ini_path) { (void)ini_path; }
void ra_apply(void) {}
void ra_status(char *out, int n) { snprintf(out, n, "Not in this build"); }
void ra_vblank(void) {}
void ra_idle(void) {}
void ra_login_password(const char *user, const char *pass) { (void)user; (void)pass; }
void ra_logout(void) {}
int ra_user(char *out, int n) { if (n > 0) out[0] = 0; return 0; }
int ra_toast(RaToast *t, int paused) { (void)t; (void)paused; return 0; }
int ra_list(const RaAch **items, char *head, int n) { *items = NULL; snprintf(head, n, "Not in this build."); return -1; }
const uint32_t *ra_badge_bgra(unsigned key, int *w, int *h) { (void)key; (void)w; (void)h; return NULL; }
void ra_toast_update(int cw, int ch, int paused) { (void)cw; (void)ch; (void)paused; }
void ra_state(StateIO *s) { (void)s; }
#endif
