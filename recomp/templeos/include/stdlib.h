#pragma once
#include <stddef.h>
void *malloc(size_t), *calloc(size_t, size_t), *realloc(void *, size_t);
void free(void *);
void exit(int) __attribute__((noreturn)), abort(void) __attribute__((noreturn));
int atoi(const char *);
double atof(const char *), strtod(const char *, char **);
long strtol(const char *, char **, int);
long long strtoll(const char *, char **, int);
unsigned long strtoul(const char *, char **, int);
unsigned long long strtoull(const char *, char **, int);
char *getenv(const char *);
static inline int abs(int x) { return x < 0 ? -x : x; }
