// Windows NVIDIA GPU identity + NVAPI I2C transport shim for bloodrgb.
//
// nvapi64.dll is loaded dynamically with LoadLibraryA + GetProcAddress
// ("nvapi_QueryInterface") so the package needs no extra import library and
// nothing links against the NVIDIA SDK. The interface ids and struct layouts
// mirror NVIDIA/nvapi's nvapi.h / nvapi_lite_common.h (2026-10):
//
//   NvAPI_Initialize             0x0150e828
//   NvAPI_EnumPhysicalGPUs       0xe5ac921f
//   NvAPI_GPU_GetFullName        0xceee8e9f
//   NvAPI_GPU_GetPCIIdentifiers  0x2ddfb66e
//   NvAPI_GPU_GetBusId           0x1be0b8e5
//   NvAPI_GPU_GetBusSlotId       0x2a0a350f
//   NvAPI_GPU_GetConnectedOutputs 0x1730bfc9
//   NvAPI_I2CRead                0x2fde12c5
//   NvAPI_I2CWrite               0xe812eb07
//   NvAPI_I2CReadEx              0x4d7b0709   (private GPU-port transport)
//   NvAPI_I2CWriteEx             0x283ac65a
//   NvAPI_GetErrorMessage        0x6c2d048c
//
// NvPhysicalGpuHandle is a pointer-sized opaque handle (NV_DECLARE_HANDLE),
// stored here as `void *`; NvAPI_ShortString is char[64]. Every NVAPI entry
// point has the __cdecl calling convention (nvapi.h: NVAPI_INTERFACE).
//
// PCI identifiers returned by NvAPI_GPU_GetPCIIdentifiers (verified live on an
// RTX 5080: pDeviceId=0x2C0210DE, pSubSystemId=0xF3381569, pRevisionId=0xA1,
// pExtDeviceId=0x2C02 for PCI\VEN_10DE&DEV_2C02&SUBSYS_F3381569&REV_A1):
//   pDeviceId    = (deviceId  << 16) | vendorId     low16 vendor 0x10DE, high16 device 0x2C02
//   pSubSystemId = (subDevice << 16) | subVendorId  low16 subvendor 0x1569, high16 subdevice 0xF338
//   pRevisionId  = revision (0xA1)
//   pExtDeviceId = external device id (0x2C02)
//
// Exports:
//   int32_t nvbus_available(void)
//   int32_t nvbus_gpu_count(void)
//   int32_t nvbus_list_json(char *out, int32_t cap)
//   int32_t nvbus_i2c_read(int32_t gpu_index, int32_t dev_addr7, const uint8_t *reg,
//                          size_t reg_len, uint8_t *out, int32_t out_len)
//   int32_t nvbus_i2c_write(int32_t gpu_index, int32_t dev_addr7, const uint8_t *reg,
//                           size_t reg_len, const uint8_t *data, int32_t data_len)
//   int32_t nvbus_i2c_read_ex(int32_t gpu_index, int32_t dev_addr7, int32_t is_ddc,
//                             uint32_t display_mask, const uint8_t *reg, size_t reg_len,
//                             uint8_t *out, int32_t out_len)
//   int32_t nvbus_i2c_write_ex(int32_t gpu_index, int32_t dev_addr7, int32_t is_ddc,
//                              uint32_t display_mask, const uint8_t *reg, size_t reg_len,
//                              const uint8_t *data, int32_t data_len)
//   int32_t nvbus_i2c_read_gpu(int32_t gpu_index, int32_t dev_addr7, const uint8_t *reg,
//                              size_t reg_len, uint8_t *out, int32_t out_len,
//                              int32_t port_id, int32_t port_set, int32_t speed_khz)
//   int32_t nvbus_i2c_write_gpu(int32_t gpu_index, int32_t dev_addr7, const uint8_t *reg,
//                               size_t reg_len, const uint8_t *data, int32_t data_len,
//                               int32_t port_id, int32_t port_set, int32_t speed_khz)
//   int32_t nvbus_gpu_identity(int32_t gpu_index, uint32_t *vendor, uint32_t *device,
//                              uint32_t *sub_vendor, uint32_t *sub_device, uint32_t *bus_id,
//                              char *name, int32_t name_cap)
//   int32_t nvbus_connected_outputs(int32_t gpu_index)
//   int32_t nvbus_selftest_json(char *out, int32_t cap)
//   int32_t nvbus_status_text(int32_t status, char *out, int32_t cap)
//
// Return encoding:
//   >= 0 : success (bytes read for nvbus_i2c_read*/0 for nvbus_i2c_write*)
//   < 0  : a raw NVAPI status code (NVAPI_OK is 0; -1 NVAPI_ERROR;
//          -5 NVAPI_INVALID_ARGUMENT; -9 NVAPI_INCOMPATIBLE_STRUCT_VERSION;
//          -104 NVAPI_NOT_SUPPORTED; ...) or one of the local sentinels below,
//          which sit outside the NVAPI status range:
//            NVBUS_ERR_ARG         -9001  null or oversized argument / bad length
//            NVBUS_ERR_GPU         -9002  gpu_index out of range
//            NVBUS_ERR_UNAVAILABLE -9003  nvapi64.dll / QueryInterface / Initialize failed
//
// JSON exports follow the mdns_* contract: bytes written excluding the trailing
// NUL on success, -(needed) when `cap` is too small, negative on bad arguments.
//
// NVAPI I2C notes (verified live against driver 32.0.16.2140, RTX 5080):
//  - NV_I2C_INFO_V3 starts with version = sizeof(NV_I2C_INFO_V3) | (3 << 16)
//    = 0x00030040 on x64; this driver accepts V3, and the V2/V1 fallback
//    layouts are only tried when the call returns NVAPI_INCOMPATIBLE_STRUCT_VERSION.
//  - i2cDevAddress is the 8-bit address: (7-bit addr << 1) with bit0 = 1 for
//    reads and bit0 = 0 for writes.
//  - The public NvAPI_I2CRead/Write entry points reject bIsDDCPort = 0 with
//    NVAPI_NOT_SUPPORTED (-104); the private NvAPI_I2CReadEx (0x4d7b0709) /
//    NvAPI_I2CWriteEx (0x283ac65a) functions (3rd arg = reserved uint32*) are
//    the private entry points used by third-party NVIDIA I2C tooling such as
//    Precision X1 to reach the GPU communication port on the live driver
//    (verified reading GPU I2C 0x25 on an RTX 5080).
//    Ex uses i2cDevAddress = addr7 << 1 (no R/W bit, matching SignalRGB /
//    Precision X1), i2cSpeed = 0xffff, i2cSpeedKhz = 0 (NVAPI default), and
//    portId = 1 with bIsPortIdSet = 1 for the default GPU bus.
//  - bIsDDCPort = 1 reaches DDC/CI only when displayMask is one connected
//    output bit (NvAPI_GPU_GetConnectedOutputs, 0x900 here = outputs 0x100 and
//    0x800); displayMask 0 or a combined mask fails with NVAPI_ERROR (-1).
//  - V3/V2 require i2cSpeed = NVAPI_I2C_SPEED_DEPRECATED (0xFFFF);
//    i2cSpeedKhz is the NV_I2C_SPEED enum (0 = default, 4 = 100 kHz).
//    V1 uses i2cSpeed in kHz (33).
//  - Zero-length writes pass a valid dummy pointer with cbSize 0; the live
//    Ex driver rejects them with -5 NVAPI_INVALID_ARGUMENT (no quick writes).
//  - Zero-length reads are rejected locally (NVBUS_ERR_ARG).

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#define NVBUS_MAX_GPUS 64
#define NVBUS_SHORT_STRING_MAX 64
#define NVBUS_REG_ADDR_MAX 4
#define NVBUS_DATA_MAX 4096

#define NVBUS_ERR_ARG (-9001)
#define NVBUS_ERR_GPU (-9002)
#define NVBUS_ERR_UNAVAILABLE (-9003)
#define NVBUS_ERR_BLOCKED (-9004)

#define NVBUS_NVAPI_OK 0
#define NVBUS_NVAPI_INCOMPATIBLE_STRUCT_VERSION (-9)

#define NVBUS_I2C_SPEED_DEPRECATED 0xFFFFu
#define NVBUS_I2C_SPEED_KHZ_DEFAULT 0
#define NVBUS_I2C_SPEED_V1_KHZ 33u

// ---------------------------------------------------------------- NVAPI mirrors

// NV_I2C_INFO_V1 / V2 / V3 from nvapi.h, laid out under #pragma pack(push,8)
// exactly like the header. On x64: V1 = 48 bytes, V2 = 56, V3 = 64.
#pragma pack(push, 8)
typedef struct {
    uint32_t version;
    uint32_t displayMask;
    uint8_t bIsDDCPort;
    uint8_t i2cDevAddress;
    uint8_t *pbI2cRegAddress;
    uint32_t regAddrSize;
    uint8_t *pbData;
    uint32_t cbSize;
    uint32_t i2cSpeed;
} NvBusI2cInfoV1;

typedef struct {
    uint32_t version;
    uint32_t displayMask;
    uint8_t bIsDDCPort;
    uint8_t i2cDevAddress;
    uint8_t *pbI2cRegAddress;
    uint32_t regAddrSize;
    uint8_t *pbData;
    uint32_t cbSize;
    uint32_t i2cSpeed;
    int32_t i2cSpeedKhz;
} NvBusI2cInfoV2;

typedef struct {
    uint32_t version;
    uint32_t displayMask;
    uint8_t bIsDDCPort;
    uint8_t i2cDevAddress;
    uint8_t *pbI2cRegAddress;
    uint32_t regAddrSize;
    uint8_t *pbData;
    uint32_t cbSize;
    uint32_t i2cSpeed;
    int32_t i2cSpeedKhz;
    uint8_t portId;
    uint32_t bIsPortIdSet;
} NvBusI2cInfoV3;
#pragma pack(pop)

#define NVBUS_MAKE_VERSION(type, ver) ((uint32_t)(sizeof(type) | ((uint32_t)(ver) << 16)))
#define NVBUS_I2C_INFO_VER1 NVBUS_MAKE_VERSION(NvBusI2cInfoV1, 1)
#define NVBUS_I2C_INFO_VER2 NVBUS_MAKE_VERSION(NvBusI2cInfoV2, 2)
#define NVBUS_I2C_INFO_VER3 NVBUS_MAKE_VERSION(NvBusI2cInfoV3, 3)

#if defined(_WIN64)
// Guard against accidental layout drift from the header (0x00030040 on x64).
typedef char nvbus_i2c_v3_size_check[(sizeof(NvBusI2cInfoV3) == 64) ? 1 : -1];
typedef char nvbus_i2c_v2_size_check[(sizeof(NvBusI2cInfoV2) == 56) ? 1 : -1];
typedef char nvbus_i2c_v1_size_check[(sizeof(NvBusI2cInfoV1) == 48) ? 1 : -1];
#endif

typedef void *(__cdecl *NvBusQueryInterfaceFn)(uint32_t id);
typedef int32_t (__cdecl *NvBusInitializeFn)(void);
typedef int32_t (__cdecl *NvBusEnumPhysicalGPUsFn)(void *handles[NVBUS_MAX_GPUS], uint32_t *count);
typedef int32_t (__cdecl *NvBusGetFullNameFn)(void *gpu, char name[NVBUS_SHORT_STRING_MAX]);
typedef int32_t (__cdecl *NvBusGetPciIdentifiersFn)(void *gpu, uint32_t *deviceId,
                                                    uint32_t *subSystemId, uint32_t *revisionId,
                                                    uint32_t *extDeviceId);
typedef int32_t (__cdecl *NvBusGetU32Fn)(void *gpu, uint32_t *value);
typedef int32_t (__cdecl *NvBusI2cFn)(void *gpu, void *info);
typedef int32_t (__cdecl *NvBusI2cExFn)(void *gpu, void *info, void *reserved);
typedef int32_t (__cdecl *NvBusGetErrorMessageFn)(int32_t status,
                                                 char desc[NVBUS_SHORT_STRING_MAX]);

#define NVBUS_STATE_UNINIT 0
#define NVBUS_STATE_LOADING 1
#define NVBUS_STATE_READY 2
#define NVBUS_STATE_FAILED 3
#define NVBUS_STATE_INIT_FAILED 4

typedef struct {
    HMODULE mod;
    volatile LONG state;
    int dll_loaded;
    int query_resolved;
    int32_t init_status;
    NvBusInitializeFn initialize;
    NvBusEnumPhysicalGPUsFn enum_gpus;
    NvBusGetFullNameFn get_full_name;
    NvBusGetPciIdentifiersFn get_pci_ids;
    NvBusGetU32Fn get_bus_id;
    NvBusGetU32Fn get_bus_slot_id;
    NvBusGetU32Fn get_connected_outputs;
    NvBusI2cFn i2c_read;
    NvBusI2cFn i2c_write;
    NvBusI2cExFn i2c_read_ex;
    NvBusI2cExFn i2c_write_ex;
    NvBusGetErrorMessageFn get_error_message;
} NvBusApi;

static NvBusApi g_nvbus;

// ---------------------------------------------------------------- string builder

typedef struct {
    char *p;
    size_t len, cap;
    int oom;
} Sb;

static int sb_reserve(Sb *s, size_t extra) {
    if (s->oom) return 0;
    if (s->len + extra + 1u <= s->cap) return 1;
    size_t nc = s->cap ? s->cap * 2u : 1024u;
    while (nc < s->len + extra + 1u) {
        if (nc > ((size_t)1 << 30)) {
            s->oom = 1;
            return 0;
        }
        nc *= 2u;
    }
    char *np = (char *)realloc(s->p, nc);
    if (!np) {
        s->oom = 1;
        return 0;
    }
    s->p = np;
    s->cap = nc;
    return 1;
}

static void sb_putc(Sb *s, char c) {
    if (!sb_reserve(s, 1u)) return;
    s->p[s->len++] = c;
    s->p[s->len] = 0;
}

static void sb_puts(Sb *s, const char *t) {
    size_t n = strlen(t);
    if (!sb_reserve(s, n)) return;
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
                if (*p < 0x20u) {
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

static void sb_putu(Sb *s, unsigned v) {
    char tmp[32];
    snprintf(tmp, sizeof tmp, "%u", v);
    sb_puts(s, tmp);
}

static void sb_puti(Sb *s, int32_t v) {
    char tmp[32];
    snprintf(tmp, sizeof tmp, "%d", (int)v);
    sb_puts(s, tmp);
}

static void sb_putbool(Sb *s, int v) {
    sb_puts(s, v ? "true" : "false");
}

static int32_t sb_finish(Sb *s, char *out, int32_t cap) {
    if (s->oom || !s->p) {
        free(s->p);
        return -3;
    }
    int32_t len = (int32_t)s->len;
    if (s->len + 1u > (size_t)cap) {
        free(s->p);
        return -(len + 1);
    }
    memcpy(out, s->p, s->len + 1u);
    free(s->p);
    return len;
}

// ---------------------------------------------------------------- dynamic API

static void nvbus_load_locked(void) {
    g_nvbus.init_status = NVBUS_ERR_UNAVAILABLE;
    g_nvbus.mod = LoadLibraryA("nvapi64.dll");
    if (!g_nvbus.mod) {
        InterlockedExchange(&g_nvbus.state, NVBUS_STATE_FAILED);
        return;
    }
    g_nvbus.dll_loaded = 1;
    NvBusQueryInterfaceFn qi = (NvBusQueryInterfaceFn)GetProcAddress(g_nvbus.mod, "nvapi_QueryInterface");
    if (!qi) {
        InterlockedExchange(&g_nvbus.state, NVBUS_STATE_FAILED);
        return;
    }
    g_nvbus.query_resolved = 1;
    g_nvbus.initialize = (NvBusInitializeFn)qi(0x0150e828u);
    g_nvbus.enum_gpus = (NvBusEnumPhysicalGPUsFn)qi(0xe5ac921fu);
    g_nvbus.get_full_name = (NvBusGetFullNameFn)qi(0xceee8e9fu);
    g_nvbus.get_pci_ids = (NvBusGetPciIdentifiersFn)qi(0x2ddfb66eu);
    g_nvbus.get_bus_id = (NvBusGetU32Fn)qi(0x1be0b8e5u);
    g_nvbus.get_bus_slot_id = (NvBusGetU32Fn)qi(0x2a0a350fu);
    g_nvbus.get_connected_outputs = (NvBusGetU32Fn)qi(0x1730bfc9u);
    g_nvbus.i2c_read = (NvBusI2cFn)qi(0x2fde12c5u);
    g_nvbus.i2c_write = (NvBusI2cFn)qi(0xe812eb07u);
    g_nvbus.i2c_read_ex = (NvBusI2cExFn)qi(0x4d7b0709u);
    g_nvbus.i2c_write_ex = (NvBusI2cExFn)qi(0x283ac65au);
    g_nvbus.get_error_message = (NvBusGetErrorMessageFn)qi(0x6c2d048cu);
    if (!g_nvbus.initialize || !g_nvbus.enum_gpus || !g_nvbus.get_full_name ||
        !g_nvbus.get_pci_ids || !g_nvbus.i2c_read || !g_nvbus.i2c_write) {
        InterlockedExchange(&g_nvbus.state, NVBUS_STATE_FAILED);
        return;
    }
    g_nvbus.init_status = g_nvbus.initialize();
    if (g_nvbus.init_status != NVBUS_NVAPI_OK) {
        InterlockedExchange(&g_nvbus.state, NVBUS_STATE_INIT_FAILED);
        return;
    }
    InterlockedExchange(&g_nvbus.state, NVBUS_STATE_READY);
}

// Loads nvapi64.dll and runs NvAPI_Initialize at most once across threads.
// Returns 1 only when initialization succeeded.
static int nvbus_ensure(void) {
    for (;;) {
        LONG st = InterlockedCompareExchange(&g_nvbus.state, 0, 0);
        if (st == NVBUS_STATE_READY) return 1;
        if (st == NVBUS_STATE_FAILED || st == NVBUS_STATE_INIT_FAILED) return 0;
        if (st == NVBUS_STATE_UNINIT) {
            if (InterlockedCompareExchange(&g_nvbus.state, NVBUS_STATE_LOADING,
                                           NVBUS_STATE_UNINIT) == NVBUS_STATE_UNINIT) {
                nvbus_load_locked();
                return g_nvbus.state == NVBUS_STATE_READY;
            }
            continue;
        }
        // Another thread is loading; yield until it settles.
        Sleep(0);
    }
}

// ---------------------------------------------------------------- GPU helpers

// Resolves the physical GPU handle at `gpu_index`. Returns 0 on success with
// `*out_handle` set, or a negative local sentinel / raw NVAPI status.
static int32_t nvbus_gpu_handle(int32_t gpu_index, void **out_handle) {
    if (!out_handle) return NVBUS_ERR_ARG;
    if (!nvbus_ensure()) return NVBUS_ERR_UNAVAILABLE;
    if (gpu_index < 0) return NVBUS_ERR_GPU;
    void *handles[NVBUS_MAX_GPUS];
    uint32_t count = 0;
    int32_t st = g_nvbus.enum_gpus(handles, &count);
    if (st != NVBUS_NVAPI_OK) return st;
    if (count > NVBUS_MAX_GPUS) count = NVBUS_MAX_GPUS;
    if ((uint32_t)gpu_index >= count) return NVBUS_ERR_GPU;
    *out_handle = handles[gpu_index];
    return 0;
}

// ---------------------------------------------------------------- exports

int32_t nvbus_available(void) {
    return nvbus_ensure() ? 1 : 0;
}

int32_t nvbus_gpu_count(void) {
    if (!nvbus_ensure()) return 0;
    void *handles[NVBUS_MAX_GPUS];
    uint32_t count = 0;
    int32_t st = g_nvbus.enum_gpus(handles, &count);
    if (st != NVBUS_NVAPI_OK) return 0;
    if (count > NVBUS_MAX_GPUS) count = NVBUS_MAX_GPUS;
    return (int32_t)count;
}

int32_t nvbus_list_json(char *out, int32_t cap) {
    if (!out || cap <= 0) return -1;

    Sb s = {0};
    sb_putc(&s, '[');

    void *handles[NVBUS_MAX_GPUS];
    uint32_t count = 0;
    int ok = 0;
    if (nvbus_ensure()) {
        int32_t st = g_nvbus.enum_gpus(handles, &count);
        if (st == NVBUS_NVAPI_OK) {
            if (count > NVBUS_MAX_GPUS) count = NVBUS_MAX_GPUS;
            ok = 1;
        }
    }
    if (ok) {
        for (uint32_t i = 0; i < count; i++) {
            void *h = handles[i];
            if (i) sb_putc(&s, ',');
            sb_puts(&s, "{\"index\":");
            sb_putu(&s, i);

            char name[NVBUS_SHORT_STRING_MAX];
            memset(name, 0, sizeof name);
            if (g_nvbus.get_full_name && g_nvbus.get_full_name(h, name) == NVBUS_NVAPI_OK) {
                name[NVBUS_SHORT_STRING_MAX - 1] = 0;
            } else {
                name[0] = 0;
            }
            sb_puts(&s, ",\"name\":");
            sb_putjson(&s, name);

            uint32_t dev_raw = 0, sub_raw = 0, rev = 0, ext = 0;
            if (!g_nvbus.get_pci_ids ||
                g_nvbus.get_pci_ids(h, &dev_raw, &sub_raw, &rev, &ext) != NVBUS_NVAPI_OK) {
                dev_raw = 0;
                sub_raw = 0;
            }
            uint32_t bus_id = 0;
            if (!g_nvbus.get_bus_id || g_nvbus.get_bus_id(h, &bus_id) != NVBUS_NVAPI_OK) {
                bus_id = 0;
            }
            sb_puts(&s, ",\"vendorId\":");
            sb_putu(&s, dev_raw & 0xFFFFu);
            sb_puts(&s, ",\"deviceId\":");
            sb_putu(&s, (dev_raw >> 16) & 0xFFFFu);
            sb_puts(&s, ",\"subVendorId\":");
            sb_putu(&s, sub_raw & 0xFFFFu);
            sb_puts(&s, ",\"subDeviceId\":");
            sb_putu(&s, (sub_raw >> 16) & 0xFFFFu);
            sb_puts(&s, ",\"busId\":");
            sb_putu(&s, bus_id);
            sb_putc(&s, '}');
        }
    }
    sb_putc(&s, ']');
    return sb_finish(&s, out, cap);
}

int32_t nvbus_gpu_identity(int32_t gpu_index, uint32_t *vendor, uint32_t *device,
                           uint32_t *sub_vendor, uint32_t *sub_device, uint32_t *bus_id,
                           char *name, int32_t name_cap) {
    if (vendor) *vendor = 0;
    if (device) *device = 0;
    if (sub_vendor) *sub_vendor = 0;
    if (sub_device) *sub_device = 0;
    if (bus_id) *bus_id = 0;
    if (name && name_cap > 0) name[0] = 0;
    if (!vendor || !device || !sub_vendor || !sub_device || !bus_id || !name || name_cap <= 0)
        return NVBUS_ERR_ARG;
    void *handle = NULL;
    int32_t st = nvbus_gpu_handle(gpu_index, &handle);
    if (st != 0) return st;
    if (!g_nvbus.get_pci_ids) return NVBUS_ERR_UNAVAILABLE;
    uint32_t dev_raw = 0, sub_raw = 0, rev = 0, ext = 0;
    st = g_nvbus.get_pci_ids(handle, &dev_raw, &sub_raw, &rev, &ext);
    if (st != NVBUS_NVAPI_OK) return st;
    *vendor = dev_raw & 0xFFFFu;
    *device = (dev_raw >> 16) & 0xFFFFu;
    *sub_vendor = sub_raw & 0xFFFFu;
    *sub_device = (sub_raw >> 16) & 0xFFFFu;
    uint32_t bid = 0;
    if (g_nvbus.get_bus_id && g_nvbus.get_bus_id(handle, &bid) != NVBUS_NVAPI_OK) bid = 0;
    *bus_id = bid;
    char tmp[NVBUS_SHORT_STRING_MAX];
    memset(tmp, 0, sizeof tmp);
    if (!g_nvbus.get_full_name || g_nvbus.get_full_name(handle, tmp) != NVBUS_NVAPI_OK) tmp[0] = 0;
    tmp[NVBUS_SHORT_STRING_MAX - 1] = 0;
    size_t n = strlen(tmp);
    if (n >= (size_t)name_cap) n = (size_t)name_cap - 1u;
    memcpy(name, tmp, n);
    name[n] = 0;
    return 0;
}

int32_t nvbus_connected_outputs(int32_t gpu_index) {
    void *handle = NULL;
    int32_t st = nvbus_gpu_handle(gpu_index, &handle);
    if (st != 0) return st;
    if (!g_nvbus.get_connected_outputs) return NVBUS_ERR_UNAVAILABLE;
    uint32_t mask = 0;
    st = g_nvbus.get_connected_outputs(handle, &mask);
    if (st != NVBUS_NVAPI_OK) return st;
    return (int32_t)(mask & 0x7FFFFFFFu);
}

// GPU communication-port transfer through the private NvAPI_I2CReadEx /
// NvAPI_I2CWriteEx entry points (used by third-party NVIDIA I2C tooling such as Precision X1).
// `port_set != 0` sets portId/bIsPortIdSet (SignalRGB uses 1/1); `speed_khz`
// is the NV_I2C_SPEED enum (0 = default). Ex uses i2cDevAddress = addr7 << 1.
// 0x50-0x57 is where monitors keep their identity (EDID); writing there can break one.
// Reads and empty writes are fine.
int32_t nvbus_write_blocked(int32_t dev_addr7, size_t reg_len, int32_t data_len) {
    return dev_addr7 >= 0x50 && dev_addr7 <= 0x57 && (reg_len > 0u || data_len > 0);
}

static int32_t nvbus_i2c_gpu_transfer(int32_t gpu_index, int32_t dev_addr7,
                                      const uint8_t *reg, size_t reg_len,
                                      uint8_t *data, int32_t data_len, int is_write,
                                      int32_t port_id, int32_t port_set, int32_t speed_khz) {
    if (dev_addr7 < 0 || dev_addr7 > 0x7F) return NVBUS_ERR_ARG;
    if (reg_len > NVBUS_REG_ADDR_MAX) return NVBUS_ERR_ARG;
    if (reg_len > 0u && !reg) return NVBUS_ERR_ARG;
    if (data_len < 0 || data_len > NVBUS_DATA_MAX) return NVBUS_ERR_ARG;
    if (is_write) {
        if (data_len > 0 && !data) return NVBUS_ERR_ARG;
        if (nvbus_write_blocked(dev_addr7, reg_len, data_len)) return NVBUS_ERR_BLOCKED;
    } else {
        if (data_len <= 0 || !data) return NVBUS_ERR_ARG;
    }
    if (port_id < 0 || port_id > 255) return NVBUS_ERR_ARG;
    if (speed_khz < 0 || speed_khz > 6) return NVBUS_ERR_ARG;

    void *handle = NULL;
    int32_t st = nvbus_gpu_handle(gpu_index, &handle);
    if (st != 0) return st;
    NvBusI2cExFn fn = is_write ? g_nvbus.i2c_write_ex : g_nvbus.i2c_read_ex;
    if (!fn) return NVBUS_ERR_UNAVAILABLE;

    uint8_t dummy = 0;
    uint8_t *data_ptr = data ? data : &dummy;
    NvBusI2cInfoV3 v3;
    memset(&v3, 0, sizeof v3);
    v3.version = NVBUS_I2C_INFO_VER3;
    v3.displayMask = 0;
    v3.bIsDDCPort = 0;
    v3.i2cDevAddress = (uint8_t)((uint32_t)dev_addr7 << 1);
    v3.pbI2cRegAddress = reg_len > 0u ? (uint8_t *)reg : NULL;
    v3.regAddrSize = (uint32_t)reg_len;
    v3.pbData = data_ptr;
    v3.cbSize = (uint32_t)data_len;
    v3.i2cSpeed = NVBUS_I2C_SPEED_DEPRECATED;
    v3.i2cSpeedKhz = speed_khz;
    v3.portId = port_set ? (uint8_t)port_id : 0;
    v3.bIsPortIdSet = port_set ? 1u : 0u;
    uint32_t reserved = 0;
    st = fn(handle, &v3, &reserved);
    if (st == NVBUS_NVAPI_OK) return is_write ? 0 : data_len;
    return st;
}

// Core NVAPI I2C transfer shared by read/write and the _ex variants.
// `is_ddc` selects bIsDDCPort (1 = DDC port, 0 = GPU communication port);
// `display_mask` is only meaningful for DDC transfers (one connected output
// bit from nvbus_connected_outputs). Tries NV_I2C_INFO_V3, then V2, then V1
// when the driver reports NVAPI_INCOMPATIBLE_STRUCT_VERSION.
static int32_t nvbus_i2c_transfer(int32_t gpu_index, int32_t dev_addr7, int32_t is_ddc,
                                  uint32_t display_mask, const uint8_t *reg, size_t reg_len,
                                  uint8_t *data, int32_t data_len, int is_write) {
    if (dev_addr7 < 0 || dev_addr7 > 0x7F) return NVBUS_ERR_ARG;
    if (reg_len > NVBUS_REG_ADDR_MAX) return NVBUS_ERR_ARG;
    if (reg_len > 0u && !reg) return NVBUS_ERR_ARG;
    if (data_len < 0 || data_len > NVBUS_DATA_MAX) return NVBUS_ERR_ARG;
    if (is_write) {
        if (data_len > 0 && !data) return NVBUS_ERR_ARG;
        if (nvbus_write_blocked(dev_addr7, reg_len, data_len)) return NVBUS_ERR_BLOCKED;
    } else {
        if (data_len <= 0 || !data) return NVBUS_ERR_ARG;
    }
    if (!is_ddc) {
        return nvbus_i2c_gpu_transfer(gpu_index, dev_addr7, reg, reg_len, data, data_len,
                                      is_write, 1, 1, NVBUS_I2C_SPEED_KHZ_DEFAULT);
    }

    void *handle = NULL;
    int32_t st = nvbus_gpu_handle(gpu_index, &handle);
    if (st != 0) return st;
    NvBusI2cFn fn = is_write ? g_nvbus.i2c_write : g_nvbus.i2c_read;
    if (!fn) return NVBUS_ERR_UNAVAILABLE;

    uint8_t dummy = 0;
    uint8_t *data_ptr = data ? data : &dummy;
    uint8_t dev8 = (uint8_t)(((uint32_t)dev_addr7 << 1) | (is_write ? 0u : 1u));

    NvBusI2cInfoV3 v3;
    memset(&v3, 0, sizeof v3);
    v3.version = NVBUS_I2C_INFO_VER3;
    v3.displayMask = display_mask;
    v3.bIsDDCPort = (uint8_t)(is_ddc ? 1 : 0);
    v3.i2cDevAddress = dev8;
    v3.pbI2cRegAddress = reg_len > 0u ? (uint8_t *)reg : NULL;
    v3.regAddrSize = (uint32_t)reg_len;
    v3.pbData = data_ptr;
    v3.cbSize = (uint32_t)data_len;
    v3.i2cSpeed = NVBUS_I2C_SPEED_DEPRECATED;
    v3.i2cSpeedKhz = NVBUS_I2C_SPEED_KHZ_DEFAULT;
    v3.portId = 0;
    v3.bIsPortIdSet = 0;
    st = fn(handle, &v3);
    if (st == NVBUS_NVAPI_OK) return is_write ? 0 : data_len;
    if (st != NVBUS_NVAPI_INCOMPATIBLE_STRUCT_VERSION) return st;

    NvBusI2cInfoV2 v2;
    memset(&v2, 0, sizeof v2);
    v2.version = NVBUS_I2C_INFO_VER2;
    v2.displayMask = display_mask;
    v2.bIsDDCPort = v3.bIsDDCPort;
    v2.i2cDevAddress = dev8;
    v2.pbI2cRegAddress = v3.pbI2cRegAddress;
    v2.regAddrSize = v3.regAddrSize;
    v2.pbData = data_ptr;
    v2.cbSize = v3.cbSize;
    v2.i2cSpeed = NVBUS_I2C_SPEED_DEPRECATED;
    v2.i2cSpeedKhz = NVBUS_I2C_SPEED_KHZ_DEFAULT;
    st = fn(handle, &v2);
    if (st == NVBUS_NVAPI_OK) return is_write ? 0 : data_len;
    if (st != NVBUS_NVAPI_INCOMPATIBLE_STRUCT_VERSION) return st;

    NvBusI2cInfoV1 v1;
    memset(&v1, 0, sizeof v1);
    v1.version = NVBUS_I2C_INFO_VER1;
    v1.displayMask = display_mask;
    v1.bIsDDCPort = v3.bIsDDCPort;
    v1.i2cDevAddress = dev8;
    v1.pbI2cRegAddress = v3.pbI2cRegAddress;
    v1.cbSize = v3.cbSize;
    v1.pbData = data_ptr;
    v1.regAddrSize = v3.regAddrSize;
    v1.i2cSpeed = NVBUS_I2C_SPEED_V1_KHZ;
    st = fn(handle, &v1);
    if (st == NVBUS_NVAPI_OK) return is_write ? 0 : data_len;
    return st;
}

int32_t nvbus_i2c_read(int32_t gpu_index, int32_t dev_addr7, const uint8_t *reg,
                       size_t reg_len, uint8_t *out, int32_t out_len) {
    return nvbus_i2c_transfer(gpu_index, dev_addr7, 0, 0u, reg, reg_len, out, out_len, 0);
}

int32_t nvbus_i2c_write(int32_t gpu_index, int32_t dev_addr7, const uint8_t *reg,
                        size_t reg_len, const uint8_t *data, int32_t data_len) {
    return nvbus_i2c_transfer(gpu_index, dev_addr7, 0, 0u, reg, reg_len,
                              (uint8_t *)data, data_len, 1);
}

int32_t nvbus_i2c_read_ex(int32_t gpu_index, int32_t dev_addr7, int32_t is_ddc,
                          uint32_t display_mask, const uint8_t *reg, size_t reg_len,
                          uint8_t *out, int32_t out_len) {
    return nvbus_i2c_transfer(gpu_index, dev_addr7, is_ddc, display_mask, reg, reg_len,
                              out, out_len, 0);
}

int32_t nvbus_i2c_write_ex(int32_t gpu_index, int32_t dev_addr7, int32_t is_ddc,
                           uint32_t display_mask, const uint8_t *reg, size_t reg_len,
                           const uint8_t *data, int32_t data_len) {
    return nvbus_i2c_transfer(gpu_index, dev_addr7, is_ddc, display_mask, reg, reg_len,
                              (uint8_t *)data, data_len, 1);
}

int32_t nvbus_i2c_read_gpu(int32_t gpu_index, int32_t dev_addr7, const uint8_t *reg,
                           size_t reg_len, uint8_t *out, int32_t out_len,
                           int32_t port_id, int32_t port_set, int32_t speed_khz) {
    return nvbus_i2c_gpu_transfer(gpu_index, dev_addr7, reg, reg_len, out, out_len, 0,
                                  port_id, port_set, speed_khz);
}

int32_t nvbus_i2c_write_gpu(int32_t gpu_index, int32_t dev_addr7, const uint8_t *reg,
                            size_t reg_len, const uint8_t *data, int32_t data_len,
                            int32_t port_id, int32_t port_set, int32_t speed_khz) {
    return nvbus_i2c_gpu_transfer(gpu_index, dev_addr7, reg, reg_len, (uint8_t *)data,
                                  data_len, 1, port_id, port_set, speed_khz);
}

int32_t nvbus_selftest_json(char *out, int32_t cap) {
    if (!out || cap <= 0) return -1;

    int avail = nvbus_ensure() ? 1 : 0;
    int32_t count = 0;
    char name[NVBUS_SHORT_STRING_MAX];
    name[0] = 0;
    uint32_t vendor = 0, device = 0, sub_vendor = 0, sub_device = 0;
    uint32_t revision = 0, ext_device = 0, bus_id = 0;
    int32_t connected = 0;
    int32_t i2c_default = NVBUS_ERR_UNAVAILABLE;
    int32_t i2c_ddc = NVBUS_ERR_UNAVAILABLE;

    if (avail) {
        void *handles[NVBUS_MAX_GPUS];
        uint32_t n = 0;
        if (g_nvbus.enum_gpus(handles, &n) == NVBUS_NVAPI_OK) {
            if (n > NVBUS_MAX_GPUS) n = NVBUS_MAX_GPUS;
            count = (int32_t)n;
            if (n > 0) {
                void *h = handles[0];
                if (g_nvbus.get_full_name(h, name) != NVBUS_NVAPI_OK) name[0] = 0;
                name[NVBUS_SHORT_STRING_MAX - 1] = 0;
                uint32_t dev_raw = 0, sub_raw = 0, rev = 0, ext = 0;
                if (g_nvbus.get_pci_ids(h, &dev_raw, &sub_raw, &rev, &ext) == NVBUS_NVAPI_OK) {
                    vendor = dev_raw & 0xFFFFu;
                    device = (dev_raw >> 16) & 0xFFFFu;
                    sub_vendor = sub_raw & 0xFFFFu;
                    sub_device = (sub_raw >> 16) & 0xFFFFu;
                    revision = rev;
                    ext_device = ext;
                }
                if (g_nvbus.get_bus_id(h, &bus_id) != NVBUS_NVAPI_OK) bus_id = 0;
                if (g_nvbus.get_connected_outputs) {
                    uint32_t mask = 0;
                    if (g_nvbus.get_connected_outputs(h, &mask) == NVBUS_NVAPI_OK) {
                        connected = (int32_t)(mask & 0x7FFFFFFFu);
                    }
                }
            }
        }
        const uint8_t reg_default[1] = {0x43};
        uint8_t buf[16];
        i2c_default = nvbus_i2c_read(0, 0x50, reg_default, 1, buf, 1);
        const uint8_t reg_zero[1] = {0x00};
        // DDC needs exactly one connected output bit, not the combined mask.
        uint32_t single_output = (uint32_t)connected & (0u - (uint32_t)connected);
        i2c_ddc = nvbus_i2c_read_ex(0, 0x50, 1, single_output, reg_zero, 1, buf, 8);
    }

    Sb s = {0};
    sb_puts(&s, "{\"available\":"); sb_putbool(&s, avail);
    sb_puts(&s, ",\"dllLoaded\":"); sb_putbool(&s, g_nvbus.dll_loaded);
    sb_puts(&s, ",\"queryInterface\":"); sb_putbool(&s, g_nvbus.query_resolved);
    sb_puts(&s, ",\"initStatus\":"); sb_puti(&s, g_nvbus.init_status);
    sb_puts(&s, ",\"gpuCount\":"); sb_puti(&s, count);
    sb_puts(&s, ",\"name\":"); sb_putjson(&s, name);
    sb_puts(&s, ",\"vendorId\":"); sb_putu(&s, vendor);
    sb_puts(&s, ",\"deviceId\":"); sb_putu(&s, device);
    sb_puts(&s, ",\"subVendorId\":"); sb_putu(&s, sub_vendor);
    sb_puts(&s, ",\"subDeviceId\":"); sb_putu(&s, sub_device);
    sb_puts(&s, ",\"revisionId\":"); sb_putu(&s, revision);
    sb_puts(&s, ",\"extDeviceId\":"); sb_putu(&s, ext_device);
    sb_puts(&s, ",\"busId\":"); sb_putu(&s, bus_id);
    sb_puts(&s, ",\"connectedOutputs\":"); sb_puti(&s, connected);
    sb_puts(&s, ",\"i2cReadStatus\":"); sb_puti(&s, i2c_default);
    sb_puts(&s, ",\"i2cReadDdcStatus\":"); sb_puti(&s, i2c_ddc);
    sb_puts(&s, "}");
    return sb_finish(&s, out, cap);
}

int32_t nvbus_status_text(int32_t status, char *out, int32_t cap) {
    if (!out || cap <= 0) return -1;
    const char *msg = NULL;
    switch (status) {
        case NVBUS_NVAPI_OK: msg = "NVAPI_OK"; break;
        case NVBUS_ERR_ARG: msg = "NVBUS_ERR_ARG (invalid argument)"; break;
        case NVBUS_ERR_GPU: msg = "NVBUS_ERR_GPU (gpu index out of range)"; break;
        case NVBUS_ERR_UNAVAILABLE: msg = "NVBUS_ERR_UNAVAILABLE (nvapi unavailable)"; break;
        default: break;
    }
    if (!msg && nvbus_ensure() && g_nvbus.get_error_message) {
        char desc[NVBUS_SHORT_STRING_MAX];
        memset(desc, 0, sizeof desc);
        if (g_nvbus.get_error_message(status, desc) == NVBUS_NVAPI_OK) {
            desc[NVBUS_SHORT_STRING_MAX - 1] = 0;
            msg = desc;
        }
    }
    if (!msg) msg = "NVAPI status";
    size_t n = strlen(msg);
    if (n + 1u > (size_t)cap) return -(int32_t)(n + 1u);
    memcpy(out, msg, n + 1u);
    return (int32_t)n;
}
