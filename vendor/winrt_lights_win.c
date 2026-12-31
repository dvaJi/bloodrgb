// Windows Dynamic Lighting (WinRT Windows.Devices.Lights.LampArray) backend for
// bloodrgb, without C++/WinRT: combase.dll is loaded dynamically
// (LoadLibraryW + GetProcAddress) and every WinRT/COM call goes through the raw
// ABI vtables. No extra import library is needed.
//
// Layouts, IIDs and vtable slot order are taken from the Windows SDK
// 10.0.26100.0 headers (winrt/):
//   windows.devices.lights.idl / .h   ILampArray, ILampArrayStatics
//   windows.devices.enumeration.idl / .h  IDeviceInformation, IDeviceInformationStatics
//   windows.foundation.collections.h IIterable<T>, IIterator<T>
//   winrt/asyncinfo.h                 IAsyncInfo
//   winrt/impl/windows.foundation.0.h IAsyncOperation<T>
//   windows.ui.h                      ABI::Windows::UI::Color { BYTE A; BYTE R; BYTE G; BYTE B; }
//
// Slot numbering: IUnknown 0..2 (QueryInterface / AddRef / Release),
// IInspectable 3..5 (GetIids / GetRuntimeClassName / GetTrustLevel), then the
// interface methods in declared order starting at slot 6:
//
//   ILampArrayStatics (IID 7bb8c98d-5fc1-452d-bb1f-4ad410d398ff)
//     6 GetDeviceSelector(HSTRING*)
//     7 FromIdAsync(HSTRING, IAsyncOperation<LampArray>**)
//
//   ILampArray (IID 7ace9787-c8a0-4e95-a1e0-d58676538649)
//     6 get_DeviceId(HSTRING*)             7 get_HardwareVendorId(UINT16*)
//     8 get_HardwareProductId(UINT16*)     9 get_HardwareVersion(UINT16*)
//    10 get_LampArrayKind(INT32*)         11 get_LampCount(INT32*)
//    12 get_MinUpdateInterval(TimeSpan*)  13 get_BoundingBox(Vector3*)
//    14 get_IsEnabled(boolean*)           15 put_IsEnabled(boolean)
//    16 get_BrightnessLevel(DOUBLE*)      17 put_BrightnessLevel(DOUBLE)
//    18 get_IsConnected(boolean*)         19 get_SupportsVirtualKeys(boolean*)
//    20 GetLampInfo(INT32, ILampInfo**)   21 GetIndicesForKey(VirtualKey, UINT32*, INT32**)
//    22 GetIndicesForPurposes(UINT32, UINT32*, INT32**) 
//    23 SetColor(Color)                   24 SetColorForIndex(INT32, Color)
//    25 SetSingleColorForIndices(Color, UINT32, INT32*)
//    26 SetColorsForIndices(UINT32, Color*, UINT32, INT32*)
//    27 SetColorsForKey(Color, INT32)     28 SetColorsForKeys(UINT32, Color*, UINT32, INT32*)
//    29 SetColorsForPurposes(Color, UINT32)
//    30 SendMessageAsync(INT32, IBuffer*, IAsyncAction**)
//    31 RequestMessageAsync(INT32, IAsyncOperation<IBuffer>**)
//
//   IDeviceInformationStatics (IID c17f100e-3a46-4a78-8013-769dc9b97390)
//     6 CreateFromIdAsync               7 CreateFromIdAsyncAdditionalProperties
//     8 FindAllAsync()                  9 FindAllAsyncDeviceClass
//    10 FindAllAsyncAqsFilter(HSTRING, IAsyncOperation<DeviceInformationCollection>**)
//   IDeviceInformation (IID aba0fb95-4398-489d-8e44-e6130927011f)
//     6 get_Id(HSTRING*)                  7 get_Name(HSTRING*)
//   IVectorView<T> (default interface of DeviceInformationCollection;
//   "requires" IIterable<T> as a *separate* QI'd interface, not vtable
//   inheritance — same rule as IAsyncOperation/IAsyncInfo):
//     6 GetAt(UINT32 index, T_abi* item)  7 get_Size(UINT32*)
//     8 IndexOf                           9 GetMany
//   IIterable<T>   6 First(IIterator<T>**)          (reachable by QI only)
//   IIterator<T>   6 get_Current(T*)  7 get_HasCurrent(boolean*)  8 MoveNext(boolean*)
//   IAsyncInfo (IID 00000036-0000-0000-c000-000000000046; QI'd from the op)
//     6 get_Id(UINT32*)      7 get_Status(INT32*)       8 get_ErrorCode(HRESULT*)
//     9 Cancel()            10 Close()
//   IAsyncOperation<T> (separate interface; "requires" IAsyncInfo, its vtable
//   is IInspectable + 3 methods — it does NOT embed IAsyncInfo's slots, so
//   get_Status/get_ErrorCode/Cancel/Close go through a QueryInterface to
//   IAsyncInfo, exactly as C++/WinRT's consume_Windows_Foundation_IAsyncInfo):
//     6 put_Completed(void*)       7 get_Completed(void**)      8 GetResults(T*)
//
// The header property is `ILampArray::LampCount` (slot 11); there is no
// `get_LedCount` in the SDK interface. This file exposes that count as JSON
// `ledCount` (SignalRGB's naming).
//
// Async waiting QIs each operation for IAsyncInfo and polls get_Status (slot 7
// of that interface) with Sleep(5) up to 3 s; once Completed it calls GetResults
// at slot 8 of the operation's own vtable; on timeout it calls Cancel() and
// returns HRESULT_FROM_WIN32(ERROR_TIMEOUT). No Completed handler is needed.
//
// Threading: every entry point balances RoInitialize(RO_INIT_MULTITHREADED) /
// RoUninitialize per call. RPC_E_CHANGED_MODE (COM already initialized in a
// different apartment by the same thread) is treated as success and does NOT
// call RoUninitialize.
//
// Return contract for every exported wdl_* entry point: >= 0 on success,
// negative on failure. Failures are either the raw negative HRESULT from
// WinRT/COM or one of the local HRESULTs below (E_INVALIDARG, E_POINTER,
// E_FAIL, E_OUTOFMEMORY, E_ABORT, HRESULT_FROM_WIN32(ERROR_TIMEOUT)).
// Nothing throws across the FFI boundary.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#define WDL_E_INVALIDARG    ((int32_t)0x80070057u) // E_INVALIDARG
#define WDL_E_POINTER       ((int32_t)0x80004003u) // E_POINTER
#define WDL_E_FAIL          ((int32_t)0x80004005u) // E_FAIL
#define WDL_E_OUTOFMEMORY   ((int32_t)0x8007000Eu) // E_OUTOFMEMORY
#define WDL_E_ABORT         ((int32_t)0x80004004u) // E_ABORT (async canceled)
#define WDL_E_TIMEOUT       ((int32_t)0x800705B4u) // HRESULT_FROM_WIN32(ERROR_TIMEOUT)
#define WDL_E_CHANGED_MODE  ((int32_t)0x80010106u) // RPC_E_CHANGED_MODE

#define WDL_AWAIT_TIMEOUT_MS 3000
#define WDL_MAX_ITEMS 512
#define WDL_MAX_ID_CHARS 1024
#define WDL_MAX_NAME_CHARS 512

// ---------------------------------------------------------------- string builder

typedef struct {
    char *p;
    size_t len, cap;
    int oom;
} Sb;

static int sb_reserve(Sb *s, size_t extra) {
    if (s->oom) return 0;
    if (s->len + extra + 1 <= s->cap) return 1;
    size_t nc = s->cap ? s->cap * 2 : 1024;
    while (nc < s->len + extra + 1) {
        if (nc > ((size_t)1 << 30)) {
            s->oom = 1;
            return 0;
        }
        nc *= 2;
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
    if (!sb_reserve(s, 1)) return;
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

// JSON string escaping for UTF-8 bytes: quote/backslash/control escaped, other
// bytes (including multi-byte UTF-8 continuations) pass through.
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

// ---------------------------------------------------------------- combase dynamic API

typedef struct {
    HMODULE mod;
    HRESULT (WINAPI *ro_initialize)(int32_t init_type);
    void (WINAPI *ro_uninitialize)(void);
    HRESULT (WINAPI *ro_get_activation_factory)(void *class_id, const void *iid, void **factory);
    HRESULT (WINAPI *windows_create_string)(const wchar_t *src, uint32_t len, void **out);
    HRESULT (WINAPI *windows_delete_string)(void *hstr);
    const wchar_t *(WINAPI *windows_get_string_raw_buffer)(void *hstr, uint32_t *len);
} WdlApi;

static WdlApi g_wdl;
static LONG g_wdl_state; // 0 untried, 1 loading, 2 ready, 3 failed

static int wdl_api_ready(void) {
    LONG st = InterlockedCompareExchange(&g_wdl_state, 0, 0);
    if (st == 2) return 1;
    if (st == 3) return 0;
    if (st == 0 && InterlockedCompareExchange(&g_wdl_state, 1, 0) == 0) {
        HMODULE mod = LoadLibraryW(L"combase.dll");
        if (mod) {
            g_wdl.ro_initialize =
                (HRESULT (WINAPI *)(int32_t))GetProcAddress(mod, "RoInitialize");
            g_wdl.ro_uninitialize =
                (void (WINAPI *)(void))GetProcAddress(mod, "RoUninitialize");
            g_wdl.ro_get_activation_factory =
                (HRESULT (WINAPI *)(void *, const void *, void **))GetProcAddress(
                    mod, "RoGetActivationFactory");
            g_wdl.windows_create_string =
                (HRESULT (WINAPI *)(const wchar_t *, uint32_t, void **))GetProcAddress(
                    mod, "WindowsCreateString");
            g_wdl.windows_delete_string =
                (HRESULT (WINAPI *)(void *))GetProcAddress(mod, "WindowsDeleteString");
            g_wdl.windows_get_string_raw_buffer =
                (const wchar_t *(WINAPI *)(void *, uint32_t *))GetProcAddress(
                    mod, "WindowsGetStringRawBuffer");
            if (g_wdl.ro_initialize && g_wdl.ro_uninitialize &&
                g_wdl.ro_get_activation_factory && g_wdl.windows_create_string &&
                g_wdl.windows_delete_string && g_wdl.windows_get_string_raw_buffer) {
                g_wdl.mod = mod;
                InterlockedExchange(&g_wdl_state, 2);
                return 1;
            }
            FreeLibrary(mod);
        }
        memset(&g_wdl, 0, sizeof g_wdl);
        InterlockedExchange(&g_wdl_state, 3);
        return 0;
    }
    // Another thread is loading; wait briefly for its verdict.
    for (int i = 0; i < 2000; i++) {
        st = InterlockedCompareExchange(&g_wdl_state, 0, 0);
        if (st == 2) return 1;
        if (st == 3) return 0;
        Sleep(1);
    }
    return 0;
}

// Balanced per-call Windows Runtime initialization (RO_INIT_MULTITHREADED = 1).
// Returns 0 when the thread is usable; *need_uninit says whether RoUninitialize
// must be called at exit. RPC_E_CHANGED_MODE means COM was already initialized
// in another apartment mode on this thread: activation still works and
// RoUninitialize must not be called.
static int32_t wdl_enter(int *need_uninit) {
    *need_uninit = 0;
    if (!wdl_api_ready()) return WDL_E_FAIL;
    HRESULT hr = g_wdl.ro_initialize(1);
    if (hr >= 0) {
        *need_uninit = 1;
        return 0;
    }
    if ((int32_t)hr == WDL_E_CHANGED_MODE) return 0;
    return (int32_t)hr;
}

static void wdl_leave(int need_uninit) {
    if (need_uninit) g_wdl.ro_uninitialize();
}

// ---------------------------------------------------------------- GUIDs (SDK values)

typedef struct {
    uint32_t d1;
    uint16_t d2;
    uint16_t d3;
    uint8_t d4[8];
} WdlGuid;

// Windows.Devices.Lights.ILampArrayStatics
static const WdlGuid kIidILampArrayStatics = {
    0x7bb8c98du, 0x5fc1u, 0x452du, { 0xbb, 0x1f, 0x4a, 0xd4, 0x10, 0xd3, 0x98, 0xff }
};

// Windows.Devices.Lights.ILampArray (default interface of LampArray; QI target)
static const WdlGuid kIidILampArray = {
    0x7ace9787u, 0xc8a0u, 0x4e95u, { 0xa1, 0xe0, 0xd5, 0x86, 0x76, 0x53, 0x86, 0x49 }
};

// Windows.Devices.Enumeration.IDeviceInformationStatics
static const WdlGuid kIidIDeviceInformationStatics = {
    0xc17f100eu, 0x3a46u, 0x4a78u, { 0x80, 0x13, 0x76, 0x9d, 0xc9, 0xb9, 0x73, 0x90 }
};

// Windows.Devices.Enumeration.IDeviceInformation
static const WdlGuid kIidIDeviceInformation = {
    0xaba0fb95u, 0x4398u, 0x489du, { 0x8e, 0x44, 0xe6, 0x13, 0x09, 0x27, 0x01, 0x1f }
};

// Windows.Foundation.IAsyncInfo (winrt/asyncinfo.h)
static const WdlGuid kIidIAsyncInfo = {
    0x00000036u, 0x0000u, 0x0000u, { 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 }
};

// ---------------------------------------------------------------- ABI helpers

static void **wdl_vtbl(void *obj) {
    return obj ? *(void ***)obj : NULL;
}

static void wdl_release(void *obj) {
    if (!obj) return;
    void **vt = wdl_vtbl(obj);
    if (!vt || !vt[2]) return;
    ((uint32_t (WINAPI *)(void *))vt[2])(obj);
}

// IUnknown::QueryInterface (slot 0). On failure *out stays NULL.
static int32_t wdl_qi(void *obj, const WdlGuid *iid, void **out) {
    *out = NULL;
    if (!obj || !iid) return WDL_E_INVALIDARG;
    void **vt = wdl_vtbl(obj);
    if (!vt || !vt[0]) return WDL_E_FAIL;
    void *res = NULL;
    int32_t hr = ((int32_t (WINAPI *)(void *, const WdlGuid *, void **))vt[0])(obj, iid, &res);
    if (hr < 0) return hr;
    if (!res) return WDL_E_POINTER;
    *out = res;
    return 0;
}

// QueryInterface an IAsyncOperation<T> for IAsyncInfo. WinRT async operations
// implement IAsyncInfo as a *separate* interface ("requires" in IDL, not COM
// vtable inheritance): the operation vtable itself is IUnknown/IInspectable
// followed by put_Completed (6), get_Completed (7), GetResults (8), while
// IAsyncInfo has its own vtable: get_Id (6), get_Status (7), get_ErrorCode (8),
// Cancel (9), Close (10). (C++/WinRT's consume_...::Status() QIs for
// IAsyncInfo the same way.)
static int32_t wdl_qi_async_info(void *op, void **out_ai) {
    *out_ai = NULL;
    if (!op) return WDL_E_POINTER;
    void **vt = wdl_vtbl(op);
    if (!vt || !vt[0]) return WDL_E_FAIL;
    void *ai = NULL;
    int32_t hr = ((int32_t (WINAPI *)(void *, const WdlGuid *, void **))vt[0])(
        op, &kIidIAsyncInfo, &ai);
    if (hr < 0) return hr;
    if (!ai) return WDL_E_POINTER;
    *out_ai = ai;
    return 0;
}

// IAsyncInfo::Close (slot 10 of the QI'd IAsyncInfo vtable). Releases the
// async operation's resources; called before the operation itself is released.
static void wdl_close_async(void *op) {
    if (!op) return;
    void *ai = NULL;
    if (wdl_qi_async_info(op, &ai) < 0) return;
    void **vt = wdl_vtbl(ai);
    if (vt && vt[10]) ((int32_t (WINAPI *)(void *))vt[10])(ai);
    wdl_release(ai);
}

// UTF-8 -> HSTRING. On failure *out stays NULL.
static int32_t wdl_hstring_from_utf8(const char *utf8, void **out) {
    *out = NULL;
    if (!utf8) return WDL_E_INVALIDARG;
    if (!wdl_api_ready()) return WDL_E_FAIL;
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    if (n <= 0) return WDL_E_INVALIDARG;
    if (n > 4096) return WDL_E_INVALIDARG; // bound device / selector ids
    wchar_t *w = (wchar_t *)malloc((size_t)n * sizeof(wchar_t));
    if (!w) return WDL_E_OUTOFMEMORY;
    if (MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w, n) <= 0) {
        free(w);
        return WDL_E_INVALIDARG;
    }
    void *h = NULL;
    HRESULT hr = g_wdl.windows_create_string(w, (uint32_t)(n - 1), &h);
    free(w);
    if (hr < 0 || !h) {
        if (h) g_wdl.windows_delete_string(h);
        *out = NULL;
        return hr < 0 ? (int32_t)hr : WDL_E_FAIL;
    }
    *out = h;
    return 0;
}

// HSTRING -> UTF-8 into out[cap]; returns bytes written, 0 when null/empty.
static int wdl_hstring_to_utf8(void *hstr, char *out, size_t cap) {
    if (!out || cap == 0) return 0;
    out[0] = 0;
    if (!hstr || !wdl_api_ready()) return 0;
    uint32_t wlen = 0;
    const wchar_t *w = g_wdl.windows_get_string_raw_buffer(hstr, &wlen);
    if (!w || wlen == 0) return 0;
    if (wlen > 65535u) wlen = 65535u;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, (int)wlen, out, (int)(cap - 1u), NULL, NULL);
    if (n <= 0) {
        out[0] = 0;
        return 0;
    }
    if ((size_t)n >= cap) n = (int)(cap - 1u);
    out[n] = 0;
    return n;
}

// Activates a WinRT runtime class factory with an explicit IID.
static int32_t wdl_activate(const wchar_t *class_id, const WdlGuid *iid, void **out_factory) {
    *out_factory = NULL;
    if (!class_id || !iid) return WDL_E_INVALIDARG;
    uint32_t len = 0;
    while (class_id[len]) len++; // manual length; wcslen is deprecated
    void *h = NULL;
    HRESULT hr = g_wdl.windows_create_string(class_id, len, &h);
    if (hr < 0 || !h) {
        if (h) g_wdl.windows_delete_string(h);
        return hr < 0 ? (int32_t)hr : WDL_E_FAIL;
    }
    void *fac = NULL;
    hr = g_wdl.ro_get_activation_factory(h, iid, &fac);
    g_wdl.windows_delete_string(h);
    if (hr < 0) return (int32_t)hr;
    if (!fac) return WDL_E_FAIL;
    *out_factory = fac;
    return 0;
}

// Polls IAsyncInfo::get_Status (slot 7 of the QI'd IAsyncInfo vtable) until
// terminal; on Completed calls the operation's GetResults (slot 8). Bounded by
// timeout_ms. On timeout Cancel() (IAsyncInfo slot 9) and return
// HRESULT_FROM_WIN32(ERROR_TIMEOUT).
static int32_t wdl_await(void *op, int32_t timeout_ms, void **out_result) {
    if (out_result) *out_result = NULL;
    if (!op) return WDL_E_POINTER;
    void **opvt = wdl_vtbl(op);
    if (!opvt || !opvt[8]) return WDL_E_FAIL; // IAsyncOperation<T>::GetResults
    void *ai = NULL;
    int32_t qhr = wdl_qi_async_info(op, &ai);
    if (qhr < 0) return qhr;
    void **vt = wdl_vtbl(ai);
    if (!vt || !vt[7]) {
        wdl_release(ai);
        return WDL_E_FAIL;
    }
    int32_t (WINAPI *get_status)(void *, int32_t *) =
        (int32_t (WINAPI *)(void *, int32_t *))vt[7];
    uint64_t start = GetTickCount64();
    int32_t rc = 0;
    for (;;) {
        int32_t status = 0;
        int32_t hr = get_status(ai, &status);
        if (hr < 0) { rc = hr; break; }
        if (status == 1) { // Completed
            void *res = NULL;
            hr = ((int32_t (WINAPI *)(void *, void **))opvt[8])(op, &res); // GetResults
            if (hr < 0) {
                rc = hr;
            } else {
                if (out_result) *out_result = res;
                else if (res) wdl_release(res);
                rc = 0;
            }
            break;
        }
        if (status == 2 || status == 3) { // Canceled / Error
            int32_t ecode = 0;
            if (vt[8]) {
                int32_t hr2 = ((int32_t (WINAPI *)(void *, int32_t *))vt[8])(ai, &ecode);
                if (hr2 >= 0 && ecode != 0) { rc = ecode; break; }
            }
            rc = status == 2 ? WDL_E_ABORT : WDL_E_FAIL;
            break;
        }
        if (status != 0) { rc = WDL_E_FAIL; break; } // unexpected enum value
        if (GetTickCount64() - start >= (uint64_t)timeout_ms) {
            if (vt[9]) ((int32_t (WINAPI *)(void *))vt[9])(ai); // Cancel
            rc = WDL_E_TIMEOUT;
            break;
        }
        Sleep(5);
    }
    wdl_release(ai);
    return rc;
}

// FromIdAsync(id) -> awaited & QI'd ILampArray*. NULL on failure with negative rc.
static int32_t wdl_lamp_from_hstring(void *lamp_factory, void *id_hstr, void **out_lamp) {
    *out_lamp = NULL;
    if (!lamp_factory || !id_hstr) return WDL_E_INVALIDARG;
    void **vt = wdl_vtbl(lamp_factory);
    if (!vt || !vt[7]) return WDL_E_FAIL; // ILampArrayStatics::FromIdAsync
    void *op = NULL;
    int32_t hr = ((int32_t (WINAPI *)(void *, void *, void **))vt[7])(lamp_factory, id_hstr, &op);
    if (hr < 0) return hr;
    if (!op) return WDL_E_POINTER;
    void *lamp_raw = NULL;
    int32_t rc = wdl_await(op, WDL_AWAIT_TIMEOUT_MS, &lamp_raw);
    wdl_close_async(op);
    wdl_release(op);
    if (rc < 0) return rc;
    if (!lamp_raw) return WDL_E_POINTER;
    // IAsyncOperation<LampArray>::GetResults yields the runtime class's default
    // interface (ILampArray); QI defensively in case it is a bare IInspectable.
    void *lamp = NULL;
    int32_t qhr = wdl_qi(lamp_raw, &kIidILampArray, &lamp);
    wdl_release(lamp_raw);
    if (qhr < 0) return qhr;
    *out_lamp = lamp;
    return 0;
}

// ILampArray int32 property (slots 10 LampArrayKind, 11 LampCount).
static int32_t wdl_lamp_get_i32(void *lamp, int slot, int32_t *out) {
    *out = 0;
    void **vt = wdl_vtbl(lamp);
    if (!vt || !vt[slot]) return WDL_E_FAIL;
    int32_t v = 0;
    int32_t hr = ((int32_t (WINAPI *)(void *, int32_t *))vt[slot])(lamp, &v);
    if (hr < 0) return hr;
    *out = v;
    return 0;
}

// ILampArray::get_IsEnabled (slot 14) -> 0/1 in *out.
static int32_t wdl_lamp_enabled(void *lamp, uint8_t *out) {
    *out = 0;
    void **vt = wdl_vtbl(lamp);
    if (!vt || !vt[14]) return WDL_E_FAIL;
    uint8_t b = 0;
    int32_t hr = ((int32_t (WINAPI *)(void *, uint8_t *))vt[14])(lamp, &b);
    if (hr < 0) return hr;
    *out = b ? 1u : 0u;
    return 0;
}

// ABI::Windows::UI::Color = { BYTE A; BYTE R; BYTE G; BYTE B; } (windows.ui.h).
// A 4-byte POD passed by value follows the MS x64 ABI as a 32-bit register slot,
// matching the MIDL signature `SetColor(ABI::Windows::UI::Color desiredColor)`.
typedef struct {
    uint8_t A;
    uint8_t R;
    uint8_t G;
    uint8_t B;
} WdlColor;

typedef int32_t (WINAPI *WdlSetColorFn)(void *self, WdlColor color);
typedef int32_t (WINAPI *WdlSetColorsForIndicesFn)(void *self, uint32_t colors_len,
                                                   WdlColor *colors, uint32_t indices_len,
                                                   int32_t *indices);

// ---------------------------------------------------------------- exports

// Enumerate present LampArray devices as a JSON array:
//   [{"id":"...","name":"...","ledCount":N,"kind":N,"enabled":bool}, ...]
// Only DeviceInformation entries from the LampArray selector that actually
// resolve through ILampArrayStatics::FromIdAsync are included. Returns bytes
// written (excluding the trailing NUL; "[]" -> 2), -(needed) when `cap` is too
// small, or a negative HRESULT on failure.
int32_t wdl_list_json(char *out, size_t cap) {
    if (!out || cap == 0) return WDL_E_INVALIDARG;
    int need_uninit = 0;
    int32_t rc = 0;
    int32_t hr = wdl_enter(&need_uninit);
    if (hr < 0) return hr;

    void *lamp_factory = NULL; // ILampArrayStatics
    void *dev_factory = NULL;  // IDeviceInformationStatics
    void *selector = NULL;     // HSTRING
    void *op = NULL;           // IAsyncOperation<DeviceInformationCollection>
    void *collection = NULL;   // IVectorView<DeviceInformation> (default interface)
    Sb s = {0};
    sb_puts(&s, "[");

    hr = wdl_activate(L"Windows.Devices.Lights.LampArray", &kIidILampArrayStatics,
                      &lamp_factory);
    if (hr < 0) { rc = hr; goto done; }
    {
        void **vt = wdl_vtbl(lamp_factory);
        if (!vt || !vt[6]) { rc = WDL_E_FAIL; goto done; } // GetDeviceSelector
        hr = ((int32_t (WINAPI *)(void *, void **))vt[6])(lamp_factory, &selector);
        if (hr < 0) { rc = hr; goto done; }
        if (!selector) { rc = WDL_E_POINTER; goto done; }
    }

    hr = wdl_activate(L"Windows.Devices.Enumeration.DeviceInformation",
                      &kIidIDeviceInformationStatics, &dev_factory);
    if (hr < 0) { rc = hr; goto done; }
    {
        void **vt = wdl_vtbl(dev_factory);
        if (!vt || !vt[10]) { rc = WDL_E_FAIL; goto done; } // FindAllAsyncAqsFilter
        hr = ((int32_t (WINAPI *)(void *, void *, void **))vt[10])(dev_factory, selector, &op);
        if (hr < 0) { rc = hr; goto done; }
        if (!op) { rc = WDL_E_POINTER; goto done; }
    }
    hr = wdl_await(op, WDL_AWAIT_TIMEOUT_MS, &collection);
    wdl_close_async(op);
    wdl_release(op);
    op = NULL;
    if (hr < 0) { rc = hr; goto done; }
    if (!collection) { rc = WDL_E_POINTER; goto done; }

    // DeviceInformationCollection's default interface is
    // IVectorView<DeviceInformation> (IVectorView "requires" IIterable as a
    // separate interface, it does not embed IIterable's vtable). IVectorView:
    // slot 6 GetAt(unsigned index, T_abi* item), slot 7 get_Size(unsigned*).
    // T_abi for the DeviceInformation runtime class is IDeviceInformation*,
    // and we QI each item for IDeviceInformation defensively anyway.
    uint32_t count = 0;
    {
        void **cvt = wdl_vtbl(collection);
        if (!cvt || !cvt[7]) { rc = WDL_E_FAIL; goto done; } // get_Size
        uint32_t sz = 0;
        hr = ((int32_t (WINAPI *)(void *, uint32_t *))cvt[7])(collection, &sz);
        if (hr < 0) { rc = hr; goto done; }
        count = sz;
        if (count > (uint32_t)WDL_MAX_ITEMS) count = (uint32_t)WDL_MAX_ITEMS;
    }

    int first = 1;
    for (uint32_t idx = 0; idx < count; idx++) {
        void **cvt = wdl_vtbl(collection);
        if (!cvt || !cvt[6]) break; // GetAt
        void *item = NULL;
        hr = ((int32_t (WINAPI *)(void *, uint32_t, void **))cvt[6])(collection, idx, &item);
        if (hr < 0 || !item) continue;
        void *di = NULL;
        int32_t dhr = wdl_qi(item, &kIidIDeviceInformation, &di);
        wdl_release(item);
        if (dhr < 0 || !di) continue;

        void *hid = NULL;
        void *hname = NULL;
        void **divt = wdl_vtbl(di);
        if (divt && divt[6]) {
            hr = ((int32_t (WINAPI *)(void *, void **))divt[6])(di, &hid); // get_Id
        }
        if (divt && divt[7]) {
            hr = ((int32_t (WINAPI *)(void *, void **))divt[7])(di, &hname); // get_Name
        }
        char idbuf[WDL_MAX_ID_CHARS];
        char namebuf[WDL_MAX_NAME_CHARS];
        idbuf[0] = 0;
        namebuf[0] = 0;
        if (hid) wdl_hstring_to_utf8(hid, idbuf, sizeof idbuf);
        if (hname) wdl_hstring_to_utf8(hname, namebuf, sizeof namebuf);

        // Probe whether this DeviceInformation id resolves to a LampArray; skip
        // anything that does not (the selector should already filter these).
        if (idbuf[0] && hid) {
            void *lamp = NULL;
            int32_t lhr = wdl_lamp_from_hstring(lamp_factory, hid, &lamp);
            if (lhr >= 0 && lamp) {
                int32_t led_count = 0;
                int32_t kind = 0;
                uint8_t enabled = 0;
                int32_t c1 = wdl_lamp_get_i32(lamp, 11, &led_count); // get_LampCount
                int32_t c2 = wdl_lamp_get_i32(lamp, 10, &kind);     // get_LampArrayKind
                int32_t c3 = wdl_lamp_enabled(lamp, &enabled);
                if (c1 >= 0 && c2 >= 0 && c3 >= 0) {
                    if (!first) sb_putc(&s, ',');
                    first = 0;
                    sb_puts(&s, "{\"id\":");
                    sb_putjson(&s, idbuf);
                    sb_puts(&s, ",\"name\":");
                    sb_putjson(&s, namebuf);
                    char num[128];
                    snprintf(num, sizeof num,
                             ",\"ledCount\":%d,\"kind\":%d,\"enabled\":%s}",
                             (int)led_count, (int)kind, enabled ? "true" : "false");
                    sb_puts(&s, num);
                }
            }
            wdl_release(lamp);
        }
        if (hid) g_wdl.windows_delete_string(hid);
        if (hname) g_wdl.windows_delete_string(hname);
        wdl_release(di);
    }
    sb_puts(&s, "]");

    if (s.oom || !s.p) {
        rc = WDL_E_OUTOFMEMORY;
        goto done;
    }
    {
        int32_t len = (int32_t)s.len;
        if (s.len + 1 > cap) {
            rc = -(int32_t)(s.len + 1); // buffer too small: -(needed)
            goto done;
        }
        memcpy(out, s.p, s.len + 1);
        rc = len;
    }

done:
    free(s.p);
    if (collection) wdl_release(collection);
    if (op) {
        wdl_close_async(op);
        wdl_release(op);
    }
    if (selector) g_wdl.windows_delete_string(selector);
    wdl_release(dev_factory);
    wdl_release(lamp_factory);
    wdl_leave(need_uninit);
    return rc;
}

// Set per-lamp colors on LampArray `id`. `rgb` is a packed RGB triplet array
// (3 bytes per lamp, alpha is forced to 255); `count` is the number of triplets
// requested. Blood's `[u8]` slice ABI passes (ptr, len) before the explicit
// `count` argument (see the required extern
// `set_colors(id: CStr, rgb: [u8], count: i32)`), so this export takes
// `rgb_len` too and clamps count to rgb_len / 3 so it can never read past `rgb`.
// Writes n = min(count, rgb_len/3, LampCount) lamps via
// ILampArray::SetColorsForIndices (slot 26) with indices 0..n-1.
// Returns n on success, or a negative HRESULT.
int32_t wdl_set_colors(const char *id, const uint8_t *rgb, size_t rgb_len, int32_t count) {
    if (!id || !id[0] || !rgb || count <= 0 || rgb_len < 3u) return WDL_E_INVALIDARG;
    uint64_t max_triplets = (uint64_t)(rgb_len / 3u);
    if ((uint64_t)(uint32_t)count > max_triplets) count = (int32_t)max_triplets;
    if (count <= 0) return WDL_E_INVALIDARG;

    int need_uninit = 0;
    int32_t rc = 0;
    int32_t hr = wdl_enter(&need_uninit);
    if (hr < 0) return hr;

    void *factory = NULL; // ILampArrayStatics
    void *idh = NULL;     // HSTRING
    void *lamp = NULL;    // ILampArray
    WdlColor *colors = NULL;
    int32_t *indices = NULL;

    hr = wdl_activate(L"Windows.Devices.Lights.LampArray", &kIidILampArrayStatics, &factory);
    if (hr < 0) { rc = hr; goto done; }
    hr = wdl_hstring_from_utf8(id, &idh);
    if (hr < 0) { rc = hr; goto done; }
    hr = wdl_lamp_from_hstring(factory, idh, &lamp);
    if (hr < 0) { rc = hr; goto done; }

    int32_t lamp_count = 0;
    hr = wdl_lamp_get_i32(lamp, 11, &lamp_count); // get_LampCount
    if (hr < 0) { rc = hr; goto done; }
    int32_t n = count < lamp_count ? count : lamp_count;
    if (n <= 0) { rc = 0; goto done; }

    colors = (WdlColor *)malloc((size_t)n * sizeof(WdlColor));
    indices = (int32_t *)malloc((size_t)n * sizeof(int32_t));
    if (!colors || !indices) { rc = WDL_E_OUTOFMEMORY; goto done; }
    for (int32_t i = 0; i < n; i++) {
        colors[i].A = 255u;
        colors[i].R = rgb[(size_t)i * 3u + 0u];
        colors[i].G = rgb[(size_t)i * 3u + 1u];
        colors[i].B = rgb[(size_t)i * 3u + 2u];
        indices[i] = i;
    }
    {
        void **vt = wdl_vtbl(lamp);
        if (!vt || !vt[26]) { rc = WDL_E_FAIL; goto done; } // SetColorsForIndices
        hr = ((WdlSetColorsForIndicesFn)vt[26])(lamp, (uint32_t)n, colors, (uint32_t)n, indices);
        rc = hr >= 0 ? n : (int32_t)hr;
    }

done:
    free(colors);
    free(indices);
    if (idh) g_wdl.windows_delete_string(idh);
    wdl_release(lamp);
    wdl_release(factory);
    wdl_leave(need_uninit);
    return rc;
}

// Set every lamp of LampArray `id` to one color via ILampArray::SetColor
// (slot 23, Windows.UI.Color by value, alpha 255). Returns the device's
// LampCount on success, or a negative HRESULT.
int32_t wdl_set_color_all(const char *id, uint8_t r, uint8_t g, uint8_t b) {
    if (!id || !id[0]) return WDL_E_INVALIDARG;
    int need_uninit = 0;
    int32_t rc = 0;
    int32_t hr = wdl_enter(&need_uninit);
    if (hr < 0) return hr;

    void *factory = NULL;
    void *idh = NULL;
    void *lamp = NULL;

    hr = wdl_activate(L"Windows.Devices.Lights.LampArray", &kIidILampArrayStatics, &factory);
    if (hr < 0) { rc = hr; goto done; }
    hr = wdl_hstring_from_utf8(id, &idh);
    if (hr < 0) { rc = hr; goto done; }
    hr = wdl_lamp_from_hstring(factory, idh, &lamp);
    if (hr < 0) { rc = hr; goto done; }

    int32_t lamp_count = 0;
    hr = wdl_lamp_get_i32(lamp, 11, &lamp_count);
    if (hr < 0) { rc = hr; goto done; }
    if (lamp_count < 0) { rc = WDL_E_FAIL; goto done; }

    WdlColor c;
    c.A = 255u;
    c.R = r;
    c.G = g;
    c.B = b;
    {
        void **vt = wdl_vtbl(lamp);
        if (!vt || !vt[23]) { rc = WDL_E_FAIL; goto done; } // SetColor
        hr = ((WdlSetColorFn)vt[23])(lamp, c);
        rc = hr >= 0 ? lamp_count : (int32_t)hr;
    }

done:
    if (idh) g_wdl.windows_delete_string(idh);
    wdl_release(lamp);
    wdl_release(factory);
    wdl_leave(need_uninit);
    return rc;
}

// ILampArray::get_IsEnabled (slot 14) for LampArray `id`: 1 when enabled, 0
// when not, negative HRESULT on failure/unknown id.
int32_t wdl_is_enabled(const char *id) {
    if (!id || !id[0]) return WDL_E_INVALIDARG;
    int need_uninit = 0;
    int32_t rc = 0;
    int32_t hr = wdl_enter(&need_uninit);
    if (hr < 0) return hr;

    void *factory = NULL;
    void *idh = NULL;
    void *lamp = NULL;

    hr = wdl_activate(L"Windows.Devices.Lights.LampArray", &kIidILampArrayStatics, &factory);
    if (hr < 0) { rc = hr; goto done; }
    hr = wdl_hstring_from_utf8(id, &idh);
    if (hr < 0) { rc = hr; goto done; }
    hr = wdl_lamp_from_hstring(factory, idh, &lamp);
    if (hr < 0) { rc = hr; goto done; }

    uint8_t enabled = 0;
    hr = wdl_lamp_enabled(lamp, &enabled);
    rc = hr >= 0 ? (int32_t)enabled : (int32_t)hr;

done:
    if (idh) g_wdl.windows_delete_string(idh);
    wdl_release(lamp);
    wdl_release(factory);
    wdl_leave(need_uninit);
    return rc;
}

// ILampArray::put_IsEnabled (slot 15, ABI boolean = 1 byte).
static int32_t wdl_lamp_set_enabled(void *lamp, uint8_t value) {
    void **vt = wdl_vtbl(lamp);
    if (!vt || !vt[15]) return WDL_E_FAIL;
    int32_t hr = ((int32_t (WINAPI *)(void *, uint8_t))vt[15])(lamp, value ? 1u : 0u);
    return hr < 0 ? hr : 0;
}

// Enables or disables Dynamic Lighting control for LampArray `id`: returns 1
// on success, negative HRESULT on failure/unknown id.
int32_t wdl_set_enabled(const char *id, int32_t enable) {
    if (!id || !id[0]) return WDL_E_INVALIDARG;
    int need_uninit = 0;
    int32_t rc = 0;
    int32_t hr = wdl_enter(&need_uninit);
    if (hr < 0) return hr;
    void *factory = NULL;
    void *idh = NULL;
    void *lamp = NULL;
    hr = wdl_activate(L"Windows.Devices.Lights.LampArray", &kIidILampArrayStatics, &factory);
    if (hr < 0) { rc = hr; goto done; }
    hr = wdl_hstring_from_utf8(id, &idh);
    if (hr < 0) { rc = hr; goto done; }
    hr = wdl_lamp_from_hstring(factory, idh, &lamp);
    if (hr < 0) { rc = hr; goto done; }
    hr = wdl_lamp_set_enabled(lamp, enable != 0 ? 1u : 0u);
    rc = hr >= 0 ? 1 : (int32_t)hr;
done:
    if (idh) g_wdl.windows_delete_string(idh);
    wdl_release(lamp);
    wdl_release(factory);
    wdl_leave(need_uninit);
    return rc;
}
