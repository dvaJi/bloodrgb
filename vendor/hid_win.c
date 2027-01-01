// Windows HID enumeration and I/O shim for bloodrgb.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <hidpi.h>
#include <cfgmgr32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "hid_win.h"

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
    s->p[s->len++] = c;
    s->p[s->len] = 0;
}

static void sb_puts(Sb *s, const char *t) {
    size_t n = strlen(t);
    sb_reserve(s, n);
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

static void wide_to_utf8(const wchar_t *w, char *out, size_t cap) {
    if (cap == 0) return;
    out[0] = 0;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
}

static int32_t path_interface(const char *path) {
    const char *m = strstr(path, "mi_");
    if (!m) return 0;
    unsigned v = 0;
    if (sscanf(m + 3, "%2x", &v) == 1) return (int32_t)v;
    return 0;
}

// "&col02" in a path is collection 2.
static int32_t path_collection(const char *path) {
    const char *m = strstr(path, "&col");
    unsigned v = 0;
    return m && sscanf(m + 4, "%2x", &v) == 1 ? (int32_t)v : 0;
}

int32_t hid_group(const char *path, char *out, size_t cap) {
    char id[512];
    if (!out || cap == 0) return 0;
    out[0] = 0;
    if (!path || strlen(path) >= sizeof id || strncmp(path, "\\\\?\\", 4) != 0) return 0;
    // "\\?\hid#vid...#instance#{class}" names the device "hid\vid...\instance".
    strcpy(id, path + 4);
    char *end = strrchr(id, '#');
    if (!end) return 0;
    *end = 0;
    for (char *p = id; *p; p++) if (*p == '#') *p = '\\';
    DEVINST node, up;
    if (CM_Locate_DevNodeA(&node, id, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) return 0;
    char first[512] = "";
    for (int i = 0; i < 6; i++) {
        if (CM_Get_Parent(&up, node, 0) != CR_SUCCESS || CM_Get_Device_IDA(up, id, sizeof id, 0) != CR_SUCCESS) break;
        if (i == 0) snprintf(first, sizeof first, "%s", id);
        // An interface ("&MI_") is a part of the device above it.
        if (_strnicmp(id, "USB\\", 4) == 0 && !strstr(id, "&MI_")) { snprintf(out, cap, "%s", id); return 1; }
        node = up;
    }
    snprintf(out, cap, "%s", first);
    return out[0] != 0;
}

int32_t hid_siblings(const char *path, HidEndpoint *out, int32_t cap) {
    char group[512], other[512];
    if (!out || cap <= 0 || !path) return 0;
    // Without a known device, `path` is its own only collection.
    int known = hid_group(path, group, sizeof group);
    GUID guid;
    HidD_GetHidGuid(&guid);
    HDEVINFO ds = SetupDiGetClassDevsA(&guid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (ds == INVALID_HANDLE_VALUE) return 0;
    int32_t n = 0;
    SP_DEVICE_INTERFACE_DATA did;
    did.cbSize = sizeof did;
    for (DWORD i = 0; n < cap && SetupDiEnumDeviceInterfaces(ds, NULL, &guid, i, &did); i++) {
        union { SP_DEVICE_INTERFACE_DETAIL_DATA_A d; char room[1024]; } det;
        det.d.cbSize = sizeof det.d;
        if (!SetupDiGetDeviceInterfaceDetailA(ds, &did, &det.d, sizeof det, NULL, NULL)) continue;
        const char *p = det.d.DevicePath;
        if (strlen(p) >= sizeof out[n].path) continue;
        if (_stricmp(p, path) != 0 && (!known || !hid_group(p, other, sizeof other) || _stricmp(group, other) != 0)) continue;
        HANDLE h = CreateFileA(p, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) continue;
        PHIDP_PREPARSED_DATA pp = NULL;
        HIDP_CAPS caps;
        if (HidD_GetPreparsedData(h, &pp)) {
            if (HidP_GetCaps(pp, &caps) == HIDP_STATUS_SUCCESS) {
                strcpy(out[n].path, p);
                out[n].interface_no = path_interface(p);
                out[n].usage = caps.Usage;
                out[n].usage_page = caps.UsagePage;
                out[n].collection = path_collection(p);
                n++;
            }
            HidD_FreePreparsedData(pp);
        }
        CloseHandle(h);
    }
    SetupDiDestroyDeviceInfoList(ds);
    return n;
}

int32_t hid_list_json(char *out, int32_t cap) {
    if (!out || cap <= 0) return -1;
    GUID guid;
    HidD_GetHidGuid(&guid);
    HDEVINFO ds = SetupDiGetClassDevsA(&guid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (ds == INVALID_HANDLE_VALUE) return -2;

    Sb s = {0};
    sb_puts(&s, "[");
    int first = 1;
    SP_DEVICE_INTERFACE_DATA did;
    did.cbSize = sizeof(SP_DEVICE_INTERFACE_DATA);

    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(ds, NULL, &guid, i, &did); i++) {
        DWORD need = 0;
        SetupDiGetDeviceInterfaceDetailA(ds, &did, NULL, 0, &need, NULL);
        if (need == 0) continue;
        PSP_DEVICE_INTERFACE_DETAIL_DATA_A det = (PSP_DEVICE_INTERFACE_DETAIL_DATA_A)malloc(need);
        if (!det) continue;
        det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);
        if (!SetupDiGetDeviceInterfaceDetailA(ds, &did, det, need, &need, NULL)) {
            free(det);
            continue;
        }
        const char *path = det->DevicePath;
        HANDLE h = CreateFileA(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            HIDD_ATTRIBUTES attr;
            attr.Size = sizeof(attr);
            if (HidD_GetAttributes(h, &attr)) {
                uint16_t usage_page = 0, usage = 0;
                PHIDP_PREPARSED_DATA pp = NULL;
                if (HidD_GetPreparsedData(h, &pp)) {
                    HIDP_CAPS caps;
                    if (HidP_GetCaps(pp, &caps) == HIDP_STATUS_SUCCESS) {
                        usage_page = caps.UsagePage;
                        usage = caps.Usage;
                    }
                    HidD_FreePreparsedData(pp);
                }
                wchar_t wbuf[256];
                char product[256];
                char manufacturer[256];
                product[0] = 0;
                manufacturer[0] = 0;
                if (HidD_GetProductString(h, wbuf, sizeof(wbuf))) wide_to_utf8(wbuf, product, sizeof product);
                if (HidD_GetManufacturerString(h, wbuf, sizeof(wbuf))) wide_to_utf8(wbuf, manufacturer, sizeof manufacturer);

                if (!first) sb_putc(&s, ',');
                first = 0;
                sb_puts(&s, "{\"path\":");
                sb_putjson(&s, path);
                char num[48];
                snprintf(num, sizeof num, ",\"vendor_id\":%u", (unsigned)attr.VendorID);
                sb_puts(&s, num);
                snprintf(num, sizeof num, ",\"product_id\":%u", (unsigned)attr.ProductID);
                sb_puts(&s, num);
                snprintf(num, sizeof num, ",\"usage_page\":%u", (unsigned)usage_page);
                sb_puts(&s, num);
                snprintf(num, sizeof num, ",\"usage\":%u", (unsigned)usage);
                sb_puts(&s, num);
                snprintf(num, sizeof num, ",\"interface\":%d", path_interface(path));
                sb_puts(&s, num);
                char group[512];
                (void)hid_group(path, group, sizeof group);
                sb_puts(&s, ",\"group\":");
                sb_putjson(&s, group);
                sb_puts(&s, ",\"product\":");
                sb_putjson(&s, product);
                sb_puts(&s, ",\"manufacturer\":");
                sb_putjson(&s, manufacturer);
                sb_putc(&s, '}');
            }
            CloseHandle(h);
        }
        free(det);
    }
    sb_puts(&s, "]");
    SetupDiDestroyDeviceInfoList(ds);

    if (!s.p) return -3;
    int32_t len = (int32_t)s.len;
    if (s.len + 1 > (size_t)cap) {
        free(s.p);
        return -(len + 1);
    }
    memcpy(out, s.p, s.len + 1);
    free(s.p);
    return len;
}

typedef struct {
    HANDLE sync;
    HANDLE ov;
    uint32_t usage_page;
    uint32_t usage;
    int32_t interface;
    uint32_t in_len;
    uint32_t out_len;
    uint32_t feat_len;
} HidHandle;

int64_t hid_open(const char *path) {
    HANDLE sync = CreateFileA(path, GENERIC_READ | GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (sync == INVALID_HANDLE_VALUE) {
        sync = CreateFileA(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    }
    if (sync == INVALID_HANDLE_VALUE) return 0;

    HANDLE ov = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                            OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
    HidHandle *h = (HidHandle *)malloc(sizeof(HidHandle));
    if (!h) {
        CloseHandle(sync);
        if (ov != INVALID_HANDLE_VALUE) CloseHandle(ov);
        return 0;
    }
    h->sync = sync;
    h->ov = (ov == INVALID_HANDLE_VALUE) ? NULL : ov;
    h->usage_page = 0;
    h->usage = 0;
    h->interface = path_interface(path);
    h->in_len = 0;
    h->out_len = 0;
    h->feat_len = 0;
    {
        PHIDP_PREPARSED_DATA pp = NULL;
        if (HidD_GetPreparsedData(sync, &pp)) {
            HIDP_CAPS caps;
            memset(&caps, 0, sizeof caps);
            if (HidP_GetCaps(pp, &caps) == HIDP_STATUS_SUCCESS) {
                h->usage_page = caps.UsagePage;
                h->usage = caps.Usage;
                h->in_len = caps.InputReportByteLength;
                h->out_len = caps.OutputReportByteLength;
                h->feat_len = caps.FeatureReportByteLength;
            }
            HidD_FreePreparsedData(pp);
        }
    }
    return (int64_t)(intptr_t)h;
}

void hid_close(int64_t hh) {
    if (!hh) return;
    HidHandle *h = (HidHandle *)(intptr_t)hh;
    if (h->sync) CloseHandle(h->sync);
    if (h->ov) CloseHandle(h->ov);
    free(h);
}

int32_t hid_write_report(int64_t hh, const uint8_t *data, int32_t len) {
    if (!hh) return -1;
    HidHandle *h = (HidHandle *)(intptr_t)hh;
    DWORD wrote = 0;
    // Windows refuses an output report shorter than the collection's.
    uint8_t full[8192];
    if (len > 0 && (uint32_t)len < h->out_len && h->out_len <= sizeof full) {
        memcpy(full, data, (size_t)len);
        memset(full + len, 0, h->out_len - (size_t)len);
        data = full;
        len = (int32_t)h->out_len;
    }
    BOOL ok = WriteFile(h->sync, data, (DWORD)len, &wrote, NULL);
    if (!ok) return -(int32_t)GetLastError();
    return (int32_t)wrote;
}

int32_t hid_send_output(int64_t hh, const uint8_t *data, int32_t len) {
    if (!hh) return -1;
    HidHandle *h = (HidHandle *)(intptr_t)hh;
    if (!HidD_SetOutputReport(h->sync, (PVOID)data, (ULONG)len)) return -(int32_t)GetLastError();
    return len;
}

void hid_product(int64_t hh, char *out, size_t cap) {
    wchar_t w[256] = {0};
    if (!out || cap == 0) return;
    out[0] = 0;
    HidHandle *h = (HidHandle *)(intptr_t)hh;
    if (h && HidD_GetProductString(h->sync, w, sizeof w - sizeof *w)) wide_to_utf8(w, out, cap);
}

int32_t hid_send_report(int64_t hh, const uint8_t *data, int32_t len) {
    if (!hh || len <= 0) return -1;
    HidHandle *h = (HidHandle *)(intptr_t)hh;
    if (h->feat_len == 0) return hid_send_output(hh, data, len);
    uint8_t full[8192];
    if ((uint32_t)len < h->feat_len && h->feat_len <= sizeof full) {
        memcpy(full, data, (size_t)len);
        memset(full + len, 0, h->feat_len - (size_t)len);
        data = full;
        len = (int32_t)h->feat_len;
    }
    return hid_set_feature(hh, data, len);
}

int32_t hid_read_timeout(int64_t hh, uint8_t *buf, int32_t len, int32_t timeout_ms) {
    if (!hh || !buf || len <= 0) return -1;
    HidHandle *h = (HidHandle *)(intptr_t)hh;
    // Windows refuses a buffer shorter than the collection's input report.
    uint8_t full[8192];
    if ((uint32_t)len < h->in_len && h->in_len <= sizeof full) {
        int32_t got = hid_read_timeout(hh, full, (int32_t)h->in_len, timeout_ms);
        if (got <= 0) return got;
        if (got > len) got = len;
        memcpy(buf, full, (size_t)got);
        return got;
    }
    HANDLE target = h->ov ? h->ov : h->sync;
    if (!h->ov) {
        // No overlapped handle: blocking read.
        DWORD got = 0;
        if (!ReadFile(h->sync, buf, (DWORD)len, &got, NULL)) return -(int32_t)GetLastError();
        return (int32_t)got;
    }
    HANDLE ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!ev) return -2;
    OVERLAPPED ov;
    memset(&ov, 0, sizeof ov);
    ov.hEvent = ev;
    DWORD got = 0;
    BOOL ok = ReadFile(target, buf, (DWORD)len, NULL, &ov);
    int32_t rc = 0;
    if (!ok) {
        DWORD e = GetLastError();
        if (e == ERROR_IO_PENDING) {
            DWORD w = WaitForSingleObject(ev, timeout_ms < 0 ? INFINITE : (DWORD)timeout_ms);
            if (w == WAIT_OBJECT_0) {
                if (!GetOverlappedResult(target, &ov, &got, FALSE)) rc = -(int32_t)GetLastError();
            } else {
                // The read owns `ov` and `buf` until it has really ended.
                CancelIoEx(target, &ov);
                if (!GetOverlappedResult(target, &ov, &got, TRUE)) rc = -1;
            }
        } else {
            rc = -(int32_t)e;
        }
    } else {
        if (!GetOverlappedResult(target, &ov, &got, TRUE)) rc = -(int32_t)GetLastError();
    }
    CloseHandle(ev);
    return rc < 0 ? rc : (int32_t)got;
}

int32_t hid_get_feature(int64_t hh, uint8_t *buf, int32_t len) {
    if (!hh) return -1;
    HidHandle *h = (HidHandle *)(intptr_t)hh;
    if (!HidD_GetFeature(h->sync, buf, (ULONG)len)) return -(int32_t)GetLastError();
    return len;
}

int32_t hid_set_feature(int64_t hh, const uint8_t *data, int32_t len) {
    if (!hh) return -1;
    HidHandle *h = (HidHandle *)(intptr_t)hh;
    if (!HidD_SetFeature(h->sync, (PVOID)data, (ULONG)len)) return -(int32_t)GetLastError();
    return len;
}

static int32_t hid_copy_out(char *out, int32_t cap, const char *buf, int n) {
    if (n < 0) return -2;
    if ((size_t)n + 1 > (size_t)cap) return -(n + 1);
    memcpy(out, buf, (size_t)n + 1);
    return n;
}

int32_t hid_caps_json(int64_t hh, char *out, int32_t cap) {
    if (!hh || !out || cap <= 0) return -1;
    HidHandle *h = (HidHandle *)(intptr_t)hh;
    char buf[256];
    int n = snprintf(buf, sizeof buf,
        "{\"featureLength\":%u,\"readLength\":%u,\"writeLength\":%u,\"usage_page\":%u,\"usage\":%u,\"interface\":%d}",
        (unsigned)h->feat_len, (unsigned)h->in_len, (unsigned)h->out_len,
        (unsigned)h->usage_page, (unsigned)h->usage, h->interface);
    return hid_copy_out(out, cap, buf, n);
}

int32_t hid_endpoints_json(int64_t hh, char *out, int32_t cap) {
    if (!out || cap <= 0) return -1;
    char buf[256];
    int n;
    if (!hh) {
        n = snprintf(buf, sizeof buf, "[]");
    } else {
        HidHandle *h = (HidHandle *)(intptr_t)hh;
        n = snprintf(buf, sizeof buf,
            "[{\"collection\":0,\"interface\":%d,\"usage\":%u,\"usage_page\":%u}]",
            h->interface, (unsigned)h->usage, (unsigned)h->usage_page);
    }
    return hid_copy_out(out, cap, buf, n);
}
