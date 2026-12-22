/* The maths functions the game uses, on the x87 (range reduction with fprem1 for big angles). */
double fabs(double x) { return __builtin_fabs(x); }
double sqrt(double x) { __asm__("sqrtsd %0, %0" : "+x"(x)); return x; }
float sqrtf(float x) { __asm__("sqrtss %0, %0" : "+x"(x)); return x; }
double atan(double x) { long double r; __asm__("fld1; fpatan" : "=t"(r) : "0"((long double)x)); return (double)r; }
double fmod(double x, double y) {
    long double r = x; unsigned short s;
    do __asm__ volatile("fprem; fnstsw %%ax" : "+t"(r), "=a"(s) : "u"((long double)y) : "cc"); while (s & 0x400);
    return (double)r;
}
static long double red(double x) {   /* into +-pi */
    long double r = x; unsigned short s;
    do __asm__ volatile("fprem1; fnstsw %%ax" : "+t"(r), "=a"(s) : "u"(6.283185307179586476925286766559L) : "cc"); while (s & 0x400);
    return r;
}
double sin(double x) { long double r; __asm__("fsin" : "=t"(r) : "0"(red(x))); return (double)r; }
double cos(double x) { long double r; __asm__("fcos" : "=t"(r) : "0"(red(x))); return (double)r; }
double tan(double x) { return sin(x) / cos(x); }
double trunc(double x) { return fabs(x) < 4503599627370496.0 ? __builtin_copysign((double)(long long)x, x) : x; }
double floor(double x) { double t = trunc(x); return t > x ? t - 1 : t; }
double ceil(double x) { double t = trunc(x); return t < x ? t + 1 : t; }
double round(double x) { double t = trunc(x); return fabs(x - t) >= .5 ? t + __builtin_copysign(1, x) : t; }
long lround(double x) { return (long)round(x); }
long lroundf(float x) { return (long)round(x); }
double rint(double x) { return fabs(x) < 4503599627370496.0 ? (double)__builtin_ia32_cvtsd2si64((__attribute__((vector_size(16))) double){ x, 0 }) : x; }
long lrint(double x) { return (long)rint(x); }
long lrintf(float x) { return (long)rint(x); }
float fabsf(float x) { return __builtin_fabsf(x); }
float sinf(float x) { return (float)sin(x); }
float cosf(float x) { return (float)cos(x); }
float tanf(float x) { return (float)tan(x); }
float floorf(float x) { return (float)floor(x); }
float ceilf(float x) { return (float)ceil(x); }
float truncf(float x) { return (float)trunc(x); }
float roundf(float x) { return (float)round(x); }
float rintf(float x) { return (float)rint(x); }
float fmodf(float x, float y) { return (float)fmod(x, y); }
double acos(double x) { long double r; __asm__("fpatan" : "=t"(r) : "0"((long double)x), "u"((long double)sqrt((1 - x) * (1 + x))) : "st(1)"); return (double)r; }
double log2(double x) { long double r; __asm__("fyl2x" : "=t"(r) : "0"((long double)x), "u"(1.0L) : "st(1)"); return (double)r; }
double exp(double x) { long double r = (long double)x * 1.4426950408889634073599246810019L, i, f;
    __asm__("frndint" : "=t"(i) : "0"(r)); f = r - i; __asm__("f2xm1" : "=t"(f) : "0"(f));
    __asm__("fscale" : "=t"(r) : "0"(f + 1), "u"(i)); return (double)r; }
double atan2(double y, double x) { long double r; __asm__("fpatan" : "=t"(r) : "0"((long double)x), "u"((long double)y) : "st(1)"); return (double)r; }
double pow(double x, double y) {
    if (y == 0 || x == 1) return 1;
    const int odd = fabs(y) < 9007199254740992.0 && y == trunc(y) && fmod(y, 2) != 0;
    if (x == 0) return y < 0 ? 1 / (odd ? x : fabs(x)) : odd ? x : 0;
    if (x < 0 && y != trunc(y)) return (x - x) / (x - x);
    long double r, i, f;   /* 2^(y * log2 |x|) */
    __asm__("fyl2x" : "=t"(r) : "0"((long double)fabs(x)), "u"((long double)y) : "st(1)");
    r = r > 20000 ? 20000 : r < -20000 ? -20000 : r;
    __asm__("frndint" : "=t"(i) : "0"(r)); f = r - i; __asm__("f2xm1" : "=t"(f) : "0"(f));
    __asm__("fscale" : "=t"(r) : "0"(f + 1), "u"(i));
    return (double)(x < 0 && odd ? -r : r);
}
float atan2f(float y, float x) { return (float)atan2(y, x); }
float powf(float x, float y) { return (float)pow(x, y); }
double fmin(double a, double b) { return a < b || b != b ? a : b; }
double fmax(double a, double b) { return a > b || b != b ? a : b; }
double copysign(double a, double b) { return __builtin_copysign(a, b); }
