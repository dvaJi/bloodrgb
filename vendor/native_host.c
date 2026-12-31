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

typedef struct NativeApi {
    HMODULE mod;
    uint32_t (*abi)(void);
    int32_t (*info)(char *out, size_t cap);
    int32_t (*validate)(int32_t iface, int32_t usage, int32_t usage_page);
    uint64_t (*open)(const uint8_t *path, size_t len);
    int32_t (*render)(uint64_t handle, const uint8_t *rgb, size_t len, int32_t w, int32_t hgt);
    int32_t (*shutdown)(uint64_t handle);
} NativeApi;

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
    if (a->mod) FreeLibrary(a->mod);
    free(a);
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
