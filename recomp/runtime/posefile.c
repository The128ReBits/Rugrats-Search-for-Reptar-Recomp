/* Pose Kit preview (2026-12-14, user: pose and animate added characters with a tool instead of by hand).

   Plays a project saved by the pose editor (recomp/tools/posekit.html, characters exported by posekit.py) on the
   level's own character objects, so a pose can be checked in the game as soon as it is saved. Debug / authoring
   feature: nothing happens unless a project is there. Finished poses get built into the game like DiDi and Stu.

   File: RUGRATS_POSEFILE=<path>, else "posekit.pose.json" in the game's folder. Re-read when it changes (checked
   about once a second), so: save in the editor, copy over, watch the game. Only when the project's db is the
   current level, in gameplay, not during streamed cutscenes.

   Each actor = one character object, found by its script id (f_800461f4, the game's own lookup; the player is never
   taken). Every game frame: the clip time (game ticks / 300, Loop / Back and forth / Once like the editor) picks two
   keys, each bone's quaternion = nlerp of the two keys' game quaternions (eased as the editor: smooth = smoothstep,
   linear, hold) written into the skeleton (part = skel + 0x34 + slot * 40, quaternion at +4, bone -> slot byte map at
   skel + 0x14); facing Euler (obj+0x24) = 0 (the project folds the yaw into bone 0, as hooks.c's posed parents do);
   position = the key's position corrected for the root offset turned by the yaw (the editor turns the whole
   character about its origin, the game only bone 0); room updated by 8004a218 when it moves; bone matrices by
   8002b240 (same calls as pa_frame in hooks.c). RUGRATS_POSELOG=1 logs loads and placements. */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include <sys/stat.h>
#include "hw.h"
#include "cpu.h"
#include "plat.h"

int hooks_cutscene_running(void);
void f_800461f4(void); void f_8004a218(void); void f_8002b240(void);

#define PF_MAXA 16
#define PF_MAXB 24
typedef struct { double t; int ease; double pos[3], yaw; uint8_t has[PF_MAXB]; double q[PF_MAXB][4]; } PfKey;
typedef struct { char name[48]; int id; int nk; PfKey *k; uint32_t obj; } PfActor;
static PfActor pf_a[PF_MAXA];
static int pf_n, pf_db = -1, pf_mode;          /* mode 0 loop, 1 back and forth, 2 once */
static double pf_len = 4;
static uint32_t pf_ticks;
static char pf_path[1200];
static long long pf_mtime = -1, pf_size = -1;
static int pf_lg = -1;

/* ---- a small JSON reader (just enough for the project file) -------------------------------------------------- */
typedef struct J { int type; double num; char *str; struct J *kid; char **keys; int n; } J;   /* type: 0 null 1 num 2 str 3 arr 4 obj 5 bool */
static const char *jp;
static void jws(void) { while (*jp == ' ' || *jp == '\n' || *jp == '\r' || *jp == '\t') jp++; }
static void jfree(J *j) {
    if (!j) return;
    for (int i = 0; i < j->n; i++) { jfree(&j->kid[i]); if (j->keys) free(j->keys[i]); }
    free(j->kid); free(j->keys); free(j->str);
}
static int jparse(J *j);
static char *jstr(void) {
    if (*jp != '"') return NULL;
    jp++;
    size_t cap = 32, n = 0; char *s = malloc(cap);
    while (*jp && *jp != '"') {
        char c = *jp++;
        if (c == '\\' && *jp) { c = *jp++; if (c == 'n') c = '\n'; else if (c == 't') c = '\t'; else if (c == 'u') { jp += 4; c = '?'; } }
        if (n + 2 > cap) s = realloc(s, cap *= 2);
        s[n++] = c;
    }
    if (*jp == '"') jp++;
    s[n] = 0;
    return s;
}
static int jparse(J *j) {
    memset(j, 0, sizeof *j);
    jws();
    if (*jp == '{' || *jp == '[') {
        const int obj = *jp == '{';
        j->type = obj ? 4 : 3;
        jp++;
        int cap = 0;
        for (;;) {
            jws();
            if (*jp == (obj ? '}' : ']')) { jp++; return 1; }
            if (j->n == cap) {
                cap = cap ? cap * 2 : 8;
                j->kid = realloc(j->kid, cap * sizeof *j->kid);
                if (obj) j->keys = realloc(j->keys, cap * sizeof *j->keys);
            }
            if (obj) {
                char *k = jstr();
                if (!k) return 0;
                jws();
                if (*jp != ':') { free(k); return 0; }
                jp++;
                j->keys[j->n] = k;
            }
            if (!jparse(&j->kid[j->n])) { if (obj) free(j->keys[j->n]); return 0; }
            j->n++;
            jws();
            if (*jp == ',') jp++;
        }
    }
    if (*jp == '"') { j->type = 2; j->str = jstr(); return j->str != NULL; }
    if (!strncmp(jp, "true", 4)) { j->type = 5; j->num = 1; jp += 4; return 1; }
    if (!strncmp(jp, "false", 5)) { j->type = 5; jp += 5; return 1; }
    if (!strncmp(jp, "null", 4)) { jp += 4; return 1; }
    char *e;
    j->num = strtod(jp, &e);
    if (e == jp) return 0;
    j->type = 1; jp = e;
    return 1;
}
static J *jget(J *o, const char *k) {
    if (!o || o->type != 4) return NULL;
    for (int i = 0; i < o->n; i++) if (!strcmp(o->keys[i], k)) return &o->kid[i];
    return NULL;
}
static double jnum(J *o, const char *k, double d) { J *v = jget(o, k); return v && (v->type == 1 || v->type == 5) ? v->num : d; }

/* ---- project file ---------------------------------------------------------------------------------------------- */
static void pf_clear(void) {
    for (int i = 0; i < pf_n; i++) free(pf_a[i].k);
    memset(pf_a, 0, sizeof pf_a);
    pf_n = 0; pf_db = -1;
}
static void pf_load(void) {
    pf_clear();
    FILE *f = fopen(pf_path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = n > 0 && n < (64 << 20) ? malloc((size_t)n + 1) : NULL;
    if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) { free(buf); fclose(f); return; }
    fclose(f);
    buf[n] = 0;
    J root;
    jp = buf;
    if (!jparse(&root) || !jget(&root, "posekit_project")) { rt_logf("posekit: %s is not a Pose Kit project\n", pf_path); jfree(&root); free(buf); return; }
    pf_db = (int)jnum(&root, "db", -1);
    pf_len = jnum(&root, "length", 4);
    if (pf_len < 0.01) pf_len = 0.01;
    J *pb = jget(&root, "playback");
    pf_mode = pb && pb->str ? (!strcmp(pb->str, "pingpong") ? 1 : !strcmp(pb->str, "once") ? 2 : 0) : 0;
    J *acts = jget(&root, "actors");
    for (int i = 0; acts && acts->type == 3 && i < acts->n && pf_n < PF_MAXA; i++) {
        J *a = &acts->kid[i], *keys = jget(a, "keys"), *nm = jget(a, "name");
        if (!keys || keys->type != 3 || !keys->n) continue;
        PfActor *A = &pf_a[pf_n];
        snprintf(A->name, sizeof A->name, "%s", nm && nm->str ? nm->str : "?");
        A->id = (int)jnum(a, "id", -1);
        A->k = calloc((size_t)keys->n, sizeof *A->k);
        for (int k = 0; k < keys->n; k++) {
            J *K = &keys->kid[k], *pos = jget(K, "pos"), *bones = jget(K, "bones"), *ease = jget(K, "ease");
            PfKey *P = &A->k[A->nk];
            P->t = jnum(K, "t", 0);
            P->yaw = jnum(K, "yaw", 0);
            P->ease = ease && ease->str ? (!strcmp(ease->str, "linear") ? 1 : !strcmp(ease->str, "hold") ? 2 : 0) : 0;
            for (int c = 0; pos && pos->type == 3 && c < 3 && c < pos->n; c++) P->pos[c] = pos->kid[c].num;
            for (int b = 0; bones && bones->type == 4 && b < bones->n; b++) {
                const int bn = atoi(bones->keys[b]);
                J *q = &bones->kid[b];
                if (bn < 0 || bn >= PF_MAXB || q->type != 3 || q->n != 4) continue;
                P->has[bn] = 1;
                for (int c = 0; c < 4; c++) P->q[bn][c] = q->kid[c].num;
            }
            A->nk++;
        }
        pf_n++;
    }
    jfree(&root);
    free(buf);
    pf_ticks = 0;
    rt_logf("posekit: %s: db %d, %d actors, %.2f s %s\n", pf_path, pf_db, pf_n, pf_len, pf_mode == 1 ? "back and forth" : pf_mode == 2 ? "once" : "loop");
    for (int i = 0; i < pf_n; i++) rt_logf("posekit:   %s (id %x), %d keys\n", pf_a[i].name, pf_a[i].id, pf_a[i].nk);
}
static void pf_check_file(void) {
    static int init, tick;
    if (!init) {
        init = 1;
        const char *e = getenv("RUGRATS_POSEFILE");
        if (e && *e) snprintf(pf_path, sizeof pf_path, "%s", e);
        else {   /* the game's folder = the parent of opt.saves */
            snprintf(pf_path, sizeof pf_path, "%s", opt.saves);
            char *s = strrchr(pf_path, PLAT_SEPC);
            if (s) *s = 0;
            size_t l = strlen(pf_path);
            snprintf(pf_path + l, sizeof pf_path - l, "%sposekit.pose.json", PLAT_SEP);
        }
        const char *g = getenv("RUGRATS_POSELOG");
        pf_lg = g && atoi(g);
    }
    if (tick-- > 0) return;
    tick = 60;
    struct stat st;
    if (stat(pf_path, &st) != 0) { if (pf_mtime != -1) { pf_clear(); pf_mtime = -1; } return; }
    if ((long long)st.st_mtime == pf_mtime && (long long)st.st_size == pf_size) return;
    pf_mtime = (long long)st.st_mtime; pf_size = (long long)st.st_size;
    pf_load();
}

/* ---- playback ---------------------------------------------------------------------------------------------- */
static uint32_t pf_call(void (*fn)(void), uint32_t ra, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    cpu.r[4] = a0; cpu.r[5] = a1; cpu.r[6] = a2; cpu.r[7] = a3; cpu.r[31] = ra;
    fn();
    return cpu.r[2];
}
static double pf_ease(int e, double u) { return e == 1 ? u : e == 2 ? 0 : u * u * (3 - 2 * u); }
static void pf_actor(PfActor *A, double t) {
    const uint32_t obj = pf_call(f_800461f4, 0x80073c68u, (uint32_t)A->id, 0, 0, 0);
    const uint32_t skel = obj ? mem_r32(obj + 0x154) : 0;
    A->obj = 0;
    if (!obj || obj == mem_r32(0x800C4A64u) || mem_r8(obj + 0xa6) != 1 || !skel) return;
    A->obj = obj;
    int i = 0;
    while (i < A->nk - 1 && A->k[i + 1].t <= t) i++;
    const PfKey *k0 = &A->k[i], *k1 = &A->k[i + 1 < A->nk ? i + 1 : i];
    double u = 0;
    if (k1 != k0 && t > k0->t && k1->t > k0->t) u = pf_ease(k0->ease, fmin(1.0, (t - k0->t) / (k1->t - k0->t)));
    double pos[3], yaw = k0->yaw + (k1->yaw - k0->yaw) * u;
    for (int c = 0; c < 3; c++) pos[c] = k0->pos[c] + (k1->pos[c] - k0->pos[c]) * u;
    {   /* the editor turns the whole character about its origin; the game turns bone 0 about its joint */
        const uint32_t s0 = mem_r8(skel + 0x14);
        if (s0 != 0xff && yaw != 0) {
            const uint32_t p = skel + 0x34 + s0 * 40u;
            const double ox = (int32_t)mem_r32(p + 0x14), oz = (int32_t)mem_r32(p + 0x1c), a = yaw * 3.14159265358979 / 180.0;
            pos[0] += ox * cos(a) + oz * sin(a) - ox;
            pos[2] += -ox * sin(a) + oz * cos(a) - oz;
        }
    }
    mem_w16(obj + 0x24, 0); mem_w16(obj + 0x26, 0); mem_w16(obj + 0x28, 0);
    int moved = 0;
    for (int c = 0; c < 3; c++) {
        const int32_t v = (int32_t)lround(pos[c]);
        if ((int32_t)mem_r32(obj + 0x18 + c * 4) != v) { mem_w32(obj + 0x18 + c * 4, (uint32_t)v); moved = 1; }
    }
    if (moved) pf_call(f_8004a218, 0x80074030u, obj, 0, 0, 0);
    for (int b = 0; b < PF_MAXB; b++) {
        if (!k0->has[b] || !k1->has[b]) continue;
        const uint32_t slot = mem_r8(skel + 0x14 + b);
        if (slot == 0xff) continue;
        const double *a = k0->q[b], *c = k1->q[b];
        const double d = a[0] * c[0] + a[1] * c[1] + a[2] * c[2] + a[3] * c[3], s = d < 0 ? -1 : 1;
        double q[4], l = 0;
        for (int k = 0; k < 4; k++) { q[k] = s * a[k] + (c[k] - s * a[k]) * u; l += q[k] * q[k]; }
        l = l > 0 ? 4096.0 / sqrt(l) : 0;
        for (int k = 0; k < 4; k++) mem_w32(skel + slot * 40u + 0x38u + k * 4, (uint32_t)(int32_t)lround(q[k] * l));
    }
    pf_call(f_8002b240, 0x800740fcu, obj + 0x18, obj + 0x140, obj + 0x13c, obj + 0x8c);
    mem_w32(obj + 0x148, mem_r32(obj + 0x13c));
    if (pf_lg) {
        static uint32_t last;
        if (pf_ticks - last >= 300 || pf_ticks < last) {
            last = pf_ticks;
            rt_logf("posekit: %s obj %08x room %d at %d %d %d t %.2f key %d\n", A->name, obj, (int8_t)mem_r8(obj + 0x3b),
                    (int32_t)mem_r32(obj + 0x18), (int32_t)mem_r32(obj + 0x1c), (int32_t)mem_r32(obj + 0x20), t, i);
        }
    }
}
/* once per game frame in gameplay (hooks_didi_frame, after the built-in posed characters, so a project wins) */
void posefile_frame(void) {
    pf_check_file();
    if (!pf_n || (int)mem_r32(0x800C5678u) != pf_db || hooks_cutscene_running()) return;
    pf_ticks += mem_r32(0x800C3F1Cu);
    const double tt = pf_ticks / 300.0;
    double t;
    if (pf_mode == 1) { t = fmod(tt, 2 * pf_len); if (t > pf_len) t = 2 * pf_len - t; }
    else if (pf_mode == 2) t = fmin(tt, pf_len);
    else t = fmod(tt, pf_len);
    uint32_t save[32];
    memcpy(save, cpu.r, sizeof save);
    for (int i = 0; i < pf_n; i++) pf_actor(&pf_a[i], t);
    memcpy(cpu.r, save, sizeof save);
}
