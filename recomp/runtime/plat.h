/* OS services the core runtime needs (threads, locks, clocks, files, folders, the settings file), so no core file
   includes windows.h. Two implementations: plat_win32.c (Windows API, the default on Windows: same calls the code
   made before) and plat_posix.c (pthreads + POSIX, for Linux / Android / macOS; build.py --plat posix also builds it
   on Windows with winpthreads, to test it). Each .c compiles to nothing unless it is the selected one.
   Not covered: the D3D11 renderer (gpu_d3d11.c, present_d3d11.c, texpack.c's GPU part), Discord's named pipe and
   the hosts (host_win32.c, host_sdl.c). */
#pragma once
#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32) && !defined(PLAT_POSIX)
#define PLAT_WIN32 1
#define PLAT_SEP "\\"
#define PLAT_SEPC '\\'
/* SRWLOCK / CONDITION_VARIABLE are one pointer, zero-initialised (SRWLOCK_INIT); kept opaque so this header needs
   no windows.h */
typedef struct { void *p; } plat_mutex;
typedef struct { void *p; } plat_cond;
#define PLAT_MUTEX_INIT { 0 }
#define PLAT_COND_INIT { 0 }
#else
#define PLAT_POSIX_IMPL 1
#include <pthread.h>
#ifdef _WIN32
#define PLAT_SEP "\\"   /* POSIX layer tested on Windows: native separators */
#define PLAT_SEPC '\\'
#else
#define PLAT_SEP "/"
#define PLAT_SEPC '/'
#endif
typedef pthread_mutex_t plat_mutex;
typedef pthread_cond_t plat_cond;
#define PLAT_MUTEX_INIT PTHREAD_MUTEX_INITIALIZER
#define PLAT_COND_INIT PTHREAD_COND_INITIALIZER
#endif

/* PLAT_D3D11: the D3D11 renderer, its presenter and texture packs are built (gpu_d3d11.c, present_d3d11.c,
   texpack.c); otherwise gpu_none.c gives their entry points as stubs and the CPU renderer draws. Windows has it
   unless built with -DPLAT_NO_D3D11 (build.py --no-d3d11, to test the stub build here). */
/* 64-bit file offsets (mods.c reads big files): the MSVCRT names everywhere; POSIX has fseeko / ftello (64-bit
   off_t on 64-bit Linux / Android) */
#ifndef _WIN32
#include <stdio.h>
#define _fseeki64 fseeko
#define _ftelli64 ftello
#endif
#if defined(_WIN32) && !defined(PLAT_NO_D3D11)
#define PLAT_D3D11 1
#endif

/* clocks */
uint64_t plat_ticks(void);        /* high-resolution monotonic counter */
uint64_t plat_tick_freq(void);    /* plat_ticks per second */
uint32_t plat_ms(void);           /* monotonic milliseconds (wraps after ~49 days; compare differences) */
void plat_sleep_ms(unsigned ms);

/* threads (detached; fn's return value is ignored) */
int plat_cpu_count(void);         /* logical processors */
int plat_thread_start(int (*fn)(void *), void *arg, int low_priority);   /* 1 = started */
void plat_lock(plat_mutex *m);
void plat_unlock(plat_mutex *m);
void plat_cond_wait(plat_cond *c, plat_mutex *m);
void plat_cond_broadcast(plat_cond *c);

/* files and folders (paths in the platform's own form, PLAT_SEP between parts) */
int plat_exists(const char *path);
int plat_is_dir(const char *path);
int plat_mkdir(const char *path);                    /* 1 = made or already there */
int plat_replace_file(const char *from, const char *to);   /* rename over an existing file; 1 = ok */
/* calls fn for every entry of dir except . and .. (names sorted ignoring case, as NTFS lists them); fn returns 0 to
   stop. Returns -1 if dir can't be read, else the number of entries passed to fn. */
int plat_list_dir(const char *dir, int (*fn)(const char *name, int is_dir, void *ud), void *ud);
/* folder of the program (exe, or what the host set: Android has no exe folder); no trailing separator */
const char *plat_app_dir(void);
void plat_set_app_dir(const char *dir);

/* one value of an ini file, read / written on the spot (rugrats.ini [mods] enabled). Same rules as Windows'
   GetPrivateProfileString / WritePrivateProfileString: names ignore case, a written key keeps its place. */
void plat_ini_get(const char *path, const char *sec, const char *key, const char *def, char *out, size_t n);
int plat_ini_set(const char *path, const char *sec, const char *key, const char *val);

/* text */
int plat_stricmp(const char *a, const char *b);
int plat_strnicmp(const char *a, const char *b, size_t n);
