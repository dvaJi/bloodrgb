// app_win.c - bloodrgb as a Windows desktop program (prefix app_*): console output for
// CLI commands, "start with Windows", one running window per user, and program paths.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#define COBJMACROS
#include <windows.h>
#include <shobjidl.h>
#include <shellapi.h>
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

// ---- reading settings ---------------------------------------------------------

// Writes `w` as UTF-8 with tabs and line breaks as spaces; the bytes written or -1.
static int app_reg_text(const wchar_t *w, uint8_t *out, int cap) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, (char *)out, cap, NULL, NULL);
    if (n <= 0) return -1;
    for (int i = 0; i < n - 1; i++) if (out[i] < 32) out[i] = ' ';
    return n - 1;
}

// Lists a key under the current user, one line each: "K<tab>subkey", then
// "V<tab>name<tab>value" for text, numbers and the colors Qt programs keep as
// "@Variant(...)", written as "#rrggbb". Other values, and what no longer fits, are left
// out. Returns the bytes written, or -1 when the key cannot be read.
int32_t app_reg_list(const char *key, uint8_t *out, size_t cap) {
    wchar_t path[1024], name[1024];
    HKEY h;
    if (!key || !out || cap > INT32_MAX || !MultiByteToWideChar(CP_UTF8, 0, key, -1, path, 1024)) return -1;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, path, 0, KEY_READ, &h) != ERROR_SUCCESS) return -1;
    int end = (int)cap, at = 0;
    for (DWORD i = 0;; i++) {
        DWORD n = 1024;
        LSTATUS rc = RegEnumKeyExW(h, i, name, &n, NULL, NULL, NULL, NULL);
        if (rc == ERROR_NO_MORE_ITEMS) break;
        if (rc != ERROR_SUCCESS) continue;
        if (end - at < 8) break;
        int w = app_reg_text(name, out + at + 2, end - at - 3);
        if (w < 0) continue;
        out[at] = 'K'; out[at + 1] = '\t'; out[at + 2 + w] = '\n';
        at += w + 3;
    }
    DWORD most = 0;
    (void)RegQueryInfoKeyW(h, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &most, NULL, NULL);
    if (most > 4u * 1024u * 1024u) most = 4u * 1024u * 1024u;
    BYTE *data = (BYTE *)calloc(1, (size_t)most + 4);
    for (DWORD i = 0; data; i++) {
        DWORD n = 1024, type = 0, bytes = most;
        LSTATUS rc = RegEnumValueW(h, i, name, &n, NULL, &type, data, &bytes);
        if (rc == ERROR_NO_MORE_ITEMS) break;
        if (rc != ERROR_SUCCESS) continue;
        wchar_t text[32];
        const wchar_t *value = text;
        const wchar_t *d = (const wchar_t *)(void *)data;
        if (type == REG_SZ || type == REG_EXPAND_SZ) {
            memset(data + bytes, 0, 4);
            value = d;
        } else if (type == REG_DWORD && bytes == 4) {
            _snwprintf_s(text, 32, _TRUNCATE, L"%lu", *(const DWORD *)(const void *)data);
        } else if (type == REG_BINARY && bytes == 50 && !wmemcmp(d, L"@Variant(\0\0\0C\1", 14)) {
            // A QColor: kind 1 is RGB, then 16 bits each of alpha, red, green and blue.
            _snwprintf_s(text, 32, _TRUNCATE, L"#%02x%02x%02x", d[16] & 255, d[18] & 255, d[20] & 255);
        } else continue;
        if (end - at < 8) break;
        int a = app_reg_text(name, out + at + 2, end - at - 4);
        if (a < 0) continue;
        int b = app_reg_text(value, out + at + 3 + a, end - at - 4 - a);
        if (b < 0) continue;
        out[at] = 'V'; out[at + 1] = '\t'; out[at + 2 + a] = '\t'; out[at + 3 + a + b] = '\n';
        at += a + b + 4;
    }
    free(data);
    RegCloseKey(h);
    return at;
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

// Before the window opens: smooth text in gray instead of ClearType, whose copies of every
// letter take 32 MB. BLOOD_UI_CLEARTYPE=1 brings it back.
void app_light_text(void) {
    if (GetEnvironmentVariableW(L"BLOOD_UI_CLEARTYPE", NULL, 0) == 0)
        SetEnvironmentVariableW(L"BLOOD_UI_CLEARTYPE", L"0");
}

// Gives Windows back the memory that is not in use. What is needed again comes back by itself.
void app_trim(void) {
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
}

// The window is closed while bloodrgb is in the tray. These put the next one where it was.
static WINDOWPLACEMENT g_place;
static int g_placed = 0, g_zoomed = 0;

static BOOL CALLBACK app_is_window(HWND h, LPARAM out) {
    DWORD pid = 0;
    wchar_t name[32];
    GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId() || !GetClassNameW(h, name, 32) || wcscmp(name, L"BloodUiWindowClass")) return TRUE;
    *(HWND *)out = h;
    return FALSE;
}

static HWND app_window(void) {
    HWND h = NULL;
    EnumWindows(app_is_window, (LPARAM)&h);
    return h;
}

// How much of the window there is to see: 0 minimized, 1 behind or beside another program's
// window, 2 in use.
int32_t app_window_seen(void) {
    static HWND h = NULL;
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    if (pid == GetCurrentProcessId()) return 2;
    if (!h || !IsWindow(h)) h = app_window();
    return h && IsIconic(h) ? 0 : 1;
}

void app_place_keep(void) {
    HWND h = app_window();
    g_place.length = sizeof g_place;
    g_placed = h && GetWindowPlacement(h, &g_place);
    if (g_placed) g_zoomed = IsZoomed(h) || (g_place.flags & WPF_RESTORETOMAXIMIZED);
}

// 1 when the new window should stay hidden until app_place_back has moved it.
int32_t app_place_kept(void) { return g_placed; }

void app_place_back(void) {
    HWND h = app_window();
    if (!h || !g_placed) return;
    g_place.flags = 0;
    g_place.showCmd = SW_HIDE;
    SetWindowPlacement(h, &g_place);
}

// Once it is visible: in front, and maximized when it was.
void app_place_show(void) {
    HWND h = app_window();
    if (!h) return;
    if (g_placed && g_zoomed) ShowWindow(h, SW_MAXIMIZE);
    SetForegroundWindow(h);
}

void app_error(const char *text) {
    wchar_t w[512];
    if (text && MultiByteToWideChar(CP_UTF8, 0, text, -1, w, 512))
        MessageBoxW(NULL, w, L"bloodrgb", MB_OK | MB_ICONERROR);
}

// ---- choosing a folder or file ------------------------------------------------
// The dialog runs on its own thread, so lighting keeps playing while it is open. One at
// a time; the thread that opened it is woken when it closes and reads the answer.

static const CLSID kFileOpenDialog = {0xdc1c5a9c, 0xe88a, 0x4dde, {0xa5, 0xa1, 0x60, 0xf8, 0x2a, 0x20, 0xae, 0xf7}};
static const IID kIFileOpenDialog = {0xd57c7288, 0xd4ad, 0x4768, {0xbe, 0x02, 0x9d, 0x96, 0x95, 0x32, 0xd9, 0x60}};

enum { PICK_IDLE = 0, PICK_OPEN = 1, PICK_DONE = 2 };
static volatile LONG g_pick = PICK_IDLE;
static HWND g_pick_owner = NULL;
static DWORD g_pick_thread = 0;
static wchar_t g_pick_title[128], g_pick_kind[64], g_pick_spec[64];
static wchar_t g_picked[APP_PATH_CAP];

static DWORD WINAPI app_pick_run(LPVOID arg) {
    (void)arg;
    HRESULT com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    IFileOpenDialog *d = NULL;
    if (SUCCEEDED(CoCreateInstance(&kFileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &kIFileOpenDialog, (void **)&d))) {
        DWORD opts = 0;
        IFileOpenDialog_GetOptions(d, &opts);
        opts |= FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST;
        if (g_pick_spec[0]) {
            COMDLG_FILTERSPEC kind = {g_pick_kind, g_pick_spec};
            IFileOpenDialog_SetFileTypes(d, 1, &kind);
            opts |= FOS_FILEMUSTEXIST;
        } else {
            opts |= FOS_PICKFOLDERS;
        }
        IFileOpenDialog_SetOptions(d, opts);
        IFileOpenDialog_SetTitle(d, g_pick_title);
        IShellItem *item = NULL;
        if (SUCCEEDED(IFileOpenDialog_Show(d, g_pick_owner)) && SUCCEEDED(IFileOpenDialog_GetResult(d, &item))) {
            wchar_t *path = NULL;
            if (SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &path))) {
                if (wcslen(path) < APP_PATH_CAP) wcscpy_s(g_picked, APP_PATH_CAP, path);
                CoTaskMemFree(path);
            }
            IShellItem_Release(item);
        }
        IFileOpenDialog_Release(d);
    }
    if (SUCCEEDED(com)) CoUninitialize();
    InterlockedExchange(&g_pick, PICK_DONE);
    PostThreadMessageW(g_pick_thread, WM_NULL, 0, 0);
    return 0;
}

// Opens the dialog over this thread's active window: a folder dialog when `spec` is
// empty, else a file dialog for `kind` files matching `spec` ("*.json"). Returns 0 when
// one is already open or it could not start.
int32_t app_pick_start(const char *title, const char *kind, const char *spec) {
    if (InterlockedCompareExchange(&g_pick, PICK_OPEN, PICK_IDLE) != PICK_IDLE) return 0;
    g_picked[0] = 0;
    g_pick_owner = GetActiveWindow();
    g_pick_thread = GetCurrentThreadId();
    HANDLE t = NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, title ? title : "", -1, g_pick_title, 128)
        && MultiByteToWideChar(CP_UTF8, 0, kind ? kind : "", -1, g_pick_kind, 64)
        && MultiByteToWideChar(CP_UTF8, 0, spec ? spec : "", -1, g_pick_spec, 64))
        t = CreateThread(NULL, 0, app_pick_run, NULL, 0, NULL);
    if (!t) {
        InterlockedExchange(&g_pick, PICK_IDLE);
        return 0;
    }
    CloseHandle(t);
    return 1;
}

// -1 while nothing was answered; then once the chosen path's byte length, 0 when cancelled.
int32_t app_pick_poll(uint8_t *out, size_t cap) {
    if (InterlockedCompareExchange(&g_pick, PICK_DONE, PICK_DONE) != PICK_DONE) return -1;
    int32_t n = g_picked[0] ? app_to_utf8(g_picked, out, cap) : 0;
    InterlockedExchange(&g_pick, PICK_IDLE);
    return n < 0 ? 0 : n;
}

// ---------------------------------------------------------------- unfinished starts

static wchar_t g_guard_path[APP_PATH_CAP];
static int g_guard_armed;
static SRWLOCK g_guard_lock = SRWLOCK_INIT;

static int app_guard_read(void) {
    char c = '0';
    DWORD n = 0;
    HANDLE f = CreateFileW(g_guard_path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    if (!ReadFile(f, &c, 1, &n, NULL) || n != 1) c = '0';
    CloseHandle(f);
    return c >= '0' && c <= '9' ? c - '0' : 0;
}

// Written through to the disk: the next thing to happen may be a frozen computer.
static int app_guard_write(int count) {
    char c = (char)('0' + (count > 9 ? 9 : count));
    DWORD n = 0;
    HANDLE f = CreateFileW(g_guard_path, GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, FILE_FLAG_WRITE_THROUGH, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    int ok = WriteFile(f, &c, 1, &n, NULL) && n == 1 && FlushFileBuffers(f);
    CloseHandle(f);
    return ok;
}

// This start went well: nothing to count. Does nothing while hardware is off.
int32_t app_guard_end(void) {
    AcquireSRWLockExclusive(&g_guard_lock);
    int ok = g_guard_armed ? app_guard_write(0) : 1;
    g_guard_armed = 0;
    ReleaseSRWLockExclusive(&g_guard_lock);
    return ok;
}

static DWORD WINAPI app_guard_wait(LPVOID ms) {
    Sleep((DWORD)(uintptr_t)ms);
    app_guard_end();
    return 0;
}

int32_t app_guard_retry(int32_t settle_ms) {
    if (!g_guard_path[0]) return 0;
    AcquireSRWLockExclusive(&g_guard_lock);
    g_guard_armed = 1;
    ReleaseSRWLockExclusive(&g_guard_lock);
    HANDLE t = CreateThread(NULL, 0, app_guard_wait, (LPVOID)(uintptr_t)(uint32_t)settle_ms, 0, NULL);
    if (t) CloseHandle(t);
    return t != NULL;
}

// Returns 1 when `limit` starts in a row ended early, so this one must leave hardware
// alone; otherwise counts this one until `settle_ms` passed or app_guard_end.
int32_t app_guard_begin(const char *path, int32_t limit, int32_t settle_ms) {
    if (!path || !MultiByteToWideChar(CP_UTF8, 0, path, -1, g_guard_path, APP_PATH_CAP)) {
        g_guard_path[0] = 0;
        return 0;
    }
    g_guard_armed = 0;
    // The settings folder does not exist on the first start.
    wchar_t *cut = NULL;
    for (wchar_t *p = g_guard_path; *p; p++) if (*p == L'\\' || *p == L'/') cut = p;
    if (cut) {
        wchar_t sep = *cut;
        *cut = 0;
        CreateDirectoryW(g_guard_path, NULL);
        *cut = sep;
    }
    int before = app_guard_read();
    if (before >= limit) return 1;
    app_guard_write(before + 1);
    app_guard_retry(settle_ms);
    return 0;
}

// Opens a web page in the user's browser. Only https, so nothing else can be started.
int32_t app_open_url(const char *url) {
    wchar_t w[APP_PATH_CAP];
    if (!url || strncmp(url, "https://", 8) != 0 || !MultiByteToWideChar(CP_UTF8, 0, url, -1, w, APP_PATH_CAP)) return 0;
    return (INT_PTR)ShellExecuteW(NULL, L"open", w, NULL, NULL, SW_SHOWNORMAL) > 32;
}
