#pragma once
#define M_PI 3.14159265358979323846
#define INFINITY __builtin_inff()
#define NAN __builtin_nanf("")
#define HUGE_VAL __builtin_inf()
#define isnan(x) __builtin_isnan(x)
#define isinf(x) __builtin_isinf(x)
#define isfinite(x) __builtin_isfinite(x)
double fabs(double), sqrt(double), sin(double), cos(double), tan(double), atan(double), atan2(double, double), acos(double);
double fmod(double, double), pow(double, double), exp(double), log2(double);
double fmin(double, double), fmax(double, double), copysign(double, double);
double trunc(double), floor(double), ceil(double), round(double), rint(double);
float fabsf(float), sqrtf(float), sinf(float), cosf(float), tanf(float), atan2f(float, float), powf(float, float);
float fmodf(float, float), truncf(float), floorf(float), ceilf(float), roundf(float), rintf(float);
long lround(double), lroundf(float), lrint(double), lrintf(float);
