/* RetroAchievements, casual (softcore) mode only, through rcheevos (RetroAchievements' own C library, MIT, vendored
   unmodified in recomp/vendor/rcheevos; build.py and the Android installer compile it in and define RA_ENABLED).

   RA's rules for recompilations (Dec 2026, forum topic 38675): casual mode only, never send hardcore unlocks; use the
   existing set for the original game as-is (Rugrats: Search for Reptar = game 826, found by hashing the user's
   disc); a clear, unique User-Agent.

   - Hardcore is switched off when the client is made and every request is checked before it is sent: one that asks
     for hardcore (h=1) is refused here and never reaches the server.
   - Memory: RA's PS1 map is 0x000000-0x1FFFFF main RAM (ram[], the same bytes the game sees) and 0x200000-0x2003FF
     the scratchpad (scratch[]). Our 6 MB extension at ram[0x200000..] is never shown to RA.
   - Achievements are checked once per 60 Hz vblank (hw.c vblank -> ra_vblank), whatever the frame rate, so frame
     counts in the set keep PS1 timing.
   - Network: a background thread does the HTTP, with what each system has: WinHTTP on Windows, the system's
     libcurl on Linux (loaded at run time: without it achievements stay off and the F1 row says so), Java's
     HttpURLConnection on Android (JNI; the APK asks for the INTERNET permission). Finished replies wait in a queue
     and their callbacks run on the game thread (ra_vblank / ra_idle), so rcheevos and the game never race.
   - Login: on Windows the launcher (Settings > Game/Input > RetroAchievements...) logs in; on the SDL host (Android,
     Linux) the pause menu's RetroAchievements login page (ra_login_password). Both keep [retroachievements] user +
     token; the password is never stored. A hand-written password= also works once: after a good login it is erased
     and the token kept. Off unless [retroachievements] enabled=1 (opt.ra; F1 > Game/Input row, ra_apply / ra_status).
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

#if defined(RA_ENABLED)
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
#include <sys/utsname.h>
#endif
#ifdef __ANDROID__
#include <jni.h>
#include <sys/system_properties.h>
#endif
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
static char agent[256];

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

/* ---- HTTP requests: a queue for the worker thread, a queue of answers for the game thread ---- */
typedef struct Req {
    struct Req *next;
    char *url, *post, *ctype;
    rc_client_server_callback_t cb;
    void *cb_data;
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
        r->status = RC_API_SERVER_RESPONSE_RETRYABLE_CLIENT_ERROR;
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

static int http_init(void) {
    wchar_t agent_w[256];
    MultiByteToWideChar(CP_UTF8, 0, agent, -1, agent_w, 256);
    session = WinHttpOpen(agent_w, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session)   /* before Windows 8.1 */
        session = WinHttpOpen(agent_w, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) { rt_logf("ra: WinHttpOpen failed %lu\n", GetLastError()); return 0; }
    WinHttpSetTimeouts(session, 10000, 10000, 30000, 30000);
    return 1;
}

static void http_do(Req *r) {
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
    (*env)->CallVoidMethod(env, con, h_prop, (*env)->NewStringUTF(env, "User-Agent"), (*env)->NewStringUTF(env, agent));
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
    c_setopt(h, C_USERAGENT, agent);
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
    enqueue(r);
}

/* run the callbacks of finished requests (game thread) */
static void pump(void) {
    for (;;) {
        q_lock();
        Req *r = pop(&done_head, &done_tail);
        q_unlock();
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

static void RC_CCONV badge_done(const rc_api_server_response_t *r, void *ud) {
    Badge *b = badge_of((uint32_t)(uintptr_t)ud);
    if (!b) return;
    b->state = 2;
    if (r->http_status_code == 200 && r->body_length > 8 && !memcmp(r->body, "\x89PNG", 4) &&
        (b->png = malloc(r->body_length)) != NULL) {
        memcpy(b->png, r->body, r->body_length);
        b->png_len = r->body_length;
    } else {
        rt_logf("ra: badge %u not loaded (http %d)\n", b->id, r->http_status_code);
    }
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
    enqueue(r);
}

/* after the game loads: the badges of the achievements still to earn, and the game's icon (set complete) */
static void badges_prefetch(void) {
    char url[512];
    rc_client_achievement_list_t *l = rc_client_create_achievement_list(client, RC_CLIENT_ACHIEVEMENT_CATEGORY_PROMOTED,
                                                                        RC_CLIENT_ACHIEVEMENT_LIST_GROUPING_LOCK_STATE);
    int n = 0;
    if (l) {
        for (uint32_t i = 0; i < l->num_buckets; i++)
            for (uint32_t k = 0; k < l->buckets[i].num_achievements; k++) {
                const rc_client_achievement_t *a = l->buckets[i].achievements[k];
                if (a->unlocked) continue;
                if (rc_client_achievement_get_image_url(a, RC_CLIENT_ACHIEVEMENT_STATE_UNLOCKED, url, sizeof url) == RC_OK) {
                    badge_fetch(a->id * 2, url);
                    n++;
                }
            }
        rc_client_destroy_achievement_list(l);
    }
    const rc_client_game_t *g = rc_client_get_game_info(client);
    if (g && rc_client_game_get_image_url(g, url, sizeof url) == RC_OK) badge_fetch(0, url);
    rt_logf("ra: fetching %d badges\n", n);
}

/* ---- achievement list ----
   A snapshot of rcheevos' list for the menus, rebuilt at most twice a second while a menu asks for it. The first
   call also fetches the badges the toasts do not need: the colour picture of each earned achievement and the grey
   one of each still locked (memory only, like the toast badges). */
static rc_client_achievement_list_t *al;
static RaAch *al_items;
static int al_n;
static uint32_t al_time;
static int ra_st_get(void);

int ra_list(const RaAch **items, char *head, int n) {
    *items = NULL;
    if (!opt.ra) { snprintf(head, n, "RetroAchievements is off. Turn it on in Settings > Game/Input > RetroAchievements."); return -1; }
    if (!client || !rc_client_is_game_loaded(client)) {
        const rc_client_user_t *u = client ? rc_client_get_user_info(client) : NULL;
        if (!u) snprintf(head, n, "Not logged in to RetroAchievements.");
        else snprintf(head, n, "Achievements are not loaded (%s).",
                      ra_st_get() == 5 ? "disc not known" : ra_st_get() == 6 ? "offline" : "loading...");   /* ST_UNKNOWN_GAME, ST_LOAD_FAILED */
        return -1;
    }
    uint32_t now = plat_ms();
    if (!al || now - al_time > 500) {
        al_time = now;
        rc_client_achievement_list_t *l = rc_client_create_achievement_list(client, RC_CLIENT_ACHIEVEMENT_CATEGORY_PROMOTED,
                                                                            RC_CLIENT_ACHIEVEMENT_LIST_GROUPING_LOCK_STATE);
        if (l) {
            int cnt = 0;
            for (uint32_t i = 0; i < l->num_buckets; i++) cnt += (int)l->buckets[i].num_achievements;
            RaAch *it = calloc(cnt ? cnt : 1, sizeof *it);
            if (it) {
                int k = 0;
                for (int pass = 0; pass < 2; pass++)   /* earned first */
                    for (uint32_t i = 0; i < l->num_buckets; i++)
                        for (uint32_t j = 0; j < l->buckets[i].num_achievements; j++) {
                            const rc_client_achievement_t *a = l->buckets[i].achievements[j];
                            int un = a->unlocked != 0;
                            if (un != (pass == 0)) continue;
                            RaAch *x = &it[k++];
                            x->title = a->title ? a->title : "";
                            x->desc = a->description ? a->description : "";
                            x->points = a->points;
                            x->unlocked = un;
                            x->key = a->id * 2 + (un ? 0 : 1);
                            if (un && a->unlock_time) {
                                time_t t = a->unlock_time;
                                struct tm *tm = localtime(&t);
                                if (tm) strftime(x->when, sizeof x->when, "%Y-%m-%d", tm);
                            }
                            if (!un && a->measured_progress[0]) {
                                snprintf(x->progress, sizeof x->progress, "%s", a->measured_progress);
                                x->pct = a->measured_percent;
                            }
                            if (!badge_of(x->key)) {
                                char url[512];
                                if (rc_client_achievement_get_image_url(a, un ? RC_CLIENT_ACHIEVEMENT_STATE_UNLOCKED :
                                                                        RC_CLIENT_ACHIEVEMENT_STATE_ACTIVE, url, sizeof url) == RC_OK)
                                    badge_fetch(x->key, url);
                            }
                        }
                if (al) rc_client_destroy_achievement_list(al);
                free(al_items);
                al = l; al_items = it; al_n = k;
            } else {
                rc_client_destroy_achievement_list(l);
            }
        }
    }
    for (int i = 0; i < al_n; i++) {   /* badges arrive while the menu is open */
        const Badge *b = badge_of(al_items[i].key);
        al_items[i].png = b && b->png ? b->png : NULL;
        al_items[i].png_len = b && b->png ? b->png_len : 0;
    }
    rc_client_user_game_summary_t s;
    rc_client_get_user_game_summary(client, &s);
    snprintf(head, n, "%u of %u unlocked, %u of %u points (casual)", s.num_unlocked_achievements, s.num_promoted_achievements,
             s.points_unlocked, s.points_available);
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

/* ---- events ---- */
static void RC_CCONV on_event(const rc_client_event_t *e, rc_client_t *c) {
    (void)c;
    switch (e->type) {
    case RC_CLIENT_EVENT_ACHIEVEMENT_TRIGGERED: {
        char head[96];
        snprintf(head, sizeof head, "Achievement unlocked - %u point%s", e->achievement->points, e->achievement->points == 1 ? "" : "s");
        toast_push(e->achievement->id * 2, head, e->achievement->title, e->achievement->description);
        break;
    }
    case RC_CLIENT_EVENT_GAME_COMPLETED: {
        const rc_client_game_t *g = rc_client_get_game_info(client);
        rc_client_user_game_summary_t s;
        rc_client_get_user_game_summary(client, &s);
        char desc[96];
        snprintf(desc, sizeof desc, "All %u achievements earned (casual)", s.num_promoted_achievements);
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
enum { ST_NONE, ST_NOLOGIN, ST_LOGGING_IN, ST_LOGIN_FAILED, ST_LOADING, ST_UNKNOWN_GAME, ST_LOAD_FAILED, ST_READY, ST_NO_NET };
static int ra_st;
static int ra_st_get(void) { return ra_st; }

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
    say("RetroAchievements (casual): %u of %u unlocked", s.num_unlocked_achievements, s.num_promoted_achievements);
    badges_prefetch();
    if (toast_sound) spu_chime_load();
}

static void RC_CCONV on_login(int result, const char *err, rc_client_t *c, void *ud) {
    (void)ud;
    if (result != RC_OK) {
        ra_st = ST_LOGIN_FAILED;
        used_password = 0;
#ifdef RA_SDL_HOST
        say("RetroAchievements: login failed (%s)", err ? err : rc_error_str(result));
#else
        say("RetroAchievements: login failed (%s). Log in again with the launcher", err ? err : rc_error_str(result));
#endif
        return;
    }
    const rc_client_user_t *u = rc_client_get_user_info(c);
    if (used_password && u && u->token) {   /* keep the token, forget the password */
        if (u->username) ini_set(ini_file, SEC, "user", u->username);
        ini_set(ini_file, SEC, "token", u->token);
        ini_set(ini_file, SEC, "password", "");
        ini_set(ini_file, SEC, "enabled", "1");
    }
    used_password = 0;
    rt_logf("ra: logged in as %s\n", u && u->display_name ? u->display_name : "?");
    ra_st = ST_LOADING;
    rc_client_begin_identify_and_load_game(c, RC_CONSOLE_PLAYSTATION, opt.disc, NULL, 0, on_load, NULL);
}

/* User-Agent: "RugratsRecomp/1.0 (<system> <version>) rcheevos/12.5" */
static void make_agent(void) {
    char clause[64] = "", os[128] = "?";
    rc_client_get_user_agent_clause(client, clause, sizeof clause);
#if defined(_WIN32)
    OSVERSIONINFOW v = { sizeof v };
    typedef LONG (WINAPI *RtlGetVersionFn)(OSVERSIONINFOW *);
    RtlGetVersionFn rgv = (RtlGetVersionFn)(void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "RtlGetVersion");
    if (!rgv || rgv(&v) != 0) { v.dwMajorVersion = 10; v.dwMinorVersion = 0; v.dwBuildNumber = 0; }
    snprintf(os, sizeof os, "Windows NT %lu.%lu.%lu", (unsigned long)v.dwMajorVersion, (unsigned long)v.dwMinorVersion,
             (unsigned long)v.dwBuildNumber);
#elif defined(__ANDROID__)
    char rel[PROP_VALUE_MAX] = "";
    __system_property_get("ro.build.version.release", rel);
    snprintf(os, sizeof os, "Android %s", rel[0] ? rel : "?");
#else
    struct utsname u;
    if (uname(&u) == 0) snprintf(os, sizeof os, "%s %s %s", u.sysname, u.release, u.machine);
    else snprintf(os, sizeof os, "Linux");
#endif
    snprintf(agent, sizeof agent, RA_AGENT " (%s) %s", os, clause);
    rt_logf("ra: user agent %s\n", agent);
}

/* the client, the HTTP backend and its thread, once */
static int ra_init(void) {
    static int failed;
    if (client) return 1;
    if (failed) return 0;
    rc_client_t *c = rc_client_create(ra_read, server_call);
    if (!c) return 0;
    client = c;
    rc_client_set_hardcore_enabled(client, 0);
    rc_client_set_unpromoted_enabled(client, 0);
    rc_client_enable_logging(client, RC_CLIENT_LOG_LEVEL_INFO, on_log);
    rc_client_set_event_handler(client, on_event);
    const char *e = getenv("RUGRATS_RA_HOST");   /* tests: a local mock server */
    if (e) rc_client_set_host(client, e);
    make_agent();
    if (!http_init() || !thread_start()) {
        rc_client_destroy(client);
        client = NULL;
        failed = 1;
        ra_st = ST_NO_NET;
#if !defined(_WIN32) && !defined(__ANDROID__)
        say("RetroAchievements: needs libcurl (install your system's curl package)");
#else
        say("RetroAchievements: no network");
#endif
        return 0;
    }
    return 1;
}

/* log in with what the ini holds (user + token; a hand-written password works once) */
static void ra_login(void) {
    char user[128], token[128], pass[256];
    ini_open(ini_file);
    ini_str(SEC, "user", "", user, sizeof user);
    ini_str(SEC, "token", "", token, sizeof token);
    ini_str(SEC, "password", "", pass, sizeof pass);
    if (!user[0] || (!token[0] && !pass[0])) {
        ra_st = ST_NOLOGIN;
#ifdef RA_SDL_HOST
        say("RetroAchievements: log in from the menu (Settings > Game/Input > RetroAchievements login)");
#else
        say("RetroAchievements: log in with the launcher (Settings > Game/Input)");
#endif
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
    memset(pass, 0, sizeof pass);
}

void ra_start(const char *ini_path) {
    snprintf(ini_file, sizeof ini_file, "%s", ini_path);
    const char *e = getenv("RUGRATS_RA");   /* tests: 0 = off, 1 = on */
    if (e) opt.ra = atoi(e) != 0;
    if (getenv("RUGRATS_RA_HOST")) rt_logf("ra: test host %s\n", getenv("RUGRATS_RA_HOST"));
    ini_open(ini_file);
    toast_sound = ini_int(SEC, "sound", 1) != 0;
    if (opt.ra) ra_login();
}

/* in-game login (SDL host's menu page): a fresh password login; the token is written when it succeeds */
void ra_login_password(const char *user, const char *pass) {
    if (!user[0] || !pass[0]) { say("RetroAchievements: enter your user name and password"); return; }
    if (!ra_init()) return;
    if (rc_client_get_user_info(client)) rc_client_logout(client);
    opt.ra = 1;
    ra_st = ST_LOGGING_IN;
    used_password = 1;
    rt_logf("ra: logging in as %s\n", user);
    rc_client_begin_login_with_password(client, user, pass, on_login, NULL);
}

void ra_logout(void) {
    if (client) rc_client_logout(client);
    ini_set(ini_file, SEC, "token", "");
    ini_set(ini_file, SEC, "password", "");
    ini_set(ini_file, SEC, "enabled", "0");
    opt.ra = 0;
    ra_st = ST_NOLOGIN;
    say("RetroAchievements: logged out");
}

int ra_user(char *out, int n) {
    const rc_client_user_t *u = client ? rc_client_get_user_info(client) : NULL;
    if (u && u->display_name) { snprintf(out, n, "%s", u->display_name); return 1; }
    ini_open(ini_file);
    ini_str(SEC, "user", "", out, (size_t)n);
    return 0;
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
#if !defined(_WIN32) && !defined(__ANDROID__)
    case ST_NO_NET: snprintf(out, n, "On - needs libcurl"); return;
#else
    case ST_NO_NET: snprintf(out, n, "On - no network"); return;
#endif
    case ST_READY: {
        rc_client_user_game_summary_t s;
        rc_client_get_user_game_summary(client, &s);
        const rc_client_user_t *u = rc_client_get_user_info(client);
        snprintf(out, n, "On - %s, %u/%u", u && u->display_name ? u->display_name : "?", s.num_unlocked_achievements,
                 s.num_promoted_achievements);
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

#else   /* built without rcheevos */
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
