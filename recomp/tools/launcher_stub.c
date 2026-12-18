/* RugratsLauncher.exe: double-click start for the release bundle (no console window, unlike Launcher.bat).
   It only starts the bundled Python with the launcher window: python\pythonw.exe -I recomp\launcher.py [args],
   both next to this exe. Built by recomp/tools/make_bundle.py with the bundled clang (icon drawn there too); never
   committed as an exe. RUGRATS_STUB_WAIT=1 waits for the launcher and returns its exit code (bundle self-test).
   For RecompLauncher (recomplauncher.json), which starts this exe for both:
     --prepare ...      the setup step: python\python.exe (console build, no window) with this exe's stdout/stderr
                        handed on, so the launcher reads its progress lines; waits and returns its exit code.
     --play --dir=DIR   starts DIR\Rugrats.exe (the game the setup step built) with any further arguments, waits and
                        returns its exit code. 2 = no game built in DIR yet. */
#include <windows.h>
#include <shellapi.h>
#include <wchar.h>

static void fail(const wchar_t *msg) {
    MessageBoxW(NULL, msg, L"Rugrats: Search for Reptar", MB_OK | MB_ICONERROR);
}

static int exists(const wchar_t *p) {
    DWORD a = GetFileAttributesW(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static DWORD run_wait(const wchar_t *exe, wchar_t *cmd, const wchar_t *cwd, int pipes) {
    STARTUPINFOW si = { sizeof si };
    PROCESS_INFORMATION pi;
    if (pipes) {   /* hand on the handles we were given (a pipe from RecompLauncher) */
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
        si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    }
    if (!CreateProcessW(exe, cmd, NULL, NULL, pipes, pipes ? CREATE_NO_WINDOW : 0, NULL, cwd, &si, &pi))
        return (DWORD)-1;
    DWORD code = 1;
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code;
}

/* appends one argument to cmd with the quoting CommandLineToArgvW undoes */
static void add_arg(wchar_t *cmd, size_t cap, const wchar_t *a) {
    size_t n = wcslen(cmd);
    if (n + 2 * wcslen(a) + 4 >= cap) return;
    cmd[n++] = L' ';
    cmd[n++] = L'"';
    for (const wchar_t *p = a;; p++) {
        size_t bs = 0;
        while (*p == L'\\') { bs++; p++; }
        if (!*p) { while (bs--) { cmd[n++] = L'\\'; cmd[n++] = L'\\'; } break; }
        if (*p == L'"') { bs = bs * 2 + 1; }
        while (bs--) cmd[n++] = L'\\';
        cmd[n++] = *p;
    }
    cmd[n++] = L'"';
    cmd[n] = 0;
}

static int play(int argc, wchar_t **argv) {
    static wchar_t game[32768], exe[32768], cmd[32768];
    for (int i = 1; i < argc; i++)
        if (!wcsncmp(argv[i], L"--dir=", 6)) wcsncpy(game, argv[i] + 6, 32767);
    size_t n = wcslen(game);
    while (n && (game[n - 1] == L'\\' || game[n - 1] == L'/')) game[--n] = 0;
    swprintf(exe, 32768, L"%ls\\Rugrats.exe", game);
    if (!n || !exists(exe)) {
        wchar_t w[4];
        if (!GetEnvironmentVariableW(L"RECOMPLAUNCHER", w, 4))
            fail(L"The game has not been built yet (no Rugrats.exe in the --dir folder).");
        return 2;
    }
    swprintf(cmd, 32768, L"\"%ls\"", exe);
    for (int i = 1; i < argc; i++)
        if (wcscmp(argv[i], L"--play") && wcsncmp(argv[i], L"--dir=", 6)) add_arg(cmd, 32768, argv[i]);
    DWORD code = run_wait(exe, cmd, game, 0);
    if (code == (DWORD)-1) { fail(L"Could not start Rugrats.exe."); return 1; }
    return (int)code;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, LPWSTR args, int show) {
    (void)inst; (void)prev; (void)show;
    static wchar_t dir[32768], py[32768], script[32768], cmd[32768];
    DWORD n = GetModuleFileNameW(NULL, dir, 32768);
    if (n == 0 || n >= 32768) { fail(L"Could not find the program's own folder."); return 1; }
    wchar_t *slash = wcsrchr(dir, L'\\');
    if (!slash) { fail(L"Could not find the program's own folder."); return 1; }
    *slash = 0;
    int argc = 0, prep = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; argv && i < argc; i++) {
        if (!wcscmp(argv[i], L"--play")) return play(argc, argv);
        if (!wcscmp(argv[i], L"--prepare")) prep = 1;
    }
    swprintf(py, 32768, L"%ls\\python\\%ls", dir, prep ? L"python.exe" : L"pythonw.exe");
    swprintf(script, 32768, L"%ls\\recomp\\launcher.py", dir);
    if (!exists(py) || !exists(script)) {
        fail(L"The python and recomp folders were not found next to RugratsLauncher.exe.\n\n"
             L"Extract the whole zip into a folder first (right-click > Extract All), then start "
             L"RugratsLauncher.exe from there.");
        return 1;
    }
    swprintf(cmd, 32768, L"\"%ls\" -I \"%ls\"%ls%ls", py, script, args && *args ? L" " : L"", args ? args : L"");
    if (prep) {   /* setup step: progress lines go to whoever started us; no window, no message boxes */
        DWORD code = run_wait(py, cmd, dir, 1);
        return code == (DWORD)-1 ? 1 : (int)code;
    }
    STARTUPINFOW si = { sizeof si };
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(py, cmd, NULL, NULL, FALSE, 0, NULL, dir, &si, &pi)) {
        fail(L"Could not start the bundled Python (python\\pythonw.exe).");
        return 1;
    }
    DWORD code = 0;
    wchar_t w[8];
    if (GetEnvironmentVariableW(L"RUGRATS_STUB_WAIT", w, 8) && w[0] == L'1') {
        WaitForSingleObject(pi.hProcess, INFINITE);
        GetExitCodeProcess(pi.hProcess, &code);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (int)code;
}
