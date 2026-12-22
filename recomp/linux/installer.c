/* Babygames: Rugrats Recomps for Linux (Search for Reptar): builds the game on this PC from the player's own disc image, then starts it.

   The program ships in a folder (.tar.xz) or an AppImage made by tools/make_linux.py, with no game data:
     RugratsRecomp       this program (AppRun is a link to it)
     lib/libSDL3.so.0    our SDL3 build
     tools/recomp        tools/recomp.c (disc -> C, checks the SHA1); tools/chd2bin (.chd -> .bin)
     zig/                the compiler (zig cc: clang + lld + C library headers), unchanged, unused files left out
     src/                runtime/, vendor/, shaders/, sdlinc/, tagsites.txt, BUILD_ID (hash of all that goes in a build)
   It never writes beside itself (an AppImage is read-only, RecompLauncher replaces the folder on an update).
   Everything goes into one game folder: rugrats, libSDL3.so.0, rugrats.ini, saves/, mods/, disc/ (a copy or unpacked
   CHD), .recomplauncher-build (the BUILD_ID it was built from), and _build/ while building.

   usage: RugratsRecomp                                             window: pick the disc, build, play
          RugratsRecomp --prepare [--game=<disc>] --dir=<folder>    RecompLauncher's setup step (no window)
          RugratsRecomp --play --dir=<folder> [game args]           start the built game (exit 2: nothing built)
   The two command lines behave like launcher.py's prepare() and play(). */
#define _GNU_SOURCE
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <errno.h>
#include <ftw.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include "plat.h"

#define DISC_BYTES 608424768LL
#define PMAX 4096
#define MARK ".recomplauncher-build"
#define ZIG_TARGET "x86_64-linux-gnu.2.31"

static char pkg[PMAX], game[PMAX];   /* our own folder / the game folder */
static char build_id[128];

/* ---- shared state: the worker threads write, the window (or the progress printer) reads ---- */
static SDL_Mutex *mu;
static struct { char step[160], err[600]; float frac; int running, done, ok, wrong_disc; } st;
static char logl[200][240];
static int logn;
static SDL_AtomicInt cancel;
static int cli;

static void logs(const char *fmt, ...) {
    char b[1024];
    va_list ap;
    va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    SDL_LockMutex(mu);
    if (cli) { puts(b); fflush(stdout); }
    snprintf(logl[logn++ % 200], sizeof logl[0], "%s", b);
    SDL_UnlockMutex(mu);
}
static void step(float f, const char *s) {
    SDL_LockMutex(mu);
    if (strcmp(st.step, s) || f - st.frac >= 0.01f || f >= 1) {
        snprintf(st.step, sizeof st.step, "%s", s);
        if (f > st.frac || f == 0) st.frac = f;
        if (cli) { printf("progress %.2f %s\n", st.frac, s); fflush(stdout); }
    }
    SDL_UnlockMutex(mu);
}
static int fail(const char *fmt, ...) {
    va_list ap;
    SDL_LockMutex(mu);
    va_start(ap, fmt); vsnprintf(st.err, sizeof st.err, fmt, ap); va_end(ap);
    SDL_UnlockMutex(mu);
    return 0;
}
static int wrong_disc(const char *fmt, ...) {   /* the player should pick another file */
    va_list ap;
    SDL_LockMutex(mu);
    va_start(ap, fmt); vsnprintf(st.err, sizeof st.err, fmt, ap); va_end(ap);
    st.wrong_disc = 1;
    SDL_UnlockMutex(mu);
    return 0;
}

/* ---- files ---- */
static char *pj(char *out, const char *a, const char *b) {
    if (snprintf(out, PMAX, "%s/%s", a, b) >= PMAX) { fprintf(stderr, "path too long\n"); exit(1); }
    return out;
}
static long long fsize(const char *p) {
    struct stat s;
    return stat(p, &s) || !S_ISREG(s.st_mode) ? -1 : (long long)s.st_size;
}
static int rm_one(const char *p, const struct stat *s, int t, struct FTW *f) { (void)s; (void)t; (void)f; return remove(p); }
static void rm_build(void) { char p[PMAX]; nftw(pj(p, game, "_build"), rm_one, 32, FTW_DEPTH | FTW_PHYS); }
static int read_line(const char *path, char *out, size_t n) {
    out[0] = 0;
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    if (!fgets(out, (int)n, f)) out[0] = 0;
    fclose(f);
    out[strcspn(out, "\r\n")] = 0;
    return out[0] != 0;
}
static int copy_file(const char *from, const char *to, mode_t mode, float f0, float f1, const char *what) {
    static char buf[1 << 20];   /* only the build thread copies */
    char part[PMAX + 8];
    snprintf(part, sizeof part, "%s.part", to);
    FILE *a = fopen(from, "rb"), *b = a ? fopen(part, "wb") : NULL;
    long long total = a ? fsize(from) : 0, done = 0;
    size_t n = 0;
    int ok = b != NULL, e = errno;
    while (ok && !SDL_GetAtomicInt(&cancel) && (n = fread(buf, 1, sizeof buf, a)) > 0) {
        ok = fwrite(buf, 1, n, b) == n;
        e = errno;
        done += (long long)n;
        if (what && total > 0) step(f0 + (f1 - f0) * (float)((double)done / (double)total), what);
    }
    if (a) fclose(a);
    if (b && fclose(b)) { ok = 0; e = errno; }
    if (ok && done == total && !chmod(part, mode) && !rename(part, to)) return 1;
    if (b) remove(part);   /* our own unfinished copy, never the player's file */
    return fail("Couldn't write %s: %s.", to, SDL_GetAtomicInt(&cancel) ? "stopped" : strerror(e));
}
static int built(void) {
    char p[PMAX], id[128];
    return fsize(pj(p, game, "rugrats")) > 0 && read_line(pj(p, game, MARK), id, sizeof id);
}
static int up_to_date(void) {
    char p[PMAX], id[128];
    return built() && read_line(pj(p, game, MARK), id, sizeof id) && !strcmp(id, build_id);
}
static void saved_disc(char *out) {
    char ini[PMAX];
    plat_ini_get(pj(ini, game, "rugrats.ini"), "game", "disc", "", out, PMAX);
}

/* ---- programs: run one, collect its output (line() sees each line), return the exit code (-1: could not start) ---- */
static int run(char **argv, char **out, void (*line)(const char *)) {
    SDL_PropertiesID p = SDL_CreateProperties();
    SDL_Environment *env = SDL_CreateEnvironment(true);
    char c[PMAX];
    pj(c, game, "_build/cache");
    SDL_SetEnvironmentVariable(env, "ZIG_GLOBAL_CACHE_DIR", c, true);
    SDL_SetEnvironmentVariable(env, "ZIG_LOCAL_CACHE_DIR", c, true);
    SDL_UnsetEnvironmentVariable(env, "LD_LIBRARY_PATH");
    SDL_SetPointerProperty(p, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, argv);
    SDL_SetPointerProperty(p, SDL_PROP_PROCESS_CREATE_ENVIRONMENT_POINTER, env);
    SDL_SetNumberProperty(p, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_APP);
    SDL_SetBooleanProperty(p, SDL_PROP_PROCESS_CREATE_STDERR_TO_STDOUT_BOOLEAN, true);
    SDL_Process *pr = SDL_CreateProcessWithProperties(p);
    SDL_DestroyProperties(p);
    SDL_DestroyEnvironment(env);
    if (!pr) { logs("can't start %s: %s", argv[0], SDL_GetError()); if (out) *out = strdup(""); return -1; }
    SDL_IOStream *io = SDL_GetProcessOutput(pr);
    size_t cap = 4096, len = 0, ls = 0;
    char *b = malloc(cap);
    int code = -1, killed = 0;
    for (;;) {
        if (!killed && SDL_GetAtomicInt(&cancel)) { SDL_KillProcess(pr, true); killed = 1; }
        if (len + 2048 > cap) b = realloc(b, cap *= 2);
        size_t n = SDL_ReadIO(io, b + len, 2047);
        if (!n) {
            if (SDL_GetIOStatus(io) != SDL_IO_STATUS_NOT_READY) break;
            SDL_Delay(5);
            continue;
        }
        len += n;
        for (char *e; line && (e = memchr(b + ls, '\n', len - ls)); ls = (size_t)(e - b) + 1) { *e = 0; line(b + ls); *e = '\n'; }
    }
    b[len] = 0;
    SDL_WaitProcess(pr, true, &code);
    SDL_DestroyProcess(pr);
    if (out) *out = b; else free(b);
    return killed ? -1 : code;
}
static void log_all(char *out) { for (char *s, *l = strtok_r(out, "\n", &s); l; l = strtok_r(NULL, "\n", &s)) logs("%s", l); }

/* ---- the disc ---- */
static int has_ext(const char *p, const char *e) { const char *d = strrchr(p, '.'); return d && !strcasecmp(d, e); }
/* .cue -> the .bin its FILE line names; the case may differ from the real file's (sheets made on Windows) */
static int resolve_cue(char *disc) {
    FILE *f = fopen(disc, "r");
    char l[1024], name[1024] = "", dir[PMAX];
    while (f && !name[0] && fgets(l, sizeof l, f)) {
        char *q = strcasestr(l, "FILE"), *a = q ? strchr(q, '"') : NULL, *z = a ? strchr(a + 1, '"') : NULL;
        if (z) { *z = 0; snprintf(name, sizeof name, "%s", a + 1); }
    }
    if (f) fclose(f);
    if (!name[0]) return wrong_disc("This .cue names no .bin file. Pick the .bin itself.");
    char *base = strrchr(name, '\\');
    base = base ? base + 1 : name;
    snprintf(dir, sizeof dir, "%s", disc);
    char *s = strrchr(dir, '/');
    if (s) *s = 0; else strcpy(dir, ".");
    pj(disc, dir, base);
    if (fsize(disc) >= 0) return 1;
    int n = 0;
    char **g = SDL_GlobDirectory(dir, "*", 0, &n);
    for (int i = 0; i < n; i++) if (!strcasecmp(g[i], base)) { pj(disc, dir, g[i]); break; }
    SDL_free(g);
    return fsize(disc) >= 0 ? 1 : wrong_disc("The .cue points to \"%s\", which isn't beside it.", base);
}
static void chd_line(const char *l) { if (!strncmp(l, "progress ", 9)) step(0.12f * (float)atof(l + 9), "Unpacking your CHD"); }
static int unpack_chd(char *disc) {
    char dir[PMAX], part[PMAX], tool[PMAX], *out = NULL;
    struct statvfs v;
    SDL_CreateDirectory(pj(dir, game, "disc"));
    pj(part, dir, "rugrats.bin.part");
    if (!statvfs(dir, &v) && (long long)v.f_bavail * (long long)v.f_frsize < DISC_BYTES + (64LL << 20))
        return fail("Not enough free space to unpack the CHD: it needs about 700 MB in %s.", game);
    char *av[] = { pj(tool, pkg, "tools/chd2bin"), disc, part, NULL };
    int rc = run(av, &out, chd_line);
    char *e = strstr(out, "error: ");
    if (e) e[strcspn(e, "\r\n")] = 0;
    e = e ? e + 7 : "it couldn't be read";
    if (!strncmp(e, "this CHD ", 9)) e += 9;
    if (rc) { remove(part); wrong_disc(e[0] == 'i' && e[1] == 's' ? "This CHD %s. Only a CHD made from the USA release's disc works." : "This CHD can't be used: %s.", e); }
    else strcpy(disc, part);   /* checked by tools/recomp, then renamed */
    free(out);
    return rc == 0;
}

/* ---- compiling: every source on every core ---- */
typedef struct { char *src, *obj; int o1; } Job;
static Job jobs[512];
static int njobs;
static SDL_AtomicInt next_job, jobs_done, job_failed;
static char *cflags[48];

static void add_job(const char *dir, const char *name, const char *pre, int o1) {
    char b[PMAX], o[400];
    if (njobs == (int)(sizeof jobs / sizeof *jobs)) return;
    Job *j = &jobs[njobs++];
    j->src = strdup(pj(b, dir, name));
    snprintf(o, sizeof o, "_build/obj/%s%s.o", pre, name);
    j->obj = strdup(pj(b, game, o));
    j->o1 = o1;
}
static void add_dir(const char *dir, const char *pre, int o1) {
    int n = 0;
    char **g = SDL_GlobDirectory(dir, "*.c", 0, &n);
    for (int i = 0; i < n; i++) if (!strchr(g[i], '/')) add_job(dir, g[i], pre, o1);
    SDL_free(g);
}
static int SDLCALL compile_thread(void *u) {
    char zig[PMAX];
    (void)u;
    pj(zig, pkg, "zig/zig");
    while (!SDL_GetAtomicInt(&job_failed) && !SDL_GetAtomicInt(&cancel)) {
        int i = SDL_AddAtomicInt(&next_job, 1), n = 0;
        if (i >= njobs) break;
        char *av[64], *out = NULL;
        av[n++] = zig; av[n++] = "cc";
        for (char **f = cflags; *f; f++) av[n++] = *f;
        av[n++] = jobs[i].o1 ? "-O1" : "-O2";   /* huge generated functions: -O1, as build.py */
        av[n++] = "-c"; av[n++] = jobs[i].src; av[n++] = "-o"; av[n++] = jobs[i].obj; av[n] = NULL;
        int rc = run(av, &out, NULL);
        const char *b = strrchr(jobs[i].src, '/') + 1;
        if (!rc) {
            char s[80];
            int d = SDL_AddAtomicInt(&jobs_done, 1) + 1;
            snprintf(s, sizeof s, "Compiling the game (%d of %d)", d, njobs);
            logs("cc %s", b);
            step(0.2f + 0.72f * (float)d / (float)njobs, cli ? "Compiling the game" : s);
        } else if (!SDL_GetAtomicInt(&cancel)) {
            SDL_SetAtomicInt(&job_failed, 1);
            log_all(out);
            logs("FAILED %s", b);
            fail("Compiling %s failed. The log below says why.", b);
        }
        free(out);
    }
    return 0;
}
static int compile_all(void) {
    static char inc[8][PMAX + 80];
    static const char *rc[] = { "api", "client", "hash", "runtime", "util" };
    static const char *id[] = { "runtime", "shaders", "sdlinc", "vendor/rcheevos/include",
                                "vendor/rl_achievements/include", "vendor/cjson" };
    static char *fixed[] = { "-target", ZIG_TARGET, "-std=c11", "-D_GNU_SOURCE", "-w", "-fwrapv", "-fno-strict-aliasing",
        "-fno-sanitize=undefined", "-pthread", "-DPLAT_POSIX", "-DPLAT_NO_D3D11", "-DPLAT_SDLGPU", "-DRA_ENABLED",
        "-DRC_CLIENT_SUPPORTS_HASH", "-DRC_HASH_NO_ENCRYPTED", "-DRC_HASH_NO_ZIP", "-DRA_SDL_HOST", "-DRLA_ENABLED",
        "-DRL_ACH_WITH_RA" };   /* = build.py --target linux */
    char d[PMAX], src[PMAX], gen[PMAX];
    int n = 0;
    pj(src, pkg, "src");
    pj(gen, game, "_build/gen");
    SDL_CreateDirectory(pj(d, game, "_build/obj"));
    for (int i = 0; i < njobs; i++) { free(jobs[i].src); free(jobs[i].obj); }
    njobs = 0;
    SDL_SetAtomicInt(&next_job, 0);
    SDL_SetAtomicInt(&jobs_done, 0);
    SDL_SetAtomicInt(&job_failed, 0);
    add_dir(gen, "", 1);   /* first: the slowest files */
    add_dir(pj(d, src, "runtime"), "", 0);
    for (int i = 0; i < 5; i++) {
        char r[64];
        snprintf(r, sizeof r, "vendor/rcheevos/src/%s", rc[i]);
        add_dir(pj(d, src, r), "rcv_", 0);
    }
    add_dir(pj(d, src, "vendor/rl_achievements/src"), "", 0);
    add_job(pj(d, src, "vendor/cjson"), "cJSON.c", "", 0);
    for (size_t i = 0; i < sizeof fixed / sizeof *fixed; i++) cflags[n++] = fixed[i];
    snprintf(inc[0], sizeof inc[0], "-I%s", gen);
    cflags[n++] = inc[0];
    for (int i = 0; i < 6; i++) { snprintf(inc[i + 1], sizeof inc[0], "-I%s/%s", src, id[i]); cflags[n++] = inc[i + 1]; }
    cflags[n] = NULL;
    SDL_Thread *t[32];
    int nt = SDL_min(SDL_GetNumLogicalCPUCores(), SDL_GetSystemRAM() / 700);   /* big generated files: ~0.5 GB each */
    nt = SDL_clamp(nt, 1, 32);
    logs("%d files, %d at a time", njobs, nt);
    for (int i = 0; i < nt; i++) t[i] = SDL_CreateThread(compile_thread, "cc", NULL);
    for (int i = 0; i < nt; i++) SDL_WaitThread(t[i], NULL);
    return !SDL_GetAtomicInt(&job_failed) && !SDL_GetAtomicInt(&cancel);
}
static int link_game(void) {
    char zig[PMAX], out[PMAX], lib[PMAX], *log = NULL;
    static char *av[600];
    int n = 0;
    av[n++] = pj(zig, pkg, "zig/zig"); av[n++] = "cc"; av[n++] = "-target"; av[n++] = ZIG_TARGET;
    for (int i = 0; i < njobs; i++) av[n++] = jobs[i].obj;
    av[n++] = "-o"; av[n++] = pj(out, game, "_build/rugrats");
    av[n++] = pj(lib, pkg, "lib/libSDL3.so.0");
    av[n++] = "-lm"; av[n++] = "-ldl"; av[n++] = "-pthread"; av[n++] = "-Wl,-rpath,$ORIGIN"; av[n++] = "-s"; av[n] = NULL;
    int rc = run(av, &log, NULL);
    if (rc) { log_all(log); fail("Linking the game failed. The log below says why."); }
    free(log);
    return rc == 0;
}

static const char INI[] =
    "[game]\n; Your Rugrats: Search for Reptar (USA) disc image. Only read, never written.\ndisc=\n\n"
    "[video]\n; Everything here can be changed in the game's menu.\n; 1 = 16:9 widescreen, 0 = original 4:3\nwidescreen=1\n"
    "scale=3\nfullscreen=0\n; gameplay frame rate. 60/75/100/150 are perfectly even.\nfps=60\nvsync=1\n"
    "; internal resolution 1..9 (4 is about 1080p, 9 is 4K)\ninternal=2\noverclock=4\nrealtime_step=1\n";

static char job_disc[PMAX];
static int job_copy;
static void recomp_line(const char *l) {
    logs("%s", l);
    if (!strncmp(l, "SHA1 ok", 7)) step(0.17f, "Translating the game's code");
}
static int build_game(void) {
    char disc[PMAX], full[PMAX], kept[PMAX], p[PMAX], q[PMAX], r[PMAX], *out = NULL;
    snprintf(disc, sizeof disc, "%s", job_disc);
    pj(kept, game, "disc/rugrats.bin");
    step(0, "Checking your disc image");
    rm_build();
    if (!SDL_CreateDirectory(pj(p, game, "_build/gen"))) return fail("Can't write to %s.", game);
    int chd = has_ext(disc, ".chd");
    if (has_ext(disc, ".cue") && !resolve_cue(disc)) return 0;
    if (fsize(disc) < 0) return wrong_disc("Your disc image can't be read: %s", disc);
    if (chd) { if (!unpack_chd(disc)) return 0; }
    else if (fsize(disc) != DISC_BYTES)
        return wrong_disc("This isn't the supported disc image: it has %lld bytes, the USA release's .bin has %lld.",
                          fsize(disc), DISC_BYTES);
    step(0.13f, "Checking your disc image");
    char *av[] = { pj(q, pkg, "tools/recomp"), disc, p, pj(r, pkg, "src/tagsites.txt"), NULL };
    int rc = run(av, &out, recomp_line), sha = strstr(out, "SHA1 mismatch") != NULL;
    free(out);
    if (rc) {
        if (chd) remove(disc);   /* the copy we unpacked, not the player's .chd */
        if (sha) return wrong_disc("This isn't the supported disc image (its SHA1 differs). Only the USA release, SLUS-00650, works.");
        return fail("Reading the game's code from the disc failed. The log below says why.");
    }
    if (chd) {
        if (rename(disc, kept)) return fail("Couldn't write %s.", kept);
        strcpy(disc, kept);
    }
    if (!compile_all()) return 0;
    step(0.93f, "Linking the game");
    if (!link_game()) return 0;
    if (!realpath(disc, full)) return wrong_disc("Your disc image can't be read: %s", disc);
    if (job_copy && !chd) {
        char k[PMAX];
        SDL_CreateDirectory(pj(p, game, "disc"));
        if (!(realpath(kept, k) && !strcmp(full, k)) && !copy_file(full, kept, 0644, 0.95f, 0.99f, "Copying your disc image")) return 0;
        if (!realpath(kept, full)) return fail("Couldn't write %s.", kept);
    }
    /* from here on the old build is replaced: no marker until everything is in place */
    remove(pj(p, game, MARK));
    if (!copy_file(pj(q, pkg, "lib/libSDL3.so.0"), pj(r, game, "libSDL3.so.0"), 0644, 0, 0, NULL)) return 0;
    if (!copy_file(pj(q, game, "_build/rugrats"), pj(r, game, "rugrats"), 0755, 0, 0, NULL)) return 0;
    pj(q, game, "rugrats.ini");
    if (fsize(q) < 0) {
        FILE *f = fopen(q, "w");
        if (f) { fputs(INI, f); fclose(f); }
    }
    if (!plat_ini_set(q, "game", "disc", full)) return fail("Couldn't write %s.", q);
    FILE *f = fopen(p, "w");
    if (!f) return fail("Couldn't write %s.", p);
    fprintf(f, "%s\n", build_id);
    return fclose(f) ? fail("Couldn't write %s.", p) : 1;
}
static int SDLCALL worker(void *u) {
    (void)u;
    char d[PMAX];
    int ok = build_game();
    rm_build();
    rmdir(pj(d, game, "disc"));   /* only when empty */
    if (ok) step(1, "Built");
    SDL_LockMutex(mu);
    st.ok = ok; st.running = 0; st.done = 1;
    SDL_UnlockMutex(mu);
    return ok;
}

static int play(int argc, char **argv) {
    char exe[PMAX];
    int n = 0;
    pj(exe, game, "rugrats");
    if (access(exe, X_OK)) {
        puts("The game has not been built yet (no rugrats in the game folder).");
        return 2;
    }
    char **av = calloc((size_t)argc + 2, sizeof *av);
    av[n++] = exe;
    for (int i = 1; i < argc; i++) if (strcmp(argv[i], "--play") && strncmp(argv[i], "--dir=", 6)) av[n++] = argv[i];
    if (chdir(game)) perror(game);
    execv(exe, av);
    perror(exe);
    return 1;
}
static void on_term(int s) { (void)s; SDL_SetAtomicInt(&cancel, 1); }
static int prepare(const char *disc) {
    char kept[PMAX], part[PMAX];
    pj(kept, game, "disc/rugrats.bin");
    remove(pj(part, game, "disc/rugrats.bin.part"));   /* left by a cancelled run, like _build */
    rm_build();
    if (up_to_date() && fsize(kept) == DISC_BYTES) { step(1, "Already built"); return 0; }
    snprintf(job_disc, sizeof job_disc, "%s", *disc ? disc : kept);
    if (fsize(job_disc) < 0) {
        puts("wrong-input game Your disc image is needed to build the game: pick your Rugrats: Search for Reptar (USA) .bin, .cue or .chd.");
        return 1;
    }
    job_copy = 1;
    signal(SIGTERM, on_term);
    signal(SIGINT, on_term);
    if (worker(NULL)) return 0;
    if (SDL_GetAtomicInt(&cancel)) { puts("Stopped."); return 1; }
    puts(st.err);
    if (st.wrong_disc && *disc) printf("wrong-input game %s\n", st.err);
    return 1;
}

#include "installer_ui.h"

int main(int argc, char **argv) {
    const char *disc = "", *dir = NULL;
    int do_prep = 0, do_play = 0;
    char p[PMAX];
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--prepare")) do_prep = 1;
        else if (!strcmp(argv[i], "--play")) do_play = 1;
        else if (!strncmp(argv[i], "--game=", 7)) disc = argv[i] + 7;
        else if (!strncmp(argv[i], "--dir=", 6) && argv[i][6]) dir = argv[i] + 6;
    }
    mu = SDL_CreateMutex();
    ssize_t n = readlink("/proc/self/exe", pkg, sizeof pkg - 1);
    if (n > 0) { pkg[n] = 0; *strrchr(pkg, '/') = 0; }
    if (dir) {
        if (dir[0] == '/' || !getcwd(p, sizeof p)) snprintf(game, sizeof game, "%s", dir);
        else pj(game, p, dir);
    } else {
        const char *rl = getenv("RECOMPLAUNCHER_DATA"), *x = getenv("XDG_DATA_HOME"), *h = getenv("HOME");
        if (rl && *rl) pj(game, rl, "game");
        else if (x && *x == '/') pj(game, x, "RugratsRecomp/game");
        else pj(game, h && *h ? h : "/tmp", ".local/share/RugratsRecomp/game");
    }
    if (do_play) return play(argc, argv);
    if (!read_line(pj(p, pkg, "src/BUILD_ID"), build_id, sizeof build_id)) {
        fprintf(stderr, "%s is missing: unpack the whole download and start RugratsRecomp from there.\n", p);
        return 1;
    }
    if (do_prep) {
        if (!dir) { puts("--prepare needs --dir=<folder>"); return 1; }
        cli = 1;
        return prepare(disc);
    }
    return window();
}
