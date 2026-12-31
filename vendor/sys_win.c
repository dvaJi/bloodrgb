// sys_win.c - Windows system info + process helpers for bloodrgb. Owner: IO workstream (symbols sys_*).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winreg.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

typedef struct {
    char *p;
    size_t len, cap;
} Sb;

static void sb_reserve(Sb *s, size_t extra) {
    if (s->len + extra + 1 <= s->cap) return;
    size_t nc = s->cap ? s->cap * 2 : 1024;
    while (nc < s->len + extra + 1) nc *= 2;
    char *np = (char *)realloc(s->p, nc);
    if (!np) return;
    s->p = np;
    s->cap = nc;
}

static void sb_putc(Sb *s, char c) {
    sb_reserve(s, 1);
    if (s->len + 1 >= s->cap) return;
    s->p[s->len++] = c;
    s->p[s->len] = 0;
}

static void sb_puts(Sb *s, const char *t) {
    size_t n = strlen(t);
    sb_reserve(s, n);
    if (s->len + n >= s->cap) return;
    memcpy(s->p + s->len, t, n);
    s->len += n;
    s->p[s->len] = 0;
}

static void sb_putjson(Sb *s, const char *t) {
    sb_putc(s, '"');
    for (const unsigned char *p = (const unsigned char *)t; *p; p++) {
        switch (*p) {
            case '"': sb_puts(s, "\\\""); break;
            case '\\': sb_puts(s, "\\\\"); break;
            case '\n': sb_puts(s, "\\n"); break;
            case '\r': sb_puts(s, "\\r"); break;
            case '\t': sb_puts(s, "\\t"); break;
            default:
                if (*p < 0x20) {
                    char tmp[8];
                    snprintf(tmp, sizeof tmp, "\\u%04x", (unsigned)*p);
                    sb_puts(s, tmp);
                } else {
                    sb_putc(s, (char)*p);
                }
        }
    }
    sb_putc(s, '"');
}

static void trim_inplace(char *s) {
    char *p = s;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) {
        s[--n] = 0;
    }
}

static void wide_to_utf8(const wchar_t *w, char *out, size_t cap) {
    if (cap == 0) return;
    out[0] = 0;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
}

static int32_t sb_finish(Sb *s, char *out, size_t cap) {
    if (!s->p) return -3;
    int32_t len = (int32_t)s->len;
    if (s->len + 1 > cap) {
        free(s->p);
        return -(len + 1);
    }
    memcpy(out, s->p, s->len + 1);
    free(s->p);
    return len;
}

// OS version via ntdll!RtlGetVersion (no manifest-dependent GetVersionEx).
typedef struct {
    ULONG dwOSVersionInfoSize;
    ULONG dwMajorVersion;
    ULONG dwMinorVersion;
    ULONG dwBuildNumber;
    ULONG dwPlatformId;
    WCHAR szCSDVersion[128];
} SysOsVersionInfoW;

typedef LONG (WINAPI *SysRtlGetVersionFn)(SysOsVersionInfoW *);

static void os_version_str(char *out, size_t cap) {
    if (cap == 0) return;
    snprintf(out, cap, "0.0.0");
    HMODULE nt = GetModuleHandleA("ntdll.dll");
    if (!nt) return;
    SysRtlGetVersionFn fn = (SysRtlGetVersionFn)(void *)GetProcAddress(nt, "RtlGetVersion");
    if (!fn) return;
    SysOsVersionInfoW vi;
    memset(&vi, 0, sizeof vi);
    vi.dwOSVersionInfoSize = sizeof vi;
    if (fn(&vi) == 0) {
        snprintf(out, cap, "%lu.%lu.%lu",
                 (unsigned long)vi.dwMajorVersion,
                 (unsigned long)vi.dwMinorVersion,
                 (unsigned long)vi.dwBuildNumber);
    }
}

// JSON {os_version, computer_name, cpu_name, ram_mb, user_name?}. Returns bytes written
// (excluding trailing NUL), or -(needed) when the buffer is too small, negative on error.
int32_t sys_info_json(char *out, size_t cap) {
    if (!out || cap == 0) return -1;
    Sb s = {0};

    char osver[64];
    os_version_str(osver, sizeof osver);

    char computername[256] = "";
    DWORD csz = sizeof computername;
    if (!GetComputerNameExA(ComputerNameDnsHostname, computername, &csz)) {
        csz = sizeof computername;
        if (!GetComputerNameA(computername, &csz)) computername[0] = 0;
    }
    computername[sizeof computername - 1] = 0;
    trim_inplace(computername);

    char cpu[512] = "";
    HKEY k;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                      0, KEY_READ, &k) == ERROR_SUCCESS) {
        DWORD type = 0;
        DWORD sz = sizeof cpu;
        if (RegQueryValueExA(k, "ProcessorNameString", NULL, &type, (LPBYTE)cpu, &sz) == ERROR_SUCCESS
            && (type == REG_SZ || type == REG_EXPAND_SZ)) {
            cpu[sizeof cpu - 1] = 0;
            trim_inplace(cpu);
        } else {
            cpu[0] = 0;
        }
        RegCloseKey(k);
    }

    unsigned long long ram_mb = 0;
    MEMORYSTATUSEX ms;
    memset(&ms, 0, sizeof ms);
    ms.dwLength = sizeof ms;
    if (GlobalMemoryStatusEx(&ms)) {
        ram_mb = (unsigned long long)(ms.ullTotalPhys / (1024ull * 1024ull));
    }

    char user[256] = "";
    DWORD usz = sizeof user;
    if (!GetUserNameA(user, &usz)) user[0] = 0;
    user[sizeof user - 1] = 0;
    trim_inplace(user);

    sb_puts(&s, "{\"os_version\":");
    sb_putjson(&s, osver);
    sb_puts(&s, ",\"computer_name\":");
    sb_putjson(&s, computername);
    sb_puts(&s, ",\"cpu_name\":");
    sb_putjson(&s, cpu);
    char num[64];
    snprintf(num, sizeof num, ",\"ram_mb\":%llu", ram_mb);
    sb_puts(&s, num);
    if (user[0]) {
        sb_puts(&s, ",\"user_name\":");
        sb_putjson(&s, user);
    }
    sb_puts(&s, "}");

    return sb_finish(&s, out, cap);
}

static int exe_matches(const char *exe, const char *want) {
    if (!exe || !want || !*want) return 0;
    if (lstrcmpiA(exe, want) == 0) return 1;
    // Accept "foo" for "foo.exe".
    size_t wl = strlen(want);
    if (wl > 0 && want[wl - 1] != '.' && wl + 4 < 512) {
        char buf[512];
        memcpy(buf, want, wl);
        memcpy(buf + wl, ".exe", 5);
        if (lstrcmpiA(exe, buf) == 0) return 1;
    }
    return 0;
}

// JSON array of unique running process exe names (e.g. ["System","explorer.exe",...]).
// Returns bytes written (excluding trailing NUL), or -(needed), negative on error.
int32_t sys_process_names_json(char *out, size_t cap) {
    if (!out || cap == 0) return -1;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return -2;

    Sb s = {0};
    sb_puts(&s, "[");
    int first = 1;
    char **seen = NULL;
    size_t nseen = 0, cseen = 0;

    PROCESSENTRY32W pe;
    memset(&pe, 0, sizeof pe);
    pe.dwSize = sizeof pe;
    if (Process32FirstW(snap, &pe)) {
        do {
            char exe[512];
            wide_to_utf8(pe.szExeFile, exe, sizeof exe);
            if (!exe[0]) continue;
            int dup = 0;
            for (size_t i = 0; i < nseen; i++) {
                if (lstrcmpiA(seen[i], exe) == 0) { dup = 1; break; }
            }
            if (dup) continue;
            if (nseen == cseen) {
                size_t nc = cseen ? cseen * 2 : 32;
                char **nv = (char **)realloc(seen, nc * sizeof(char *));
                if (!nv) continue;
                seen = nv;
                cseen = nc;
            }
            size_t l = strlen(exe);
            char *cp = (char *)malloc(l + 1);
            if (!cp) continue;
            memcpy(cp, exe, l + 1);
            seen[nseen++] = cp;

            if (!first) sb_putc(&s, ',');
            first = 0;
            sb_putjson(&s, exe);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    sb_puts(&s, "]");

    for (size_t i = 0; i < nseen; i++) free(seen[i]);
    free(seen);

    return sb_finish(&s, out, cap);
}

// 1 when any process with exe name `name` (case-insensitive, ".exe" optional) is running,
// 0 otherwise. Never terminates anything.
int32_t sys_process_running(const char *name) {
    if (!name || !*name) return 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;

    int32_t found = 0;
    PROCESSENTRY32W pe;
    memset(&pe, 0, sizeof pe);
    pe.dwSize = sizeof pe;
    if (Process32FirstW(snap, &pe)) {
        do {
            char exe[512];
            wide_to_utf8(pe.szExeFile, exe, sizeof exe);
            if (exe_matches(exe, name)) {
                found = 1;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

// Terminates every process whose exe name matches `name` (SignalRGB ConflictingProcesses).
// Skips the current process, PID 0 and PID 4. Returns the number terminated (>= 0),
// or -1 when the snapshot could not be taken.
int32_t sys_kill_processes(const char *name) {
    if (!name || !*name) return 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return -1;

    DWORD self = GetCurrentProcessId();
    int32_t killed = 0;
    PROCESSENTRY32W pe;
    memset(&pe, 0, sizeof pe);
    pe.dwSize = sizeof pe;
    if (Process32FirstW(snap, &pe)) {
        do {
            char exe[512];
            wide_to_utf8(pe.szExeFile, exe, sizeof exe);
            if (!exe_matches(exe, name)) continue;
            if (pe.th32ProcessID == 0 || pe.th32ProcessID == 4 || pe.th32ProcessID == self) continue;
            HANDLE ph = OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
            if (!ph) continue;
            if (TerminateProcess(ph, 1)) killed++;
            CloseHandle(ph);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return killed;
}
