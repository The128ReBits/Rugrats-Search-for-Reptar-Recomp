/* plat.h on the Windows API: the calls the core made directly before 2026-12-13. */
#include "plat.h"
#ifdef PLAT_WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint64_t plat_ticks(void) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return (uint64_t)t.QuadPart; }
uint64_t plat_tick_freq(void) {
    static LARGE_INTEGER f;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    return (uint64_t)f.QuadPart;
}
uint32_t plat_ms(void) { return GetTickCount(); }
void plat_sleep_ms(unsigned ms) { Sleep(ms); }

int plat_cpu_count(void) { SYSTEM_INFO si; GetSystemInfo(&si); return (int)si.dwNumberOfProcessors; }

typedef struct { int (*fn)(void *); void *arg; } Start;
static DWORD WINAPI thread_main(LPVOID p) {
    Start s = *(Start *)p;
    free(p);
    s.fn(s.arg);
    return 0;
}
int plat_thread_start(int (*fn)(void *), void *arg, int low_priority) {
    Start *s = malloc(sizeof *s);
    if (!s) return 0;
    s->fn = fn; s->arg = arg;
    HANDLE t = CreateThread(NULL, 0, thread_main, s, 0, NULL);
    if (!t) { free(s); return 0; }
    if (low_priority) SetThreadPriority(t, THREAD_PRIORITY_BELOW_NORMAL);
    CloseHandle(t);
    return 1;
}
void plat_lock(plat_mutex *m) { AcquireSRWLockExclusive((PSRWLOCK)m); }
void plat_unlock(plat_mutex *m) { ReleaseSRWLockExclusive((PSRWLOCK)m); }
void plat_cond_wait(plat_cond *c, plat_mutex *m) { SleepConditionVariableSRW((PCONDITION_VARIABLE)c, (PSRWLOCK)m, INFINITE, 0); }
void plat_cond_broadcast(plat_cond *c) { WakeAllConditionVariable((PCONDITION_VARIABLE)c); }

int plat_exists(const char *path) { return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES; }
int plat_is_dir(const char *path) {
    DWORD a = GetFileAttributesA(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
int plat_mkdir(const char *path) { return CreateDirectoryA(path, NULL) || GetLastError() == ERROR_ALREADY_EXISTS; }
int plat_replace_file(const char *from, const char *to) { return MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING) != 0; }

int plat_list_dir(const char *dir, int (*fn)(const char *name, int is_dir, void *ud), void *ud) {
    char pat[1200];
    snprintf(pat, sizeof pat, "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return -1;
    int n = 0;
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        n++;
        if (!fn(fd.cFileName, (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0, ud)) break;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return n;
}

static char app_dir[1024];
const char *plat_app_dir(void) {
    if (!app_dir[0]) {
        GetModuleFileNameA(NULL, app_dir, sizeof app_dir);
        char *s = strrchr(app_dir, '\\');
        if (s) *s = 0;
    }
    return app_dir;
}
void plat_set_app_dir(const char *dir) { snprintf(app_dir, sizeof app_dir, "%s", dir); }

void plat_ini_get(const char *path, const char *sec, const char *key, const char *def, char *out, size_t n) {
    GetPrivateProfileStringA(sec, key, def, out, (DWORD)n, path);
}
int plat_ini_set(const char *path, const char *sec, const char *key, const char *val) {
    return WritePrivateProfileStringA(sec, key, val, path) != 0;
}

int plat_stricmp(const char *a, const char *b) { return _stricmp(a, b); }
int plat_strnicmp(const char *a, const char *b, size_t n) { return _strnicmp(a, b, n); }
#endif
