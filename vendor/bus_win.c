// bus_win.c - SMBus/bus backend for SMBUS-type SignalRGB plugins (symbols bus_*).
//
// Real SMBus access goes through PawnIO, the open-source signed Windows I/O
// driver by namazso (NOT SignalRGB's driver; nothing here opens SignalRgbDriver.sys
// or \\.\SignalIo/WinRing0). PawnIO loads signed modules; the official
// PawnIO.Modules SMBus modules are:
//   - SmbusPIIX4.bin   (AMD 1022:790b Kerncz PIIX4, tag "PIIX4")   -> kind 1
//   - SmbusI801.bin    (Intel I801,                 tag "i801")    -> kind 2
//   - SmbusNCT6793.bin (Nuvoton NCT67xx SuperIO,    tag "NCT6793") -> kind 3
//
// User-mode contract (PawnIO/include/pawnio_um.h, PawnIOLib/PawnIOLib.cpp):
//   device type 41394, open \Device\PawnIO via NtOpenFile (or \\.\PawnIO),
//   IOCTL_PIO_LOAD_BINARY   = CTL_CODE(41394, 0x821, METHOD_BUFFERED, FILE_ANY_ACCESS)
//   IOCTL_PIO_EXECUTE_FN    = CTL_CODE(41394, 0x841, METHOD_BUFFERED, FILE_ANY_ACCESS)
//   EXECUTE_FN input = 32-byte NUL-padded name + ULONG64 in[] cells;
//   output = ULONG64 out[] cells; the IOCTL status is the module function's
//   NTSTATUS (see PawnIO/src/driver.cpp: vm_execute_function's return becomes
//   irp->IoStatus.Status). NT_SUCCESS == status >= 0.
//
// Module search order for lazy auto-init: %LOCALAPPDATA%\bloodrgb\pawnio\ then
// <exe dir>\pawnio\, trying SmbusPIIX4.bin, SmbusI801.bin, SmbusNCT6793.bin.
// Each candidate gets a fresh PawnIO file handle (LOAD_BINARY is once per
// handle). A module only counts when LOAD_BINARY succeeds AND its
// ioctl_identity tag is one of PIIX4/i801/NCT*.
//
// SMBus transactions use ioctl_smbus_xfer with 9 input cells:
//   in[0]=7-bit addr, in[1]=read(1)/write(0), in[2]=command(reg), in[3]=protocol
//   (0 QUICK, 1 BYTE, 2 BYTE_DATA, 3 WORD_DATA, 5 BLOCK_DATA, 8 I2C_BLOCK_DATA),
//   in[4..8]=40 bytes packed little-endian (write data: byte0=len for blocks,
//   byte0=value lo, byte1=value hi for words; reads: requested len at byte0
//   for I2C_BLOCK_DATA).
// Output cells 0..4 = 40 bytes packed little-endian; simple read value in
// cell 0; block read byte0=length, bytes 1..len = data (verified against all
// three official module sources).
//
// When PawnIO or the modules are absent, every operation returns a negative
// error and never crashes: bus_available()==0, bus_kind()==0.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wchar.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define BUS_PAWNIO_DEVICE_TYPE 41394u
#define BUS_IOCTL_LOAD_BINARY ((BUS_PAWNIO_DEVICE_TYPE << 16) | (0x821u << 2))
#define BUS_IOCTL_EXECUTE_FN ((BUS_PAWNIO_DEVICE_TYPE << 16) | (0x841u << 2))

#define BUS_OK 0
#define BUS_ERR_UNAVAILABLE (-1)
#define BUS_ERR_BAD_ARG (-2)
#define BUS_ERR_LOAD (-3)
#define BUS_ERR_IOCTL (-4)
#define BUS_ERR_BUSY (-5)
#define BUS_ERR_BLOCKED (-6)

#define BUS_KIND_NONE 0
#define BUS_KIND_PIIX4 1
#define BUS_KIND_I801 2
#define BUS_KIND_NCT6793 3

#define BUS_PENDING_STATUS 0x00000103L
#define BUS_MAX_BLOCK 32
#define BUS_NAME_BYTES 32

#define BUS_FN_XFER "ioctl_smbus_xfer"
#define BUS_FN_IDENT "ioctl_identity"
#define BUS_FN_PORT_SEL "ioctl_piix4_port_sel"

#define BUS_SMBUS_READ 1
#define BUS_SMBUS_WRITE 0
#define BUS_PROTO_QUICK 0
#define BUS_PROTO_BYTE 1
#define BUS_PROTO_BYTE_DATA 2
#define BUS_PROTO_WORD_DATA 3
#define BUS_PROTO_BLOCK_DATA 5
#define BUS_PROTO_I2C_BLOCK_DATA 8

typedef int32_t BUS_NTSTATUS;

typedef struct _BUS_UNICODE_STRING {
    USHORT Length;
    USHORT MaximumLength;
    PWSTR Buffer;
} BUS_UNICODE_STRING;

typedef struct _BUS_OBJECT_ATTRIBUTES {
    ULONG Length;
    HANDLE RootDirectory;
    BUS_UNICODE_STRING *ObjectName;
    ULONG Attributes;
    PVOID SecurityDescriptor;
    PVOID SecurityQualityOfService;
} BUS_OBJECT_ATTRIBUTES;

typedef struct _BUS_IO_STATUS_BLOCK {
    union {
        LONG Status;
        PVOID Pointer;
    } u;
    ULONG_PTR Information;
} BUS_IO_STATUS_BLOCK;

typedef BUS_NTSTATUS(WINAPI *PFN_NtOpenFile)(PHANDLE, ACCESS_MASK,
                                             BUS_OBJECT_ATTRIBUTES *,
                                             BUS_IO_STATUS_BLOCK *, ULONG, ULONG);
typedef BUS_NTSTATUS(WINAPI *PFN_NtDeviceIoControlFile)(
    HANDLE, HANDLE, PVOID, PVOID, BUS_IO_STATUS_BLOCK *, ULONG, PVOID, ULONG,
    PVOID, ULONG);
typedef BUS_NTSTATUS(WINAPI *PFN_NtCreateEvent)(PHANDLE, ACCESS_MASK,
                                                BUS_OBJECT_ATTRIBUTES *, ULONG,
                                                BOOLEAN);
typedef BUS_NTSTATUS(WINAPI *PFN_NtWaitForSingleObject)(HANDLE, BOOLEAN,
                                                        PLARGE_INTEGER);
typedef BUS_NTSTATUS(WINAPI *PFN_NtClose)(HANDLE);

static SRWLOCK g_bus_lock = SRWLOCK_INIT;
static HANDLE g_pawnio = NULL;
static int32_t g_kind = BUS_KIND_NONE;
static int32_t g_available = 0;
static int32_t g_inited = 0;
static int32_t g_port = 0;
static uint32_t g_base = 0;
static uint64_t g_pci = 0;
static char g_controller[24] = "";
static int32_t g_last_error = 0;

static int32_t g_nt_state = 0; // 0 untried, 1 ok, -1 failed
static PFN_NtOpenFile g_pNtOpenFile = NULL;
static PFN_NtDeviceIoControlFile g_pNtDeviceIoControlFile = NULL;
static PFN_NtCreateEvent g_pNtCreateEvent = NULL;
static PFN_NtWaitForSingleObject g_pNtWaitForSingleObject = NULL;
static PFN_NtClose g_pNtClose = NULL;

static HANDLE g_named_mutex = NULL;
static int32_t g_named_mutex_tried = 0;

// ---------------------------------------------------------------- small utils

static void bus_lock(void) { AcquireSRWLockExclusive(&g_bus_lock); }
static void bus_unlock(void) { ReleaseSRWLockExclusive(&g_bus_lock); }

static int32_t bus_nt_success(int32_t status) { return status >= 0; }

static void bus_close_handle_locked(HANDLE h) {
    if (!h) return;
    if (g_pNtClose) g_pNtClose(h);
    else CloseHandle(h);
}

// ---------------------------------------------------------------- dynamic ntdll

static int bus_load_ntdll_locked(void) {
    if (g_nt_state > 0) return 1;
    if (g_nt_state < 0) return 0;
    g_nt_state = -1;
    HMODULE mod = GetModuleHandleA("ntdll.dll");
    if (!mod) mod = LoadLibraryA("ntdll.dll");
    if (!mod) return 0;
    g_pNtOpenFile = (PFN_NtOpenFile)GetProcAddress(mod, "NtOpenFile");
    g_pNtDeviceIoControlFile =
        (PFN_NtDeviceIoControlFile)GetProcAddress(mod, "NtDeviceIoControlFile");
    g_pNtCreateEvent = (PFN_NtCreateEvent)GetProcAddress(mod, "NtCreateEvent");
    g_pNtWaitForSingleObject =
        (PFN_NtWaitForSingleObject)GetProcAddress(mod, "NtWaitForSingleObject");
    g_pNtClose = (PFN_NtClose)GetProcAddress(mod, "NtClose");
    if (!g_pNtOpenFile || !g_pNtDeviceIoControlFile || !g_pNtCreateEvent ||
        !g_pNtWaitForSingleObject || !g_pNtClose) {
        g_pNtOpenFile = NULL;
        g_pNtDeviceIoControlFile = NULL;
        g_pNtCreateEvent = NULL;
        g_pNtWaitForSingleObject = NULL;
        g_pNtClose = NULL;
        return 0;
    }
    g_nt_state = 1;
    return 1;
}

static HANDLE bus_open_device_locked(void) {
    if (!bus_load_ntdll_locked()) return NULL;
    HANDLE h = NULL;
    static const wchar_t devpath[] = L"\\Device\\PawnIO";
    BUS_UNICODE_STRING us;
    us.Length = (USHORT)(wcslen(devpath) * sizeof(wchar_t));
    us.MaximumLength = (USHORT)((wcslen(devpath) + 1) * sizeof(wchar_t));
    us.Buffer = (PWSTR)devpath;
    BUS_OBJECT_ATTRIBUTES oa;
    memset(&oa, 0, sizeof oa);
    oa.Length = sizeof(oa);
    oa.ObjectName = &us;
    oa.Attributes = 0;
    BUS_IO_STATUS_BLOCK iosb;
    memset(&iosb, 0, sizeof iosb);
    BUS_NTSTATUS st = g_pNtOpenFile(
        &h, GENERIC_READ | GENERIC_WRITE, &oa, &iosb,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0);
    if (bus_nt_success(st) && h) return h;
    // Fallback for drivers that only created the deprecated \DosDevices\PawnIO
    // symlink (reachable as \\.\PawnIO through Win32).
    h = CreateFileW(L"\\\\.\\PawnIO", GENERIC_READ | GENERIC_WRITE,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                    OPEN_EXISTING, 0, NULL);
    if (h != INVALID_HANDLE_VALUE && h != NULL) return h;
    return NULL;
}

static int32_t bus_sync_ioctl_locked(HANDLE h, uint32_t ioctl, const void *in,
                                     uint32_t in_len, void *out,
                                     uint32_t out_len) {
    if (!h) return BUS_ERR_UNAVAILABLE;
    if (!g_pNtDeviceIoControlFile || !g_pNtCreateEvent ||
        !g_pNtWaitForSingleObject || !g_pNtClose)
        return BUS_ERR_IOCTL;
    HANDLE ev = NULL;
    BUS_NTSTATUS st =
        g_pNtCreateEvent(&ev, EVENT_ALL_ACCESS, NULL, 0 /* NotificationEvent */,
                         FALSE);
    if (!bus_nt_success(st) || !ev) return BUS_ERR_IOCTL;
    BUS_IO_STATUS_BLOCK iosb;
    memset(&iosb, 0, sizeof iosb);
    st = g_pNtDeviceIoControlFile(h, ev, NULL, NULL, &iosb, ioctl, (PVOID)in,
                                  in_len, out, out_len);
    if (st == BUS_PENDING_STATUS) {
        st = g_pNtWaitForSingleObject(ev, FALSE, NULL);
        if (bus_nt_success(st)) st = iosb.u.Status;
    }
    g_pNtClose(ev);
    return (int32_t)st;
}

// Packs a 32-byte NUL-padded function name followed by the raw little-endian
// bytes of the input cells (PawnIOLib's execute input layout).
static int32_t bus_execute_cells_handle(HANDLE h, const char *fn,
                                        const uint64_t *cells, int32_t ncell,
                                        uint64_t *out, int32_t nout) {
    if (!h) return BUS_ERR_UNAVAILABLE;
    if (!fn) return BUS_ERR_BAD_ARG;
    size_t nlen = strlen(fn);
    if (nlen >= BUS_NAME_BYTES) return BUS_ERR_BAD_ARG;
    if (ncell < 0 || ncell > 16) return BUS_ERR_BAD_ARG;
    if (nout < 0 || nout > 16) return BUS_ERR_BAD_ARG;
    uint8_t inbuf[BUS_NAME_BYTES + 16 * 8];
    size_t inlen = BUS_NAME_BYTES + (size_t)ncell * 8;
    memset(inbuf, 0, BUS_NAME_BYTES);
    memcpy(inbuf, fn, nlen);
    for (int32_t i = 0; i < ncell; i++) {
        memcpy(inbuf + BUS_NAME_BYTES + (size_t)i * 8, &cells[i], 8);
    }
    if (out && nout > 0) memset(out, 0, (size_t)nout * 8);
    return bus_sync_ioctl_locked(h, BUS_IOCTL_EXECUTE_FN, inbuf,
                                 (uint32_t)inlen, out,
                                 (uint32_t)(nout > 0 ? (size_t)nout * 8 : 0));
}

// ---------------------------------------------------------------- named mutant

// PawnIO module docs ask callers to hold "\BaseNamedObjects\Access_SMBUS.HTP.Method"
// around ioctl_piix4_port_sel / ioctl_smbus_xfer. Best effort: open the global
// mutex if another program created it, otherwise create one; if creation fails
// we still serialize with our own SRW lock. Wait timeout -> BUS_ERR_BUSY.
static HANDLE bus_named_mutex_locked(void) {
    if (g_named_mutex_tried) return g_named_mutex;
    g_named_mutex_tried = 1;
    HANDLE h = OpenMutexW(MUTEX_MODIFY_STATE | SYNCHRONIZE, FALSE,
                          L"Access_SMBUS.HTP.Method");
    if (!h)
        h = OpenMutexW(MUTEX_MODIFY_STATE | SYNCHRONIZE, FALSE,
                       L"Global\\Access_SMBUS.HTP.Method");
    if (!h)
        h = CreateMutexW(NULL, FALSE, L"Global\\Access_SMBUS.HTP.Method");
    if (!h) h = CreateMutexW(NULL, FALSE, L"Access_SMBUS.HTP.Method");
    g_named_mutex = h;
    return h;
}

static int32_t bus_lock_named_locked(int32_t *held) {
    *held = 0;
    HANDLE h = bus_named_mutex_locked();
    if (!h) return 0; // best effort: no named mutex, SRW lock still serializes
    DWORD w = WaitForSingleObject(h, 1000);
    if (w == WAIT_OBJECT_0 || w == WAIT_ABANDONED) {
        *held = 1;
        return 0;
    }
    return BUS_ERR_BUSY;
}

static void bus_unlock_named_locked(int32_t held) {
    if (held && g_named_mutex) ReleaseMutex(g_named_mutex);
}

// ---------------------------------------------------------------- module files

static int bus_append_w(wchar_t *out, size_t cap, const wchar_t *a,
                        const wchar_t *b) {
    size_t la = wcslen(a), lb = wcslen(b);
    if (la + lb + 1 > cap) return 0;
    memcpy(out, a, la * sizeof(wchar_t));
    memcpy(out + la, b, (lb + 1) * sizeof(wchar_t));
    return 1;
}

static int bus_read_whole_file_w(const wchar_t *path, uint8_t **out,
                                 size_t *out_len) {
    *out = NULL;
    *out_len = 0;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(f, &sz) || sz.QuadPart <= 0 ||
        sz.QuadPart > 8 * 1024 * 1024) {
        CloseHandle(f);
        return 0;
    }
    size_t total = (size_t)sz.QuadPart;
    uint8_t *buf = (uint8_t *)malloc(total);
    if (!buf) {
        CloseHandle(f);
        return 0;
    }
    size_t got = 0;
    while (got < total) {
        DWORD rd = 0;
        DWORD want = (DWORD)(total - got > 0x100000 ? 0x100000 : total - got);
        if (!ReadFile(f, buf + got, want, &rd, NULL) || rd == 0) break;
        got += rd;
    }
    CloseHandle(f);
    if (got != total) {
        free(buf);
        return 0;
    }
    *out = buf;
    *out_len = total;
    return 1;
}

// Decodes ioctl_identity out[0] (little-endian packed characters) into a
// printable tag string.
static void bus_decode_tag(uint64_t cell, char *out, size_t cap) {
    char raw[9];
    memcpy(raw, &cell, 8);
    raw[8] = 0;
    size_t n = 0;
    for (size_t i = 0; i < 8 && n + 1 < cap; i++) {
        unsigned char c = (unsigned char)raw[i];
        if (c == 0) break;
        if (c >= 0x21 && c < 0x7f && c != '"' && c != '\\') out[n++] = (char)c;
    }
    out[n] = 0;
}

static int32_t bus_kind_from_tag(const char *tag) {
    if (!tag) return BUS_KIND_NONE;
    if (_strnicmp(tag, "PIIX4", 5) == 0) return BUS_KIND_PIIX4;
    if (_strnicmp(tag, "i801", 4) == 0) return BUS_KIND_I801;
    if (_strnicmp(tag, "NCT", 3) == 0) return BUS_KIND_NCT6793;
    return BUS_KIND_NONE;
}

// Tries one module binary at `wpath`: fresh PawnIO handle, LOAD_BINARY,
// ioctl_identity, adopt on a recognised tag. Returns 1 adopted, else negative.
static int32_t bus_try_module_file_locked(const wchar_t *wpath) {
    uint8_t *blob = NULL;
    size_t blob_len = 0;
    if (!bus_read_whole_file_w(wpath, &blob, &blob_len)) return BUS_ERR_LOAD;
    HANDLE h = bus_open_device_locked();
    if (!h) {
        free(blob);
        return BUS_ERR_UNAVAILABLE;
    }
    int32_t st = bus_sync_ioctl_locked(h, BUS_IOCTL_LOAD_BINARY, blob,
                                       (uint32_t)blob_len, NULL, 0);
    free(blob);
    if (!bus_nt_success(st)) {
        bus_close_handle_locked(h);
        return st < 0 ? st : BUS_ERR_LOAD;
    }
    uint64_t ident[3] = {0, 0, 0};
    st = bus_execute_cells_handle(h, BUS_FN_IDENT, NULL, 0, ident, 3);
    if (!bus_nt_success(st)) {
        bus_close_handle_locked(h);
        return st < 0 ? st : BUS_ERR_LOAD;
    }
    char tag[24];
    bus_decode_tag(ident[0], tag, sizeof tag);
    int32_t kind = bus_kind_from_tag(tag);
    if (kind == BUS_KIND_NONE) {
        bus_close_handle_locked(h);
        g_last_error = BUS_ERR_LOAD;
        return BUS_ERR_LOAD;
    }
    if (g_pawnio) bus_close_handle_locked(g_pawnio);
    g_pawnio = h;
    g_kind = kind;
    snprintf(g_controller, sizeof g_controller, "%s", tag);
    g_base = (uint32_t)(ident[1] & 0xffffffffull);
    g_pci = ident[2];
    g_available = 1;
    g_inited = 1;
    g_port = 0;
    g_last_error = 0;
    return 1;
}

static void bus_auto_init_locked(void) {
    if (g_pawnio) return; // already have an opened device file
    HANDLE probe = bus_open_device_locked();
    if (!probe) {
        g_available = 0;
        g_kind = BUS_KIND_NONE;
        g_controller[0] = 0;
        g_last_error = BUS_ERR_UNAVAILABLE;
        return;
    }
    bus_close_handle_locked(probe);

    wchar_t dirs[2][MAX_PATH];
    int ndirs = 0;
    wchar_t env[MAX_PATH];
    DWORD el = GetEnvironmentVariableW(L"LOCALAPPDATA", env, MAX_PATH);
    if (el > 0 && el < MAX_PATH && env[0]) {
        if (bus_append_w(dirs[ndirs], MAX_PATH, env, L"\\bloodrgb\\pawnio"))
            ndirs++;
    }
    wchar_t exe[MAX_PATH];
    DWORD ml = GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (ml > 0 && ml < MAX_PATH) {
        wchar_t *slash = wcsrchr(exe, L'\\');
        if (slash) {
            *slash = 0;
            if (bus_append_w(dirs[ndirs], MAX_PATH, exe, L"\\pawnio")) ndirs++;
        }
    }
    static const wchar_t *mods[3] = {L"SmbusPIIX4.bin", L"SmbusI801.bin",
                                     L"SmbusNCT6793.bin"};
    int32_t last = BUS_ERR_UNAVAILABLE;
    for (int d = 0; d < ndirs; d++) {
        for (int m = 0; m < 3; m++) {
            wchar_t path[MAX_PATH + 64];
            size_t la = wcslen(dirs[d]), lm = wcslen(mods[m]);
            if (la + 1 + lm + 1 > MAX_PATH + 64) continue;
            memcpy(path, dirs[d], la * sizeof(wchar_t));
            path[la] = L'\\';
            memcpy(path + la + 1, mods[m], (lm + 1) * sizeof(wchar_t));
            int32_t r = bus_try_module_file_locked(path);
            if (r == 1) return;
            if (r < 0) last = r;
        }
    }
    g_available = 0;
    g_kind = BUS_KIND_NONE;
    g_controller[0] = 0;
    g_last_error = last;
}

static void bus_ensure_ready_locked(void) {
    if (g_inited) return;
    g_inited = 1;
    bus_auto_init_locked();
}

// ---------------------------------------------------------------- SMBus core

// Addresses no light uses and where a write can do lasting harm. Reads are always fine.
//   0x00-0x07, 0x78-0x7F  reserved by the bus (0x00 reaches every device at once)
//   0x30-0x35             memory write-protect commands
//   0x36-0x37             memory page select: byte writes only
//   0x48-0x4D             DDR5 power controllers (0x4E/0x4F stay open: ASUS lighting)
//   0x50-0x57             the memory's own data, which the PC needs to start. An empty
//                         "is anything there" write stays allowed: it carries no data.
// Do not loosen this to make a plugin work; hardware_tests.blood pins every address.
int32_t bus_write_blocked(int32_t addr, int32_t protocol) {
    if (addr < 0x08 || addr > 0x77) return 1;
    if (addr >= 0x30 && addr <= 0x35) return 1;
    if (addr == 0x36 || addr == 0x37)
        return protocol != BUS_PROTO_QUICK && protocol != BUS_PROTO_BYTE && protocol != BUS_PROTO_BYTE_DATA;
    if (addr >= 0x48 && addr <= 0x4D) return 1;
    if (addr >= 0x50 && addr <= 0x57) return protocol != BUS_PROTO_QUICK;
    return 0;
}

// Sends one ioctl_smbus_xfer. `blob` is the 40-byte packed in[4..8] area.
static int32_t bus_xfer_raw_locked(int32_t addr, int32_t rw, int32_t cmd,
                                   int32_t protocol, const uint8_t *blob,
                                   uint64_t out[5]) {
    if (!g_available || !g_pawnio) return BUS_ERR_UNAVAILABLE;
    if (addr < 0 || addr > 0x7F) return BUS_ERR_BAD_ARG;
    if (rw != BUS_SMBUS_READ && rw != BUS_SMBUS_WRITE) return BUS_ERR_BAD_ARG;
    if (protocol < 0 || protocol > 8) return BUS_ERR_BAD_ARG;
    if (rw == BUS_SMBUS_WRITE && bus_write_blocked(addr, protocol)) return BUS_ERR_BLOCKED;
    uint64_t cells[9];
    memset(cells, 0, sizeof cells);
    cells[0] = (uint64_t)(uint32_t)addr;
    cells[1] = (uint64_t)(uint32_t)rw;
    cells[2] = (uint64_t)(uint32_t)(cmd & 0xFF);
    cells[3] = (uint64_t)(uint32_t)protocol;
    if (blob) memcpy(((uint8_t *)cells) + 32, blob, 40);
    int32_t held = 0;
    int32_t lr = bus_lock_named_locked(&held);
    if (lr != 0) return lr;
    int32_t st =
        bus_execute_cells_handle(g_pawnio, BUS_FN_XFER, cells, 9, out, 5);
    bus_unlock_named_locked(held);
    if (!bus_nt_success(st)) {
        g_last_error = st;
        return st;
    }
    return BUS_OK;
}

// Simple (quick/byte/byte_data/word_data) transfer. For writes, `value` is
// packed little-endian into blob bytes 0..1.
static int32_t bus_simple_xfer_locked(int32_t addr, int32_t rw, int32_t cmd,
                                      int32_t protocol, uint16_t value,
                                      uint64_t out[5]) {
    uint8_t blob[40];
    memset(blob, 0, sizeof blob);
    if (rw == BUS_SMBUS_WRITE) {
        blob[0] = (uint8_t)(value & 0xFF);
        blob[1] = (uint8_t)((value >> 8) & 0xFF);
    }
    return bus_xfer_raw_locked(addr, rw, cmd, protocol, blob, out);
}

// Block transfer (BLOCK_DATA or I2C_BLOCK_DATA). For a write, `data` holds
// `len` bytes (1..32). For a read, `len` is the requested byte count (used by
// I2C_BLOCK_DATA; SMBus BLOCK_DATA reads ignore it). On success fills
// out_bytes[0..len-1] with block data and *out_len with the actual length.
static int32_t bus_block_xfer_locked(int32_t addr, int32_t rw, int32_t cmd,
                                     int32_t protocol, const uint8_t *data,
                                     int32_t len, uint8_t *out_bytes,
                                     int32_t *out_len) {
    if (len < 0 || len > BUS_MAX_BLOCK) return BUS_ERR_BAD_ARG;
    if (rw == BUS_SMBUS_WRITE && (len < 1 || !data)) return BUS_ERR_BAD_ARG;
    if (rw == BUS_SMBUS_READ && len < 1) len = BUS_MAX_BLOCK;
    uint8_t blob[40];
    memset(blob, 0, sizeof blob);
    if (rw == BUS_SMBUS_WRITE) {
        blob[0] = (uint8_t)len;
        memcpy(blob + 1, data, (size_t)len);
    } else {
        blob[0] = (uint8_t)len;
    }
    uint64_t out[5];
    memset(out, 0, sizeof out);
    int32_t st = bus_xfer_raw_locked(addr, rw, cmd, protocol, blob, out);
    if (st < 0) return st;
    if (rw == BUS_SMBUS_READ) {
        uint8_t ob[40];
        memcpy(ob, out, 40);
        int32_t l = (int32_t)ob[0];
        if (l < 1 || l > BUS_MAX_BLOCK) return BUS_ERR_BAD_ARG;
        if (out_bytes) memcpy(out_bytes, ob + 1, (size_t)l);
        if (out_len) *out_len = l;
    }
    return BUS_OK;
}

// ---------------------------------------------------------------- public API

int32_t bus_available(void) {
    bus_lock();
    bus_ensure_ready_locked();
    int32_t r = g_available ? 1 : 0;
    bus_unlock();
    return r;
}

int32_t bus_init(void) {
    bus_lock();
    if (!g_available) {
        g_inited = 0;
        bus_ensure_ready_locked();
    }
    int32_t r = g_available ? 1 : 0;
    bus_unlock();
    return r;
}

int32_t bus_kind(void) {
    bus_lock();
    bus_ensure_ready_locked();
    int32_t r = g_available ? g_kind : BUS_KIND_NONE;
    bus_unlock();
    return r;
}

int32_t bus_port(void) {
    bus_lock();
    bus_ensure_ready_locked();
    int32_t r = g_port;
    bus_unlock();
    return r;
}

int32_t bus_last_error(void) {
    bus_lock();
    int32_t r = g_last_error;
    bus_unlock();
    return r;
}

int32_t bus_name(char *out, int32_t cap) {
    if (!out || cap <= 0) return BUS_ERR_BAD_ARG;
    bus_lock();
    bus_ensure_ready_locked();
    if (!g_available) {
        out[0] = 0;
        bus_unlock();
        return 0;
    }
    size_t n = strlen(g_controller);
    if ((int32_t)n + 1 > cap) {
        bus_unlock();
        return -(int32_t)(n + 1);
    }
    memcpy(out, g_controller, n + 1);
    bus_unlock();
    return (int32_t)n;
}

int32_t bus_identity_json(char *out, int32_t cap) {
    if (!out || cap <= 0) return BUS_ERR_BAD_ARG;
    bus_lock();
    bus_ensure_ready_locked();
    int n = snprintf(
        out, (size_t)cap,
        "{\"available\":%s,\"kind\":%d,\"controller\":\"%s\",\"base\":%u,"
        "\"pci\":%llu,\"vendor\":%u,\"product\":%u,\"subvendor\":%u,"
        "\"subdevice\":%u,\"error\":%d}",
        g_available ? "true" : "false", g_available ? g_kind : 0,
        g_available ? g_controller : "", g_available ? g_base : 0u,
        (unsigned long long)(g_available ? g_pci : 0ull),
        (unsigned)(g_available ? (g_pci & 0xffffu) : 0u),
        (unsigned)(g_available ? ((g_pci >> 16) & 0xffffu) : 0u),
        (unsigned)(g_available ? ((g_pci >> 32) & 0xffffu) : 0u),
        (unsigned)(g_available ? ((g_pci >> 48) & 0xffffu) : 0u),
        g_available ? 0 : g_last_error);
    bus_unlock();
    if (n < 0) return BUS_ERR_BAD_ARG;
    if (n >= cap) return -(n + 1);
    return n;
}

int32_t bus_load_module(const char *path) {
    if (!path || !path[0]) return BUS_ERR_BAD_ARG;
    wchar_t wpath[MAX_PATH * 2];
    int need = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wpath,
                                   (int)(sizeof(wpath) / sizeof(wpath[0])));
    if (need <= 0) return BUS_ERR_BAD_ARG;
    bus_lock();
    int32_t r = bus_try_module_file_locked(wpath);
    bus_unlock();
    return r;
}

int32_t bus_set_port(int32_t port) {
    if (port < -1 || port > 4) return BUS_ERR_BAD_ARG;
    bus_lock();
    bus_ensure_ready_locked();
    if (!g_available || !g_pawnio) {
        bus_unlock();
        return BUS_ERR_UNAVAILABLE;
    }
    if (g_kind != BUS_KIND_PIIX4) {
        bus_unlock();
        return BUS_ERR_BAD_ARG;
    }
    uint64_t in[1];
    in[0] = (uint64_t)(int64_t)port;
    uint64_t out[1] = {0};
    int32_t held = 0;
    int32_t lr = bus_lock_named_locked(&held);
    if (lr != 0) {
        bus_unlock();
        return lr;
    }
    int32_t st = bus_execute_cells_handle(g_pawnio, BUS_FN_PORT_SEL, in, 1, out, 1);
    bus_unlock_named_locked(held);
    if (!bus_nt_success(st)) {
        g_last_error = st;
        bus_unlock();
        return st < 0 ? st : BUS_ERR_IOCTL;
    }
    if (port >= 0) g_port = port;
    else g_port = (int32_t)(out[0] & 0xffffffffull);
    bus_unlock();
    return BUS_OK;
}

// Legacy count-style read used by bus.blood's `bus_read_byte`: returns 1 on
// success with out[0] set, otherwise the negative error.
int32_t bus_read_byte(int32_t addr, int32_t reg, uint8_t *out, size_t len) {
    bus_lock();
    bus_ensure_ready_locked();
    if (!g_available) {
        if (out && len > 0) out[0] = 0;
        bus_unlock();
        return BUS_ERR_UNAVAILABLE;
    }
    uint64_t cells[5] = {0, 0, 0, 0, 0};
    int32_t st = bus_simple_xfer_locked(addr, BUS_SMBUS_READ, reg & 0xFF,
                                        BUS_PROTO_BYTE_DATA, 0, cells);
    int32_t r = st < 0 ? st : 1;
    if (r == 1 && out && len > 0) out[0] = (uint8_t)(cells[0] & 0xFF);
    bus_unlock();
    return r;
}

// Legacy write used by bus.blood's `bus_write_byte`: 0 on success, negative error.
int32_t bus_write_byte(int32_t addr, int32_t reg, uint8_t val) {
    if (bus_write_blocked(addr, BUS_PROTO_BYTE_DATA)) return BUS_ERR_BLOCKED;
    bus_lock();
    bus_ensure_ready_locked();
    if (!g_available) {
        bus_unlock();
        return BUS_ERR_UNAVAILABLE;
    }
    uint64_t cells[5] = {0, 0, 0, 0, 0};
    int32_t st = bus_simple_xfer_locked(addr, BUS_SMBUS_WRITE, reg & 0xFF,
                                        BUS_PROTO_BYTE_DATA, (uint16_t)(val & 0xFF),
                                        cells);
    bus_unlock();
    return st < 0 ? st : BUS_OK;
}

int32_t bus_read_byte_val(int32_t addr, int32_t reg) {
    bus_lock();
    bus_ensure_ready_locked();
    if (!g_available) {
        bus_unlock();
        return BUS_ERR_UNAVAILABLE;
    }
    uint64_t cells[5] = {0, 0, 0, 0, 0};
    int32_t st = bus_simple_xfer_locked(addr, BUS_SMBUS_READ, reg & 0xFF,
                                        BUS_PROTO_BYTE_DATA, 0, cells);
    int32_t r = st < 0 ? st : (int32_t)(cells[0] & 0xFF);
    bus_unlock();
    return r;
}

int32_t bus_write_byte_val(int32_t addr, int32_t reg, int32_t val) {
    if (bus_write_blocked(addr, BUS_PROTO_BYTE_DATA)) return BUS_ERR_BLOCKED;
    bus_lock();
    bus_ensure_ready_locked();
    if (!g_available) {
        bus_unlock();
        return BUS_ERR_UNAVAILABLE;
    }
    uint64_t cells[5] = {0, 0, 0, 0, 0};
    int32_t st = bus_simple_xfer_locked(addr, BUS_SMBUS_WRITE, reg & 0xFF,
                                        BUS_PROTO_BYTE_DATA,
                                        (uint16_t)(val & 0xFF), cells);
    bus_unlock();
    return st < 0 ? st : BUS_OK;
}

int32_t bus_read_word_val(int32_t addr, int32_t reg) {
    bus_lock();
    bus_ensure_ready_locked();
    if (!g_available) {
        bus_unlock();
        return BUS_ERR_UNAVAILABLE;
    }
    uint64_t cells[5] = {0, 0, 0, 0, 0};
    int32_t st = bus_simple_xfer_locked(addr, BUS_SMBUS_READ, reg & 0xFF,
                                        BUS_PROTO_WORD_DATA, 0, cells);
    int32_t r = st < 0 ? st : (int32_t)(cells[0] & 0xFFFF);
    bus_unlock();
    return r;
}

int32_t bus_write_word_val(int32_t addr, int32_t reg, int32_t val) {
    if (bus_write_blocked(addr, BUS_PROTO_WORD_DATA)) return BUS_ERR_BLOCKED;
    bus_lock();
    bus_ensure_ready_locked();
    if (!g_available) {
        bus_unlock();
        return BUS_ERR_UNAVAILABLE;
    }
    uint64_t cells[5] = {0, 0, 0, 0, 0};
    int32_t st = bus_simple_xfer_locked(addr, BUS_SMBUS_WRITE, reg & 0xFF,
                                        BUS_PROTO_WORD_DATA,
                                        (uint16_t)(val & 0xFFFF), cells);
    bus_unlock();
    return st < 0 ? st : BUS_OK;
}

int32_t bus_quick_write(int32_t addr) {
    if (bus_write_blocked(addr, BUS_PROTO_QUICK)) return BUS_ERR_BLOCKED;
    bus_lock();
    bus_ensure_ready_locked();
    if (!g_available) {
        bus_unlock();
        return BUS_ERR_UNAVAILABLE;
    }
    uint64_t cells[5] = {0, 0, 0, 0, 0};
    int32_t st = bus_simple_xfer_locked(addr, BUS_SMBUS_WRITE, 0,
                                        BUS_PROTO_QUICK, 0, cells);
    bus_unlock();
    return st < 0 ? st : BUS_OK;
}

int32_t bus_read_byte_noreg(int32_t addr) {
    bus_lock();
    bus_ensure_ready_locked();
    if (!g_available) {
        bus_unlock();
        return BUS_ERR_UNAVAILABLE;
    }
    uint64_t cells[5] = {0, 0, 0, 0, 0};
    int32_t st = bus_simple_xfer_locked(addr, BUS_SMBUS_READ, 0,
                                        BUS_PROTO_BYTE, 0, cells);
    int32_t r = st < 0 ? st : (int32_t)(cells[0] & 0xFF);
    bus_unlock();
    return r;
}

int32_t bus_block_read(int32_t addr, int32_t reg, uint8_t *out, size_t cap) {
    bus_lock();
    bus_ensure_ready_locked();
    if (!g_available) {
        bus_unlock();
        return BUS_ERR_UNAVAILABLE;
    }
    uint8_t tmp[BUS_MAX_BLOCK];
    int32_t len = 0;
    int32_t st = bus_block_xfer_locked(addr, BUS_SMBUS_READ, reg & 0xFF,
                                       BUS_PROTO_BLOCK_DATA, NULL, BUS_MAX_BLOCK,
                                       tmp, &len);
    if (st < 0) {
        bus_unlock();
        return st;
    }
    if (out && cap > 0) {
        size_t take = (size_t)len < cap ? (size_t)len : cap;
        memcpy(out, tmp, take);
    }
    bus_unlock();
    return len;
}

int32_t bus_block_write(int32_t addr, int32_t reg, const uint8_t *data,
                        size_t len) {
    if (bus_write_blocked(addr, BUS_PROTO_BLOCK_DATA)) return BUS_ERR_BLOCKED;
    if (!data || len < 1 || len > BUS_MAX_BLOCK) return BUS_ERR_BAD_ARG;
    bus_lock();
    bus_ensure_ready_locked();
    if (!g_available) {
        bus_unlock();
        return BUS_ERR_UNAVAILABLE;
    }
    int32_t st = bus_block_xfer_locked(addr, BUS_SMBUS_WRITE, reg & 0xFF,
                                       BUS_PROTO_BLOCK_DATA, data, (int32_t)len,
                                       NULL, NULL);
    bus_unlock();
    return st < 0 ? st : BUS_OK;
}

int32_t bus_block_read_noreg(int32_t addr, int32_t len, uint8_t *out,
                             size_t cap) {
    if (len < 1 || len > BUS_MAX_BLOCK) return BUS_ERR_BAD_ARG;
    bus_lock();
    bus_ensure_ready_locked();
    if (!g_available) {
        bus_unlock();
        return BUS_ERR_UNAVAILABLE;
    }
    uint8_t tmp[BUS_MAX_BLOCK];
    int32_t got = 0;
    int32_t st = bus_block_xfer_locked(addr, BUS_SMBUS_READ, 0,
                                       BUS_PROTO_I2C_BLOCK_DATA, NULL, len, tmp,
                                       &got);
    if (st < 0) {
        bus_unlock();
        return st;
    }
    if (out && cap > 0) {
        size_t take = (size_t)got < cap ? (size_t)got : cap;
        memcpy(out, tmp, take);
    }
    bus_unlock();
    return got;
}

int32_t bus_block_write_noreg(int32_t addr, const uint8_t *data, size_t len) {
    if (bus_write_blocked(addr, BUS_PROTO_I2C_BLOCK_DATA)) return BUS_ERR_BLOCKED;
    if (!data || len < 1 || len > BUS_MAX_BLOCK) return BUS_ERR_BAD_ARG;
    bus_lock();
    bus_ensure_ready_locked();
    if (!g_available) {
        bus_unlock();
        return BUS_ERR_UNAVAILABLE;
    }
    int32_t st = bus_block_xfer_locked(addr, BUS_SMBUS_WRITE, 0,
                                       BUS_PROTO_I2C_BLOCK_DATA, data,
                                       (int32_t)len, NULL, NULL);
    bus_unlock();
    return st < 0 ? st : BUS_OK;
}

// Pure helper for the PawnIO execute input contract: 32-byte NUL-padded name
// followed by `in_count` ULONG64 cells little-endian. Returns total bytes or
// BUS_ERR_BAD_ARG (name >= 32 chars, too many cells, or out too small).
int32_t bus_build_execute_input(const char *name, const uint64_t *in,
                                size_t in_count, uint8_t *out, size_t out_cap) {
    if (!name || !out) return BUS_ERR_BAD_ARG;
    size_t nlen = strlen(name);
    if (nlen >= BUS_NAME_BYTES) return BUS_ERR_BAD_ARG;
    if (in_count > 64) return BUS_ERR_BAD_ARG;
    if (in_count > 0 && !in) return BUS_ERR_BAD_ARG;
    size_t need = BUS_NAME_BYTES + in_count * 8;
    if (out_cap < need) return BUS_ERR_BAD_ARG;
    memset(out, 0, BUS_NAME_BYTES);
    memcpy(out, name, nlen);
    for (size_t i = 0; i < in_count; i++) {
        uint64_t v = in[i];
        memcpy(out + BUS_NAME_BYTES + i * 8, &v, 8);
    }
    return (int32_t)need;
}
