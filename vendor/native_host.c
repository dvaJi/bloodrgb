// native_host.c - loads native Blood plugins (cdylib DLLs) and calls their exported ABI.
// Native plugin ABI (C):
//   uint32_t bloodrgb_native_abi(void);
//   int32_t  bloodrgb_native_info(char *out, size_t cap);            // JSON descriptor, returns length
//   int32_t  bloodrgb_native_validate(int32_t iface, int32_t usage, int32_t usage_page);
//   uint64_t bloodrgb_native_open(const uint8_t *path, size_t len);  // device path bytes, returns handle
//   int32_t  bloodrgb_native_render(uint64_t handle, const uint8_t *rgb, size_t len, int32_t w, int32_t h);
//   int32_t  bloodrgb_native_shutdown(uint64_t handle);
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct NativeApi {
    HMODULE mod;
    uint32_t (*abi)(void);
    int32_t (*info)(char *out, size_t cap);
    int32_t (*validate)(int32_t iface, int32_t usage, int32_t usage_page);
    uint64_t (*open)(const uint8_t *path, size_t len);
    int32_t (*render)(uint64_t handle, const uint8_t *rgb, size_t len, int32_t w, int32_t hgt);
    int32_t (*shutdown)(uint64_t handle);
    // Playback (nat_play_*): one worker does everything, so a slow device never holds up
    // the caller and the plugin always hears from the same thread.
    HANDLE worker, kick, idle;
    int job;
    uint64_t dev;
    uint8_t *data;
    size_t len, cap;
    int32_t w, h;
} NativeApi;

enum { NAT_QUIT, NAT_OPEN, NAT_RENDER, NAT_SHUTDOWN };

// Two devices of one plugin share its DLL, which never promised to be thread-safe.
static SRWLOCK g_nat_turn[16];

static void nat_job_now(NativeApi *a) {
    SRWLOCK *turn = &g_nat_turn[((uintptr_t)a->mod >> 16) % 16];
    AcquireSRWLockExclusive(turn);
    if (a->job == NAT_OPEN) a->dev = a->open ? a->open(a->data, a->len) : 0;
    if (a->job == NAT_RENDER && a->render) a->render(a->dev, a->data, a->len, a->w, a->h);
    if (a->job == NAT_SHUTDOWN && a->shutdown) a->shutdown(a->dev);
    ReleaseSRWLockExclusive(turn);
}

static DWORD WINAPI nat_worker(LPVOID arg) {
    NativeApi *a = (NativeApi *)arg;
    for (;;) {
        WaitForSingleObject(a->kick, INFINITE);
        if (a->job == NAT_QUIT) return 0;
        nat_job_now(a);
        SetEvent(a->idle);
    }
}

// Hands the worker a job; 0 when it is still at the last one, negative on error.
static int32_t nat_job(NativeApi *a, int job, const uint8_t *data, size_t len, int32_t w, int32_t h) {
    if (!a->worker) {
        if (!a->kick) a->kick = CreateEventW(NULL, FALSE, FALSE, NULL);
        if (!a->idle) a->idle = CreateEventW(NULL, TRUE, TRUE, NULL);
        if (a->kick && a->idle)
            a->worker = CreateThread(NULL, 8u << 20, nat_worker, a, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    }
    if (a->worker && WaitForSingleObject(a->idle, 0) != WAIT_OBJECT_0) return 0;
    if (len > a->cap) {
        uint8_t *d = (uint8_t *)realloc(a->data, len);
        if (!d) return -1;
        a->data = d;
        a->cap = len;
    }
    if (len) memcpy(a->data, data, len);
    a->len = len;
    a->w = w;
    a->h = h;
    a->job = job;
    if (!a->worker) {
        nat_job_now(a);
        return 1;
    }
    ResetEvent(a->idle);
    SetEvent(a->kick);
    return 1;
}

int64_t nat_load(const char *path) {
    if (!path || !path[0]) return 0;
    HMODULE m = LoadLibraryA(path);
    if (!m) return 0;
    NativeApi *a = (NativeApi *)calloc(1, sizeof(NativeApi));
    if (!a) {
        FreeLibrary(m);
        return 0;
    }
    a->mod = m;
    a->abi = (uint32_t (*)(void))(void *)GetProcAddress(m, "bloodrgb_native_abi");
    a->info = (int32_t (*)(char *, size_t))(void *)GetProcAddress(m, "bloodrgb_native_info");
    a->validate = (int32_t (*)(int32_t, int32_t, int32_t))(void *)GetProcAddress(m, "bloodrgb_native_validate");
    a->open = (uint64_t (*)(const uint8_t *, size_t))(void *)GetProcAddress(m, "bloodrgb_native_open");
    a->render = (int32_t (*)(uint64_t, const uint8_t *, size_t, int32_t, int32_t))(void *)GetProcAddress(m, "bloodrgb_native_render");
    a->shutdown = (int32_t (*)(uint64_t))(void *)GetProcAddress(m, "bloodrgb_native_shutdown");
    if (!a->abi || !a->info) {
        FreeLibrary(m);
        free(a);
        return 0;
    }
    if (a->abi() != 1u) {
        FreeLibrary(m);
        free(a);
        return 0;
    }
    return (int64_t)(intptr_t)a;
}

void nat_free(int64_t hh) {
    if (!hh) return;
    NativeApi *a = (NativeApi *)(intptr_t)hh;
    if (a->worker) {
        WaitForSingleObject(a->idle, INFINITE);
        a->job = NAT_QUIT;
        SetEvent(a->kick);
        WaitForSingleObject(a->worker, INFINITE);
        CloseHandle(a->worker);
    }
    if (a->kick) CloseHandle(a->kick);
    if (a->idle) CloseHandle(a->idle);
    if (a->mod) FreeLibrary(a->mod);
    free(a->data);
    free(a);
}

// Opens the device at `path` in the background.
int32_t nat_play_open(int64_t hh, const uint8_t *path, size_t len) {
    NativeApi *a = (NativeApi *)(intptr_t)hh;
    return a ? nat_job(a, NAT_OPEN, path, len, 0, 0) : -1;
}

// Shows a frame in the background: 1 taken, 0 still busy with the last one.
int32_t nat_play_render(int64_t hh, const uint8_t *rgb, size_t len, int32_t w, int32_t h) {
    NativeApi *a = (NativeApi *)(intptr_t)hh;
    return a ? nat_job(a, NAT_RENDER, rgb, len, w, h) : -1;
}

int32_t nat_play_busy(int64_t hh) {
    NativeApi *a = (NativeApi *)(intptr_t)hh;
    return a && a->worker && WaitForSingleObject(a->idle, 0) != WAIT_OBJECT_0;
}

void nat_play_wait(int64_t hh) {
    NativeApi *a = (NativeApi *)(intptr_t)hh;
    if (a && a->worker) WaitForSingleObject(a->idle, INFINITE);
}

// Lets go of the device in the background, after the frame it may be at.
int32_t nat_play_shutdown(int64_t hh) {
    nat_play_wait(hh);
    NativeApi *a = (NativeApi *)(intptr_t)hh;
    return a ? nat_job(a, NAT_SHUTDOWN, NULL, 0, 0, 0) : -1;
}

int32_t nat_info(int64_t hh, char *out, int32_t cap) {
    NativeApi *a = (NativeApi *)(intptr_t)hh;
    if (!a || !out || cap <= 0) return -1;
    return a->info(out, (size_t)cap);
}

int32_t nat_validate(int64_t hh, int32_t iface, int32_t usage, int32_t usage_page) {
    NativeApi *a = (NativeApi *)(intptr_t)hh;
    if (!a) return -1;
    if (!a->validate) return 1;
    return a->validate(iface, usage, usage_page);
}

uint64_t nat_open(int64_t hh, const uint8_t *path, size_t len) {
    NativeApi *a = (NativeApi *)(intptr_t)hh;
    if (!a || !a->open) return 0;
    return a->open(path, len);
}

int32_t nat_render(int64_t hh, uint64_t dev, const uint8_t *rgb, size_t len, int32_t w, int32_t hgt) {
    NativeApi *a = (NativeApi *)(intptr_t)hh;
    if (!a || !a->render) return -1;
    return a->render(dev, rgb, len, w, hgt);
}

int32_t nat_shutdown(int64_t hh, uint64_t dev) {
    NativeApi *a = (NativeApi *)(intptr_t)hh;
    if (!a) return -1;
    if (!a->shutdown) return 0;
    return a->shutdown(dev);
}
