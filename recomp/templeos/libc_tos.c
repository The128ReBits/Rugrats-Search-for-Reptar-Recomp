/* The small part of the C library the game uses, and plat.h, on top of the HolyC callbacks. No threads, files are
   read-only from the CD image, except the memory card (save disk). Built with -fno-builtin. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include <time.h>
#include <sys/stat.h>
#include "hw.h"
#include "plat.h"
#include "tos.h"
TosTab T;
void snd_poll(void), snd_stop(void);   /* sound_tos.c */

/* ---- memory ---- */
#define HEAP (128u << 20)
static uint8_t heap[HEAP] __attribute__((aligned(16)));
typedef struct Blk { size_t n; struct Blk *next; } Blk;   /* free list in address order; n = whole block */
static Blk *fl;
static int heap_on;
void *malloc(size_t n) {
    if (!heap_on) { heap_on = 1; fl = (Blk *)heap; fl->n = HEAP; fl->next = 0; }
    if (n > HEAP) return 0;
    n = (n + 16 + 15) & ~(size_t)15;
    if (n < 32) n = 32;
    for (Blk **p = &fl; *p; p = &(*p)->next) if ((*p)->n >= n) {
        Blk *b = *p;
        if (b->n - n >= 32) {
            Blk *r = (Blk *)((uint8_t *)b + n);
            r->n = b->n - n; r->next = b->next; b->n = n; *p = r;
        } else *p = b->next;
        return (uint8_t *)b + 16;
    }
    rt_logf("host: out of memory (%u bytes)\n", (unsigned)n);
    return 0;
}
void free(void *q) {
    if (!q) return;
    Blk *b = (Blk *)((uint8_t *)q - 16), **p = &fl, *prev = 0;
    while (*p && *p < b) { prev = *p; p = &(*p)->next; }
    b->next = *p; *p = b;
    if (b->next && (uint8_t *)b + b->n == (uint8_t *)b->next) { b->n += b->next->n; b->next = b->next->next; }
    if (prev && (uint8_t *)prev + prev->n == (uint8_t *)b) { prev->n += b->n; prev->next = b->next; }
}
void *calloc(size_t a, size_t b) { void *p = malloc(a * b); if (p) memset(p, 0, a * b); return p; }
void *realloc(void *q, size_t n) {
    if (!q) return malloc(n);
    size_t old = ((Blk *)((uint8_t *)q - 16))->n - 16;
    if (old >= n) return q;
    void *p = malloc(n);
    if (p) { memcpy(p, q, old); free(q); }
    return p;
}

/* ---- strings ---- */
void *memcpy(void *d, const void *s, size_t n) { void *r = d; __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n) :: "memory"); return r; }
void *memset(void *d, int c, size_t n) { void *r = d; __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(c) : "memory"); return r; }
void *memmove(void *d, const void *s, size_t n) {
    if ((uintptr_t)d - (uintptr_t)s >= n) return memcpy(d, s, n);
    uint8_t *a = d; const uint8_t *b = s;
    while (n--) a[n] = b[n];
    return d;
}
int memcmp(const void *a, const void *b, size_t n) {
    const uint8_t *x = a, *y = b;
    for (; n--; x++, y++) if (*x != *y) return *x - *y;
    return 0;
}
int bcmp(const void *a, const void *b, size_t n) { return memcmp(a, b, n); }
void *memchr(const void *a, int c, size_t n) { const uint8_t *x = a; for (; n--; x++) if (*x == (uint8_t)c) return (void *)x; return 0; }
size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
int strncmp(const char *a, const char *b, size_t n) {
    for (; n--; a++, b++) { if (*a != *b) return (uint8_t)*a - (uint8_t)*b; if (!*a) break; }
    return 0;
}
int strcmp(const char *a, const char *b) { return strncmp(a, b, (size_t)-1); }
char *strchr(const char *s, int c) { for (;; s++) { if (*s == (char)c) return (char *)s; if (!*s) return 0; } }
char *strrchr(const char *s, int c) { char *r = 0; for (;; s++) { if (*s == (char)c) r = (char *)s; if (!*s) return r; } }
char *strstr(const char *h, const char *n) {
    size_t l = strlen(n);
    if (!l) return (char *)h;
    for (; *h; h++) if (!strncmp(h, n, l)) return (char *)h;
    return 0;
}
size_t strcspn(const char *s, const char *r) { size_t n = 0; while (s[n] && !strchr(r, s[n])) n++; return n; }
size_t strspn(const char *s, const char *r) { size_t n = 0; while (s[n] && strchr(r, s[n])) n++; return n; }
char *strcpy(char *d, const char *s) { memcpy(d, s, strlen(s) + 1); return d; }
char *strcat(char *d, const char *s) { strcpy(d + strlen(d), s); return d; }
char *strncpy(char *d, const char *s, size_t n) { size_t i = 0; for (; i < n && s[i]; i++) d[i] = s[i]; for (; i < n; i++) d[i] = 0; return d; }
char *strncat(char *d, const char *s, size_t n) { size_t l = strlen(d), i = 0; for (; i < n && s[i]; i++) d[l + i] = s[i]; d[l + i] = 0; return d; }
char *strtok(char *s, const char *sep) {
    static char *p;
    if (s) p = s;
    if (!p) return 0;
    p += strspn(p, sep);
    if (!*p) { p = 0; return 0; }
    char *r = p;
    p += strcspn(p, sep);
    if (*p) *p++ = 0; else p = 0;
    return r;
}
char *strdup(const char *s) { size_t n = strlen(s) + 1; char *p = malloc(n); if (p) memcpy(p, s, n); return p; }
int (toupper)(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
int (tolower)(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
int (isspace)(int c) { return c == ' ' || (c >= 9 && c <= 13); }
int (isdigit)(int c) { return c >= '0' && c <= '9'; }
int (isalpha)(int c) { return (c | 32) >= 'a' && (c | 32) <= 'z'; }
int (isalnum)(int c) { return isdigit(c) || isalpha(c); }
int (isxdigit)(int c) { return isdigit(c) || ((c | 32) >= 'a' && (c | 32) <= 'f'); }
int (isprint)(int c) { return c >= 32 && c < 127; }
int (ispunct)(int c) { return c > 32 && c < 127 && !isalnum(c); }
int (isupper)(int c) { return c >= 'A' && c <= 'Z'; }
int (islower)(int c) { return c >= 'a' && c <= 'z'; }
int plat_strnicmp(const char *a, const char *b, size_t n) {
    for (; n--; a++, b++) { int d = (tolower)((uint8_t)*a) - (tolower)((uint8_t)*b); if (d || !*a) return d; }
    return 0;
}
int plat_stricmp(const char *a, const char *b) { return plat_strnicmp(a, b, (size_t)-1); }
unsigned long long strtoull(const char *s, char **e, int base) {
    const char *p = s; int neg = 0; unsigned long long v = 0;
    while (isspace((uint8_t)*p)) p++;
    if (*p == '-' || *p == '+') neg = *p++ == '-';
    if ((base == 0 || base == 16) && *p == '0' && (p[1] | 32) == 'x' && isxdigit((uint8_t)p[2])) { p += 2; base = 16; }
    if (!base) base = *p == '0' ? 8 : 10;
    const char *q = p;
    for (;; p++) {
        int d = isdigit((uint8_t)*p) ? *p - '0' : isalpha((uint8_t)*p) ? (*p | 32) - 'a' + 10 : 99;
        if (d >= base) break;
        v = v * base + d;
    }
    if (e) *e = (char *)(p == q ? s : p);
    return neg ? -v : v;
}
unsigned long strtoul(const char *s, char **e, int b) { return strtoull(s, e, b); }
long strtol(const char *s, char **e, int b) { return (long)strtoull(s, e, b); }
long long strtoll(const char *s, char **e, int b) { return (long long)strtoull(s, e, b); }
int atoi(const char *s) { return (int)strtol(s, 0, 10); }
double strtod(const char *s, char **e) {
    const char *p = s; int neg = 0, any = 0; double v = 0, k = 1;
    while (isspace((uint8_t)*p)) p++;
    if (*p == '-' || *p == '+') neg = *p++ == '-';
    for (; isdigit((uint8_t)*p); p++, any = 1) v = v * 10 + (*p - '0');
    if (*p == '.') for (p++; isdigit((uint8_t)*p); p++, any = 1) v += (*p - '0') * (k /= 10);
    if (any && (*p | 32) == 'e') {
        char *q; long x = strtol(p + 1, &q, 10);
        if (q != p + 1) { p = q; for (; x > 0; x--) v *= 10; for (; x < 0; x++) v /= 10; }
    }
    if (e) *e = (char *)(any ? p : s);
    return neg ? -v : v;
}
double atof(const char *s) { return strtod(s, 0); }

/* ---- printf / scanf ---- */
int vsnprintf(char *o, size_t cap, const char *f, va_list ap) {
    size_t n = 0;
#define OUT(c) do { char c_ = (c); if (n + 1 < cap) o[n] = c_; n++; } while (0)
    for (; *f; f++) {
        if (*f != '%') { OUT(*f); continue; }
        int left = 0, zero = 0, plus = 0, sp = 0, alt = 0, w = 0, pr = -1, l = 0;
        for (f++;; f++) {
            if (*f == '-') left = 1; else if (*f == '0') zero = 1; else if (*f == '+') plus = 1;
            else if (*f == ' ') sp = 1; else if (*f == '#') alt = 1; else break;
        }
        if (*f == '*') { w = va_arg(ap, int); if (w < 0) { left = 1; w = -w; } f++; }
        else while (isdigit((uint8_t)*f)) w = w * 10 + *f++ - '0';
        if (*f == '.') {
            pr = 0; f++;
            if (*f == '*') { pr = va_arg(ap, int); f++; } else while (isdigit((uint8_t)*f)) pr = pr * 10 + *f++ - '0';
        }
        for (;; f++) { if (*f == 'l' || *f == 'z' || *f == 'j' || *f == 't') l = 2; else if (*f == 'h') l--; else break; }
        if (!*f) break;
        char b[400], sign[4]; int bl = 0, sl = 0; const char *s = b;
        if (*f == '%') { OUT('%'); continue; }
        if (*f == 's') { s = va_arg(ap, const char *); if (!s) s = "(null)"; while ((pr < 0 || bl < pr) && s[bl]) bl++; zero = 0; }
        else if (*f == 'c') { b[0] = (char)va_arg(ap, int); bl = 1; zero = 0; }
        else if (strchr("diuxXpo", *f)) {
            uint64_t v; unsigned base = *f == 'x' || *f == 'X' || *f == 'p' ? 16 : *f == 'o' ? 8 : 10;
            if (*f == 'd' || *f == 'i') {
                int64_t q = l == 2 ? va_arg(ap, int64_t) : va_arg(ap, int);
                if (l == -1) q = (int16_t)q;
                if (l == -2) q = (int8_t)q;
                if (q < 0) sign[sl++] = '-'; else if (plus) sign[sl++] = '+'; else if (sp) sign[sl++] = ' ';
                v = q < 0 ? -(uint64_t)q : (uint64_t)q;
            } else {
                v = l == 2 || *f == 'p' ? va_arg(ap, uint64_t) : va_arg(ap, unsigned);
                if (l == -1) v = (uint16_t)v;
                if (l == -2) v = (uint8_t)v;
                if (alt && base == 16 && v) { sign[sl++] = '0'; sign[sl++] = 'x'; }
            }
            char t[80]; int k = 0;
            while (v) { t[k++] = (*f == 'X' ? "0123456789ABCDEF" : "0123456789abcdef")[v % base]; v /= base; }
            if (pr < 0) { if (!k) t[k++] = '0'; } else zero = 0;
            while (k < pr && k < 79) t[k++] = '0';
            while (k) b[bl++] = t[--k];
        } else if (strchr("fFgGeE", *f)) {
            double v = va_arg(ap, double); int g = (*f | 32) == 'g';
            if (pr < 0) pr = 6;
            if (pr > 17) pr = 17;
            if (__builtin_signbit(v)) { sign[sl++] = '-'; v = -v; } else if (plus) sign[sl++] = '+'; else if (sp) sign[sl++] = ' ';
            if (v != v || v > 1e18) { strcpy(b, v != v ? "nan" : v > 1e300 ? "inf" : "big"); bl = 3; zero = 0; }
            else {
                if (g) {
                    double m = v;
                    if (--pr < 0) pr = 0;
                    while (m >= 10 && pr > 0) { m /= 10; pr--; }
                    while (m > 0 && m < 1 && pr < 17) { m *= 10; pr++; }
                }
                double r = .5;
                for (int i = 0; i < pr; i++) r /= 10;
                v += r;
                uint64_t ip = (uint64_t)v; double fr = v - (double)ip; char t[32]; int k = 0;
                do t[k++] = (char)('0' + ip % 10); while (ip /= 10);
                while (k) b[bl++] = t[--k];
                if (pr) {
                    b[bl++] = '.';
                    for (int i = 0; i < pr; i++) { fr *= 10; int d = (int)fr; if (d > 9) d = 9; b[bl++] = (char)('0' + d); fr -= d; }
                    if (g) { while (b[bl - 1] == '0') bl--; if (b[bl - 1] == '.') bl--; }
                }
            }
        } else { OUT('%'); OUT(*f); continue; }
        int pad = w - bl - sl;
        if (!left && !zero) while (pad-- > 0) OUT(' ');
        for (int i = 0; i < sl; i++) OUT(sign[i]);
        if (!left && zero) while (pad-- > 0) OUT('0');
        for (int i = 0; i < bl; i++) OUT(s[i]);
        if (left) while (pad-- > 0) OUT(' ');
    }
    if (cap) o[n < cap ? n : cap - 1] = 0;
    return (int)n;
}
int vsprintf(char *o, const char *f, va_list a) { return vsnprintf(o, 1 << 20, f, a); }
int snprintf(char *o, size_t n, const char *f, ...) { va_list a; va_start(a, f); int r = vsnprintf(o, n, f, a); va_end(a); return r; }
int sprintf(char *o, const char *f, ...) { va_list a; va_start(a, f); int r = vsnprintf(o, 1 << 20, f, a); va_end(a); return r; }
/* only used for debug switches (environment variables), which are never set here */
int sscanf(const char *s, const char *f, ...) { (void)s; (void)f; return 0; }

/* ---- files: by name, from the CD image ---- */
struct _IO_FILE { const TosFile *f; uint64_t pos; int card; };   /* card: 1 = reading, 2 = writing the memory card */
static struct _IO_FILE f_std;
FILE *const stderr = &f_std, *const stdout = &f_std, *const stdin = &f_std;
#define CBLK 128   /* blocks per cache line: 64 KB */
#define CN 64
static uint8_t cbuf[CN][CBLK * 512] __attribute__((aligned(16)));
static uint64_t ctag[CN], cuse[CN], cnow;
static const uint8_t *cache(uint64_t line) {
    int lru = 0;
    for (int i = 0; i < CN; i++) {
        if (ctag[i] == line + 1) { cuse[i] = ++cnow; return cbuf[i]; }
        if (cuse[i] < cuse[lru]) lru = i;
    }
    snd_poll();
    HC(read, cbuf[lru], line * CBLK, CBLK);
    snd_poll();
    ctag[lru] = line + 1; cuse[lru] = ++cnow;
    return cbuf[lru];
}
static const TosFile *find(const char *p) {
    const char *b = strrchr(p, '/');
    b = b ? b + 1 : p;
    for (uint64_t i = 0; i < T.nfiles; i++) if (!plat_stricmp(T.files[i].name, b)) return &T.files[i];
    return 0;
}
/* The memory card (saves/card1.mcd) lives in memory and on the save disk, in two copies that take turns: a copy counts
   only if its sum fits, so a VM stopped in the middle of a write leaves the other (previous) one. The game writes the
   whole card for every sector it changes, so the disk write waits until the card was left alone for half a second. */
#define CARD 0x20000
typedef struct { char magic[8]; uint64_t gen, size, sum; uint8_t pad[480]; } CardHdr;
static uint8_t card[CARD], card_on_disk[2][CARD];
static CardHdr ch;
static uint64_t card_gen[2], card_ms;
static int card_have, card_dirty, card_loaded;
static const int card_blk[2] = { 8, 272 };   /* from the partition start (mkdisk.py: 72, 336) */
static uint64_t card_sum(const uint8_t *c, uint64_t gen) {
    uint64_t h = 0xcbf29ce484222325u ^ gen, x;
    for (int i = 0; i < CARD; i += 8) { memcpy(&x, c + i, 8); h = (h ^ x) * 0x100000001b3u; }
    return h;
}
static void card_load(void) {
    if (card_loaded) return;
    card_loaded = 1;
    if (!T.sread) return;
    for (int i = 0; i < 2; i++) {
        if (!HC(sread, &ch, card_blk[i], 1) || !HC(sread, card_on_disk[i], card_blk[i] + 1, CARD / 512)) {
            rt_logf("save disk: read error, saving is off\n"); T.swrite = 0; card_have = 0; return;
        }
        if (!memcmp(ch.magic, "RUGCARD1", 8) && ch.size == CARD && ch.sum == card_sum(card_on_disk[i], ch.gen)) card_gen[i] = ch.gen;
    }
    if (card_gen[0] || card_gen[1]) {
        int n = card_gen[1] > card_gen[0];
        memcpy(card, card_on_disk[n], CARD); card_have = 1;
        rt_logf("save disk: memory card loaded (save %u)\n", (unsigned)card_gen[n]);
    } else rt_logf("save disk: no memory card yet\n");
}
void card_flush(int now) {
    if (!card_dirty || (!now && HC(usec, 0, 0, 0) - card_ms < 500000)) return;
    card_dirty = 0;
    if (!T.swrite) return;
    int cur = card_gen[1] > card_gen[0], n = !cur, k = 0;
    if (card_gen[cur] && !memcmp(card, card_on_disk[cur], CARD)) return;   /* nothing new */
    uint64_t gen = card_gen[cur] + 1;
    card_gen[n] = 0;
    for (int i = 0; i < CARD; i += 512) {
        if (!memcmp(card + i, card_on_disk[n] + i, 512)) continue;
        if (!HC(swrite, card + i, card_blk[n] + 1 + i / 512, 1)) goto bad;
        memcpy(card_on_disk[n] + i, card + i, 512); k++;
    }
    memset(&ch, 0, sizeof ch); memcpy(ch.magic, "RUGCARD1", 8);
    ch.gen = gen; ch.size = CARD; ch.sum = card_sum(card, gen);
    if (!HC(swrite, &ch, card_blk[n], 1)) goto bad;
    card_gen[n] = gen;
    rt_logf("save disk: card written (save %u, %d blocks)\n", (unsigned)gen, k);
    return;
bad:
    rt_logf("save disk: WRITE ERROR, the last save is not on the disk\n");
}
static int is_card(const char *p) { size_t n = strlen(p); return n >= 9 && !plat_stricmp(p + n - 9, "card1.mcd"); }

FILE *fopen(const char *p, const char *m) {
    if (is_card(p)) {
        card_load();
        if (*m == 'r' ? !card_have : *m != 'w' || !T.swrite) return 0;
        FILE *f = calloc(1, sizeof *f);
        f->card = *m == 'r' ? 1 : 2;
        return f;
    }
    const TosFile *t = *m == 'r' ? find(p) : 0;
    if (!t) return 0;
    FILE *f = malloc(sizeof *f);
    f->f = t; f->pos = 0; f->card = 0;
    return f;
}
int fclose(FILE *f) {
    if (f->card == 2) { card_have = card_dirty = 1; card_ms = HC(usec, 0, 0, 0); }
    if (f != &f_std) free(f); return 0; }
size_t fread(void *d, size_t sz, size_t cnt, FILE *f) {
    if (f->card == 1 && sz) {
        uint64_t n = sz * cnt;
        if (n > CARD - f->pos) n = CARD - f->pos;
        memcpy(d, card + f->pos, n); f->pos += n;
        return n / sz;
    }
    if (!f->f || !sz) return 0;
    uint64_t n = sz * cnt, left = f->pos < f->f->size ? f->f->size - f->pos : 0, done = 0;
    if (n > left) n = left;
    while (done < n) {
        uint64_t a = f->f->blk * 512 + f->pos, o = a % (CBLK * 512), k = CBLK * 512 - o;
        if (k > n - done) k = n - done;
        memcpy((uint8_t *)d + done, cache(a / (CBLK * 512)) + o, k);
        done += k; f->pos += k;
    }
    return done / sz;
}
int fseek(FILE *f, long o, int w) { f->pos = (w == SEEK_SET ? 0 : w == SEEK_CUR ? f->pos : f->f->size) + o; return 0; }
int fseeko(FILE *f, off_t o, int w) { return fseek(f, o, w); }
long ftell(FILE *f) { return (long)f->pos; }
off_t ftello(FILE *f) { return (off_t)f->pos; }
static void put(const char *s) { HC(log, s, 0, 0); }
size_t fwrite(const void *d, size_t s, size_t n, FILE *f) {
    char b[512]; size_t k = s * n;
    if (f && f->card == 2) {
        if (k > CARD - f->pos) return 0;
        memcpy(card + f->pos, d, k); f->pos += k;
        return n;
    }
    if (k > 511) k = 511;
    memcpy(b, d, k); b[k] = 0; put(b);
    return n;
}
int vfprintf(FILE *f, const char *m, va_list a) { char b[1024]; (void)f; int n = vsnprintf(b, sizeof b, m, a); put(b); return n; }
int fprintf(FILE *f, const char *m, ...) { va_list a; va_start(a, m); int n = vfprintf(f, m, a); va_end(a); return n; }
int vprintf(const char *m, va_list a) { return vfprintf(0, m, a); }
int printf(const char *m, ...) { va_list a; va_start(a, m); int n = vfprintf(0, m, a); va_end(a); return n; }
int fputs(const char *s, FILE *f) { (void)f; put(s); return 0; }
int fputc(int c, FILE *f) { char b[2] = { (char)c, 0 }; return fputs(b, f); }
int putc(int c, FILE *f) { return fputc(c, f); }
int putchar(int c) { return fputc(c, 0); }
int puts(const char *s) { put(s); put("\n"); return 0; }
char *fgets(char *s, int n, FILE *f) { int i = 0; while (i < n - 1 && fread(s + i, 1, 1, f) == 1) if (s[i++] == '\n') break; s[i] = 0; return i ? s : 0; }
int fflush(FILE *f) { (void)f; return 0; }
int remove(const char *p) { (void)p; return -1; }
int rename(const char *a, const char *b) { (void)a; (void)b; return -1; }
int stat(const char *p, struct stat *s) {
    const TosFile *t = find(p);
    if (!t) return -1;
    memset(s, 0, sizeof *s); s->st_size = (off_t)t->size;
    return 0;
}
char *getenv(const char *n) { (void)n; return 0; }
time_t time(time_t *t) { time_t v = 1797897600 + (time_t)(HC(usec, 0, 0, 0) / 1000000); if (t) *t = v; return v; }
struct tm *localtime(const time_t *t) { static struct tm m; (void)t; m.tm_mday = 22; m.tm_mon = 11; m.tm_year = 126; return &m; }
static int errno_;
int *__errno_location(void) { return &errno_; }
void exit(int c) { snd_stop(); card_flush(1); rt_logf("exit %d\n", c); tos_exit_asm(); }
void abort(void) { snd_stop(); rt_logf("abort\n"); tos_exit_asm(); }

/* ---- plat.h ---- */
uint64_t plat_ticks(void) { return HC(usec, 0, 0, 0); }
uint64_t plat_tick_freq(void) { return 1000000; }
uint32_t plat_ms(void) { return (uint32_t)(plat_ticks() / 1000); }
void plat_sleep_ms(unsigned ms) { (void)ms; }
int plat_cpu_count(void) { return 1; }
int plat_thread_start(int (*fn)(void *), void *a, int lo) { (void)fn; (void)a; (void)lo; return 0; }
void plat_lock(plat_mutex *m) { (void)m; }
void plat_unlock(plat_mutex *m) { (void)m; }
void plat_cond_wait(plat_cond *c, plat_mutex *m) { (void)c; (void)m; rt_logf("host: a thread wait without threads\n"); exit(9); }
void plat_cond_broadcast(plat_cond *c) { (void)c; }
int plat_exists(const char *p) { return find(p) != 0; }
int plat_is_dir(const char *p) { (void)p; return 0; }
int plat_mkdir(const char *p) { (void)p; return 0; }
int plat_replace_file(const char *a, const char *b) { (void)a; (void)b; return 0; }
int plat_list_dir(const char *d, int (*fn)(const char *, int, void *), void *ud) { (void)d; (void)fn; (void)ud; return -1; }
const char *plat_app_dir(void) { return "."; }
void plat_set_app_dir(const char *d) { (void)d; }
void plat_ini_get(const char *p, const char *s, const char *k, const char *def, char *o, size_t n) { (void)p; (void)s; (void)k; snprintf(o, n, "%s", def ? def : ""); }
int plat_ini_set(const char *p, const char *s, const char *k, const char *v) { (void)p; (void)s; (void)k; (void)v; return 0; }
