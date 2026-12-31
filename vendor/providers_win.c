// providers_win.c - best-effort hardware providers for bloodrgb (WS-L).
// C ABI prefix prov_*:
//   prov_gpu_names_json   - DXGI adapter names via runtime LoadLibraryW("dxgi.dll")
//                           + CreateDXGIFactory1 COM vtable, falling back to the
//                           display-class registry (DriverDesc).
//   prov_temps_json       - NVIDIA GPU temperatures via runtime NVAPI
//                           (nvapi64.dll / nvapi.dll -> nvapi_QueryInterface).
//   prov_fans_json        - always [] (NVAPI has no generic fan-RPM API; its
//                           cooler API reports duty %, and Windows exposes no
//                           generic fan RPM interface).
//   prov_motherboard_json - SMBIOS type 2 (Baseboard) manufacturer/product,
//                           falling back to type 1 (System), from the raw
//                           firmware table (GetSystemFirmwareTable('RSMB', 0)).
//
// No new import libs: dxgi.dll and nvapi*.dll are loaded at runtime; kernel32
// (LoadLibraryW/GetProcAddress/GetSystemFirmwareTable/WideCharToMultiByte) and
// advapi32 (RegOpenKeyExA/RegEnumKeyExA/RegQueryValueExA) are already linked.
// Everything is null/len-checked and bounded: no exceptions cross the C ABI.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winreg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---------------------------------------------------------------- JSON builder

typedef struct {
    char *p;
    size_t len, cap;
} prov_sb;

static void prov_sb_reserve(prov_sb *s, size_t extra) {
    if (s->len + extra + 1u <= s->cap) return;
    size_t nc = s->cap ? s->cap * 2u : 1024u;
    while (nc < s->len + extra + 1u) {
        if (nc > (size_t)0x40000000u) { nc = s->len + extra + 1u; break; }
        nc *= 2u;
    }
    char *np = (char *)realloc(s->p, nc);
    if (!np) return;
    s->p = np;
    s->cap = nc;
}

static void prov_sb_putc(prov_sb *s, char c) {
    prov_sb_reserve(s, 1u);
    if (!s->p || s->len + 1u >= s->cap) return;
    s->p[s->len++] = c;
    s->p[s->len] = 0;
}

static void prov_sb_puts(prov_sb *s, const char *t) {
    if (!t) return;
    size_t n = strlen(t);
    prov_sb_reserve(s, n);
    if (!s->p || s->len + n >= s->cap) return;
    memcpy(s->p + s->len, t, n);
    s->len += n;
    s->p[s->len] = 0;
}

static void prov_sb_putjson(prov_sb *s, const char *t) {
    prov_sb_putc(s, '"');
    if (t) {
        for (const unsigned char *p = (const unsigned char *)t; *p; p++) {
            switch (*p) {
                case '"': prov_sb_puts(s, "\\\""); break;
                case '\\': prov_sb_puts(s, "\\\\"); break;
                case '\n': prov_sb_puts(s, "\\n"); break;
                case '\r': prov_sb_puts(s, "\\r"); break;
                case '\t': prov_sb_puts(s, "\\t"); break;
                default:
                    if (*p < 0x20u) {
                        char tmp[8];
                        snprintf(tmp, sizeof tmp, "\\u%04x", (unsigned)*p);
                        prov_sb_puts(s, tmp);
                    } else {
                        prov_sb_putc(s, (char)*p);
                    }
            }
        }
    }
    prov_sb_putc(s, '"');
}

// Copies the JSON text (with trailing NUL) into `out`; returns its byte length
// (excluding NUL), or -(needed) when `cap` is too small, negative on failure.
static int32_t prov_sb_finish(prov_sb *s, char *out, size_t cap) {
    if (!s->p) return -3;
    if (s->len + 1u > cap) {
        size_t needed = s->len + 1u;
        free(s->p);
        if (needed > (size_t)0x7fffffff) return -1;
        return -(int32_t)needed;
    }
    memcpy(out, s->p, s->len + 1u);
    int32_t len = (int32_t)s->len;
    free(s->p);
    return len;
}

// Writes a short literal JSON value ("[]", "{}"); returns its length (>= 0).
static int32_t prov_write_literal(char *out, size_t cap, const char *lit) {
    size_t n = strlen(lit);
    if (n + 1u > cap) {
        if (n + 1u > (size_t)0x7fffffff) return -1;
        return -(int32_t)(n + 1u);
    }
    memcpy(out, lit, n + 1u);
    return (int32_t)n;
}

static void prov_trim_inplace(char *s) {
    if (!s) return;
    char *p = s;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (p != s) memmove(s, p, strlen(p) + 1u);
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1u] == ' ' || s[n - 1u] == '\t' || s[n - 1u] == '\r' || s[n - 1u] == '\n')) {
        s[--n] = 0;
    }
}

// UTF-16 (explicit length, no NUL required) -> UTF-8, NUL-terminated.
static void prov_wide_to_utf8(const wchar_t *w, size_t wlen, char *out, size_t cap) {
    if (cap == 0u) return;
    out[0] = 0;
    if (!w || wlen == 0u) return;
    if (wlen > (size_t)0x7fffffffu) wlen = (size_t)0x7fffffffu;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, (int)wlen, out, (int)(cap - 1u), NULL, NULL);
    if (n < 0) n = 0;
    out[(size_t)n] = 0;
}

// ANSI/ACP bytes -> UTF-8, NUL-terminated; raw copy when conversion fails.
static void prov_acp_to_utf8(const char *in, char *out, size_t cap) {
    if (cap == 0u) return;
    out[0] = 0;
    if (!in || !*in) return;
    int wl = MultiByteToWideChar(CP_ACP, 0, in, -1, NULL, 0);
    if (wl > 0) {
        wchar_t *w = (wchar_t *)malloc((size_t)wl * sizeof(wchar_t));
        if (w) {
            if (MultiByteToWideChar(CP_ACP, 0, in, -1, w, wl) > 0) {
                int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
                if (n <= 0) out[0] = 0;
                out[cap - 1u] = 0;
                free(w);
                if (n > 0) return;
            } else {
                free(w);
            }
        }
    }
    size_t n = strlen(in);
    if (n > cap - 1u) n = cap - 1u;
    memcpy(out, in, n);
    out[n] = 0;
}

// ---------------------------------------------------------------- GPU names

// Minimal DXGI COM layouts (no C++ headers): IUnknown(3) + IDXGIObject(4) +
// IDXGIFactory(5) = 12 methods, then IDXGIFactory1::EnumAdapters1 at index 12.
// IDXGIAdapter: 7 base + EnumOutputs/GetDesc/CheckInterfaceSupport = 10, then
// IDXGIAdapter1::GetDesc1 at index 10.

typedef struct {
    WCHAR Description[128];
    UINT VendorId;
    UINT DeviceId;
    UINT SubSysId;
    UINT Revision;
    SIZE_T DedicatedVideoMemory;
    SIZE_T DedicatedSystemMemory;
    SIZE_T SharedSystemMemory;
    LUID AdapterLuid;
    UINT Flags;
} prov_dxgi_adapter_desc1;

typedef HRESULT (WINAPI *prov_enum_adapters1_fn)(void *self, UINT adapter, void **out_adapter);
typedef HRESULT (WINAPI *prov_get_desc1_fn)(void *self, prov_dxgi_adapter_desc1 *desc);
typedef HRESULT (WINAPI *prov_dxgi_release_fn)(void *self);
typedef HRESULT (WINAPI *prov_create_dxgi_factory1_fn)(const GUID *riid, void **factory);

static const GUID prov_iid_idxgi_factory1 = {
    0x770aae78u, 0xf26fu, 0x4dbau,
    { 0xa8u, 0x29u, 0x25u, 0x3cu, 0x83u, 0xd1u, 0xb3u, 0x87u }
};

// Appends DXGI adapter descriptions to `s` (as JSON array items). Returns the
// number appended; 0 when dxgi.dll/CreateDXGIFactory1 is unavailable or fails.
static int prov_gpu_dxgi_items(prov_sb *s) {
    HMODULE mod = LoadLibraryW(L"dxgi.dll");
    if (!mod) return 0;
    prov_create_dxgi_factory1_fn create =
        (prov_create_dxgi_factory1_fn)(void *)GetProcAddress(mod, "CreateDXGIFactory1");
    if (!create) {
        FreeLibrary(mod);
        return 0;
    }
    void *factory = NULL;
    GUID iid = prov_iid_idxgi_factory1;
    HRESULT hr = create(&iid, &factory);
    if (hr != 0 || factory == NULL) {
        FreeLibrary(mod);
        return 0;
    }
    int count = 0;
    for (UINT i = 0u; i < 16u; i++) {
        void **fvt = *(void ***)factory;
        if (!fvt) break;
        prov_enum_adapters1_fn enum_fn = (prov_enum_adapters1_fn)fvt[12];
        if (!enum_fn) break;
        void *adapter = NULL;
        hr = enum_fn(factory, i, &adapter);
        if (hr != 0 || adapter == NULL) break;
        void **avt = *(void ***)adapter;
        if (avt) {
            prov_get_desc1_fn desc_fn = (prov_get_desc1_fn)avt[10];
            if (desc_fn) {
                prov_dxgi_adapter_desc1 desc;
                memset(&desc, 0, sizeof desc);
                if (desc_fn(adapter, &desc) == 0) {
                    if ((desc.Flags & 2u) != 0u) {
                        // DXGI_ADAPTER_FLAG_SOFTWARE: skip the WARP/Basic Render
                        // software adapter; only report real GPU adapters.
                    } else {
                        size_t wl = 0u;
                        while (wl < 128u && desc.Description[wl] != 0) wl++;
                        char name[512];
                        prov_wide_to_utf8(desc.Description, wl, name, sizeof name);
                        prov_trim_inplace(name);
                        if (name[0]) {
                            if (count > 0) prov_sb_putc(s, ',');
                            prov_sb_putjson(s, name);
                            count++;
                        }
                    }
                }
            }
            prov_dxgi_release_fn rel = (prov_dxgi_release_fn)avt[2];
            if (rel) rel(adapter);
        }
    }
    void **fvt = *(void ***)factory;
    if (fvt) {
        prov_dxgi_release_fn rel = (prov_dxgi_release_fn)fvt[2];
        if (rel) rel(factory);
    }
    FreeLibrary(mod);
    return count;
}

// Appends display-class registry DriverDesc values to `s`; used when DXGI
// fails. Returns the number appended.
static int prov_gpu_registry_items(prov_sb *s) {
    static const char *class_key =
        "SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}";
    HKEY root = NULL;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, class_key, 0, KEY_READ, &root) != ERROR_SUCCESS) return 0;
    int count = 0;
    for (DWORD idx = 0u; idx < 64u; idx++) {
        char sub[256];
        DWORD sublen = (DWORD)sizeof sub;
        LONG r = RegEnumKeyExA(root, idx, sub, &sublen, NULL, NULL, NULL, NULL);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r != ERROR_SUCCESS) continue;
        sub[sizeof sub - 1u] = 0;
        if (sublen == 0u || sublen >= (DWORD)sizeof sub) continue;
        // Only 4+ digit adapter instance subkeys ("0000", "0001", ...).
        int numeric = 1;
        for (DWORD k = 0u; k < sublen; k++) {
            if (sub[k] < '0' || sub[k] > '9') { numeric = 0; break; }
        }
        if (!numeric) continue;
        HKEY k2 = NULL;
        if (RegOpenKeyExA(root, sub, 0, KEY_READ, &k2) != ERROR_SUCCESS) continue;
        char raw[512];
        DWORD type = 0u;
        DWORD sz = (DWORD)sizeof raw;
        if (RegQueryValueExA(k2, "DriverDesc", NULL, &type, (LPBYTE)raw, &sz) == ERROR_SUCCESS
            && (type == REG_SZ || type == REG_EXPAND_SZ)) {
            raw[sizeof raw - 1u] = 0;
            char name[1024];
            prov_acp_to_utf8(raw, name, sizeof name);
            prov_trim_inplace(name);
            if (name[0]) {
                if (count > 0) prov_sb_putc(s, ',');
                prov_sb_putjson(s, name);
                count++;
            }
        }
        RegCloseKey(k2);
    }
    RegCloseKey(root);
    return count;
}

// JSON array of GPU adapter names. Returns bytes written (excluding NUL), or
// -(needed) when `cap` is too small; negative on error. "[]" is valid (rc 2).
int32_t prov_gpu_names_json(char *out, size_t cap) {
    if (!out || cap == 0u) return -1;
    prov_sb s = {0};
    prov_sb_putc(&s, '[');
    int count = prov_gpu_dxgi_items(&s);
    if (count == 0) {
        s.len = 0u;
        if (s.p) s.p[0] = 0;
        prov_sb_putc(&s, '[');
        count = prov_gpu_registry_items(&s);
    }
    prov_sb_putc(&s, ']');
    return prov_sb_finish(&s, out, cap);
}

// ---------------------------------------------------------------- temperatures (NVAPI)

typedef uint32_t prov_nv_status;
typedef void *prov_nv_handle;

typedef struct {
    uint32_t controller;
    int32_t defaultMinTemp;
    int32_t defaultMaxTemp;
    int32_t currentTemp;
    uint32_t target;
} prov_nv_thermal_sensor;

typedef struct {
    uint32_t version;
    uint32_t count;
    prov_nv_thermal_sensor sensor[3];
} prov_nv_thermal_settings;

typedef char prov_nv_thermal_size_check[(sizeof(prov_nv_thermal_settings) == 68) ? 1 : -1];

typedef void *(WINAPI *prov_nv_query_interface_fn)(uint32_t id);
typedef uint32_t (WINAPI *prov_nv_initialize_fn)(void);
typedef uint32_t (WINAPI *prov_nv_enum_physical_gpus_fn)(prov_nv_handle *handles, uint32_t *count);
typedef uint32_t (WINAPI *prov_nv_get_thermal_settings_fn)(
    prov_nv_handle gpu, uint32_t sensor_index, prov_nv_thermal_settings *settings);

static HMODULE prov_nv_module = NULL;
static int prov_nv_tried = 0;
static int prov_nv_inited = 0;
static prov_nv_query_interface_fn prov_nv_query = NULL;
static prov_nv_initialize_fn prov_nv_init = NULL;
static prov_nv_enum_physical_gpus_fn prov_nv_enum = NULL;
static prov_nv_get_thermal_settings_fn prov_nv_thermal = NULL;

// Resolves NVAPI entry points once. Returns 1 when all three functions exist.
static int prov_nv_load(void) {
    if (prov_nv_tried) return prov_nv_thermal != NULL;
    prov_nv_tried = 1;
    HMODULE mod = LoadLibraryW(L"nvapi64.dll");
    if (!mod) mod = LoadLibraryW(L"nvapi.dll");
    if (!mod) return 0;
    prov_nv_query = (prov_nv_query_interface_fn)(void *)GetProcAddress(mod, "nvapi_QueryInterface");
    if (!prov_nv_query) {
        FreeLibrary(mod);
        return 0;
    }
    // NvAPI_Initialize 0x0150E828, NvAPI_EnumPhysicalGPUs 0xE5AC921F,
    // NvAPI_GPU_GetThermalSettings 0xE3640A56.
    prov_nv_init = (prov_nv_initialize_fn)prov_nv_query(0x0150E828u);
    prov_nv_enum = (prov_nv_enum_physical_gpus_fn)prov_nv_query(0xE5AC921Fu);
    prov_nv_thermal = (prov_nv_get_thermal_settings_fn)prov_nv_query(0xE3640A56u);
    if (!prov_nv_init || !prov_nv_enum || !prov_nv_thermal) return 0;
    prov_nv_module = mod; // kept loaded for the process lifetime
    return 1;
}

// JSON array of {"name":"GPU N","celsius":NN} from NVAPI, or "[]" (rc 2) when
// NVAPI or the thermal query is unavailable. Returns bytes written (excluding
// NUL), -(needed) when too small, negative on error.
int32_t prov_temps_json(char *out, size_t cap) {
    if (!out || cap == 0u) return -1;
    if (!prov_nv_load()) return prov_write_literal(out, cap, "[]");
    if (!prov_nv_inited) {
        if (prov_nv_init() != 0u) return prov_write_literal(out, cap, "[]");
        prov_nv_inited = 1;
    }

    prov_nv_handle handles[64];
    memset(handles, 0, sizeof handles);
    uint32_t gpu_count = 0u;
    if (prov_nv_enum(handles, &gpu_count) != 0u || gpu_count == 0u) {
        return prov_write_literal(out, cap, "[]");
    }
    if (gpu_count > 64u) gpu_count = 64u;

    // NV_GPU_THERMAL_SETTINGS_V2: version = sizeof | (2 << 16) = 0x00020044.
    const uint32_t thermal_ver = (uint32_t)sizeof(prov_nv_thermal_settings) | (2u << 16);

    prov_sb s = {0};
    prov_sb_putc(&s, '[');
    int32_t emitted = 0;
    for (uint32_t gi = 0u; gi < gpu_count; gi++) {
        if (!handles[gi]) continue;
        prov_nv_thermal_settings ts;
        memset(&ts, 0, sizeof ts);
        ts.version = thermal_ver;
        ts.count = 3u;
        // NVAPI_THERMAL_TARGET_ALL = 0x0F asks for every sensor; fall back to
        // sensor index 0 when the driver rejects the wildcard.
        prov_nv_status r = prov_nv_thermal(handles[gi], 0x0Fu, &ts);
        if (r != 0u) {
            memset(&ts, 0, sizeof ts);
            ts.version = thermal_ver;
            ts.count = 3u;
            r = prov_nv_thermal(handles[gi], 0u, &ts);
        }
        if (r != 0u) continue;
        uint32_t n = ts.count;
        if (n > 3u) n = 3u;

        int32_t celsius = 0;
        int found = 0;
        // Prefer the GPU core sensor (NVAPI_THERMAL_TARGET_GPU = 1).
        for (uint32_t k = 0u; k < n; k++) {
            if (ts.sensor[k].target == 1u && ts.sensor[k].currentTemp > 0) {
                celsius = ts.sensor[k].currentTemp;
                found = 1;
                break;
            }
        }
        if (!found) {
            for (uint32_t k = 0u; k < n; k++) {
                if (ts.sensor[k].currentTemp > 0) {
                    celsius = ts.sensor[k].currentTemp;
                    found = 1;
                    break;
                }
            }
        }
        if (!found) continue;

        char num[32];
        snprintf(num, sizeof num, "%d", (int)celsius);
        char name[32];
        snprintf(name, sizeof name, "GPU %u", (unsigned)gi);
        if (emitted > 0) prov_sb_putc(&s, ',');
        prov_sb_puts(&s, "{\"name\":\"");
        prov_sb_puts(&s, name);
        prov_sb_puts(&s, "\",\"celsius\":");
        prov_sb_puts(&s, num);
        prov_sb_putc(&s, '}');
        emitted++;
    }
    prov_sb_putc(&s, ']');
    return prov_sb_finish(&s, out, cap);
}

// ---------------------------------------------------------------- fans

// Fan RPMs: NVAPI exposes no generic fan-RPM query (its cooler API reports fan
// duty percentage) and Windows has no generic RPM interface, so this provider
// is honest about having nothing: always "[]" (rc 2). Returns -(needed) when
// `cap` is too small; negative on bad arguments.
int32_t prov_fans_json(char *out, size_t cap) {
    if (!out || cap == 0u) return -1;
    return prov_write_literal(out, cap, "[]");
}

// ---------------------------------------------------------------- motherboard (SMBIOS)

static uint32_t prov_read_u32_le(const uint8_t *p) {
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

// Position just past this structure's string table (double NUL terminator), or
// `len` when the table ends first.
static uint64_t prov_smbios_strings_end(const uint8_t *t, uint32_t len, uint64_t start) {
    uint64_t n = (uint64_t)len;
    if (start >= n) return n;
    uint64_t p = start;
    while (p + 1u < n) {
        if (t[p] == 0u && t[p + 1u] == 0u) return p + 2u;
        p++;
    }
    return n;
}

// Copies the 1-based `index` string of a structure's string table into `out`.
static void prov_smbios_get_string(const uint8_t *t, uint64_t start, uint64_t end,
                                   uint32_t index, char *out, size_t cap) {
    if (cap == 0u) return;
    out[0] = 0;
    if (index == 0u || start >= end) return;
    uint64_t p = start;
    uint32_t cur = 1u;
    while (p < end) {
        uint64_t q = p;
        while (q < end && t[q] != 0u) q++;
        if (cur == index) {
            uint64_t sl = q - p;
            if (sl > (uint64_t)(cap - 1u)) sl = (uint64_t)(cap - 1u);
            memcpy(out, t + p, (size_t)sl);
            out[(size_t)sl] = 0;
            return;
        }
        if (q >= end) break;
        p = q + 1u;
        cur++;
    }
}

// Reads the raw SMBIOS table: returns the allocated raw buffer (whose first 8
// bytes are the RawSMBIOSData header) and the SMBIOSTableData length.
static int prov_smbios_read(uint8_t **out_raw, uint32_t *out_len) {
    *out_raw = NULL;
    *out_len = 0u;
    DWORD size = GetSystemFirmwareTable('RSMB', 0, NULL, 0);
    if (size == 0u || size < 8u || size > 4u * 1024u * 1024u) return 0;
    uint8_t *buf = (uint8_t *)malloc((size_t)size);
    if (!buf) return 0;
    DWORD got = GetSystemFirmwareTable('RSMB', 0, buf, size);
    if (got == 0u || got > size || got < 8u) {
        free(buf);
        return 0;
    }
    uint32_t len = prov_read_u32_le(buf + 4);
    uint32_t avail = (uint32_t)(got - 8u);
    if (len == 0u) {
        free(buf);
        return 0;
    }
    if (len > avail) len = avail;
    *out_raw = buf;
    *out_len = len;
    return 1;
}

// Extracts Baseboard (type 2) manufacturer/product; falls back to System
// (type 1). Empty strings when neither structure yields data.
static void prov_smbios_extract(const uint8_t *table, uint32_t len,
                                char *mfr, size_t mfr_cap,
                                char *prod, size_t prod_cap) {
    if (mfr_cap > 0u) mfr[0] = 0;
    if (prod_cap > 0u) prod[0] = 0;
    for (int pass = 0; pass < 2; pass++) {
        uint8_t want = (pass == 0) ? 2u : 1u;
        uint64_t off = 0u;
        while (off + 4u <= (uint64_t)len) {
            uint8_t type = table[off];
            uint8_t flen = table[off + 1u];
            // SMBIOS Length includes the 4-byte type/length/handle header; the
            // string table starts right at off + flen.
            uint64_t fmt_end = off + (uint64_t)flen;
            if (flen < 4u || fmt_end > (uint64_t)len) break;
            uint64_t str_start = fmt_end;
            uint64_t str_end = prov_smbios_strings_end(table, len, str_start);
            if (type == want && flen >= 6u) {
                uint32_t m_idx = table[off + 4u];
                uint32_t p_idx = table[off + 5u];
                char raw_m[512];
                char raw_p[512];
                raw_m[0] = 0;
                raw_p[0] = 0;
                prov_smbios_get_string(table, str_start, str_end, m_idx, raw_m, sizeof raw_m);
                prov_smbios_get_string(table, str_start, str_end, p_idx, raw_p, sizeof raw_p);
                char m_utf[1024];
                char p_utf[1024];
                prov_acp_to_utf8(raw_m, m_utf, sizeof m_utf);
                prov_acp_to_utf8(raw_p, p_utf, sizeof p_utf);
                prov_trim_inplace(m_utf);
                prov_trim_inplace(p_utf);
                if (m_utf[0] || p_utf[0]) {
                    if (mfr_cap > 0u) snprintf(mfr, mfr_cap, "%s", m_utf);
                    if (prod_cap > 0u) snprintf(prod, prod_cap, "%s", p_utf);
                    return;
                }
            }
            if (str_end <= fmt_end) break; // never stall on a malformed table
            off = str_end;
        }
    }
}

// JSON object {"manufacturer":"...","product":"..."} from SMBIOS. Returns
// "{}" (rc 2) when the raw table or the Baseboard/System strings are absent.
int32_t prov_motherboard_json(char *out, size_t cap) {
    if (!out || cap == 0u) return -1;
    char mfr[1024];
    char prod[1024];
    mfr[0] = 0;
    prod[0] = 0;
    uint8_t *raw = NULL;
    uint32_t len = 0u;
    if (prov_smbios_read(&raw, &len)) {
        prov_smbios_extract(raw + 8u, len, mfr, sizeof mfr, prod, sizeof prod);
        free(raw);
    }
    if (!mfr[0] && !prod[0]) return prov_write_literal(out, cap, "{}");
    prov_sb s = {0};
    prov_sb_puts(&s, "{\"manufacturer\":");
    prov_sb_putjson(&s, mfr);
    prov_sb_puts(&s, ",\"product\":");
    prov_sb_putjson(&s, prod);
    prov_sb_puts(&s, "}");
    return prov_sb_finish(&s, out, cap);
}

// ---------------------------------------------------------------- bios (SMBIOS type 0)

int32_t prov_bios_json(char *out, size_t cap) {
    if (!out || cap == 0u) return -1;
    char vendor[512];
    char ver[512];
    char date[512];
    vendor[0] = 0;
    ver[0] = 0;
    date[0] = 0;
    uint8_t *raw = NULL;
    uint32_t len = 0u;
    if (prov_smbios_read(&raw, &len)) {
        const uint8_t *t = raw + 8u;
        uint64_t off = 0u;
        while (off + 4u <= (uint64_t)len) {
            uint8_t type = t[off];
            uint8_t flen = t[off + 1u];
            uint64_t fmt_end = off + (uint64_t)flen;
            if (flen < 4u || fmt_end > (uint64_t)len) break;
            uint64_t ss = fmt_end;
            uint64_t se = prov_smbios_strings_end(t, len, ss);
            if (type == 0u && flen >= 9u) {
                char rv[512];
                char rver[512];
                char rdate[512];
                rv[0] = 0;
                rver[0] = 0;
                rdate[0] = 0;
                prov_smbios_get_string(t, ss, se, t[off + 4u], rv, sizeof rv);
                prov_smbios_get_string(t, ss, se, t[off + 5u], rver, sizeof rver);
                prov_smbios_get_string(t, ss, se, t[off + 8u], rdate, sizeof rdate);
                prov_acp_to_utf8(rv, vendor, sizeof vendor);
                prov_acp_to_utf8(rver, ver, sizeof ver);
                prov_acp_to_utf8(rdate, date, sizeof date);
                prov_trim_inplace(vendor);
                prov_trim_inplace(ver);
                prov_trim_inplace(date);
                break;
            }
            if (se <= fmt_end) break;
            off = se;
        }
        free(raw);
    }
    if (!vendor[0] && !ver[0] && !date[0]) return prov_write_literal(out, cap, "{}");
    prov_sb s = {0};
    prov_sb_puts(&s, "{\"vendor\":");
    prov_sb_putjson(&s, vendor);
    prov_sb_puts(&s, ",\"manufacturer\":");
    prov_sb_putjson(&s, vendor);
    prov_sb_puts(&s, ",\"version\":");
    prov_sb_putjson(&s, ver);
    prov_sb_puts(&s, ",\"versionName\":");
    prov_sb_putjson(&s, ver);
    prov_sb_puts(&s, ",\"releaseDate\":");
    prov_sb_putjson(&s, date);
    prov_sb_puts(&s, "}");
    return prov_sb_finish(&s, out, cap);
}

// ---------------------------------------------------------------- ram (SMBIOS type 17)

int32_t prov_ram_json(char *out, size_t cap) {
    if (!out || cap == 0u) return -1;
    prov_sb s = {0};
    prov_sb_puts(&s, "[");
    int first = 1;
    uint8_t *raw = NULL;
    uint32_t len = 0u;
    if (prov_smbios_read(&raw, &len)) {
        const uint8_t *t = raw + 8u;
        uint64_t off = 0u;
        while (off + 4u <= (uint64_t)len) {
            uint8_t type = t[off];
            uint8_t flen = t[off + 1u];
            uint64_t fmt_end = off + (uint64_t)flen;
            if (flen < 4u || fmt_end > (uint64_t)len) break;
            uint64_t ss = fmt_end;
            uint64_t se = prov_smbios_strings_end(t, len, ss);
            if (type == 17u && flen >= 0x1Bu) {
                const uint8_t *p = t + off;
                uint16_t size_mb = (uint16_t)(p[0x0C] | (p[0x0D] << 8));
                uint32_t capacity = 0u;
                if (size_mb == 0x7FFFu && flen >= 0x20u) {
                    uint32_t ext = prov_read_u32_le(p + 0x1C);
                    if ((ext & 0x80000000u) == 0u) capacity = ext;
                } else if (size_mb & 0x8000u) {
                    capacity = (uint32_t)(size_mb & 0x7FFFu) / 1024u;
                } else if (size_mb != 0xFFFFu) {
                    capacity = size_mb;
                }
                uint16_t speed = (uint16_t)(p[0x15] | (p[0x16] << 8));
                char rp[256];
                char rm[256];
                char rs[256];
                char rl[256];
                rp[0] = 0;
                rm[0] = 0;
                rs[0] = 0;
                rl[0] = 0;
                prov_smbios_get_string(t, ss, se, p[0x1A], rp, sizeof rp);
                prov_smbios_get_string(t, ss, se, p[0x17], rm, sizeof rm);
                prov_smbios_get_string(t, ss, se, p[0x18], rs, sizeof rs);
                prov_smbios_get_string(t, ss, se, p[0x10], rl, sizeof rl);
                char part[512];
                char man[512];
                char ser[512];
                char loc[512];
                prov_acp_to_utf8(rp, part, sizeof part);
                prov_acp_to_utf8(rm, man, sizeof man);
                prov_acp_to_utf8(rs, ser, sizeof ser);
                prov_acp_to_utf8(rl, loc, sizeof loc);
                prov_trim_inplace(part);
                prov_trim_inplace(man);
                prov_trim_inplace(ser);
                prov_trim_inplace(loc);
                if (capacity > 0u || part[0]) {
                    if (!first) prov_sb_puts(&s, ",");
                    first = 0;
                    prov_sb_puts(&s, "{\"partNumber\":");
                    prov_sb_putjson(&s, part);
                    prov_sb_puts(&s, ",\"manufacturer\":");
                    prov_sb_putjson(&s, man);
                    prov_sb_puts(&s, ",\"serialNumber\":");
                    prov_sb_putjson(&s, ser);
                    prov_sb_puts(&s, ",\"slot\":");
                    prov_sb_putjson(&s, loc);
                    char num[64];
                    snprintf(num, sizeof num, ",\"capacity\":%u,\"speed\":%u}", (unsigned)capacity, (unsigned)speed);
                    prov_sb_puts(&s, num);
                }
            }
            if (se <= fmt_end) break;
            off = se;
        }
        free(raw);
    }
    prov_sb_puts(&s, "]");
    return prov_sb_finish(&s, out, cap);
}
