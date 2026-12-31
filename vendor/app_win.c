// app_win.c - bloodrgb as a Windows desktop program (prefix app_*): console output for
// CLI commands, "start with Windows", one running window per user, and program paths.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define APP_PATH_CAP 4096
#define APP_ARGS L" ui --background"

static int app_handle_ok(HANDLE h) {
    // A launcher can leave handle numbers behind that mean nothing in this process.
    if (h == NULL || h == INVALID_HANDLE_VALUE) return 0;
    SetLastError(NO_ERROR);
    return GetFileType(h) != FILE_TYPE_UNKNOWN || GetLastError() == NO_ERROR;
}

// The program is linked as a windowed one, so it starts without a console. With
// `attach` its output goes to the console it was started from; otherwise (or when there
// is none) it is dropped. Attaching replaces the standard handles, so redirected ones
// are put back. Returns 1 when attached.
int32_t app_console(int32_t attach) {
    static const DWORD which[2] = { STD_OUTPUT_HANDLE, STD_ERROR_HANDLE };
    HANDLE before[2] = { GetStdHandle(which[0]), GetStdHandle(which[1]) };
    int attached = attach && AttachConsole(ATTACH_PARENT_PROCESS);
    for (int i = 0; i < 2; i++) {
        HANDLE h = before[i];
        if (!app_handle_ok(h)) {
            h = CreateFileW(attached ? L"CONOUT$" : L"NUL", GENERIC_READ | GENERIC_WRITE,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        }
        if (app_handle_ok(h)) SetStdHandle(which[i], h);
    }
    return attached ? 1 : 0;
}

static int app_exe(wchar_t *out, DWORD cap) {
    DWORD n = GetModuleFileNameW(NULL, out, cap);
    return n > 0 && n < cap;
}

static int32_t app_to_utf8(const wchar_t *w, uint8_t *out, size_t cap) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    if (n <= 0 || (size_t)n > cap) return -1;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, (char *)out, n, NULL, NULL);
    return n - 1;
}

// The folder of the running program; returns its byte length or -1.
int32_t app_exe_dir(uint8_t *out, size_t cap) {
    wchar_t path[APP_PATH_CAP];
    if (!app_exe(path, APP_PATH_CAP)) return -1;
    wchar_t *slash = wcsrchr(path, L'\\');
    if (!slash) return -1;
    *slash = 0;
    return app_to_utf8(path, out, cap);
}

// `path` made absolute against the current folder; returns its byte length or -1.
int32_t app_full_path(const char *path, uint8_t *out, size_t cap) {
    wchar_t in[APP_PATH_CAP], full[APP_PATH_CAP];
    if (!path || !MultiByteToWideChar(CP_UTF8, 0, path, -1, in, APP_PATH_CAP)) return -1;
    DWORD n = GetFullPathNameW(in, APP_PATH_CAP, full, NULL);
    if (n == 0 || n >= APP_PATH_CAP) return -1;
    return app_to_utf8(full, out, cap);
}

// ---- start with Windows -----------------------------------------------------
// `base` is the CurrentVersion key (tests pass their own). Windows keeps "disabled in
// Task Manager" apart from the Run value, in Explorer\StartupApproved\Run.

static int app_key(const char *base, const wchar_t *sub, wchar_t *out, size_t cap) {
    wchar_t w[512];
    if (!base || !MultiByteToWideChar(CP_UTF8, 0, base, -1, w, 512)) return 0;
    return _snwprintf_s(out, cap, _TRUNCATE, L"%ls\\%ls", w, sub) > 0;
}

static int app_run_value(const char *base, wchar_t *out, DWORD cap) {
    wchar_t key[640];
    DWORD bytes = cap * sizeof(wchar_t);
    if (!app_key(base, L"Run", key, 640)) return 0;
    return RegGetValueW(HKEY_CURRENT_USER, key, L"bloodrgb", RRF_RT_REG_SZ, NULL, out, &bytes) == ERROR_SUCCESS;
}

static int app_command(wchar_t *out, size_t cap) {
    wchar_t exe[APP_PATH_CAP];
    if (!app_exe(exe, APP_PATH_CAP)) return 0;
    return _snwprintf_s(out, cap, _TRUNCATE, L"\"%ls\"%ls", exe, APP_ARGS) > 0;
}

// 1 when Windows will start bloodrgb at sign-in.
int32_t app_autostart_get(const char *base) {
    wchar_t value[APP_PATH_CAP + 64], key[640];
    if (!app_run_value(base, value, APP_PATH_CAP + 64)) return 0;
    BYTE state[64];
    DWORD bytes = sizeof state;
    if (app_key(base, L"Explorer\\StartupApproved\\Run", key, 640)
        && RegGetValueW(HKEY_CURRENT_USER, key, L"bloodrgb", RRF_RT_REG_BINARY, NULL, state, &bytes) == ERROR_SUCCESS
        && bytes > 0 && (state[0] & 1u)) return 0;
    return 1;
}

// Turns starting at sign-in on or off; returns 1 when the change was stored.
int32_t app_autostart_set(const char *base, int32_t on) {
    wchar_t key[640], approved[640], value[APP_PATH_CAP + 64];
    if (!app_key(base, L"Run", key, 640) || !app_key(base, L"Explorer\\StartupApproved\\Run", approved, 640)) return 0;
    if (on) {
        if (!app_command(value, APP_PATH_CAP + 64)) return 0;
        DWORD bytes = (DWORD)((wcslen(value) + 1) * sizeof(wchar_t));
        if (RegSetKeyValueW(HKEY_CURRENT_USER, key, L"bloodrgb", REG_SZ, value, bytes) != ERROR_SUCCESS) return 0;
    } else {
        LSTATUS rc = RegDeleteKeyValueW(HKEY_CURRENT_USER, key, L"bloodrgb");
        if (rc != ERROR_SUCCESS && rc != ERROR_FILE_NOT_FOUND) return 0;
    }
    (void)RegDeleteKeyValueW(HKEY_CURRENT_USER, approved, L"bloodrgb");
    return 1;
}

// The program may have been moved since it was turned on: when the stored program is
// gone, points the entry at this one. Returns 1 when it was changed.
int32_t app_autostart_repair(const char *base) {
    wchar_t value[APP_PATH_CAP + 64], now[APP_PATH_CAP + 64], key[640];
    if (!app_run_value(base, value, APP_PATH_CAP + 64) || value[0] != L'"') return 0;
    if (!app_command(now, APP_PATH_CAP + 64) || _wcsicmp(value, now) == 0) return 0;
    wchar_t *end = wcschr(value + 1, L'"');
    if (!end) return 0;
    *end = 0;
    if (GetFileAttributesW(value + 1) != INVALID_FILE_ATTRIBUTES) return 0;
    if (!app_key(base, L"Run", key, 640)) return 0;
    DWORD bytes = (DWORD)((wcslen(now) + 1) * sizeof(wchar_t));
    return RegSetKeyValueW(HKEY_CURRENT_USER, key, L"bloodrgb", REG_SZ, now, bytes) == ERROR_SUCCESS;
}

// ---- one window per user ----------------------------------------------------

static HANDLE g_instance = NULL;

// 1 when this is the only bloodrgb window in this session. Otherwise returns 0 and,
// with `show`, asks the running one to come to the front.
int32_t app_claim(int32_t show) {
    if (g_instance) return 1;
    HANDLE m = CreateMutexW(NULL, FALSE, L"Local\\bloodrgb-window");
    DWORD err = GetLastError();
    if (m && err != ERROR_ALREADY_EXISTS) { g_instance = m; return 1; }
    if (!m && err != ERROR_ACCESS_DENIED) return 1;
    if (m) CloseHandle(m);
    if (!show) return 0;
    // The running one may still be starting, so give its tray window a moment.
    for (int i = 0; i < 30; i++) {
        HWND w = FindWindowW(L"BloodRgbTrayWnd", NULL);
        if (w) {
            DWORD pid = 0;
            GetWindowThreadProcessId(w, &pid);
            AllowSetForegroundWindow(pid);
            PostMessageW(w, RegisterWindowMessageW(L"bloodrgb.show"), 0, 0);
            break;
        }
        Sleep(100);
    }
    return 0;
}

void app_error(const char *text) {
    wchar_t w[512];
    if (text && MultiByteToWideChar(CP_UTF8, 0, text, -1, w, 512))
        MessageBoxW(NULL, w, L"bloodrgb", MB_OK | MB_ICONERROR);
}
