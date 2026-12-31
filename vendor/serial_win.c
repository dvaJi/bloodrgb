// serial_win.c - Windows serial (COM) port backend for bloodrgb. Owner: IO workstream (symbols serial_*).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winreg.h>
#include <setupapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "serial_win.h"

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

typedef struct {
    char **v;
    size_t n, cap;
} NameSet;

static int nameset_has(NameSet *ns, const char *name) {
    for (size_t i = 0; i < ns->n; i++) {
        if (strcmp(ns->v[i], name) == 0) return 1;
    }
    return 0;
}

static int nameset_add(NameSet *ns, const char *name) {
    if (nameset_has(ns, name)) return 0;
    if (ns->n == ns->cap) {
        size_t nc = ns->cap ? ns->cap * 2 : 16;
        char **nv = (char **)realloc(ns->v, nc * sizeof(char *));
        if (!nv) return -1;
        ns->v = nv;
        ns->cap = nc;
    }
    size_t l = strlen(name);
    char *cp = (char *)malloc(l + 1);
    if (!cp) return -1;
    memcpy(cp, name, l + 1);
    ns->v[ns->n++] = cp;
    return 1;
}

static void nameset_free(NameSet *ns) {
    for (size_t i = 0; i < ns->n; i++) free(ns->v[i]);
    free(ns->v);
    ns->v = NULL;
    ns->n = 0;
    ns->cap = 0;
}

static void emit_port(Sb *s, NameSet *ns, int *first, const char *name) {
    if (nameset_add(ns, name) <= 0) return;
    if (!*first) sb_putc(s, ',');
    *first = 0;
    sb_putjson(s, name);
}

// Enumerate present COM ports as a JSON array of port names (e.g. ["COM1","COM3"]).
// Reads HKLM\HARDWARE\DEVICEMAP\SERIALCOMM first, then falls back to a QueryDosDeviceA scan.
// Returns bytes written (excluding the trailing NUL) or -(needed) when the buffer is too small.
int32_t serial_list_json(char *out, size_t cap) {
    if (!out || cap == 0) return -1;
    Sb s = {0};
    NameSet ns = {0};
    sb_puts(&s, "[");
    int first = 1;

    HKEY key;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "HARDWARE\\DEVICEMAP\\SERIALCOMM", 0, KEY_READ, &key) == ERROR_SUCCESS) {
        DWORD i = 0;
        for (;;) {
            char vname[256];
            DWORD vlen = sizeof vname;
            DWORD type = 0;
            char data[512];
            DWORD dlen = sizeof data;
            LONG rc = RegEnumValueA(key, i, vname, &vlen, NULL, &type, (LPBYTE)data, &dlen);
            i++;
            if (rc == ERROR_NO_MORE_ITEMS) break;
            if (rc != ERROR_SUCCESS) continue;
            if (type != REG_SZ && type != REG_EXPAND_SZ) continue;
            if (dlen == 0) continue;
            data[(dlen < sizeof data) ? dlen : (sizeof data - 1)] = 0;
            trim_inplace(data);
            if (data[0] == 0) continue;
            emit_port(&s, &ns, &first, data);
        }
        RegCloseKey(key);
    }

    if (ns.n == 0) {
        // Fallback: scan DOS device names for COM<n> symlinks.
        const DWORD sz = 65536;
        char *buf = (char *)malloc(sz);
        if (buf) {
            DWORD got = QueryDosDeviceA(NULL, buf, sz);
            if (got > 0) {
                const char *p = buf;
                const char *end = buf + got;
                while (p < end && *p) {
                    size_t l = strlen(p);
                    if (l >= 4 && memcmp(p, "COM", 3) == 0 && p[3] >= '0' && p[3] <= '9') {
                        emit_port(&s, &ns, &first, p);
                    }
                    p += l + 1;
                }
            }
            free(buf);
        }
    }

    sb_puts(&s, "]");
    nameset_free(&ns);

    if (!s.p) return -3;
    int32_t len = (int32_t)s.len;
    if (s.len + 1 > cap) {
        free(s.p);
        return -(len + 1);
    }
    memcpy(out, s.p, s.len + 1);
    free(s.p);
    return len;
}

// Open a COM port with explicit framing.
//   data_bits:      5..8 (anything else falls back to 8)
//   stop_bits_code: 0 = 1 stop bit, 1 = 1.5 stop bits, 2 = 2 stop bits (DCB ONESTOPBIT/ONE5STOPBITS/TWOSTOPBITS)
//   parity_code:    0 = None, 1 = Odd, 2 = Even, 3 = Mark, 4 = Space
// Returns an opaque handle, 0 on failure.
int64_t serial_open_ex(const char *port, int32_t baud, int32_t data_bits, int32_t stop_bits_code, int32_t parity_code) {
    if (!port || !*port) return 0;
    char path[512];
    if (port[0] == '\\' || port[0] == '/') {
        if (strlen(port) >= sizeof path) return 0;
        snprintf(path, sizeof path, "%s", port);
    } else {
        if (strlen(port) + 16 >= sizeof path) return 0;
        snprintf(path, sizeof path, "\\\\.\\%s", port);
    }

    HANDLE h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;

    DCB dcb;
    memset(&dcb, 0, sizeof dcb);
    dcb.DCBlength = sizeof dcb;
    if (!GetCommState(h, &dcb)) {
        CloseHandle(h);
        return 0;
    }
    BYTE bits = 8;
    if (data_bits >= 5 && data_bits <= 8) bits = (BYTE)data_bits;
    BYTE parity = NOPARITY;
    switch (parity_code) {
        case 1: parity = ODDPARITY; break;
        case 2: parity = EVENPARITY; break;
        case 3: parity = MARKPARITY; break;
        case 4: parity = SPACEPARITY; break;
        default: parity = NOPARITY; break;
    }
    BYTE stop = ONESTOPBIT;
    switch (stop_bits_code) {
        case 1: stop = ONE5STOPBITS; break;
        case 2: stop = TWOSTOPBITS; break;
        default: stop = ONESTOPBIT; break;
    }
    dcb.BaudRate = (DWORD)(baud > 0 ? baud : 9600);
    dcb.ByteSize = bits;
    dcb.Parity = parity;
    dcb.StopBits = stop;
    dcb.fBinary = TRUE;
    dcb.fParity = (parity != NOPARITY) ? TRUE : FALSE;
    dcb.fOutxCtsFlow = FALSE;
    dcb.fOutxDsrFlow = FALSE;
    dcb.fDtrControl = DTR_CONTROL_ENABLE;
    dcb.fDsrSensitivity = FALSE;
    dcb.fOutX = FALSE;
    dcb.fInX = FALSE;
    dcb.fRtsControl = RTS_CONTROL_ENABLE;
    dcb.fAbortOnError = FALSE;
    if (!SetCommState(h, &dcb)) {
        CloseHandle(h);
        return 0;
    }

    COMMTIMEOUTS ct;
    memset(&ct, 0, sizeof ct);
    ct.ReadIntervalTimeout = MAXDWORD;
    ct.ReadTotalTimeoutMultiplier = 0;
    ct.ReadTotalTimeoutConstant = 100;
    ct.WriteTotalTimeoutMultiplier = 0;
    ct.WriteTotalTimeoutConstant = 2000;
    if (!SetCommTimeouts(h, &ct)) {
        CloseHandle(h);
        return 0;
    }
    PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR);
    return (int64_t)(intptr_t)h;
}

// Open a COM port (e.g. "COM3") at baud with 8N1 framing. Returns an opaque handle, 0 on failure.
int64_t serial_open(const char *port, int32_t baud) {
    return serial_open_ex(port, baud, 8, 0, 0);
}

// ---------------------------------------------------------------- port metadata (best effort)

static int ci_eq(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

static int ci_starts(const char *s, const char *prefix) {
    while (*prefix) {
        char cs = *s, cp = *prefix;
        if (cs >= 'A' && cs <= 'Z') cs = (char)(cs - 'A' + 'a');
        if (cp >= 'A' && cp <= 'Z') cp = (char)(cp - 'A' + 'a');
        if (!cs || cs != cp) return 0;
        s++;
        prefix++;
    }
    return 1;
}

// True when a device friendly name like "USB-SERIAL CH340 (COM3)" names `port` exactly.
static int friendly_has_port(const char *friendly, const char *port) {
    const char *lp = NULL;
    for (const char *p = friendly; *p; p++) {
        if (*p == '(') lp = p;
    }
    if (!lp) return 0;
    const char *rp = strchr(lp, ')');
    if (!rp) return 0;
    size_t n = (size_t)(rp - lp - 1);
    size_t m = strlen(port);
    if (n != m) return 0;
    return ci_starts(lp + 1, port);
}

// Finds `tag` (case-insensitive, e.g. "vid_") followed by exactly 4 hex digits. Returns 1 on match.
static int parse_hex4_tag(const char *s, const char *tag, uint32_t *out) {
    if (!s || !tag) return 0;
    for (const char *p = s; *p; p++) {
        if (!ci_starts(p, tag)) continue;
        uint32_t v = 0;
        int ok = 1;
        for (int i = 0; i < 4; i++) {
            char c = p[i + 4];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= (uint32_t)(c - '0');
            else if (c >= 'a' && c <= 'f') v |= (uint32_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= (uint32_t)(c - 'A' + 10);
            else { ok = 0; break; }
        }
        if (ok) {
            *out = v;
            return 1;
        }
    }
    return 0;
}

static int reg_prop_str(HDEVINFO ds, SP_DEVINFO_DATA *did, DWORD prop, char *out, size_t cap) {
    if (cap == 0) return 0;
    out[0] = 0;
    char buf[512];
    memset(buf, 0, sizeof buf);
    DWORD type = 0;
    DWORD need = 0;
    if (!SetupDiGetDeviceRegistryPropertyA(ds, did, prop, &type, (PBYTE)buf, (DWORD)(sizeof buf - 1), &need)) {
        return 0;
    }
    if (type != REG_SZ && type != REG_EXPAND_SZ && type != REG_MULTI_SZ) return 0;
    buf[sizeof buf - 1] = 0;
    trim_inplace(buf);
    if (!buf[0]) return 0;
    snprintf(out, cap, "%s", buf);
    return 1;
}

static int dev_key_port_name(HDEVINFO ds, SP_DEVINFO_DATA *did, char *out, size_t cap) {
    if (cap == 0) return 0;
    out[0] = 0;
    HKEY key = SetupDiOpenDevRegKey(ds, did, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
    if (key == INVALID_HANDLE_VALUE) return 0;
    char val[128];
    memset(val, 0, sizeof val);
    DWORD vl = (DWORD)(sizeof val - 1);
    DWORD type = 0;
    LONG rc = RegQueryValueExA(key, "PortName", NULL, &type, (LPBYTE)val, &vl);
    RegCloseKey(key);
    if (rc != ERROR_SUCCESS) return 0;
    if (type != REG_SZ && type != REG_EXPAND_SZ) return 0;
    val[sizeof val - 1] = 0;
    trim_inplace(val);
    if (!val[0]) return 0;
    snprintf(out, cap, "%s", val);
    return 1;
}

// Best-effort metadata for one COM port as JSON:
// {"portName":"COMx","vendorId":N,"productId":N,"manufacturer":"...","product":"...","serialNumber":"..."}
// Unknown ports still yield a well-formed object with vendorId/productId 0 and empty strings.
// Returns bytes written (excluding the trailing NUL), negative on bad args or a short buffer.
int32_t serial_port_info_json(const char *port, char *out, int32_t cap) {
    if (!port || !*port || !out || cap <= 0) return -1;

    // Accept the Win32 device path form (\\\\.\\COM3) as well as the plain port name.
    const char *name = port;
    if (strncmp(name, "\\\\.\\", 4) == 0) name = name + 4;

    char vendor_s[16];
    char product_s[16];
    char mfg[256];
    char product[256];
    char serial[128];
    vendor_s[0] = 0;
    product_s[0] = 0;
    mfg[0] = 0;
    product[0] = 0;
    serial[0] = 0;
    uint32_t vid = 0, pid = 0;

    // GUID_DEVCLASS_PORTS = {4d36e978-e325-11ce-bfc1-08002be10318}
    static const GUID k_guid_ports = {
        0x4d36e978, 0xe325, 0x11ce, { 0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18 }
    };
    HDEVINFO ds = SetupDiGetClassDevsA(&k_guid_ports, NULL, NULL, DIGCF_PRESENT);
    if (ds != INVALID_HANDLE_VALUE) {
        for (DWORD i = 0; ; i++) {
            SP_DEVINFO_DATA did;
            memset(&did, 0, sizeof did);
            did.cbSize = sizeof did;
            if (!SetupDiEnumDeviceInfo(ds, i, &did)) break;

            char friendly[256];
            char desc[256];
            char pname[128];
            char inst[512];
            friendly[0] = 0;
            desc[0] = 0;
            pname[0] = 0;
            inst[0] = 0;
            reg_prop_str(ds, &did, SPDRP_FRIENDLYNAME, friendly, sizeof friendly);
            reg_prop_str(ds, &did, SPDRP_DEVICEDESC, desc, sizeof desc);
            dev_key_port_name(ds, &did, pname, sizeof pname);

            int match = 0;
            if (pname[0] && ci_eq(pname, name)) match = 1;
            else if (friendly[0] && ci_eq(friendly, name)) match = 1;
            else if (friendly[0] && friendly_has_port(friendly, name)) match = 1;
            else if (desc[0] && ci_eq(desc, name)) match = 1;
            if (!match) continue;

            char m[256];
            m[0] = 0;
            if (reg_prop_str(ds, &did, SPDRP_MFG, m, sizeof m)) {
                snprintf(mfg, sizeof mfg, "%s", m);
            }
            if (friendly[0]) snprintf(product, sizeof product, "%s", friendly);
            else if (desc[0]) snprintf(product, sizeof product, "%s", desc);
            if (inst[0] == 0) {
                SetupDiGetDeviceInstanceIdA(ds, &did, inst, (DWORD)(sizeof inst - 1), NULL);
                inst[sizeof inst - 1] = 0;
            }
            char hwids[512];
            memset(hwids, 0, sizeof hwids);
            DWORD htype = 0, hneed = 0;
            if (SetupDiGetDeviceRegistryPropertyA(ds, &did, SPDRP_HARDWAREID, &htype,
                                                  (PBYTE)hwids, (DWORD)(sizeof hwids - 1), &hneed)) {
                hwids[sizeof hwids - 1] = 0;
            } else {
                hwids[0] = 0;
            }
            int have_vid = parse_hex4_tag(inst, "vid_", &vid);
            int have_pid = parse_hex4_tag(inst, "pid_", &pid);
            if (!have_vid) have_vid = parse_hex4_tag(hwids, "vid_", &vid);
            if (!have_pid) have_pid = parse_hex4_tag(hwids, "pid_", &pid);
            if (!have_vid) vid = 0;
            if (!have_pid) pid = 0;
            // Instance id tail is the USB serial when it is not a generated "&"-id.
            if (inst[0]) {
                const char *tail = strrchr(inst, '\\');
                if (tail && tail[1] && !strchr(tail + 1, '&')) {
                    snprintf(serial, sizeof serial, "%s", tail + 1);
                }
            }
            break;
        }
        SetupDiDestroyDeviceInfoList(ds);
    }
    snprintf(vendor_s, sizeof vendor_s, "%u", (unsigned)vid);
    snprintf(product_s, sizeof product_s, "%u", (unsigned)pid);

    Sb s = {0};
    sb_puts(&s, "{\"portName\":");
    sb_putjson(&s, name);
    sb_puts(&s, ",\"vendorId\":");
    sb_puts(&s, vendor_s);
    sb_puts(&s, ",\"productId\":");
    sb_puts(&s, product_s);
    sb_puts(&s, ",\"manufacturer\":");
    sb_putjson(&s, mfg);
    sb_puts(&s, ",\"product\":");
    sb_putjson(&s, product);
    sb_puts(&s, ",\"serialNumber\":");
    sb_putjson(&s, serial);
    sb_puts(&s, "}");

    if (!s.p) return -3;
    int32_t len = (int32_t)s.len;
    if ((int64_t)s.len + 1 > (int64_t)cap) {
        free(s.p);
        return -(len + 1);
    }
    memcpy(out, s.p, s.len + 1);
    free(s.p);
    return len;
}

// Write all bytes. Returns bytes written, negative on error.
int32_t serial_write(int64_t hh, const uint8_t *data, size_t len) {
    if (hh == 0) return -1;
    if (!data || len == 0) return 0;
    HANDLE h = (HANDLE)(intptr_t)hh;
    size_t off = 0;
    while (off < len) {
        DWORD chunk = (DWORD)((len - off) > 0x10000u ? 0x10000u : (len - off));
        DWORD wrote = 0;
        if (!WriteFile(h, data + off, chunk, &wrote, NULL)) {
            return -(int32_t)GetLastError();
        }
        if (wrote == 0) break;
        off += wrote;
    }
    return (int32_t)off;
}

// Read up to `len` bytes. timeout_ms < 0 blocks until the buffer fills; otherwise the call
// returns as soon as any bytes arrive or after timeout_ms with none. Returns bytes read or negative.
int32_t serial_read(int64_t hh, uint8_t *buf, size_t len, int32_t timeout_ms) {
    if (hh == 0) return -1;
    if (!buf || len == 0) return 0;
    HANDLE h = (HANDLE)(intptr_t)hh;
    DWORD chunk = (DWORD)(len > 0x10000u ? 0x10000u : len);
    COMMTIMEOUTS ct;
    memset(&ct, 0, sizeof ct);
    if (timeout_ms < 0) {
        ct.ReadIntervalTimeout = 0;
        ct.ReadTotalTimeoutMultiplier = 0;
        ct.ReadTotalTimeoutConstant = 0;
    } else {
        ct.ReadIntervalTimeout = MAXDWORD;
        ct.ReadTotalTimeoutMultiplier = 0;
        ct.ReadTotalTimeoutConstant = (DWORD)timeout_ms;
    }
    if (!SetCommTimeouts(h, &ct)) return -(int32_t)GetLastError();
    DWORD got = 0;
    if (!ReadFile(h, buf, chunk, &got, NULL)) return -(int32_t)GetLastError();
    return (int32_t)got;
}

// Close a handle returned by serial_open; 0 is a no-op.
void serial_close(int64_t hh) {
    if (hh == 0) return;
    CloseHandle((HANDLE)(intptr_t)hh);
}
