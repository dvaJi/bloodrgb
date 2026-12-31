// Windows WinUSB raw-USB enumeration and I/O shim for bloodrgb.
// winusb.dll is loaded dynamically (LoadLibraryW + GetProcAddress) so the
// package needs no extra import library beyond kernel32/setupapi/advapi32.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <setupapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "rawusb_win.h"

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

// ---------------------------------------------------------------- WinUSB dynamic API

// WINUSB_SETUP_PACKET from winusb.h (8 bytes: 1 + 1 + 2 + 2 + 2).
#pragma pack(push, 1)
typedef struct {
    UCHAR RequestType;
    UCHAR Request;
    USHORT Value;
    USHORT Index;
    USHORT Length;
} RusbSetupPacket;
#pragma pack(pop)

typedef struct {
    HMODULE mod;
    int tried;
    BOOL (WINAPI *initialize)(HANDLE, void **);
    BOOL (WINAPI *free_iface)(void *);
    BOOL (WINAPI *control)(void *, RusbSetupPacket, PUCHAR, ULONG, PULONG, LPOVERLAPPED);
    BOOL (WINAPI *read_pipe)(void *, UCHAR, PUCHAR, ULONG, PULONG, LPOVERLAPPED);
    BOOL (WINAPI *write_pipe)(void *, UCHAR, PUCHAR, ULONG, PULONG, LPOVERLAPPED);
    BOOL (WINAPI *get_result)(void *, LPOVERLAPPED, LPDWORD, BOOL);
} RusbApi;

static RusbApi g_api;

static int rusb_api_ready(void) {
    if (g_api.mod) return 1;
    if (g_api.tried) return 0;
    g_api.tried = 1;
    HMODULE mod = LoadLibraryW(L"winusb.dll");
    if (!mod) return 0;
    g_api.initialize = (BOOL (WINAPI *)(HANDLE, void **))GetProcAddress(mod, "WinUsb_Initialize");
    g_api.free_iface = (BOOL (WINAPI *)(void *))GetProcAddress(mod, "WinUsb_Free");
    g_api.control = (BOOL (WINAPI *)(void *, RusbSetupPacket, PUCHAR, ULONG, PULONG, LPOVERLAPPED))GetProcAddress(mod, "WinUsb_ControlTransfer");
    g_api.read_pipe = (BOOL (WINAPI *)(void *, UCHAR, PUCHAR, ULONG, PULONG, LPOVERLAPPED))GetProcAddress(mod, "WinUsb_ReadPipe");
    g_api.write_pipe = (BOOL (WINAPI *)(void *, UCHAR, PUCHAR, ULONG, PULONG, LPOVERLAPPED))GetProcAddress(mod, "WinUsb_WritePipe");
    g_api.get_result = (BOOL (WINAPI *)(void *, LPOVERLAPPED, LPDWORD, BOOL))GetProcAddress(mod, "WinUsb_GetOverlappedResult");
    if (!g_api.initialize || !g_api.free_iface || !g_api.control || !g_api.read_pipe ||
        !g_api.write_pipe || !g_api.get_result) {
        FreeLibrary(mod);
        memset(&g_api, 0, sizeof g_api);
        g_api.tried = 1;
        return 0;
    }
    g_api.mod = mod;
    return 1;
}

// ---------------------------------------------------------------- enumeration

// GUID_DEVINTERFACE_USB_DEVICE {a5dcbf10-6530-11d2-901f-00c04fb951ed}
static const GUID kUsbDeviceGuid = {
    0xa5dcbf10, 0x6530, 0x11d2, { 0x90, 0x1f, 0x00, 0xc0, 0x4f, 0xb9, 0x51, 0xed }
};

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int ieq_prefix(const char *s, const char *tag) {
    for (size_t i = 0; tag[i]; i++) {
        char a = s[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (a != tag[i]) return 0;
    }
    return 1;
}

// Finds case-insensitive `tag` ("vid_" / "pid_") in `path` and parses up to four
// hex digits after it. Returns 1 when an id was parsed into `*out`.
static int parse_usb_id(const char *path, const char *tag, uint16_t *out) {
    if (!path || !tag) return 0;
    for (const char *p = path; *p; p++) {
        if (!ieq_prefix(p, tag)) continue;
        const char *q = p + strlen(tag);
        unsigned v = 0;
        int digits = 0;
        while (digits < 4) {
            int h = hex_nibble(*q);
            if (h < 0) break;
            v = (v << 4) | (unsigned)h;
            q++;
            digits++;
        }
        if (digits > 0) {
            *out = (uint16_t)v;
            return 1;
        }
    }
    return 0;
}

static void query_product(HDEVINFO ds, SP_DEVINFO_DATA *devinfo, char *out, size_t cap) {
    if (cap == 0) return;
    out[0] = 0;
    char buf[512];
    DWORD type = 0, req = 0;
    if (SetupDiGetDeviceRegistryPropertyA(ds, devinfo, SPDRP_FRIENDLYNAME, &type,
                                          (PBYTE)buf, sizeof buf, &req) &&
        (type == REG_SZ || type == REG_MULTI_SZ)) {
        buf[sizeof buf - 1] = 0;
        snprintf(out, cap, "%s", buf);
        if (out[0]) return;
    }
    if (SetupDiGetDeviceRegistryPropertyA(ds, devinfo, SPDRP_DEVICEDESC, &type,
                                          (PBYTE)buf, sizeof buf, &req) &&
        (type == REG_SZ || type == REG_MULTI_SZ)) {
        buf[sizeof buf - 1] = 0;
        snprintf(out, cap, "%s", buf);
    }
}

int32_t rusb_list_json(char *out, size_t cap) {
    if (!out || cap == 0) return -1;
    int api_ok = rusb_api_ready();
    HDEVINFO ds = SetupDiGetClassDevsA(&kUsbDeviceGuid, NULL, NULL,
                                       DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (ds == INVALID_HANDLE_VALUE) return -2;

    Sb s = {0};
    sb_puts(&s, "[");
    int first = 1;
    SP_DEVICE_INTERFACE_DATA did;
    memset(&did, 0, sizeof did);
    did.cbSize = sizeof(SP_DEVICE_INTERFACE_DATA);

    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(ds, NULL, &kUsbDeviceGuid, i, &did); i++) {
        DWORD need = 0;
        SetupDiGetDeviceInterfaceDetailA(ds, &did, NULL, 0, &need, NULL);
        if (need == 0) continue;
        PSP_DEVICE_INTERFACE_DETAIL_DATA_A det =
            (PSP_DEVICE_INTERFACE_DETAIL_DATA_A)malloc(need);
        if (!det) continue;
        det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);
        SP_DEVINFO_DATA devinfo;
        memset(&devinfo, 0, sizeof devinfo);
        devinfo.cbSize = sizeof(SP_DEVINFO_DATA);
        if (!SetupDiGetDeviceInterfaceDetailA(ds, &did, det, need, &need, &devinfo)) {
            free(det);
            continue;
        }
        const char *path = det->DevicePath;
        uint16_t vid = 0, pid = 0;
        if (!parse_usb_id(path, "vid_", &vid) || !parse_usb_id(path, "pid_", &pid)) {
            free(det);
            continue;
        }
        char product[512];
        query_product(ds, &devinfo, product, sizeof product);

        int winusb = 0;
        if (api_ok) {
            HANDLE f = CreateFileA(path, GENERIC_READ | GENERIC_WRITE,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                                   OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
            if (f != INVALID_HANDLE_VALUE) {
                void *iface = NULL;
                if (g_api.initialize(f, &iface) && iface) {
                    winusb = 1;
                    g_api.free_iface(iface);
                }
                CloseHandle(f);
            }
        }

        if (!first) sb_putc(&s, ',');
        first = 0;
        sb_puts(&s, "{\"path\":");
        sb_putjson(&s, path);
        char num[64];
        snprintf(num, sizeof num, ",\"vendorId\":%u", (unsigned)vid);
        sb_puts(&s, num);
        snprintf(num, sizeof num, ",\"productId\":%u", (unsigned)pid);
        sb_puts(&s, num);
        sb_puts(&s, ",\"product\":");
        sb_putjson(&s, product);
        sb_puts(&s, winusb ? ",\"winusb\":true}" : ",\"winusb\":false}");
        free(det);
    }
    sb_puts(&s, "]");
    SetupDiDestroyDeviceInfoList(ds);

    if (s.oom || !s.p) {
        free(s.p);
        return -3;
    }
    int32_t len = (int32_t)s.len;
    if (s.len + 1 > cap) {
        free(s.p);
        return -(len + 1);
    }
    memcpy(out, s.p, s.len + 1);
    free(s.p);
    return len;
}

// ---------------------------------------------------------------- handles

#define RUSB_MAGIC 0x52555342u

typedef struct {
    uint32_t magic;
    HANDLE file;
    void *iface;
    uint16_t vid;
    uint16_t pid;
} RusbHandle;

int64_t rusb_open(const char *path) {
    if (!path || !path[0]) return 0;
    if (!rusb_api_ready()) return 0;
    HANDLE file = CreateFileA(path, GENERIC_READ | GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                              OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
    if (file == INVALID_HANDLE_VALUE) return 0;
    void *iface = NULL;
    if (!g_api.initialize(file, &iface) || !iface) {
        CloseHandle(file);
        return 0;
    }
    RusbHandle *h = (RusbHandle *)malloc(sizeof(RusbHandle));
    if (!h) {
        g_api.free_iface(iface);
        CloseHandle(file);
        return 0;
    }
    uint16_t vid = 0, pid = 0;
    parse_usb_id(path, "vid_", &vid);
    parse_usb_id(path, "pid_", &pid);
    h->magic = RUSB_MAGIC;
    h->file = file;
    h->iface = iface;
    h->vid = vid;
    h->pid = pid;
    return (int64_t)(intptr_t)h;
}

void rusb_close(int64_t hh) {
    if (!hh) return;
    RusbHandle *h = (RusbHandle *)(intptr_t)hh;
    if (h->magic != RUSB_MAGIC) return;
    h->magic = 0;
    if (h->iface && g_api.free_iface) g_api.free_iface(h->iface);
    if (h->file) CloseHandle(h->file);
    free(h);
}

// Waits for an overlapped WinUSB transfer that has already been started. A
// timeout cancels the request (CancelIoEx) and drains it before returning so
// the caller's buffer and OVERLAPPED stay valid. Returns bytes transferred
// (>= 0) or a negative error; -1 when the wait timed out.
static int32_t rusb_finish(HANDLE file, void *iface, OVERLAPPED *ov, BOOL started_ok,
                           DWORD start_err, DWORD transferred, int32_t timeout_ms) {
    DWORD got = 0;
    if (started_ok) {
        // Completed synchronously; WinUSB filled *lpNumberOfBytesTransferred.
        if (g_api.get_result(iface, ov, &got, FALSE)) return (int32_t)got;
        return (int32_t)transferred;
    }
    if (start_err != ERROR_IO_PENDING) return -(int32_t)start_err;
    DWORD w = WaitForSingleObject(ov->hEvent,
                                  timeout_ms < 0 ? INFINITE : (DWORD)timeout_ms);
    if (w == WAIT_OBJECT_0) {
        if (!g_api.get_result(iface, ov, &got, FALSE)) return -(int32_t)GetLastError();
        return (int32_t)got;
    }
    // Timeout (or a wait failure): cancel and wait for completion so the
    // transfer buffer and OVERLAPPED stay alive until the driver is done.
    CancelIoEx(file, ov);
    WaitForSingleObject(ov->hEvent, INFINITE);
    DWORD dummy = 0;
    g_api.get_result(iface, ov, &dummy, FALSE);
    return -1;
}

int32_t rusb_control_transfer(int64_t hh, int32_t request_type, int32_t request,
                              int32_t value, int32_t index, const uint8_t *data,
                              int32_t len, int32_t timeout_ms,
                              uint8_t *out, int32_t out_cap) {
    if (!hh) return -1;
    RusbHandle *h = (RusbHandle *)(intptr_t)hh;
    if (h->magic != RUSB_MAGIC) return -1;
    if (!rusb_api_ready()) return -2;
    if (len < 0 || len > 0xFFFF) return -3;
    if (out_cap < 0) return -3;

    int is_in = ((request_type & 0x80) != 0);
    uint8_t *buf;
    ULONG xfer;
    if (is_in) {
        if (len == 0) return 0;
        if (!out || out_cap <= 0) return -4;
        int32_t use = len < out_cap ? len : out_cap;
        if (use <= 0) return -4;
        buf = out;
        xfer = (ULONG)use;
    } else {
        if (len == 0) return 0;
        if (!data) return -4;
        buf = (uint8_t *)data;
        xfer = (ULONG)len;
    }

    RusbSetupPacket pkt;
    memset(&pkt, 0, sizeof pkt);
    pkt.RequestType = (UCHAR)(request_type & 0xFF);
    pkt.Request = (UCHAR)(request & 0xFF);
    pkt.Value = (USHORT)(value & 0xFFFF);
    pkt.Index = (USHORT)(index & 0xFFFF);
    pkt.Length = (USHORT)xfer;

    HANDLE ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!ev) return -5;
    OVERLAPPED ov;
    memset(&ov, 0, sizeof ov);
    ov.hEvent = ev;
    DWORD transferred = 0;
    BOOL ok = g_api.control(h->iface, pkt, buf, xfer, &transferred, &ov);
    DWORD err = ok ? 0 : GetLastError();
    int32_t rc = rusb_finish(h->file, h->iface, &ov, ok, err, transferred, timeout_ms);
    CloseHandle(ev);
    return rc;
}

int32_t rusb_bulk_transfer(int64_t hh, int32_t endpoint, const uint8_t *data,
                           int32_t len, int32_t timeout_ms,
                           uint8_t *out, int32_t out_cap) {
    if (!hh) return -1;
    RusbHandle *h = (RusbHandle *)(intptr_t)hh;
    if (h->magic != RUSB_MAGIC) return -1;
    if (!rusb_api_ready()) return -2;
    if (endpoint < 0 || endpoint > 0xFF) return -3;
    if (len < 0) return -3;

    UCHAR pipe = (UCHAR)(endpoint & 0xFF);
    int is_in = ((endpoint & 0x80) != 0);
    uint8_t *buf;
    ULONG xfer;
    if (is_in) {
        if (len == 0) return 0;
        if (!out || out_cap <= 0) return -4;
        int32_t use = len < out_cap ? len : out_cap;
        if (use <= 0) return -4;
        buf = out;
        xfer = (ULONG)use;
    } else {
        if (len == 0) return 0;
        if (!data) return -4;
        if (len > 16 * 1024 * 1024) return -3;
        buf = (uint8_t *)data;
        xfer = (ULONG)len;
    }

    HANDLE ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!ev) return -5;
    OVERLAPPED ov;
    memset(&ov, 0, sizeof ov);
    ov.hEvent = ev;
    DWORD transferred = 0;
    BOOL ok = is_in
        ? g_api.read_pipe(h->iface, pipe, buf, xfer, &transferred, &ov)
        : g_api.write_pipe(h->iface, pipe, buf, xfer, &transferred, &ov);
    DWORD err = ok ? 0 : GetLastError();
    int32_t rc = rusb_finish(h->file, h->iface, &ov, ok, err, transferred, timeout_ms);
    CloseHandle(ev);
    return rc;
}
