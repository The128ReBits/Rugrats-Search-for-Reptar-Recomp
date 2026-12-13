/* plat.h on pthreads + POSIX (Linux, Android, macOS). build.py --plat posix also builds it on Windows (llvm-mingw's
   winpthreads), so it can be tested against plat_win32.c on the same machine: the few _WIN32 lines below are only
   for that test build. */
#define _GNU_SOURCE
#include "plat.h"
#ifdef PLAT_POSIX_IMPL
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef _WIN32
#include <direct.h>
#endif

uint64_t plat_ticks(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}
uint64_t plat_tick_freq(void) { return 1000000000u; }
uint32_t plat_ms(void) { return (uint32_t)(plat_ticks() / 1000000u); }
void plat_sleep_ms(unsigned ms) {
    struct timespec t = { (time_t)(ms / 1000), (long)(ms % 1000) * 1000000L };
    while (nanosleep(&t, &t) && errno == EINTR) {}
}

int plat_cpu_count(void) {
#ifdef _WIN32
    int n = pthread_num_processors_np();
#else
    long n = sysconf(_SC_NPROCESSORS_ONLN);
#endif
    return n > 0 ? (int)n : 1;
}

typedef struct { int (*fn)(void *); void *arg; } Start;
static void *thread_main(void *p) {
    Start s = *(Start *)p;
    free(p);
    s.fn(s.arg);
    return NULL;
}
int plat_thread_start(int (*fn)(void *), void *arg, int low_priority) {
    (void)low_priority;   /* not needed off Windows so far (Discord's thread) */
    Start *s = malloc(sizeof *s);
    if (!s) return 0;
    s->fn = fn; s->arg = arg;
    pthread_t t;
    if (pthread_create(&t, NULL, thread_main, s)) { free(s); return 0; }
    pthread_detach(t);
    return 1;
}
void plat_lock(plat_mutex *m) { pthread_mutex_lock(m); }
void plat_unlock(plat_mutex *m) { pthread_mutex_unlock(m); }
void plat_cond_wait(plat_cond *c, plat_mutex *m) { pthread_cond_wait(c, m); }
void plat_cond_broadcast(plat_cond *c) { pthread_cond_broadcast(c); }

int plat_exists(const char *path) { struct stat st; return stat(path, &st) == 0; }
int plat_is_dir(const char *path) { struct stat st; return stat(path, &st) == 0 && S_ISDIR(st.st_mode); }
int plat_mkdir(const char *path) {
#ifdef _WIN32
    int r = _mkdir(path);
#else
    int r = mkdir(path, 0777);
#endif
    return r == 0 || errno == EEXIST;
}
int plat_replace_file(const char *from, const char *to) {
#ifdef _WIN32
    remove(to);   /* msvcrt's rename does not replace (test build only) */
#endif
    return rename(from, to) == 0;
}

static int name_cmp(const void *a, const void *b) { return strcasecmp(*(char *const *)a, *(char *const *)b); }
int plat_list_dir(const char *dir, int (*fn)(const char *name, int is_dir, void *ud), void *ud) {
    DIR *d = opendir(dir);
    if (!d) return -1;
    char **names = NULL;
    int n = 0, cap = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 64;
            char **nn = realloc(names, sizeof *names * (size_t)cap);
            if (!nn) break;
            names = nn;
        }
        names[n] = strdup(e->d_name);
        if (names[n]) n++;
    }
    closedir(d);
    qsort(names, (size_t)n, sizeof *names, name_cmp);
    int k = 0, go = 1;
    for (int i = 0; i < n; i++) {
        if (go) {
            char p[1400];
            snprintf(p, sizeof p, "%s" PLAT_SEP "%s", dir, names[i]);
            k++;
            go = fn(names[i], plat_is_dir(p), ud);
        }
        free(names[i]);
    }
    free(names);
    return k;
}

static char app_dir[1024];
const char *plat_app_dir(void) {
    if (!app_dir[0]) {
#ifdef _WIN32
        snprintf(app_dir, sizeof app_dir, "%s", _pgmptr ? _pgmptr : ".");
#else
        ssize_t l = readlink("/proc/self/exe", app_dir, sizeof app_dir - 1);
        app_dir[l > 0 ? l : 0] = 0;
        if (l <= 0) snprintf(app_dir, sizeof app_dir, ".");
#endif
        char *s = strrchr(app_dir, PLAT_SEPC);
        if (s) *s = 0;
    }
    return app_dir;
}
void plat_set_app_dir(const char *dir) { snprintf(app_dir, sizeof app_dir, "%s", dir); }

/* ---- ini values: GetPrivateProfileString / WritePrivateProfileString rules ---- */
static char *trim(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) *--e = 0;
    return s;
}
/* the file as lines (each malloc'd, without the line end); NULL if it can't be read */
static char **read_lines(const char *path, int *count) {
    *count = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char **l = NULL, buf[4096];
    int cap = 0;
    while (fgets(buf, sizeof buf, f)) {
        size_t len = strlen(buf);
        while (len && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) buf[--len] = 0;
        if (*count == cap) { cap = cap ? cap * 2 : 64; char **nl = realloc(l, sizeof *l * (size_t)cap); if (!nl) break; l = nl; }
        l[(*count)++] = strdup(buf);
    }
    fclose(f);
    return l;
}
#ifdef _WIN32
#define EOL "\r\n"
#else
#define EOL "\n"
#endif
static void free_lines(char **l, int n) { for (int i = 0; i < n; i++) free(l[i]); free(l); }
/* section header name in line (copied to out), or 0 */
static int is_section(const char *line, char *out, size_t n) {
    char tmp[256];
    snprintf(tmp, sizeof tmp, "%s", line);
    char *s = trim(tmp);
    if (*s != '[') return 0;
    char *r = strchr(s, ']');
    if (!r) return 0;
    *r = 0;
    snprintf(out, n, "%s", trim(s + 1));
    return 1;
}
/* key of a "key=value" line equals key? value start in *val */
static int key_line(const char *line, const char *key, const char **val) {
    const char *eq = strchr(line, '=');
    if (!eq || *line == ';') return 0;
    char k[256];
    size_t kl = (size_t)(eq - line) < sizeof k - 1 ? (size_t)(eq - line) : sizeof k - 1;
    memcpy(k, line, kl);
    k[kl] = 0;
    if (strcasecmp(trim(k), key)) return 0;
    *val = eq + 1;
    return 1;
}

void plat_ini_get(const char *path, const char *sec, const char *key, const char *def, char *out, size_t n) {
    if (!n) return;
    snprintf(out, n, "%s", def ? def : "");
    int cnt;
    char **l = read_lines(path, &cnt);
    int in = 0;
    for (int i = 0; i < cnt; i++) {
        char s[256];
        const char *v;
        if (is_section(l[i], s, sizeof s)) { in = !strcasecmp(s, sec); continue; }
        if (in && key_line(l[i], key, &v)) {
            char tmp[4096];
            snprintf(tmp, sizeof tmp, "%s", v);
            char *t = trim(tmp);
            size_t len = strlen(t);
            if (len >= 2 && (t[0] == '"' || t[0] == '\'') && t[len - 1] == t[0]) { t[len - 1] = 0; t++; }
            snprintf(out, n, "%s", t);
            break;
        }
    }
    free_lines(l, cnt);
}

int plat_ini_set(const char *path, const char *sec, const char *key, const char *val) {
    int cnt;
    char **l = read_lines(path, &cnt);
    char tmp[1400];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) { free_lines(l, cnt); return 0; }
    int in = 0, done = 0, last_in = -1;   /* last_in: last non-empty line of the matching section */
    for (int i = 0; i < cnt && !done; i++) {
        char s[256];
        const char *v;
        if (is_section(l[i], s, sizeof s)) { in = !strcasecmp(s, sec); if (in) last_in = i; continue; }
        if (in && *trim(l[i]) && !key_line(l[i], key, &v)) last_in = i;
        if (in && key_line(l[i], key, &v)) {   /* keeps the line's own key spelling up to '=', as Windows does */
            size_t kl = (size_t)(v - l[i]), z = kl + strlen(val) + 1;
            char *nl2 = malloc(z);
            if (nl2) { memcpy(nl2, l[i], kl); snprintf(nl2 + kl, z - kl, "%s", val); free(l[i]); l[i] = nl2; }
            done = 1;
        }
    }
    for (int i = 0; i < cnt; i++) {
        fprintf(f, "%s" EOL, l[i]);
        if (!done && i == last_in) { fprintf(f, "%s=%s" EOL, key, val); done = 1; }
    }
    if (!done) fprintf(f, "[%s]" EOL "%s=%s" EOL, sec, key, val);
    fclose(f);
    free_lines(l, cnt);
    return plat_replace_file(tmp, path);
}

int plat_stricmp(const char *a, const char *b) { return strcasecmp(a, b); }
int plat_strnicmp(const char *a, const char *b, size_t n) { return strncasecmp(a, b, n); }
#endif
