// rjs_host.c - SignalRGB-compatible JS plugin host on QuickJS.
// Flat C ABI for Blood: handles are int64, byte/string buffers cross as pointers.
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>
#include "image_enc.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "quickjs.h"
#include "hid_win.h"
#include "rawusb_win.h"

int32_t prov_motherboard_json(char *out, size_t cap);
int32_t prov_bios_json(char *out, size_t cap);
int32_t prov_ram_json(char *out, size_t cap);
int32_t prov_gpu_names_json(char *out, size_t cap);
int32_t sys_info_json(char *out, size_t cap);

// serial_win.c exports used by the @SignalRGB/serial module bridge.
int32_t serial_list_json(char *out, size_t cap);
int32_t serial_port_info_json(const char *port, char *out, int32_t cap);
int64_t serial_open_ex(const char *port, int32_t baud, int32_t data_bits, int32_t stop_bits_code, int32_t parity_code);
int32_t serial_write(int64_t h, const uint8_t *data, size_t len);
int32_t serial_read(int64_t h, uint8_t *buf, size_t len, int32_t timeout_ms);
void serial_close(int64_t h);

// bus_win.c PawnIO-backed SMBus exports used by the JS bus shim.
int32_t bus_available(void);
int32_t bus_kind(void);
int32_t bus_identity_json(char *out, int32_t cap);
int32_t bus_read_byte_val(int32_t addr, int32_t reg);
int32_t bus_write_byte_val(int32_t addr, int32_t reg, int32_t val);
int32_t bus_read_word_val(int32_t addr, int32_t reg);
int32_t bus_write_word_val(int32_t addr, int32_t reg, int32_t val);
int32_t bus_quick_write(int32_t addr);
int32_t bus_read_byte_noreg(int32_t addr);
int32_t bus_block_read(int32_t addr, int32_t reg, uint8_t *out, size_t cap);
int32_t bus_block_write(int32_t addr, int32_t reg, const uint8_t *data, size_t len);
int32_t bus_block_read_noreg(int32_t addr, int32_t len, uint8_t *out, size_t cap);
int32_t bus_block_write_noreg(int32_t addr, const uint8_t *data, size_t len);
int32_t bus_port(void);
int32_t bus_set_port(int32_t port);

// nvbus_win.c NVIDIA GPU identity / GPU-port I2C exports used when the JS
// `bus` global is switched to an NVIDIA FreeAddressBus (NvidiaI2CBus mode).
int32_t nvbus_gpu_identity(int32_t gpu_index, uint32_t *vendor, uint32_t *device,
                           uint32_t *sub_vendor, uint32_t *sub_device, uint32_t *bus_id,
                           char *name, int32_t name_cap);
int32_t nvbus_i2c_read_gpu(int32_t gpu_index, int32_t dev_addr7, const uint8_t *reg,
                           size_t reg_len, uint8_t *out, int32_t out_len,
                           int32_t port_id, int32_t port_set, int32_t speed_khz);
int32_t nvbus_i2c_write_gpu(int32_t gpu_index, int32_t dev_addr7, const uint8_t *reg,
                            size_t reg_len, const uint8_t *data, int32_t data_len,
                            int32_t port_id, int32_t port_set, int32_t speed_khz);

#define HID_ENDPOINTS_MAX 32

typedef struct RjsHost {
    JSRuntime *rt;
    JSContext *ctx;
    JSValue ns; // module namespace (exports)
    int has_ns;
    int64_t hid; // the collection in use, one of `eps` when the device is known
    HidEndpoint *eps;
    int64_t ep_hid[HID_ENDPOINTS_MAX]; // opened when first used
    int32_t ep_n;
    uint64_t write_fails;
    int32_t vendor_id;
    int32_t product_id;
    uint8_t *canvas;
    int32_t cw, ch;
    // What an LCD shows instead of the canvas, and the size its plugin last asked for.
    uint8_t *screen;
    int32_t sw, sh;
    int32_t want_w, want_h;
    int size_w, size_h;     // what the plugin last gave device.setSize, 0 before it did
    int32_t last_read_size;
    int32_t endpoint_interface, endpoint_usage, endpoint_usage_page;
    uint64_t write_count;
    uint64_t read_count;
    uint64_t udp_count;
    char err[1024];
    int32_t battery_level;
    int32_t battery_state;
    int64_t serial_handle;
    char serial_port[64];
    int64_t rawusb;
    int gpu_bus;
    int smbus;
    int32_t gpu_index;
    int32_t gpu_port;
    int32_t gpu_port_set;
    uint32_t gpu_vendor;
    uint32_t gpu_device;
    uint32_t gpu_sub_vendor;
    uint32_t gpu_sub_device;
    uint32_t gpu_bus_id;
    char gpu_name[64];
    // Background calls (rjs_start): one worker, created on first use.
    HANDLE worker, kick, idle;
    volatile LONG quit;
    char start_fn[32];
} RjsHost;

// Waits for a background call to finish and makes this thread the runtime's current one
// (QuickJS measures its stack from there).
static void rjs_sync(RjsHost *h) {
    if (!h->worker) return;
    WaitForSingleObject(h->idle, INFINITE);
    JS_UpdateStackTop(h->rt);
}

static void rjs_hid_close(RjsHost *h) {
    int known = 0;
    for (int32_t i = 0; i < h->ep_n; i++) {
        if (h->ep_hid[i] == h->hid) known = 1;
        if (h->ep_hid[i]) hid_close(h->ep_hid[i]);
        h->ep_hid[i] = 0;
    }
    if (h->hid && !known) hid_close(h->hid);
    h->hid = 0;
    free(h->eps);
    h->eps = NULL;
    h->ep_n = 0;
}

// Opens `path` and looks up the other collections of its device, for set_endpoint.
static int64_t rjs_hid_open(RjsHost *h, const char *path) {
    int64_t hid = hid_open(path);
    if (!hid) return 0;
    h->eps = (HidEndpoint *)calloc(HID_ENDPOINTS_MAX, sizeof(HidEndpoint));
    if (h->eps) h->ep_n = hid_siblings(path, h->eps, HID_ENDPOINTS_MAX);
    for (int32_t i = 0; i < h->ep_n; i++) {
        h->ep_hid[i] = _stricmp(h->eps[i].path, path) == 0 ? hid : 0;
    }
    return hid;
}

static void set_err(RjsHost *h, const char *msg) {
    snprintf(h->err, sizeof h->err, "%s", msg ? msg : "");
}

static void capture_exception(RjsHost *h) {
    JSValue e = JS_GetException(h->ctx);
    const char *s = JS_ToCString(h->ctx, e);
    set_err(h, s ? s : "exception");
    if (s) JS_FreeCString(h->ctx, s);
    JS_FreeValue(h->ctx, e);
}

static int32_t js_array_len(JSContext *ctx, JSValueConst val) {
    JSValue lv = JS_GetPropertyStr(ctx, val, "length");
    int32_t n = 0;
    JS_ToInt32(ctx, &n, lv);
    JS_FreeValue(ctx, lv);
    return n < 0 ? 0 : n;
}

static int32_t js_bytes_into(JSContext *ctx, JSValueConst val, uint8_t *out, int32_t maxlen) {
    int32_t n = js_array_len(ctx, val);
    if (n > maxlen) n = maxlen;
    for (int32_t i = 0; i < n; i++) {
        JSValue v = JS_GetPropertyUint32(ctx, val, i);
        int32_t b = 0;
        if (!JS_IsUndefined(v) && !JS_IsNull(v)) JS_ToInt32(ctx, &b, v);
        JS_FreeValue(ctx, v);
        out[i] = (uint8_t)b;
    }
    return n;
}

static JSValue js_array_of_len(JSContext *ctx, const uint8_t *buf, int32_t len) {
    JSValue a = JS_NewArray(ctx);
    for (int32_t i = 0; i < len; i++) {
        JS_SetPropertyUint32(ctx, a, (uint32_t)i, JS_NewInt32(ctx, buf[i]));
    }
    return a;
}

static int parse_hex_color(const char *s, int *r, int *g, int *b) {
    if (!s) return 0;
    if (*s == '#') s++;
    unsigned rr = 0, gg = 0, bb = 0;
    if (sscanf(s, "%2x%2x%2x", &rr, &gg, &bb) == 3) {
        *r = (int)rr; *g = (int)gg; *b = (int)bb;
        return 1;
    }
    return 0;
}

// ---------------------------------------------------------------- device API

static JSValue js_device_color(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    RjsHost *h = (RjsHost *)JS_GetContextOpaque(ctx);
    int32_t x = 0, y = 0;
    if (argc > 0) JS_ToInt32(ctx, &x, argv[0]);
    if (argc > 1) JS_ToInt32(ctx, &y, argv[1]);
    int r = 0, g = 0, b = 0;
    if (h->canvas && x >= 0 && y >= 0 && x < h->cw && y < h->ch) {
        size_t o = ((size_t)y * (size_t)h->cw + (size_t)x) * 3;
        r = h->canvas[o];
        g = h->canvas[o + 1];
        b = h->canvas[o + 2];
    }
    JSValue a = JS_NewArray(ctx);
    JS_SetPropertyUint32(ctx, a, 0, JS_NewInt32(ctx, r));
    JS_SetPropertyUint32(ctx, a, 1, JS_NewInt32(ctx, g));
    JS_SetPropertyUint32(ctx, a, 2, JS_NewInt32(ctx, b));
    return a;
}

// device.setSize: many plugins know their size only once they know the model.
static JSValue js_bloodrgb_size(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    RjsHost *h = (RjsHost *)JS_GetContextOpaque(ctx);
    int32_t w = 0, hgt = 0;
    if (argc > 0) JS_ToInt32(ctx, &w, argv[0]);
    if (argc > 1) JS_ToInt32(ctx, &hgt, argv[1]);
    if (w > 0 && hgt > 0 && w <= 1024 && hgt <= 1024) { h->size_w = w; h->size_h = hgt; }
    return JS_UNDEFINED;
}

// Pixel (fx, fy), each 0..1, of what an LCD shows, blended from its neighbours.
static void screen_at(const RjsHost *h, double fx, double fy, uint8_t *out) {
    const uint8_t *src = h->screen ? h->screen : h->canvas;
    int w = h->screen ? h->sw : h->cw, ht = h->screen ? h->sh : h->ch;
    if (!src) {
        out[0] = out[1] = out[2] = 0;
        return;
    }
    double x = fx * w - 0.5, y = fy * ht - 0.5;
    x = x < 0 ? 0 : x > w - 1 ? w - 1 : x;
    y = y < 0 ? 0 : y > ht - 1 ? ht - 1 : y;
    int x0 = (int)x, y0 = (int)y;
    int x1 = x0 + 1 < w ? x0 + 1 : x0, y1 = y0 + 1 < ht ? y0 + 1 : y0;
    double ax = x - x0, ay = y - y0;
    for (int k = 0; k < 3; k++) {
        double a = src[((size_t)y0 * w + x0) * 3 + k] * (1 - ax) + src[((size_t)y0 * w + x1) * 3 + k] * ax;
        double b = src[((size_t)y1 * w + x0) * 3 + k] * (1 - ax) + src[((size_t)y1 * w + x1) * 3 + k] * ax;
        out[k] = (uint8_t)(a * (1 - ay) + b * ay + 0.5);
    }
}

// The bytes of `rgb` in the format a plugin asked for; [] when it is not one we have.
static JSValue image_bytes(JSContext *ctx, const uint8_t *rgb, int w, int h, const char *format) {
    size_t n = (size_t)w * (size_t)h, len = 0;
    if (!_stricmp(format, "JPEG") || !_stricmp(format, "JPG") || !_stricmp(format, "BMP")) {
        uint8_t *enc = toupper((unsigned char)format[0]) == 'B' ? img_bmp(rgb, w, h, &len) : img_jpeg(rgb, w, h, 90, &len);
        JSValue a = enc ? js_array_of_len(ctx, enc, (int32_t)len) : JS_NewArray(ctx);
        free(enc);
        return a;
    }
    JSValue a = JS_NewArray(ctx);
    uint32_t at = 0;
    for (size_t i = 0; i < n; i++) {
        const uint8_t *p = rgb + i * 3;
        uint8_t o[4] = {p[0], p[1], p[2], 255};
        int m = 3;
        if (!_stricmp(format, "RGBA")) m = 4;
        else if (!_stricmp(format, "BGR")) o[0] = p[2], o[2] = p[0];
        else if (!_stricmp(format, "GRB")) o[0] = p[1], o[1] = p[0];
        else if (!_stricmp(format, "RGB565")) {
            int v = (p[0] >> 3) << 11 | (p[1] >> 2) << 5 | p[2] >> 3;
            o[0] = (uint8_t)v;
            o[1] = (uint8_t)(v >> 8);
            m = 2;
        } else if (_stricmp(format, "RGB")) break;
        for (int k = 0; k < m; k++) JS_SetPropertyUint32(ctx, a, at++, JS_NewInt32(ctx, o[k]));
    }
    return a;
}

#define IMAGE_MAX 1024

// __bloodrgb_image(x, y, w, h, deviceW, deviceH, outW, outH, flipH, flipV, format): the
// part of the device's picture from (x, y) to (x + w, y + h), as a file or raw pixels.
static JSValue js_host_image(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    RjsHost *h = (RjsHost *)JS_GetContextOpaque(ctx);
    double v[10] = {0};
    if (argc < 11) return JS_NewArray(ctx);
    for (int i = 0; i < 10; i++)
        if (JS_ToFloat64(ctx, &v[i], argv[i]) || !isfinite(v[i])) return JS_NewArray(ctx);
    if (v[2] <= 0 || v[3] <= 0 || v[4] <= 0 || v[5] <= 0 || v[6] < 1 || v[7] < 1 || v[6] > IMAGE_MAX || v[7] > IMAGE_MAX) return JS_NewArray(ctx);
    int ow = (int)v[6], oh = (int)v[7];
    // The whole picture at this scale; a Stream Deck asks for one button at a time.
    double ww = ow * v[4] / v[2], wh = oh * v[5] / v[3];
    h->want_w = (int32_t)(ww > IMAGE_MAX ? IMAGE_MAX : ww < 1 ? 1 : ww);
    h->want_h = (int32_t)(wh > IMAGE_MAX ? IMAGE_MAX : wh < 1 ? 1 : wh);
    uint8_t *rgb = (uint8_t *)malloc((size_t)ow * (size_t)oh * 3);
    const char *format = JS_ToCString(ctx, argv[10]);
    JSValue out = JS_UNDEFINED;
    if (rgb && format) {
        for (int y = 0; y < oh; y++)
            for (int x = 0; x < ow; x++) {
                double px = ((v[8] != 0 ? ow - 1 - x : x) + 0.5) / ow, py = ((v[9] != 0 ? oh - 1 - y : y) + 0.5) / oh;
                screen_at(h, (v[0] + px * v[2]) / v[4], (v[1] + py * v[3]) / v[5], rgb + ((size_t)y * ow + x) * 3);
            }
        out = image_bytes(ctx, rgb, ow, oh, format);
    }
    if (format) JS_FreeCString(ctx, format);
    free(rgb);
    return JS_IsUndefined(out) ? JS_NewArray(ctx) : out;
}

// __bloodrgb_flat_image("#rrggbb", w, h, format): one color all over.
static JSValue js_host_flat_image(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    int32_t w = 0, h = 0;
    int r = 0, g = 0, b = 0;
    if (argc < 4 || JS_ToInt32(ctx, &w, argv[1]) || JS_ToInt32(ctx, &h, argv[2]) || w < 1 || h < 1 || w > IMAGE_MAX || h > IMAGE_MAX) return JS_NewArray(ctx);
    const char *color = JS_ToCString(ctx, argv[0]), *format = JS_ToCString(ctx, argv[3]);
    size_t n = (size_t)w * (size_t)h;
    uint8_t *rgb = (uint8_t *)malloc(n * 3);
    JSValue out = JS_UNDEFINED;
    if (color && format && rgb) {
        parse_hex_color(color, &r, &g, &b);
        for (size_t i = 0; i < n; i++) {
            rgb[i * 3] = (uint8_t)r;
            rgb[i * 3 + 1] = (uint8_t)g;
            rgb[i * 3 + 2] = (uint8_t)b;
        }
        out = image_bytes(ctx, rgb, w, h, format);
    }
    if (color) JS_FreeCString(ctx, color);
    if (format) JS_FreeCString(ctx, format);
    free(rgb);
    return JS_IsUndefined(out) ? JS_NewArray(ctx) : out;
}

static JSValue js_device_write(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    RjsHost *h = (RjsHost *)JS_GetContextOpaque(ctx);
    if (argc < 1) return JS_UNDEFINED;
    int32_t length = 64;
    if (argc > 1) JS_ToInt32(ctx, &length, argv[1]);
    if (length <= 0 || length > 8192) length = 64;
    uint8_t buf[8192];
    memset(buf, 0, (size_t)length);
    js_bytes_into(ctx, argv[0], buf, length);
    h->write_count++;
    if (h->hid && hid_write_report(h->hid, buf, length) < 0) h->write_fails++;
    return JS_UNDEFINED;
}

static JSValue js_device_send_report(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    RjsHost *h = (RjsHost *)JS_GetContextOpaque(ctx);
    if (argc < 1) return JS_UNDEFINED;
    int32_t length = 64;
    if (argc > 1) JS_ToInt32(ctx, &length, argv[1]);
    if (length <= 0 || length > 8192) length = 64;
    uint8_t buf[8192];
    memset(buf, 0, (size_t)length);
    js_bytes_into(ctx, argv[0], buf, length);
    h->write_count++;
    if (h->hid && hid_send_report(h->hid, buf, length) < 0) h->write_fails++;
    return JS_UNDEFINED;
}

static JSValue js_device_read(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    RjsHost *h = (RjsHost *)JS_GetContextOpaque(ctx);
    int32_t length = 64, timeout = 200;
    if (argc > 1) JS_ToInt32(ctx, &length, argv[1]);
    if (argc > 2) JS_ToInt32(ctx, &timeout, argv[2]);
    if (length <= 0 || length > 8192) length = 64;
    if (timeout < 0) timeout = 0;
    uint8_t buf[8192];
    memset(buf, 0, (size_t)length);
    int32_t got = 0;
    if (h->hid) {
        got = hid_read_timeout(h->hid, buf, length, timeout);
        if (got < 0) got = 0;
    }
    h->last_read_size = got;
    h->read_count++;
    return js_array_of_len(ctx, buf, length);
}

static JSValue js_device_get_report(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    RjsHost *h = (RjsHost *)JS_GetContextOpaque(ctx);
    int32_t length = 64;
    if (argc > 1) JS_ToInt32(ctx, &length, argv[1]);
    if (length <= 0 || length > 8192) length = 64;
    uint8_t buf[8192];
    memset(buf, 0, (size_t)length);
    // The first byte says which report to read.
    if (argc > 0) js_bytes_into(ctx, argv[0], buf, length);
    if (h->hid) hid_get_feature(h->hid, buf, length);
    h->last_read_size = length;
    return js_array_of_len(ctx, buf, length);
}

static JSValue js_device_pause(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    int32_t ms = 0;
    if (argc > 0) JS_ToInt32(ctx, &ms, argv[0]);
    if (ms > 0) Sleep((DWORD)ms);
    return JS_UNDEFINED;
}

static JSValue js_device_set_endpoint(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    RjsHost *h = (RjsHost *)JS_GetContextOpaque(ctx);
    int32_t a = 0, b = 0, c = 0;
    if (argc > 0) JS_ToInt32(ctx, &a, argv[0]);
    if (argc > 1) JS_ToInt32(ctx, &b, argv[1]);
    if (argc > 2) JS_ToInt32(ctx, &c, argv[2]);
    h->endpoint_interface = a;
    h->endpoint_usage = b;
    h->endpoint_usage_page = c;
    int32_t collection = -1;
    if (argc > 3 && JS_IsNumber(argv[3])) JS_ToInt32(ctx, &collection, argv[3]);
    // The collection number only decides between two that are otherwise the same.
    int32_t at = -1;
    for (int32_t i = 0; i < h->ep_n; i++) {
        const HidEndpoint *e = &h->eps[i];
        if (e->interface_no != a || e->usage != b || e->usage_page != c) continue;
        if (at < 0 || e->collection == collection) at = i;
    }
    // Without such a collection, the one `Validate` accepted stays in use.
    if (at < 0) return JS_UNDEFINED;
    if (!h->ep_hid[at]) h->ep_hid[at] = hid_open(h->eps[at].path);
    if (h->ep_hid[at]) h->hid = h->ep_hid[at];
    return JS_UNDEFINED;
}

static JSValue js_device_get_last_read_size(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th; (void)argc; (void)argv;
    RjsHost *h = (RjsHost *)JS_GetContextOpaque(ctx);
    return JS_NewInt32(ctx, h->last_read_size);
}

static JSValue js_device_product_id(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th; (void)argc; (void)argv;
    RjsHost *h = (RjsHost *)JS_GetContextOpaque(ctx);
    return JS_NewInt32(ctx, h->product_id);
}

static JSValue js_device_vendor_id(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th; (void)argc; (void)argv;
    RjsHost *h = (RjsHost *)JS_GetContextOpaque(ctx);
    return JS_NewInt32(ctx, h->vendor_id);
}

static JSValue js_device_create_color_array(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    int r = 0, g = 0, b = 0;
    if (argc > 0) {
        if (JS_IsString(argv[0])) {
            const char *s = JS_ToCString(ctx, argv[0]);
            if (s) {
                parse_hex_color(s, &r, &g, &b);
                JS_FreeCString(ctx, s);
            }
        } else if (JS_IsArray(argv[0])) {
            int32_t n = js_array_len(ctx, argv[0]);
            int32_t v[3] = {0, 0, 0};
            for (int32_t i = 0; i < 3 && i < n; i++) {
                JSValue e = JS_GetPropertyUint32(ctx, argv[0], (uint32_t)i);
                JS_ToInt32(ctx, &v[i], e);
                JS_FreeValue(ctx, e);
            }
            r = v[0]; g = v[1]; b = v[2];
        }
    }
    int32_t count = 1;
    if (argc > 1) JS_ToInt32(ctx, &count, argv[1]);
    if (count < 0 || count > 1024) count = 1;

    const char *order = "RGB";
    char order_buf[8] = "RGB";
    if (argc > 3) {
        const char *o = JS_ToCString(ctx, argv[3]);
        if (o) {
            snprintf(order_buf, sizeof order_buf, "%s", o);
            JS_FreeCString(ctx, o);
        }
    }
    order = order_buf;

    int cr = 0, cg = 1, cb = 2;
    if (strcmp(order, "RBG") == 0) { cr = 0; cg = 2; cb = 1; }
    else if (strcmp(order, "BGR") == 0) { cr = 2; cg = 1; cb = 0; }
    else if (strcmp(order, "BRG") == 0) { cr = 1; cg = 2; cb = 0; }
    else if (strcmp(order, "GBR") == 0) { cr = 1; cg = 0; cb = 2; }
    else if (strcmp(order, "GRB") == 0) { cr = 2; cg = 0; cb = 1; }

    int sr[3] = {r, g, b};
    const char *array_order = "Inline";
    char ao_buf[16];
    ao_buf[0] = 0;
    if (argc > 2) {
        const char *o = JS_ToCString(ctx, argv[2]);
        if (o) {
            snprintf(ao_buf, sizeof ao_buf, "%s", o);
            JS_FreeCString(ctx, o);
            array_order = ao_buf;
        }
    }
    if (strcmp(array_order, "Separate") == 0) {
        JSValue outer = JS_NewArray(ctx);
        for (int32_t i = 0; i < count; i++) {
            JSValue inner = JS_NewArray(ctx);
            JS_SetPropertyUint32(ctx, inner, 0, JS_NewInt32(ctx, sr[cr]));
            JS_SetPropertyUint32(ctx, inner, 1, JS_NewInt32(ctx, sr[cg]));
            JS_SetPropertyUint32(ctx, inner, 2, JS_NewInt32(ctx, sr[cb]));
            JS_SetPropertyUint32(ctx, outer, (uint32_t)i, inner);
        }
        return outer;
    }
    JSValue flat = JS_NewArray(ctx);
    for (int32_t i = 0; i < count; i++) {
        JS_SetPropertyUint32(ctx, flat, (uint32_t)(i * 3), JS_NewInt32(ctx, sr[cr]));
        JS_SetPropertyUint32(ctx, flat, (uint32_t)(i * 3 + 1), JS_NewInt32(ctx, sr[cg]));
        JS_SetPropertyUint32(ctx, flat, (uint32_t)(i * 3 + 2), JS_NewInt32(ctx, sr[cb]));
    }
    return flat;
}

static JSValue js_device_clear_read_buffer(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th; (void)argc; (void)argv;
    RjsHost *h = (RjsHost *)JS_GetContextOpaque(ctx);
    if (!h) return JS_UNDEFINED;
    if (h->hid) {
        uint8_t tmp[256];
        for (int i = 0; i < 64; i++) {
            int32_t got = hid_read_timeout(h->hid, tmp, (int32_t)sizeof tmp, 0);
            if (got <= 0) break;
        }
    }
    h->last_read_size = 0;
    return JS_UNDEFINED;
}

// ---------------------------------------------------------------- canvas info

static JSValue js_device_canvas_size(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th; (void)argc; (void)argv;
    RjsHost *h = (RjsHost *)JS_GetContextOpaque(ctx);
    JSValue a = JS_NewArray(ctx);
    JS_SetPropertyUint32(ctx, a, 0, JS_NewInt32(ctx, h ? h->cw : 0));
    JS_SetPropertyUint32(ctx, a, 1, JS_NewInt32(ctx, h ? h->ch : 0));
    return a;
}

// ---------------------------------------------------------------- host HTTP / UDP

static int g_wsa_ready = 0;

static void rjs_wsa_init(void) {
    if (g_wsa_ready) return;
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) == 0) g_wsa_ready = 1;
}

typedef struct {
    char *p;
    size_t len, cap;
} HostSb;

static void hsb_reserve(HostSb *s, size_t extra) {
    if (s->len + extra + 1 <= s->cap) return;
    size_t nc = s->cap ? s->cap * 2 : 256;
    while (nc < s->len + extra + 1) nc *= 2;
    char *np = (char *)realloc(s->p, nc);
    if (!np) return;
    s->p = np;
    s->cap = nc;
}

static void hsb_putc(HostSb *s, char c) {
    hsb_reserve(s, 1);
    s->p[s->len++] = c;
    s->p[s->len] = 0;
}

static void hsb_puts(HostSb *s, const char *t) {
    size_t n = strlen(t);
    hsb_reserve(s, n);
    memcpy(s->p + s->len, t, n);
    s->len += n;
    s->p[s->len] = 0;
}

static void hsb_putjson(HostSb *s, const char *t, size_t n) {
    hsb_putc(s, '"');
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)t[i];
        switch (c) {
            case '"': hsb_puts(s, "\\\""); break;
            case '\\': hsb_puts(s, "\\\\"); break;
            case '\n': hsb_puts(s, "\\n"); break;
            case '\r': hsb_puts(s, "\\r"); break;
            case '\t': hsb_puts(s, "\\t"); break;
            default:
                if (c < 0x20) {
                    char tmp[8];
                    snprintf(tmp, sizeof tmp, "\\u%04x", (unsigned)c);
                    hsb_puts(s, tmp);
                } else {
                    hsb_putc(s, (char)c);
                }
        }
    }
    hsb_putc(s, '"');
}

static wchar_t *rjs_wide_from_utf8(const char *s) {
    if (!s) s = "";
    int need = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (need <= 0) return NULL;
    wchar_t *w = (wchar_t *)malloc((size_t)need * sizeof(wchar_t));
    if (!w) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, s, -1, w, need) <= 0) {
        free(w);
        return NULL;
    }
    return w;
}

// __bloodrgb_http(method, url, headerLines, body, hasBody) -> JSON {status, text[, error]}
static JSValue js_host_http(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    const char *method = NULL, *url = NULL, *headers = NULL, *body = NULL;
    if (argc > 0) method = JS_ToCString(ctx, argv[0]);
    if (argc > 1) url = JS_ToCString(ctx, argv[1]);
    if (argc > 2) headers = JS_ToCString(ctx, argv[2]);
    if (argc > 3) body = JS_ToCString(ctx, argv[3]);
    int32_t has_body = 0;
    if (argc > 4) JS_ToInt32(ctx, &has_body, argv[4]);

    HostSb out = {0};
    char errbuf[256] = "";
    DWORD status = 0;
    HostSb txt = {0};

    wchar_t *wurl = rjs_wide_from_utf8(url ? url : "");
    wchar_t *wmethod = rjs_wide_from_utf8((method && method[0]) ? method : "GET");
    wchar_t *whdrs = (headers && headers[0]) ? rjs_wide_from_utf8(headers) : NULL;

    if (!wurl || !wmethod) {
        snprintf(errbuf, sizeof errbuf, "wide conversion failed");
    } else {
        URL_COMPONENTS uc;
        memset(&uc, 0, sizeof uc);
        uc.dwStructSize = sizeof uc;
        uc.dwSchemeLength = (DWORD)-1;
        uc.dwHostNameLength = (DWORD)-1;
        uc.dwUserNameLength = (DWORD)-1;
        uc.dwPasswordLength = (DWORD)-1;
        uc.dwUrlPathLength = (DWORD)-1;
        uc.dwExtraInfoLength = (DWORD)-1;
        if (!WinHttpCrackUrl(wurl, 0, 0, &uc)) {
            snprintf(errbuf, sizeof errbuf, "bad url");
        } else {
            wchar_t host[260];
            DWORD hl = uc.dwHostNameLength;
            if (hl > 259) hl = 259;
            memcpy(host, uc.lpszHostName, hl * sizeof(wchar_t));
            host[hl] = 0;

            wchar_t pathw[2048];
            DWORD pi = 0;
            if (uc.dwUrlPathLength > 0) {
                DWORD pl = uc.dwUrlPathLength;
                if (pl > 1000) pl = 1000;
                memcpy(pathw, uc.lpszUrlPath, pl * sizeof(wchar_t));
                pi = pl;
            } else {
                pathw[pi++] = L'/';
            }
            if (uc.dwExtraInfoLength > 0) {
                DWORD el = uc.dwExtraInfoLength;
                if (pi + el > 2047) el = 2047 - pi;
                memcpy(pathw + pi, uc.lpszExtraInfo, el * sizeof(wchar_t));
                pi += el;
            }
            pathw[pi] = 0;

            HINTERNET ses = WinHttpOpen(L"bloodrgb/0.1", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
            HINTERNET con = NULL, req = NULL;
            if (!ses) {
                snprintf(errbuf, sizeof errbuf, "open failed");
            } else {
                WinHttpSetTimeouts(ses, 2000, 2000, 2000, 4000);
                con = WinHttpConnect(ses, host, uc.nPort, 0);
                if (!con) {
                    snprintf(errbuf, sizeof errbuf, "connect failed");
                } else {
                    DWORD wflags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
                    req = WinHttpOpenRequest(con, wmethod, pathw, NULL, NULL, NULL, wflags);
                    if (!req) {
                        snprintf(errbuf, sizeof errbuf, "request failed");
                    } else {
                        if (whdrs) WinHttpAddRequestHeaders(req, whdrs, (DWORD)-1L,
                                                           WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
                        BOOL ok;
                        if (has_body) {
                            DWORD bl = (DWORD)strlen(body ? body : "");
                            ok = WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                                    (LPVOID)(body ? body : ""), bl, bl, 0);
                        } else {
                            ok = WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                                    WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
                        }
                        if (ok) ok = WinHttpReceiveResponse(req, NULL);
                        if (!ok) {
                            snprintf(errbuf, sizeof errbuf, "send failed err=%lu", (unsigned long)GetLastError());
                        } else {
                            DWORD sz = sizeof status;
                            if (!WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                                     WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz,
                                                     WINHTTP_NO_HEADER_INDEX)) {
                                status = 0;
                            }
                            for (;;) {
                                DWORD avail = 0;
                                if (!WinHttpQueryDataAvailable(req, &avail) || avail == 0) break;
                                char chunk[8192];
                                DWORD want = avail > (DWORD)sizeof chunk ? (DWORD)sizeof chunk : avail;
                                DWORD got = 0;
                                if (!WinHttpReadData(req, chunk, want, &got) || got == 0) break;
                                if (txt.len + got > 1024 * 1024) break;
                                hsb_reserve(&txt, got);
                                memcpy(txt.p + txt.len, chunk, got);
                                txt.len += got;
                                txt.p[txt.len] = 0;
                            }
                        }
                    }
                }
            }
            if (req) WinHttpCloseHandle(req);
            if (con) WinHttpCloseHandle(con);
            if (ses) WinHttpCloseHandle(ses);
        }
    }

    char num[32];
    if (errbuf[0] != 0) {
        hsb_puts(&out, "{\"status\":"); snprintf(num, sizeof num, "%lu", (unsigned long)status); hsb_puts(&out, num);
        hsb_puts(&out, ",\"text\":\"\",\"error\":"); hsb_putjson(&out, errbuf, strlen(errbuf)); hsb_puts(&out, "}");
    } else {
        hsb_puts(&out, "{\"status\":"); snprintf(num, sizeof num, "%lu", (unsigned long)status); hsb_puts(&out, num);
        hsb_puts(&out, ",\"text\":"); hsb_putjson(&out, txt.p ? txt.p : "", txt.p ? txt.len : 0); hsb_puts(&out, "}");
    }
    free(txt.p);
    if (wurl) free(wurl);
    if (wmethod) free(wmethod);
    if (whdrs) free(whdrs);
    if (method) JS_FreeCString(ctx, method);
    if (url) JS_FreeCString(ctx, url);
    if (headers) JS_FreeCString(ctx, headers);
    if (body) JS_FreeCString(ctx, body);

    const char *json = out.p ? out.p : "{\"status\":0,\"text\":\"\"}";
    JSValue rv = JS_NewStringLen(ctx, json, strlen(json));
    free(out.p);
    return rv;
}

// __bloodrgb_udp(host, port, bytesArray) -> i32 (bytes sent >=0, negative error)
static JSValue js_host_udp(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    RjsHost *h = (RjsHost *)JS_GetContextOpaque(ctx);
    const char *host = NULL;
    int32_t port = 0;
    if (argc > 0) host = JS_ToCString(ctx, argv[0]);
    if (argc > 1) JS_ToInt32(ctx, &port, argv[1]);

    static uint8_t ubuf[65507];
    int32_t len = 0;
    if (argc > 2) {
        int32_t n = js_array_len(ctx, argv[2]);
        if (n > (int32_t)sizeof ubuf) n = (int32_t)sizeof ubuf;
        for (int32_t i = 0; i < n; i++) {
            JSValue e = JS_GetPropertyUint32(ctx, argv[2], (uint32_t)i);
            int32_t b = 0;
            if (!JS_IsUndefined(e) && !JS_IsNull(e)) JS_ToInt32(ctx, &b, e);
            JS_FreeValue(ctx, e);
            ubuf[i] = (uint8_t)(b & 0xFF);
        }
        len = n;
    }

    int32_t rc = 0;
    if (!host || !host[0] || port <= 0 || port > 65535) {
        rc = -1;
    } else {
        rjs_wsa_init();
        struct addrinfo hints;
        memset(&hints, 0, sizeof hints);
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        struct addrinfo *res = NULL;
        if (!g_wsa_ready || getaddrinfo(host, NULL, &hints, &res) != 0 || !res) {
            rc = -2;
        } else {
            SOCKET s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
            if (s == INVALID_SOCKET) {
                rc = -3;
            } else {
                struct sockaddr_in sa;
                memcpy(&sa, res->ai_addr, sizeof sa);
                sa.sin_port = htons((u_short)port);
                int sent = sendto(s, (const char *)ubuf, len, 0, (struct sockaddr *)&sa, sizeof sa);
                rc = sent < 0 ? -4 : (int32_t)sent;
                closesocket(s);
            }
            freeaddrinfo(res);
        }
    }
    if (h && rc >= 0) h->udp_count++;
    if (host) JS_FreeCString(ctx, host);
    return JS_NewInt32(ctx, rc);
}

// ---------------------------------------------------------------- PawnIO SMBus bridge

static int32_t js_bus_arg_i32(JSContext *ctx, JSValueConst v, int32_t dflt) {
    int32_t n = dflt;
    if (!JS_IsUndefined(v) && !JS_IsNull(v)) {
        if (JS_ToInt32(ctx, &n, v) != 0) n = dflt;
    }
    return n;
}

static RjsHost *js_host_rjs(JSContext *ctx) {
    return (RjsHost *)JS_GetContextOpaque(ctx);
}

static int host_gpu_bus(const RjsHost *h) {
    return h && h->gpu_bus;
}

static int32_t gpu_read(RjsHost *h, int32_t addr, const uint8_t *reg, size_t reg_len,
                        uint8_t *out, int32_t len) {
    return nvbus_i2c_read_gpu(h->gpu_index, addr, reg, reg_len, out, len,
                              h->gpu_port, h->gpu_port_set, 0);
}

static int32_t gpu_write(RjsHost *h, int32_t addr, const uint8_t *reg, size_t reg_len,
                         const uint8_t *data, int32_t len) {
    return nvbus_i2c_write_gpu(h->gpu_index, addr, reg, reg_len, data, len,
                               h->gpu_port, h->gpu_port_set, 0);
}

// __bloodrgb_bus_identity() -> identity object from bus_identity_json()
static JSValue js_host_bus_identity(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th; (void)argc; (void)argv;
    RjsHost *h = js_host_rjs(ctx);
    if (host_gpu_bus(h)) {
        char name[160];
        size_t o = 0;
        for (const char *p = h->gpu_name; p && *p && o + 7u < sizeof name; p++) {
            unsigned char c = (unsigned char)*p;
            if (c == '"' || c == '\\') {
                name[o++] = '\\';
                name[o++] = (char)c;
            } else if (c < 0x20u) {
                name[o++] = ' ';
            } else {
                name[o++] = (char)c;
            }
        }
        name[o] = 0;
        char buf[512];
        snprintf(buf, sizeof buf,
                 "{\"available\":true,\"kind\":0,\"controller\":\"%s\",\"base\":0,"
                 "\"pci\":0,\"vendor\":%u,\"product\":%u,\"subvendor\":%u,"
                 "\"subdevice\":%u,\"error\":0,\"gpu\":true}",
                 name, (unsigned)h->gpu_vendor, (unsigned)h->gpu_device,
                 (unsigned)h->gpu_sub_vendor, (unsigned)h->gpu_sub_device);
        return JS_ParseJSON(ctx, buf, strlen(buf), "gpuBusIdentity");
    }
    char buf[1024];
    int32_t n = bus_identity_json(buf, (int32_t)sizeof buf);
    if (n > 0) {
        JSValue v = JS_ParseJSON(ctx, buf, (size_t)n, "busIdentity");
        if (!JS_IsException(v)) return v;
        JS_FreeValue(ctx, JS_GetException(ctx));
    }
    const char *fb = "{\"available\":false,\"kind\":0,\"controller\":\"\",\"base\":0,"
                     "\"pci\":0,\"vendor\":0,\"product\":0,\"subvendor\":0,"
                     "\"subdevice\":0,\"error\":-1}";
    return JS_ParseJSON(ctx, fb, strlen(fb), "busIdentity");
}

static JSValue js_host_bus_available(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th; (void)argc; (void)argv;
    RjsHost *h = js_host_rjs(ctx);
    if (host_gpu_bus(h)) return JS_NewInt32(ctx, 1);
    return JS_NewInt32(ctx, bus_available());
}

static JSValue js_host_bus_kind(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th; (void)argc; (void)argv;
    RjsHost *h = js_host_rjs(ctx);
    if (host_gpu_bus(h)) return JS_NewInt32(ctx, 0);
    return JS_NewInt32(ctx, bus_kind());
}

static JSValue js_host_bus_port(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th; (void)argc; (void)argv;
    RjsHost *h = js_host_rjs(ctx);
    if (host_gpu_bus(h)) return JS_NewInt32(ctx, h->gpu_port);
    return JS_NewInt32(ctx, bus_port());
}

static JSValue js_host_bus_set_port(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    RjsHost *h = js_host_rjs(ctx);
    int32_t port = argc > 0 ? js_bus_arg_i32(ctx, argv[0], 0) : 0;
    if (host_gpu_bus(h)) return JS_NewInt32(ctx, -1);
    return JS_NewInt32(ctx, bus_set_port(port));
}

static JSValue js_host_bus_read_byte(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    RjsHost *h = js_host_rjs(ctx);
    int32_t addr = argc > 0 ? js_bus_arg_i32(ctx, argv[0], 0) : 0;
    int32_t reg = argc > 1 ? js_bus_arg_i32(ctx, argv[1], 0) : 0;
    if (host_gpu_bus(h)) {
        uint8_t regb = (uint8_t)reg, val = 0;
        int32_t rc = gpu_read(h, addr, &regb, 1, &val, 1);
        return JS_NewInt32(ctx, rc == 1 ? (int32_t)val : (rc < 0 ? rc : -1));
    }
    return JS_NewInt32(ctx, bus_read_byte_val(addr, reg));
}

static JSValue js_host_bus_write_byte(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    RjsHost *h = js_host_rjs(ctx);
    int32_t addr = argc > 0 ? js_bus_arg_i32(ctx, argv[0], 0) : 0;
    int32_t reg = argc > 1 ? js_bus_arg_i32(ctx, argv[1], 0) : 0;
    int32_t val = argc > 2 ? js_bus_arg_i32(ctx, argv[2], 0) : 0;
    if (host_gpu_bus(h)) {
        uint8_t regb = (uint8_t)reg, data = (uint8_t)val;
        return JS_NewInt32(ctx, gpu_write(h, addr, &regb, 1, &data, 1));
    }
    return JS_NewInt32(ctx, bus_write_byte_val(addr, reg, val));
}

static JSValue js_host_bus_read_word(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    RjsHost *h = js_host_rjs(ctx);
    int32_t addr = argc > 0 ? js_bus_arg_i32(ctx, argv[0], 0) : 0;
    int32_t reg = argc > 1 ? js_bus_arg_i32(ctx, argv[1], 0) : 0;
    if (host_gpu_bus(h)) {
        uint8_t regb = (uint8_t)reg, val[2] = {0, 0};
        int32_t rc = gpu_read(h, addr, &regb, 1, val, 2);
        if (rc == 2) return JS_NewInt32(ctx, (int32_t)(val[0] | ((int32_t)val[1] << 8)));
        return JS_NewInt32(ctx, rc < 0 ? rc : -1);
    }
    return JS_NewInt32(ctx, bus_read_word_val(addr, reg));
}

static JSValue js_host_bus_write_word(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    RjsHost *h = js_host_rjs(ctx);
    int32_t addr = argc > 0 ? js_bus_arg_i32(ctx, argv[0], 0) : 0;
    int32_t reg = argc > 1 ? js_bus_arg_i32(ctx, argv[1], 0) : 0;
    int32_t val = argc > 2 ? js_bus_arg_i32(ctx, argv[2], 0) : 0;
    if (host_gpu_bus(h)) {
        uint8_t regb = (uint8_t)reg;
        uint8_t data[2] = {(uint8_t)(val & 0xFF), (uint8_t)((val >> 8) & 0xFF)};
        return JS_NewInt32(ctx, gpu_write(h, addr, &regb, 1, data, 2));
    }
    return JS_NewInt32(ctx, bus_write_word_val(addr, reg, val));
}

static JSValue js_host_bus_write_quick(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    RjsHost *h = js_host_rjs(ctx);
    int32_t addr = argc > 0 ? js_bus_arg_i32(ctx, argv[0], 0) : 0;
    if (host_gpu_bus(h)) return JS_NewInt32(ctx, -1);
    return JS_NewInt32(ctx, bus_quick_write(addr));
}

static JSValue js_host_bus_read_byte_noreg(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    RjsHost *h = js_host_rjs(ctx);
    int32_t addr = argc > 0 ? js_bus_arg_i32(ctx, argv[0], 0) : 0;
    if (host_gpu_bus(h)) {
        uint8_t val = 0;
        int32_t rc = gpu_read(h, addr, NULL, 0, &val, 1);
        return JS_NewInt32(ctx, rc == 1 ? (int32_t)val : (rc < 0 ? rc : -1));
    }
    return JS_NewInt32(ctx, bus_read_byte_noreg(addr));
}

// __bloodrgb_bus_read_block(addr, reg, count) -> [code, bytes[]]
// code 0 on success with up to count bytes; negative error code with [].
static JSValue js_host_bus_read_block(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    RjsHost *h = js_host_rjs(ctx);
    int32_t addr = argc > 0 ? js_bus_arg_i32(ctx, argv[0], 0) : 0;
    int32_t reg = argc > 1 ? js_bus_arg_i32(ctx, argv[1], 0) : 0;
    int32_t count = argc > 2 ? js_bus_arg_i32(ctx, argv[2], 32) : 32;
    if (count < 1 || count > 32) count = 32;
    uint8_t buf[32];
    memset(buf, 0, sizeof buf);
    int32_t n;
    if (host_gpu_bus(h)) {
        uint8_t regb = (uint8_t)reg;
        n = gpu_read(h, addr, &regb, 1, buf, count);
    } else {
        n = bus_block_read(addr, reg, buf, sizeof buf);
    }
    JSValue arr = JS_NewArray(ctx);
    if (n < 0) {
        JS_SetPropertyUint32(ctx, arr, 0, JS_NewInt32(ctx, n));
        JS_SetPropertyUint32(ctx, arr, 1, JS_NewArray(ctx));
        return arr;
    }
    int32_t take = n > count ? count : n;
    JS_SetPropertyUint32(ctx, arr, 0, JS_NewInt32(ctx, 0));
    JS_SetPropertyUint32(ctx, arr, 1, js_array_of_len(ctx, buf, take));
    return arr;
}

// __bloodrgb_bus_read_block_noreg(addr, count) -> [code, bytes[]]
static JSValue js_host_bus_read_block_noreg(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    RjsHost *h = js_host_rjs(ctx);
    int32_t addr = argc > 0 ? js_bus_arg_i32(ctx, argv[0], 0) : 0;
    int32_t count = argc > 1 ? js_bus_arg_i32(ctx, argv[1], 32) : 32;
    if (count < 1 || count > 32) count = 32;
    uint8_t buf[32];
    memset(buf, 0, sizeof buf);
    int32_t n;
    if (host_gpu_bus(h)) {
        n = gpu_read(h, addr, NULL, 0, buf, count);
    } else {
        n = bus_block_read_noreg(addr, count, buf, sizeof buf);
    }
    JSValue arr = JS_NewArray(ctx);
    if (n < 0) {
        JS_SetPropertyUint32(ctx, arr, 0, JS_NewInt32(ctx, n));
        JS_SetPropertyUint32(ctx, arr, 1, JS_NewArray(ctx));
        return arr;
    }
    int32_t take = n > count ? count : n;
    JS_SetPropertyUint32(ctx, arr, 0, JS_NewInt32(ctx, 0));
    JS_SetPropertyUint32(ctx, arr, 1, js_array_of_len(ctx, buf, take));
    return arr;
}

// __bloodrgb_bus_write_block(addr, reg, bytesArray) -> i32
static JSValue js_host_bus_write_block(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    RjsHost *h = js_host_rjs(ctx);
    int32_t addr = argc > 0 ? js_bus_arg_i32(ctx, argv[0], 0) : 0;
    int32_t reg = argc > 1 ? js_bus_arg_i32(ctx, argv[1], 0) : 0;
    uint8_t buf[32];
    memset(buf, 0, sizeof buf);
    int32_t n = argc > 2 ? js_bytes_into(ctx, argv[2], buf, (int32_t)sizeof buf) : 0;
    if (n <= 0) return JS_NewInt32(ctx, -2);
    if (host_gpu_bus(h)) {
        uint8_t regb = (uint8_t)reg;
        return JS_NewInt32(ctx, gpu_write(h, addr, &regb, 1, buf, n));
    }
    return JS_NewInt32(ctx, bus_block_write(addr, reg, buf, (size_t)n));
}

// __bloodrgb_bus_write_block_noreg(addr, bytesArray) -> i32
static JSValue js_host_bus_write_block_noreg(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    RjsHost *h = js_host_rjs(ctx);
    int32_t addr = argc > 0 ? js_bus_arg_i32(ctx, argv[0], 0) : 0;
    uint8_t buf[32];
    memset(buf, 0, sizeof buf);
    int32_t n = argc > 1 ? js_bytes_into(ctx, argv[1], buf, (int32_t)sizeof buf) : 0;
    if (n <= 0) return JS_NewInt32(ctx, -2);
    if (host_gpu_bus(h)) return JS_NewInt32(ctx, gpu_write(h, addr, NULL, 0, buf, n));
    return JS_NewInt32(ctx, bus_block_write_noreg(addr, buf, (size_t)n));
}

// ---------------------------------------------------------------- bootstrap

static const char BOOTSTRAP_JS[] =
    "(() => {\n"
    "  globalThis.console = Object.assign({ log() {}, warn() {}, error() {}, info() {}, debug() {} }, globalThis.console || {});\n"
    "  globalThis.hexToRgb = function (hex) {\n"
    "    const m = /^#?([0-9a-fA-F]{2})([0-9a-fA-F]{2})([0-9a-fA-F]{2})/.exec(String(hex));\n"
    "    return m ? [parseInt(m[1], 16), parseInt(m[2], 16), parseInt(m[3], 16)] : [0, 0, 0];\n"
    "  };\n"
    "  globalThis.battery = {\n"
    "    setBatteryLevel(v) { if (typeof __bloodrgb_battery_level === 'function') __bloodrgb_battery_level(v); },\n"
    "    setBatteryState(v) { if (typeof __bloodrgb_battery_state === 'function') __bloodrgb_battery_state(v); },\n"
    "    disabled: -1, Disabled() { return -1; },\n"
    "    unknown: 0, Unknown() { return 0; }, draining: 1, Draining() { return 1; }, charging: 2, Charging() { return 2; },\n"
    "    fullCharging: 3, FullCharging() { return 3; }, full: 4, Full() { return 4; },\n"
    "    wirelessCharging: 5, WirelessCharging() { return 5; },\n"
    "  };\n"
    "  const __svcControllers = [];\n"
    "  const __svcSettings = new Map();\n"
    "  const __svcSuppressed = new Set();\n"
    "  const __svcMark = (c, key, val) => { try { Object.defineProperty(c, key, { value: val, enumerable: false, configurable: true, writable: true }); } catch (e) {} };\n"
    "  const __svcLink = (c) => {\n"
    "    if (!c || typeof c !== 'object') return;\n"
    "    if (c.obj !== c) __svcMark(c, 'obj', c);\n"
    "  };\n"
    "  const __svcFind = (c) => {\n"
    "    if (!c || typeof c !== 'object') return -1;\n"
    "    for (let i = 0; i < __svcControllers.length; i++) {\n"
    "      if (__svcControllers[i] === c) return i;\n"
    "    }\n"
    "    const id = c.id, mac = c.mac, ip = c.ip;\n"
    "    for (let i = 0; i < __svcControllers.length; i++) {\n"
    "      const e = __svcControllers[i];\n"
    "      if (!e || typeof e !== 'object') continue;\n"
    "      if (id !== undefined && id !== '' && e.id === id) return i;\n"
    "      if (mac !== undefined && mac !== '' && e.mac === mac) return i;\n"
    "      if (ip !== undefined && ip !== '' && e.ip === ip) return i;\n"
    "    }\n"
    "    return -1;\n"
    "  };\n"
    "  const __svcUpsert = (c) => {\n"
    "    __svcLink(c);\n"
    "    const i = __svcFind(c);\n"
    "    if (i >= 0) __svcControllers[i] = c;\n"
    "    else __svcControllers.push(c);\n"
    "  };\n"
    "  globalThis.service = {\n"
    "    controllers: __svcControllers,\n"
    "    log() {},\n"
    "    addController(c) {\n"
    "      if (!c || typeof c !== 'object') return;\n"
    "      __svcSuppressed.delete(c);\n"
    "      __svcLink(c);\n"
    "      if (__svcControllers.indexOf(c) < 0) __svcControllers.push(c);\n"
    "    },\n"
    "    removeController(c) {\n"
    "      let i = __svcControllers.indexOf(c);\n"
    "      if (i < 0) i = __svcFind(c);\n"
    "      if (i >= 0) __svcControllers.splice(i, 1);\n"
    "    },\n"
    "    updateController(c) {\n"
    "      if (!c || typeof c !== 'object') return;\n"
    "      if (__svcSuppressed.has(c)) {\n"
    "        const i = __svcControllers.indexOf(c);\n"
    "        if (i >= 0) __svcControllers.splice(i, 1);\n"
    "        return;\n"
    "      }\n"
    "      __svcUpsert(c);\n"
    "    },\n"
    "    hasController(id) { for (const c of __svcControllers) if (c && c.id === id) return true; return false; },\n"
    "    getController(id) { for (const c of __svcControllers) if (c && c.id === id) return c; return undefined; },\n"
    "    getSetting(id, key) { return __svcSettings.get(id + \"\\u0000\" + key); },\n"
    "    saveSetting(id, key, value) { __svcSettings.set(id + \"\\u0000\" + key, value); },\n"
    "    removeSetting(id, key) { __svcSettings.delete(id + \"\\u0000\" + key); },\n"
    "    announceController(c) {\n"
    "      if (!c || typeof c !== 'object') return;\n"
    "      __svcSuppressed.delete(c);\n"
    "      __svcUpsert(c);\n"
    "      __svcMark(c, '__announced', true);\n"
    "    },\n"
    "    suppressController(c) {\n"
    "      if (!c || typeof c !== 'object') return;\n"
    "      __svcSuppressed.add(c);\n"
    "      __svcMark(c, '__suppressed', true);\n"
    "      __svcMark(c, '__announced', false);\n"
    "      let i = __svcControllers.indexOf(c);\n"
    "      if (i < 0) i = __svcFind(c);\n"
    "      if (i >= 0) __svcControllers.splice(i, 1);\n"
    "    },\n"
    "    png() { return ''; },\n"
    "    broadcast() {},\n"
    "    resolve(host, cb) { if (typeof cb === 'function') { try { cb(undefined); } catch (e) {} } },\n"
    "  };\n"
    "  globalThis.udp = {\n"
    "    send(host, port, data, bigEndian) {\n"
    "      let bytes = [];\n"
    "      if (Array.isArray(data)) { for (const b of data) bytes.push(Number(b) & 255); }\n"
    "      else if (typeof data === 'string') { for (let i = 0; i < data.length; i++) bytes.push(data.charCodeAt(i) & 255); }\n"
    "      else { const s = JSON.stringify(data); for (let i = 0; i < s.length; i++) bytes.push(s.charCodeAt(i) & 255); }\n"
    "      try { __bloodrgb_udp(String(host), Number(port) | 0, bytes); } catch (e) {}\n"
    "    },\n"
    "  };\n"
    "  globalThis.XMLHttpRequest = class XMLHttpRequest {\n"
    "    constructor() {\n"
    "      this.readyState = 0; this.status = 0; this.responseText = ''; this.response = ''; this.responseType = '';\n"
    "      this.onreadystatechange = null; this.onload = null; this.onerror = null;\n"
    "      this._method = 'GET'; this._url = ''; this._headers = {};\n"
    "    }\n"
    "    open(method, url, async) { this._method = String(method || 'GET'); this._url = String(url || ''); this.readyState = 1; }\n"
    "    setRequestHeader(k, v) { this._headers[String(k)] = String(v); }\n"
    "    send(body) {\n"
    "      let hs = '';\n"
    "      for (const k in this._headers) hs += k + ': ' + this._headers[k] + '\\r\\n';\n"
    "      const hasBody = body !== undefined && body !== null && body !== '';\n"
    "      let r = { status: 0, text: '' };\n"
    "      try { r = JSON.parse(__bloodrgb_http(this._method, this._url, hs, hasBody ? String(body) : '', hasBody ? 1 : 0)); } catch (e) { r = { status: 0, text: '' }; }\n"
    "      this.status = Number(r.status) || 0;\n"
    "      this.responseText = r.text === undefined ? '' : String(r.text);\n"
    "      if (this.responseType === 'json') { try { this.response = JSON.parse(this.responseText); } catch (e) { this.response = null; } }\n"
    "      else this.response = this.responseText;\n"
    "      this.readyState = 4;\n"
    "      try { if (typeof this.onreadystatechange === 'function') this.onreadystatechange(); } catch (e) {}\n"
    "      try { if (this.status >= 200 && typeof this.onload === 'function') this.onload(); } catch (e) {}\n"
    "      try { if (this.status === 0 && typeof this.onerror === 'function') this.onerror(); } catch (e) {}\n"
    "    }\n"
    "    getResponseHeader() { return null; }\n"
    "    abort() {}\n"
    "  };\n"
    "  globalThis.XmlHttp = globalThis.XmlHttp || {\n"
    "    Get(url, callback, async) {\n"
    "      try {\n"
    "        const xhr = new XMLHttpRequest();\n"
    "        xhr.open('GET', String(url), async === undefined ? true : async);\n"
    "        xhr.setRequestHeader('Accept', 'application/json');\n"
    "        xhr.setRequestHeader('Content-Type', 'application/json');\n"
    "        if (typeof callback === 'function') xhr.onreadystatechange = callback.bind(null, xhr);\n"
    "        xhr.send();\n"
    "      } catch (e) {\n"
    "        if (typeof callback === 'function') { try { callback({ readyState: 4, status: 0, responseText: '', response: '' }); } catch (e2) {} }\n"
    "      }\n"
    "    },\n"
    "    Post(url, callback, data, async) {\n"
    "      try {\n"
    "        const xhr = new XMLHttpRequest();\n"
    "        xhr.open('POST', String(url), async === undefined ? true : async);\n"
    "        xhr.setRequestHeader('Accept', 'application/json');\n"
    "        xhr.setRequestHeader('Content-Type', 'application/json');\n"
    "        if (typeof callback === 'function') xhr.onreadystatechange = callback.bind(null, xhr);\n"
    "        let body = '';\n"
    "        try { body = typeof data === 'string' ? data : JSON.stringify(data); } catch (e) { body = ''; }\n"
    "        xhr.send(body);\n"
    "      } catch (e) {\n"
    "        if (typeof callback === 'function') { try { callback({ readyState: 4, status: 0, responseText: '', response: '' }); } catch (e2) {} }\n"
    "      }\n"
    "    },\n"
    "  };\n"
    "\n"
    "  const D = globalThis.device;\n"
    "  if (!D) return;\n"
    "\n"
    "  const isFn = (f) => typeof f === 'function';\n"
    "  const num = (v, d) => { const n = Number(v); return Number.isFinite(n) ? n : d; };\n"
    "  const int = (v, d) => { const n = Number(v); return Number.isFinite(n) ? (n | 0) : d; };\n"
    "  const str = (v) => (v === undefined || v === null) ? '' : String(v);\n"
    "  const toStrArray = (a) => Array.isArray(a) ? a.map((x) => str(x)) : [];\n"
    "  const toPosArray = (a) => {\n"
    "    if (!Array.isArray(a)) return [];\n"
    "    const out = [];\n"
    "    for (const p of a) {\n"
    "      if (Array.isArray(p)) out.push([int(p[0], 0), int(p[1], 0)]);\n"
    "      else out.push([0, 0]);\n"
    "    }\n"
    "    return out;\n"
    "  };\n"
    "\n"
    "  const state = {\n"
    "    name: '',\n"
    "    size: [0, 0],\n"
    "    brightness: 100,\n"
    "    features: {},\n"
    "    featureList: [],\n"
    "    notifications: {},\n"
    "    messages: {},\n"
    "    properties: {},\n"
    "    propertyOrder: [],\n"
    "    ledNames: [],\n"
    "    ledPositions: [],\n"
    "    ledLimit: 0,\n"
    "    channels: {},\n"
    "    channelOrder: [],\n"
    "    subdevices: {},\n"
    "    subdeviceOrder: [],\n"
    "    fans: {},\n"
    "    fanOrder: [],\n"
    "    temperatures: {},\n"
    "    pulseColors: {},\n"
    "    hidInfo: { featureLength: 64, readLength: 64, writeLength: 64 },\n"
    "    image: '',\n"
    "    logs: [],\n"
    "    notifySeq: 0,\n"
    "    fanDisabled: false,\n"
    "  };\n"
    "\n"
    "  const host = globalThis.__bloodrgbHost || (globalThis.__bloodrgbHost = {});\n"
    "  host.device = state;\n"
    "  if (!Array.isArray(host.virtualDevices)) host.virtualDevices = [];\n"
    "\n"
    "  // ---- logging and miscellaneous device APIs -------------------------------\n"
    "  D.log = (data, options) => {\n"
    "    let text;\n"
    "    try { text = typeof data === 'string' ? data : JSON.stringify(data); } catch (e) { text = String(data); }\n"
    "    state.logs.push({ data: text, options: options === undefined ? null : options });\n"
    "    if (state.logs.length > 200) state.logs.shift();\n"
    "  };\n"
    "  D.addFeature = (name) => {\n"
    "    const key = str(name);\n"
    "    if (!key) return;\n"
    "    state.features[key] = true;\n"
    "    if (state.featureList.indexOf(key) < 0) state.featureList.push(key);\n"
    "  };\n"
    "  D.notify = (title, description, priority, action) => {\n"
    "    state.notifySeq += 1;\n"
    "    const id = 'alert' + state.notifySeq;\n"
    "    state.notifications[id] = {\n"
    "      title: str(title),\n"
    "      description: str(description),\n"
    "      priority: int(priority, 0),\n"
    "      action: (action === undefined || action === null) ? '' : str(action),\n"
    "    };\n"
    "    return id;\n"
    "  };\n"
    "  D.denotify = (id) => { delete state.notifications[str(id)]; };\n"
    "  D.addMessage = (id, message, tooltip) => {\n"
    "    state.messages[str(id)] = { message: str(message), tooltip: str(tooltip) };\n"
    "  };\n"
    "  D.removeMessage = (id) => { delete state.messages[str(id)]; };\n"
    "  D.setName = (name) => { state.name = str(name); };\n"
    "  D.setSize = (size) => {\n"
    "    if (Array.isArray(size)) state.size = [int(size[0], 0), int(size[1], 0)];\n"
    "    else if (size && typeof size === 'object') state.size = [int(size.width, 0), int(size.height, 0)];\n"
    "    if (typeof __bloodrgb_size === 'function') __bloodrgb_size(state.size[0], state.size[1]);\n"
    "  };\n"
    "  D.setBrightness = (b) => { state.brightness = int(b, state.brightness); };\n"
    "  D.getBrightness = () => state.brightness;\n"
    "  D.setImageFromBase64 = (b64) => { state.image = str(b64); };\n"
    "  D.setImageFromResource = (res) => { state.image = str(res); };\n"
    "  D.setImageFromUrl = (url) => { state.image = str(url); };\n"
    "  D.getMotherboardName = () => { try { const v = (typeof __bloodrgb_motherboard_name === 'function') ? __bloodrgb_motherboard_name() : ''; return (typeof v === 'string') ? v : ''; } catch (e) { return ''; } };\n"
    "  D.flush = () => { D.clearReadBuffer(); };\n"
    "  D.getHidInfo = () => {\n"
    "    const v = (typeof __bloodrgb_hid_info === 'function') ? __bloodrgb_hid_info() : null;\n"
    "    if (v && typeof v === 'object') return v;\n"
    "    return { featureLength: state.hidInfo.featureLength, readLength: state.hidInfo.readLength, writeLength: state.hidInfo.writeLength };\n"
    "  };\n"
    "  D.getHidEndpoints = () => {\n"
    "    const e = (typeof __bloodrgb_hid_endpoints === 'function') ? __bloodrgb_hid_endpoints() : null;\n"
    "    return Array.isArray(e) ? e : [];\n"
    "  };\n"
    "  D.getDeviceInfo = () => ({\n"
    "    product: (typeof __bloodrgb_product === 'function' && __bloodrgb_product()) || state.name,\n"
    "    manufacturer: '',\n"
    "    serialNumber: '',\n"
    "    vendorId: D.vendorId(),\n"
    "    productId: D.productId(),\n"
    "  });\n"
    "  D.control_transfer = (iType, iRequest, iValue, iReqIdx, data, iLen, iTimeout) => {\n"
    "    try {\n"
    "      if (typeof __bloodrgb_rawusb_control !== 'function') return [];\n"
    "      const out = __bloodrgb_rawusb_control(int(iType, 0), int(iRequest, 0), int(iValue, 0), int(iReqIdx, 0), Array.isArray(data) ? data : [], int(iLen, 0), int(iTimeout, 1000));\n"
    "      return Array.isArray(out) ? out : [];\n"
    "    } catch (e) { return []; }\n"
    "  };\n"
    "  D.bulk_transfer = (endpoint, data, len, timeout) => {\n"
    "    try {\n"
    "      if (typeof __bloodrgb_rawusb_bulk !== 'function') return [];\n"
    "      const out = __bloodrgb_rawusb_bulk(int(endpoint, 0), Array.isArray(data) ? data : [], int(len, 0), int(timeout, 1000));\n"
    "      return Array.isArray(out) ? out : [];\n"
    "    } catch (e) { return []; }\n"
    "  };\n"
    "  // (x, y, w, h, { outputWidth, outputHeight, flipH, flipV, format }), or the older\n"
    "  // (x, y, w, h, outputWidth, outputHeight, format).\n"
    "  D.getImageBuffer = (x, y, w, h, opts, outH, format) => {\n"
    "    const o = (opts && typeof opts === 'object') ? opts : { outputWidth: opts, outputHeight: outH, format };\n"
    "    const size = D.__canvasSize();\n"
    "    const dw = Math.max(int(state.size && state.size[0], 0) || size[0] || 0, num(x, 0) + num(w, 0));\n"
    "    const dh = Math.max(int(state.size && state.size[1], 0) || size[1] || 0, num(y, 0) + num(h, 0));\n"
    "    return __bloodrgb_image(num(x, 0), num(y, 0), num(w, 0), num(h, 0), dw, dh,\n"
    "      int(o.outputWidth, 0) || int(w, 0), int(o.outputHeight, 0) || int(h, 0), o.flipH ? 1 : 0, o.flipV ? 1 : 0, str(o.format) || 'JPEG');\n"
    "  };\n"
    "  D.ConvertColorToImageBuffer = (color, w, h, format) => __bloodrgb_flat_image(str(color), int(w, 0), int(h, 0), str(format) || 'JPEG');\n"
    "  D.createTemperatureSensor = (name) => { state.temperatures[str(name)] = 0; };\n"
    "  D.removeTemperatureSensor = (name) => { delete state.temperatures[str(name)]; };\n"
    "  D.SetTemperature = (name, celsius) => { state.temperatures[str(name)] = num(celsius, 0); };\n"
    "  D.repollName = () => undefined;\n"
    "  D.repollLeds = () => undefined;\n"
    "  D.repollSize = () => undefined;\n"
    "  D.refresh = () => undefined;\n"
    "  D.set_something = () => undefined;\n"
    "\n"
    "  // ---- controllable LEDs ---------------------------------------------------\n"
    "  D.setControllableLeds = (names, positions) => {\n"
    "    state.ledNames = toStrArray(names);\n"
    "    state.ledPositions = toPosArray(positions);\n"
    "  };\n"
    "\n"
    "  // ---- properties ----------------------------------------------------------\n"
    "  D.addProperty = (opts) => {\n"
    "    if (!opts || typeof opts !== 'object') return;\n"
    "    const name = str(opts.property);\n"
    "    if (!name) return;\n"
    "    if (!Object.prototype.hasOwnProperty.call(state.properties, name)) state.propertyOrder.push(name);\n"
    "    const copy = {};\n"
    "    for (const k of Object.keys(opts)) copy[k] = opts[k];\n"
    "    state.properties[name] = copy;\n"
    "  };\n"
    "  D.getProperty = (name) => state.properties[str(name)];\n"
    "  D.removeProperty = (name) => {\n"
    "    const key = str(name);\n"
    "    delete state.properties[key];\n"
    "    const i = state.propertyOrder.indexOf(key);\n"
    "    if (i >= 0) state.propertyOrder.splice(i, 1);\n"
    "  };\n"
    "  D.getPropertyNames = () => state.propertyOrder.slice();\n"
    "  D.hasProperty = (name) => Object.prototype.hasOwnProperty.call(state.properties, str(name));\n"
    "\n"
    "  // ---- color helpers -------------------------------------------------------\n"
    "  const COLOR_ORDERS = { RGB: [0, 1, 2], RBG: [0, 2, 1], BGR: [2, 1, 0], BRG: [1, 2, 0], GBR: [1, 0, 2], GRB: [2, 0, 1] };\n"
    "  const orderIndex = (order) => COLOR_ORDERS[str(order || 'RGB').toUpperCase()] || COLOR_ORDERS.RGB;\n"
    "  const hexToRgbLocal = (value) => {\n"
    "    if (Array.isArray(value)) return [int(value[0], 0), int(value[1], 0), int(value[2], 0)];\n"
    "    const m = /^#?([0-9a-fA-F]{2})([0-9a-fA-F]{2})([0-9a-fA-F]{2})/.exec(str(value));\n"
    "    if (!m) return [0, 0, 0];\n"
    "    return [parseInt(m[1], 16), parseInt(m[2], 16), parseInt(m[3], 16)];\n"
    "  };\n"
    "  const canvasSize = () => {\n"
    "    if (isFn(D.__canvasSize)) {\n"
    "      const s = D.__canvasSize();\n"
    "      return [int(s[0], 0), int(s[1], 0)];\n"
    "    }\n"
    "    return [int(state.size[0], 0), int(state.size[1], 0)];\n"
    "  };\n"
    "  const sampleCanvas = (index) => {\n"
    "    const sz = canvasSize();\n"
    "    const w = sz[0], h = sz[1];\n"
    "    if (w <= 0 || h <= 0) return [0, 0, 0];\n"
    "    const x = ((index % w) + w) % w;\n"
    "    const y = ((Math.floor(index / w) % h) + h) % h;\n"
    "    const c = D.color(x, y);\n"
    "    return [int(c[0], 0), int(c[1], 0), int(c[2], 0)];\n"
    "  };\n"
    "  const packColors = (list, arrayOrder, colorOrder) => {\n"
    "    if (str(arrayOrder || 'Inline') === 'Separate') {\n"
    "      return list.map((c) => [c[0], c[1], c[2]]);\n"
    "    }\n"
    "    const idx = orderIndex(colorOrder);\n"
    "    const out = [];\n"
    "    for (const c of list) out.push(c[idx[0]], c[idx[1]], c[idx[2]]);\n"
    "    return out;\n"
    "  };\n"
    "\n"
    "  // ---- subdevices ----------------------------------------------------------\n"
    "  const ensureSubdevice = (id) => {\n"
    "    const key = str(id);\n"
    "    if (!key) return null;\n"
    "    let sd = state.subdevices[key];\n"
    "    if (!sd) {\n"
    "      sd = { id: key, name: key, width: 0, height: 0, ledNames: [], ledPositions: [], image: '', ledMap: null };\n"
    "      state.subdevices[key] = sd;\n"
    "      state.subdeviceOrder.push(key);\n"
    "    }\n"
    "    return sd;\n"
    "  };\n"
    "  D.createSubdevice = (id) => { ensureSubdevice(id); };\n"
    "  D.removeSubdevice = (id) => {\n"
    "    const key = str(id);\n"
    "    if (!Object.prototype.hasOwnProperty.call(state.subdevices, key)) return;\n"
    "    delete state.subdevices[key];\n"
    "    const i = state.subdeviceOrder.indexOf(key);\n"
    "    if (i >= 0) state.subdeviceOrder.splice(i, 1);\n"
    "  };\n"
    "  D.setSubdeviceName = (id, newName) => { const sd = ensureSubdevice(id); if (sd) sd.name = str(newName); };\n"
    "  D.setSubdeviceSize = (id, w, h) => {\n"
    "    const sd = ensureSubdevice(id);\n"
    "    if (sd) { sd.width = int(w, 0); sd.height = int(h, 0); }\n"
    "  };\n"
    "  D.setSubdeviceLeds = (id, names, positions) => {\n"
    "    const sd = ensureSubdevice(id);\n"
    "    if (sd) { sd.ledNames = toStrArray(names); sd.ledPositions = toPosArray(positions); }\n"
    "  };\n"
    "  D.setSubdeviceImage = (id, image) => { const sd = ensureSubdevice(id); if (sd) sd.image = str(image); };\n"
    "  D.setSubdeviceImageUrl = (id, url) => { const sd = ensureSubdevice(id); if (sd) sd.image = str(url); };\n"
    "  D.setSubdeviceLedMap = (id, mapping) => { const sd = ensureSubdevice(id); if (sd) sd.ledMap = mapping; };\n"
    "  D.getCurrentSubdevices = () => state.subdeviceOrder.slice();\n"
    "  D.subdeviceColor = (id, x, y) => {\n"
    "    const sd = state.subdevices[str(id)];\n"
    "    if (!sd) return [0, 0, 0];\n"
    "    const c = D.color(int(x, 0), int(y, 0));\n"
    "    return [int(c[0], 0), int(c[1], 0), int(c[2], 0)];\n"
    "  };\n"
    "\n"
    "  // ---- component channels --------------------------------------------------\n"
    "  const makeChannel = (id, ledLimit, defaultLedCount) => {\n"
    "    const name = str(id);\n"
    "    let limit = Math.max(0, int(ledLimit, 0));\n"
    "    let count;\n"
    "    if (defaultLedCount !== undefined && defaultLedCount !== null) count = Math.max(0, int(defaultLedCount, limit));\n"
    "    else count = limit;\n"
    "    if (limit < count) limit = count;\n"
    "    const chosen = globalThis['channel:' + name];\n"
    "    if (typeof chosen === 'number' && chosen >= 0) count = limit > 0 ? Math.min(int(chosen, 0), limit) : int(chosen, 0);\n"
    "\n"
    "    return {\n"
    "      id: name,\n"
    "      get ledCount() { return count; },\n"
    "      set ledCount(v) { const n = Math.max(0, int(v, count)); count = limit > 0 ? Math.min(n, limit) : n; },\n"
    "      get ledLimit() { return limit; },\n"
    "      LedCount() { return count; },\n"
    "      SetLedLimit(n) {\n"
    "        limit = Math.max(0, int(n, limit));\n"
    "        if (count > limit) count = limit;\n"
    "      },\n"
    "      getColors(arrayOrder, colorOrder) {\n"
    "        const list = [];\n"
    "        for (let i = 0; i < count; i++) list.push(sampleCanvas(i));\n"
    "        return packColors(list, arrayOrder, colorOrder);\n"
    "      },\n"
    "      getComponentNames() { return state.subdeviceOrder.slice(); },\n"
    "      getComponentColors(componentId, arrayOrder) {\n"
    "        const sd = state.subdevices[str(componentId)];\n"
    "        const list = [];\n"
    "        if (sd) {\n"
    "          if (sd.ledPositions && sd.ledPositions.length > 0) {\n"
    "            for (const p of sd.ledPositions) {\n"
    "              const c = D.color(int(p[0], 0), int(p[1], 0));\n"
    "              list.push([int(c[0], 0), int(c[1], 0), int(c[2], 0)]);\n"
    "            }\n"
    "          } else {\n"
    "            const n = sd.ledNames ? sd.ledNames.length : 0;\n"
    "            for (let i = 0; i < n; i++) list.push(sampleCanvas(i));\n"
    "          }\n"
    "        }\n"
    "        return packColors(list, arrayOrder);\n"
    "      },\n"
    "      shouldPulseColors() { return count === 0; },\n"
    "      getPulse(n, arrayOrder, colorOrder) {\n"
    "        const total = Math.max(0, int(n, count));\n"
    "        const rgb = hexToRgbLocal(D.getChannelPulseColor(name));\n"
    "        const list = [];\n"
    "        for (let i = 0; i < total; i++) list.push(rgb);\n"
    "        return packColors(list, arrayOrder, colorOrder);\n"
    "      },\n"
    "      OverrideColors() { return false; },\n"
    "      get overrideColors() { return false; },\n"
    "    };\n"
    "  };\n"
    "  D.addChannel = (id, ledLimit, defaultLedCount) => {\n"
    "    const name = str(id);\n"
    "    if (!name) return;\n"
    "    if (!Object.prototype.hasOwnProperty.call(state.channels, name)) {\n"
    "      state.channels[name] = makeChannel(name, ledLimit, defaultLedCount);\n"
    "      state.channelOrder.push(name);\n"
    "    } else if (ledLimit !== undefined) {\n"
    "      state.channels[name].SetLedLimit(ledLimit);\n"
    "    }\n"
    "  };\n"
    "  D.removeChannel = (id) => {\n"
    "    const key = str(id);\n"
    "    if (!Object.prototype.hasOwnProperty.call(state.channels, key)) return;\n"
    "    delete state.channels[key];\n"
    "    const i = state.channelOrder.indexOf(key);\n"
    "    if (i >= 0) state.channelOrder.splice(i, 1);\n"
    "  };\n"
    "  D.getChannelNames = () => state.channelOrder.slice();\n"
    "  D.channel = (id) => {\n"
    "    const key = str(id);\n"
    "    return Object.prototype.hasOwnProperty.call(state.channels, key) ? state.channels[key] : null;\n"
    "  };\n"
    "  D.getChannelPulseColor = (id) => {\n"
    "    const key = str(id);\n"
    "    return Object.prototype.hasOwnProperty.call(state.pulseColors, key) ? state.pulseColors[key] : '#FFFFFF';\n"
    "  };\n"
    "  D.getLedCount = () => {\n"
    "    let total = 0;\n"
    "    for (const n of state.channelOrder) total += state.channels[n].ledCount;\n"
    "    return total;\n"
    "  };\n"
    "  D.SetLedLimit = (n) => { state.ledLimit = Math.max(0, int(n, state.ledLimit)); };\n"
    "\n"
    "  // ---- fan control ---------------------------------------------------------\n"
    "  const ensureFan = (id) => {\n"
    "    const key = str(id);\n"
    "    if (!key) return null;\n"
    "    let fan = state.fans[key];\n"
    "    if (!fan) {\n"
    "      fan = { id: key, rpm: 0, level: 0.5 };\n"
    "      state.fans[key] = fan;\n"
    "      state.fanOrder.push(key);\n"
    "    }\n"
    "    return fan;\n"
    "  };\n"
    "  D.createFanControl = (id) => { ensureFan(id); };\n"
    "  D.removeFanControl = (id) => {\n"
    "    const key = str(id);\n"
    "    if (!Object.prototype.hasOwnProperty.call(state.fans, key)) return;\n"
    "    delete state.fans[key];\n"
    "    const i = state.fanOrder.indexOf(key);\n"
    "    if (i >= 0) state.fanOrder.splice(i, 1);\n"
    "  };\n"
    "  D.setRPM = (id, rpm) => {\n"
    "    const fan = ensureFan(id);\n"
    "    if (fan) fan.rpm = Math.max(0, num(rpm, 0));\n"
    "  };\n"
    "  D.getNormalizedFanlevel = (id) => {\n"
    "    if (state.fanDisabled) return 0.5;\n"
    "    const fan = state.fans[str(id)];\n"
    "    return fan ? fan.level : 0.5;\n"
    "  };\n"
    "  D.getFanlevel = (id) => Math.round(D.getNormalizedFanlevel(id) * 100);\n"
    "  D.fanControlDisabled = () => !!state.fanDisabled;\n"
    "  D.setFans = () => undefined;\n"
    "  D.setFanSpeeds = () => undefined;\n"
    "\n"
    "  // ---- host introspection hook (tests / diagnostics) -----------------------\n"
    "  D.__state = () => host;\n"
    "})()";

// Full SignalRGB `bus` global shim. Every method used across the public
// SignalRGB plugin corpus is present with the tolerant overload rules:
//   ReadByte(reg) / ReadByte(addr, reg)
//   WriteByte(reg, val) / WriteByte(addr, reg, val)
//   ReadWord(reg) / ReadWord(addr, reg)
//   WriteWord(reg, val) / WriteWord(addr, reg, val)
//   ReadBlockBytes(reg, count) / ReadBlockBytes(addr, reg, count) -> [code, bytes]
//   WriteBlock(reg, len, data) / WriteBlock(addr, reg, len, data)
//   ReadBlockWithoutRegister(count) / (addr, count) -> [code, bytes]
//   WriteBlockWithoutRegister(len, data) / (addr, len, data)
//   ReadByteWithoutRegister() / (addr)
//   WriteBlockBytes(reg, len, data) / (addr, reg, len, data)
//   WriteQuick(addr), GetAddress(), Type() ("Free" unbound / "Fixed" after
//   __bloodrgb_bus_bind(addr) with addr > 0; falsy/0/negative/absent unbinds), Port(), Name(), Vendor()/SubVendor()/Product()/
//   SubDevice(), IsSystemBus()/IsIntelBus()/IsAMDBus()/IsNuvotonBus() (from the
//   PawnIO controller kind; all false in GPU bus mode), IsGpuBus()/IsNvidiaBus()
//   (GPU bus mode set by rjs_bus_set_gpu; identity and PCI ids come from NVAPI,
//   transactions route to nvbus_i2c_*_gpu on the selected GPU/port, quick writes
//   are rejected on the GPU bus), IsAMDGpuBus() (false),
//   log(msg, opts), pause(ms), FetchRamInfo()
//   (""), TransactionLock/Unlock/HasTransactionLock (JS reentrancy-safe depth).
// All operations route through __bloodrgb_bus_* host bridge functions and return
// safe failure values when PawnIO/modules are absent. host.bus.calls records the
// normalized (op, addr, reg, val) of each call for tests/diagnostics.
static const char BUS_SHIM_JS[] =
    "(() => {\n"
    "  const host = globalThis.__bloodrgbHost || (globalThis.__bloodrgbHost = {});\n"
    "  const bs = host.bus = host.bus || { bound: false, address: 0, calls: [], logs: [], lockDepth: 0, locks: 0, unlocks: 0 };\n"
    "  if (typeof bs.bound !== 'boolean') bs.bound = false;\n"
    "  if (typeof bs.address !== 'number') bs.address = 0;\n"
    "  if (!Array.isArray(bs.calls)) bs.calls = [];\n"
    "  if (!Array.isArray(bs.logs)) bs.logs = [];\n"
    "  if (typeof bs.lockDepth !== 'number') bs.lockDepth = 0;\n"
    "  if (typeof bs.locks !== 'number') bs.locks = 0;\n"
    "  if (typeof bs.unlocks !== 'number') bs.unlocks = 0;\n"
    "  const call = (name, args, dflt) => {\n"
    "    try {\n"
    "      if (typeof globalThis[name] === 'function') {\n"
    "        const v = globalThis[name].apply(null, args || []);\n"
    "        if (v === undefined || v === null) return dflt;\n"
    "        return v;\n"
    "      }\n"
    "    } catch (e) {}\n"
    "    return dflt;\n"
    "  };\n"
    "  const num = (v, d) => { const n = Number(v); return Number.isFinite(n) ? (n | 0) : d; };\n"
    "  const toBytes = (data) => {\n"
    "    const out = [];\n"
    "    if (Array.isArray(data)) {\n"
    "      for (let i = 0; i < data.length; i++) out.push(num(data[i], 0) & 255);\n"
    "      return out;\n"
    "    }\n"
    "    if (typeof data === 'string') {\n"
    "      for (let i = 0; i < data.length; i++) out.push(data.charCodeAt(i) & 255);\n"
    "      return out;\n"
    "    }\n"
    "    if (data && typeof ArrayBuffer !== 'undefined' && ArrayBuffer.isView(data)) {\n"
    "      const u = new Uint8Array(data.buffer, data.byteOffset, data.byteLength);\n"
    "      for (let i = 0; i < u.length; i++) out.push(u[i] & 255);\n"
    "    }\n"
    "    return out;\n"
    "  };\n"
    "  const boundAddr = () => (bs.bound ? (bs.address | 0) : 0);\n"
    "  const record = (op, addr, reg, val) => {\n"
    "    try {\n"
    "      bs.calls.push({ op: String(op), addr: addr | 0, reg: reg | 0, val: val | 0 });\n"
    "      if (bs.calls.length > 160) bs.calls.shift();\n"
    "    } catch (e) {}\n"
    "  };\n"
    "  const ident = () => {\n"
    "    try {\n"
    "      const v = call('__bloodrgb_bus_identity', [], null);\n"
    "      if (v && typeof v === 'object') return v;\n"
    "    } catch (e) {}\n"
    "    return {};\n"
    "  };\n"
    "  const kind = () => num(call('__bloodrgb_bus_kind', [], 0), 0);\n"
    "  const available = () => num(call('__bloodrgb_bus_available', [], 0), 0) === 1;\n"
    "  const isGpu = () => ident().gpu === true;\n"
    "  const bus = {\n"
    "    IsSystemBus() { return !isGpu() && (available() || (kind() >= 1 && kind() <= 3)); },\n"
    "    IsIntelBus() { return !isGpu() && kind() === 2; },\n"
    "    IsAMDBus() { return !isGpu() && kind() === 1; },\n"
    "    IsNuvotonBus() { return !isGpu() && kind() === 3; },\n"
    "    IsNvidiaBus() { return isGpu() && (num(ident().vendor, 0) & 0xffff) === 0x10de; },\n"
    "    IsAMDGpuBus() { return false; },\n"
    "    IsGpuBus() { return isGpu(); },\n"
    "    Name() { return String(ident().controller || ''); },\n"
    "    Vendor() { return num(ident().vendor, 0) & 0xffff; },\n"
    "    SubVendor() { return num(ident().subvendor, 0) & 0xffff; },\n"
    "    Product() { return num(ident().product, 0) & 0xffff; },\n"
    "    SubDevice() { return num(ident().subdevice, 0) & 0xffff; },\n"
    "    Port() { return num(call('__bloodrgb_bus_port', [], 0), 0); },\n"
    "    SetPort(port) { return num(call('__bloodrgb_bus_set_port', [num(port, 0)], -1), -1); },\n"
    "    GetAddress() { return bs.bound ? (bs.address | 0) : 0; },\n"
    "    Type() { return bs.bound ? 'Fixed' : 'Free'; },\n"
    "    HasTransactionLock() { return bs.lockDepth > 0; },\n"
    "    TransactionLock() { bs.lockDepth += 1; bs.locks += 1; record('TransactionLock', 0, 0, 0); return undefined; },\n"
    "    TransactionUnlock() { if (bs.lockDepth > 0) bs.lockDepth -= 1; bs.unlocks += 1; record('TransactionUnlock', 0, 0, 0); return undefined; },\n"
    "    log(msg, opts) {\n"
    "      try {\n"
    "        bs.logs.push({ data: typeof msg === 'string' ? msg : String(msg), options: opts === undefined ? null : opts });\n"
    "        if (bs.logs.length > 64) bs.logs.shift();\n"
    "      } catch (e) {}\n"
    "      record('log', 0, 0, 0);\n"
    "      return undefined;\n"
    "    },\n"
    "    pause(ms) {\n"
    "      const n = Math.max(0, num(ms, 0));\n"
    "      record('pause', 0, 0, n);\n"
    "      if (n > 0) {\n"
    "        try {\n"
    "          const D = globalThis.device;\n"
    "          if (D && typeof D.pause === 'function') D.pause(n);\n"
    "        } catch (e) {}\n"
    "      }\n"
    "      return undefined;\n"
    "    },\n"
    "    ReadByte(a, b) {\n"
    "      let addr, reg;\n"
    "      if (arguments.length >= 2) { addr = num(a, 0); reg = num(b, 0); }\n"
    "      else { addr = boundAddr(); reg = num(a, 0); }\n"
    "      record('ReadByte', addr, reg, 0);\n"
    "      return num(call('__bloodrgb_bus_read_byte', [addr, reg], -1), -1);\n"
    "    },\n"
    "    ReadByteWithoutRegister(a) {\n"
    "      const addr = arguments.length >= 1 ? num(a, 0) : boundAddr();\n"
    "      record('ReadByteWithoutRegister', addr, 0, 0);\n"
    "      return num(call('__bloodrgb_bus_read_byte_noreg', [addr], -1), -1);\n"
    "    },\n"
    "    ReadWord(a, b) {\n"
    "      let addr, reg;\n"
    "      if (arguments.length >= 2) { addr = num(a, 0); reg = num(b, 0); }\n"
    "      else { addr = boundAddr(); reg = num(a, 0); }\n"
    "      record('ReadWord', addr, reg, 0);\n"
    "      return num(call('__bloodrgb_bus_read_word', [addr, reg], -1), -1);\n"
    "    },\n"
    "    ReadBlockBytes(a, b, c) {\n"
    "      let addr, reg, count;\n"
    "      if (arguments.length >= 3) { addr = num(a, 0); reg = num(b, 0); count = num(c, 32); }\n"
    "      else if (arguments.length === 2) { addr = boundAddr(); reg = num(a, 0); count = num(b, 32); }\n"
    "      else { addr = boundAddr(); reg = num(a, 0); count = 32; }\n"
    "      if (count < 1 || count > 32) count = 32;\n"
    "      record('ReadBlockBytes', addr, reg, count);\n"
    "      const r = call('__bloodrgb_bus_read_block', [addr, reg, count], null);\n"
    "      if (Array.isArray(r) && r.length >= 2) return r;\n"
    "      return [-1, []];\n"
    "    },\n"
    "    ReadBlockWithoutRegister(a, b) {\n"
    "      let addr, count;\n"
    "      if (arguments.length >= 2) { addr = num(a, 0); count = num(b, 32); }\n"
    "      else { addr = boundAddr(); count = num(a, 32); }\n"
    "      if (count < 1 || count > 32) count = 32;\n"
    "      record('ReadBlockWithoutRegister', addr, count, 0);\n"
    "      const r = call('__bloodrgb_bus_read_block_noreg', [addr, count], null);\n"
    "      if (Array.isArray(r) && r.length >= 2) return r;\n"
    "      return [-1, []];\n"
    "    },\n"
    "    WriteByte(a, b, c) {\n"
    "      let addr, reg, val;\n"
    "      if (arguments.length >= 3) { addr = num(a, 0); reg = num(b, 0); val = num(c, 0); }\n"
    "      else if (arguments.length === 2) { addr = boundAddr(); reg = num(a, 0); val = num(b, 0); }\n"
    "      else { addr = boundAddr(); reg = num(a, 0); val = 0; }\n"
    "      record('WriteByte', addr, reg, val & 255);\n"
    "      return num(call('__bloodrgb_bus_write_byte', [addr, reg & 255, val & 255], -1), -1);\n"
    "    },\n"
    "    WriteWord(a, b, c) {\n"
    "      let addr, reg, val;\n"
    "      if (arguments.length >= 3) { addr = num(a, 0); reg = num(b, 0); val = num(c, 0); }\n"
    "      else if (arguments.length === 2) { addr = boundAddr(); reg = num(a, 0); val = num(b, 0); }\n"
    "      else { addr = boundAddr(); reg = num(a, 0); val = 0; }\n"
    "      record('WriteWord', addr, reg, val & 0xffff);\n"
    "      return num(call('__bloodrgb_bus_write_word', [addr, reg & 255, val & 0xffff], -1), -1);\n"
    "    },\n"
    "    WriteQuick(a) {\n"
    "      const addr = arguments.length >= 1 ? num(a, 0) : boundAddr();\n"
    "      record('WriteQuick', addr, 0, 0);\n"
    "      return num(call('__bloodrgb_bus_write_quick', [addr], -1), -1);\n"
    "    },\n"
    "    WriteBlock(a, b, c, d) {\n"
    "      let addr, reg, len, data;\n"
    "      if (arguments.length >= 4) { addr = num(a, 0); reg = num(b, 0); len = num(c, 0); data = d; }\n"
    "      else if (arguments.length === 3) { addr = boundAddr(); reg = num(a, 0); len = num(b, 0); data = c; }\n"
    "      else if (arguments.length === 2) { addr = boundAddr(); reg = num(a, 0); data = b; len = 0; }\n"
    "      else { addr = boundAddr(); reg = num(a, 0); len = 0; data = []; }\n"
    "      let bytes = toBytes(data);\n"
    "      if (len > 0 && bytes.length > len) bytes = bytes.slice(0, len);\n"
    "      if (len <= 0) len = bytes.length;\n"
    "      record('WriteBlock', addr, reg, len);\n"
    "      return num(call('__bloodrgb_bus_write_block', [addr, reg & 255, bytes], -1), -1);\n"
    "    },\n"
    "    WriteBlockBytes(a, b, c, d) {\n"
    "      let addr, reg, len, data;\n"
    "      if (arguments.length >= 4) { addr = num(a, 0); reg = num(b, 0); len = num(c, 0); data = d; }\n"
    "      else if (arguments.length === 3) { addr = boundAddr(); reg = num(a, 0); len = num(b, 0); data = c; }\n"
    "      else if (arguments.length === 2) { addr = boundAddr(); reg = num(a, 0); data = b; len = 0; }\n"
    "      else { addr = boundAddr(); reg = num(a, 0); len = 0; data = []; }\n"
    "      let bytes = toBytes(data);\n"
    "      if (len > 0 && bytes.length > len) bytes = bytes.slice(0, len);\n"
    "      if (len <= 0) len = bytes.length;\n"
    "      record('WriteBlockBytes', addr, reg, len);\n"
    "      return num(call('__bloodrgb_bus_write_block', [addr, reg & 255, bytes], -1), -1);\n"
    "    },\n"
    "    WriteBlockWithoutRegister(a, b, c) {\n"
    "      let addr, len, data;\n"
    "      if (arguments.length >= 3) { addr = num(a, 0); len = num(b, 0); data = c; }\n"
    "      else if (arguments.length === 2) { addr = boundAddr(); len = num(a, 0); data = b; }\n"
    "      else { addr = boundAddr(); len = num(a, 0); data = []; }\n"
    "      const bytes = toBytes(data);\n"
    "      record('WriteBlockWithoutRegister', addr, len, bytes.length);\n"
    "      return num(call('__bloodrgb_bus_write_block_noreg', [addr, bytes], -1), -1);\n"
    "    },\n"
    "    FetchRamInfo() { record('FetchRamInfo', 0, 0, 0); return ''; },\n"
    "    __state() { return bs; },\n"
    "  };\n"
    "  globalThis.bus = bus;\n"
    "  globalThis.__bloodrgb_bus_bind = (addr) => {\n"
    "    const n = Number(addr);\n"
    "    if (Number.isFinite(n) && n > 0) { bs.bound = true; bs.address = n | 0; }\n"
    "    else { bs.bound = false; bs.address = 0; }\n"
    "    return bs.bound ? bs.address : 0;\n"
    "  };\n"
    "  globalThis.__bloodrgb_bus_state = () => JSON.stringify({\n"
    "    bound: !!bs.bound, address: bs.address | 0, kind: kind(), available: available(),\n"
    "    gpu: isGpu(), isNvidia: bus.IsNvidiaBus(), port: bus.Port(),\n"
    "    lockDepth: bs.lockDepth | 0, calls: bs.calls.length, logs: bs.logs.length,\n"
    "  });\n"
    "  return bus;\n"
    "})()";

static const char MOD_ERRORS_JS[] =
    "(() => {\n"
    "  const log = (kind, args) => {\n"
    "    try {\n"
    "      const c = globalThis.console;\n"
    "      if (c && typeof c[kind] === 'function') c[kind].apply(c, args);\n"
    "    } catch (e) {}\n"
    "  };\n"
    "  const fmtCtx = (context) => {\n"
    "    if (context === undefined || context === null) return '';\n"
    "    try { return ' ' + JSON.stringify(context); } catch (e) { return ' ' + String(context); }\n"
    "  };\n"
    "  class ContextError extends Error {\n"
    "    constructor(message, context) {\n"
    "      super(String(message === undefined ? '' : message));\n"
    "      this.name = 'ContextError';\n"
    "      this.context = context;\n"
    "    }\n"
    "  }\n"
    "  const fail = (message, context) => {\n"
    "    const text = String(message === undefined ? 'Assertion failed' : message) + fmtCtx(context);\n"
    "    log('error', ['[Assert] ' + text]);\n"
    "    throw new ContextError(text, context);\n"
    "  };\n"
    "  const Assert = {\n"
    "    isOk(condition, message, context) {\n"
    "      if (!condition) fail(message === undefined ? 'Assertion failed: expected truthy value' : message, context);\n"
    "      return condition;\n"
    "    },\n"
    "    isNotOk(condition, message, context) {\n"
    "      if (condition) fail(message === undefined ? 'Assertion failed: expected falsy value' : message, context);\n"
    "      return condition;\n"
    "    },\n"
    "    isEqual(actual, expected, message, context) {\n"
    "      if (actual !== expected) {\n"
    "        fail((message === undefined ? 'Assertion failed: values differ' : message) + ' (actual=' + String(actual) + ', expected=' + String(expected) + ')', context);\n"
    "      }\n"
    "      return actual;\n"
    "    },\n"
    "    isNotEqual(actual, expected, message, context) {\n"
    "      if (actual === expected) fail(message === undefined ? 'Assertion failed: values are equal' : message, context);\n"
    "      return actual;\n"
    "    },\n"
    "    isDefined(value, message, context) {\n"
    "      if (value === undefined || value === null) fail(message === undefined ? 'Assertion failed: value is not defined' : message, context);\n"
    "      return value;\n"
    "    },\n"
    "    fail(message, context) { return fail(message === undefined ? 'Assert failed' : message, context); },\n"
    "    unreachable(message, context) {\n"
    "      return fail('Unreachable' + (message === undefined || message === null || message === '' ? '' : ': ' + String(message)), context);\n"
    "    },\n"
    "    softIsOk(condition, message, context) {\n"
    "      if (!condition) {\n"
    "        log('warn', ['[Assert:soft] ' + String(message === undefined ? 'expected truthy value' : message) + fmtCtx(context)]);\n"
    "        return false;\n"
    "      }\n"
    "      return true;\n"
    "    },\n"
    "    softIsDefined(value, message, context) {\n"
    "      if (value === undefined || value === null) {\n"
    "        log('warn', ['[Assert:soft] ' + String(message === undefined ? 'value is not defined' : message) + fmtCtx(context)]);\n"
    "        return false;\n"
    "      }\n"
    "      return true;\n"
    "    },\n"
    "    softIsEqual(actual, expected, message, context) {\n"
    "      if (actual !== expected) {\n"
    "        log('warn', ['[Assert:soft] ' + String(message === undefined ? 'values differ' : message) + fmtCtx(context)]);\n"
    "        return false;\n"
    "      }\n"
    "      return true;\n"
    "    },\n"
    "    softFail(message, context) {\n"
    "      log('warn', ['[Assert:soft] ' + String(message === undefined ? 'soft failure' : message) + fmtCtx(context)]);\n"
    "      return false;\n"
    "    },\n"
    "  };\n"
    "  const store = {};\n"
    "  const globalContext = {\n"
    "    set(key, value) { store[String(key)] = value; },\n"
    "    get(key, fallback) { const k = String(key); return Object.prototype.hasOwnProperty.call(store, k) ? store[k] : fallback; },\n"
    "    has(key) { return Object.prototype.hasOwnProperty.call(store, String(key)); },\n"
    "    delete(key) { delete store[String(key)]; },\n"
    "    clear() { for (const k of Object.keys(store)) delete store[k]; },\n"
    "    keys() { return Object.keys(store); },\n"
    "  };\n"
    "  return { Assert, globalContext, ContextError };\n"
    "})()";

static const char MOD_DISCOVERY_JS[] =
    "(() => {\n"
    "  const host = globalThis.__bloodrgbHost || (globalThis.__bloodrgbHost = {});\n"
    "  if (!Array.isArray(host.virtualDevices)) host.virtualDevices = [];\n"
    "  const DeviceDiscovery = {\n"
    "    foundVirtualDevice(info) {\n"
    "      const rec = {};\n"
    "      if (info && typeof info === 'object') {\n"
    "        for (const k of Object.keys(info)) rec[k] = info[k];\n"
    "      }\n"
    "      host.virtualDevices.push(rec);\n"
    "      return rec;\n"
    "    },\n"
    "    getFoundDevices() { return host.virtualDevices.slice(); },\n"
    "    clear() { host.virtualDevices.length = 0; },\n"
    "  };\n"
    "  return DeviceDiscovery;\n"
    "})()";

static const char MOD_LCD_JS[] =
    "(() => {\n"
    "  const host = globalThis.__bloodrgbHost || (globalThis.__bloodrgbHost = {});\n"
    "  const st = host.lcd = host.lcd || {\n"
    "    initialized: false, width: 0, height: 0, circular: false, circularPreview: false,\n"
    "    frameCalls: 0, lastOptions: null, options: null,\n"
    "  };\n"
    "  const num = (v, d) => { const n = Number(v); return Number.isFinite(n) ? n : d; };\n"
    "  const LCD = {\n"
    "    initialize(opts) {\n"
    "      opts = opts || {};\n"
    "      st.initialized = true;\n"
    "      st.width = Math.max(0, num(opts.width, 0) | 0);\n"
    "      st.height = Math.max(0, num(opts.height, 0) | 0);\n"
    "      st.circular = !!opts.circular;\n"
    "      st.circularPreview = !!opts.circularPreview;\n"
    "      const copy = {};\n"
    "      for (const k of Object.keys(opts)) copy[k] = opts[k];\n"
    "      st.options = copy;\n"
    "      return true;\n"
    "    },\n"
    "    getFrame(opts) {\n"
    "      st.frameCalls += 1;\n"
    "      const copy = {};\n"
    "      if (opts && typeof opts === 'object') for (const k of Object.keys(opts)) copy[k] = opts[k];\n"
    "      st.lastOptions = copy;\n"
    "      const format = String((opts && opts.format) || 'RGB').toUpperCase();\n"
    "      const w = st.width | 0, h = st.height | 0;\n"
    "      if (w <= 0 || h <= 0) return [];\n"
    "      return __bloodrgb_image(0, 0, 1, 1, 1, 1, w, h, 0, 0, format);\n"
    "    },\n"
    "    isInitialized() { return !!st.initialized; },\n"
    "    getSize() { return { width: st.width, height: st.height }; },\n"
    "    state() { return st; },\n"
    "    reset() {\n"
    "      st.initialized = false;\n"
    "      st.width = 0;\n"
    "      st.height = 0;\n"
    "      st.circular = false;\n"
    "      st.circularPreview = false;\n"
    "      st.frameCalls = 0;\n"
    "      st.lastOptions = null;\n"
    "      st.options = null;\n"
    "    },\n"
    "  };\n"
    "  return LCD;\n"
    "})()";

static const char MOD_PERMISSIONS_JS[] =
    "(() => {\n"
    "  const host = globalThis.__bloodrgbHost || (globalThis.__bloodrgbHost = {});\n"
    "  const st = host.permissions = host.permissions || { callback: null, updates: 0 };\n"
    "  const permissive = () => new Proxy({}, {\n"
    "    get(target, prop) { return typeof prop === 'symbol' ? undefined : true; },\n"
    "    has() { return true; },\n"
    "    ownKeys() { return []; },\n"
    "    getOwnPropertyDescriptor() { return undefined; },\n"
    "  });\n"
    "  const all = new Proxy({}, {\n"
    "    get(target, prop) {\n"
    "      if (typeof prop === 'symbol') return undefined;\n"
    "      if (prop === 'toJSON') return () => ({});\n"
    "      return permissive();\n"
    "    },\n"
    "    has() { return true; },\n"
    "    ownKeys() { return []; },\n"
    "    getOwnPropertyDescriptor() { return undefined; },\n"
    "  });\n"
    "  const permissions = {\n"
    "    setCallback(cb) {\n"
    "      st.callback = typeof cb === 'function' ? cb : null;\n"
    "      return st.callback;\n"
    "    },\n"
    "    permissions() { return all; },\n"
    "    getCallback() { return st.callback; },\n"
    "    update(data) {\n"
    "      st.updates += 1;\n"
    "      if (typeof st.callback === 'function') st.callback(data);\n"
    "      return st.updates;\n"
    "    },\n"
    "  };\n"
    "  return permissions;\n"
    "})()";

static const char MOD_SYSTEMINFO_JS[] =
    "(() => {\n"
    "  const host = globalThis.__bloodrgbHost || (globalThis.__bloodrgbHost = {});\n"
    "  const call = (fn, d) => { try { if (typeof globalThis[fn] === 'function') { const v = globalThis[fn](); if (v !== undefined && v !== null) return v; } } catch (e) {} return d; };\n"
    "  const sys = call('__bloodrgb_sys_info', {});\n"
    "  const mb = call('__bloodrgb_motherboard', {});\n"
    "  const bios = call('__bloodrgb_bios', {});\n"
    "  const ram = call('__bloodrgb_ram', []);\n"
    "  const gpus = call('__bloodrgb_gpu_names', []);\n"
    "  const info = host.systeminfo = host.systeminfo || {};\n"
    "  info.motherboard = {\n"
    "    model: String(mb.product || ''), manufacturer: String(mb.manufacturer || ''),\n"
    "    product: String(mb.product || ''), version: '', serialNumber: '',\n"
    "    biosVersion: String(bios.version || ''), biosReleaseDate: String(bios.releaseDate || ''),\n"
    "  };\n"
    "  info.bios = {\n"
    "    version: String(bios.version || ''), versionName: String(bios.versionName || bios.version || ''),\n"
    "    releaseDate: String(bios.releaseDate || ''), manufacturer: String(bios.vendor || ''), vendor: String(bios.vendor || ''),\n"
    "  };\n"
    "  info.ram = Array.isArray(ram) ? ram.map(r => ({ partNumber: String(r.partNumber || ''), manufacturer: String(r.manufacturer || ''), serialNumber: String(r.serialNumber || ''), slot: String(r.slot || ''), capacity: Number(r.capacity || 0), speed: Number(r.speed || 0) })) : [];\n"
    "  info.cpu = { name: String(sys.cpu_name || ''), manufacturer: '', cores: 0, threads: 0 };\n"
    "  info.gpus = Array.isArray(gpus) ? gpus.map(n => ({ name: String(n), manufacturer: '', model: String(n) })) : [];\n"
    "  info.computerName = String(sys.computer_name || '');\n"
    "  const copy = (o) => { const out = {}; for (const k of Object.keys(o)) out[k] = o[k]; return out; };\n"
    "  const systeminfo = {\n"
    "    GetMotherboardInfo() { return copy(info.motherboard); },\n"
    "    GetBiosInfo() { return copy(info.bios); },\n"
    "    GetRamInfo() { return info.ram.map(copy); },\n"
    "    GetCpuInfo() { return copy(info.cpu); },\n"
    "    GetGpuInfo() { return info.gpus.map(copy); },\n"
    "    GetComputerName() { return info.computerName; },\n"
    "  };\n"
    "  return systeminfo;\n"
    "})()";

static const char MOD_SERIAL_JS[] =
    "(() => {\n"
    "  const host = globalThis.__bloodrgbHost || (globalThis.__bloodrgbHost = {});\n"
    "  const st = host.serial = host.serial || { connected: false, options: null, port: '', writes: 0, reads: 0, lastWrite: null, requested: '', picked: '' };\n"
    "  if (typeof st.requested !== 'string') st.requested = '';\n"
    "  if (typeof st.picked !== 'string') st.picked = '';\n"
    "  const has = (name) => typeof globalThis[name] === 'function';\n"
    "  const bridge = has('__bloodrgb_serial_ports') && has('__bloodrgb_serial_info') && has('__bloodrgb_serial_open')\n"
    "    && has('__bloodrgb_serial_disconnect') && has('__bloodrgb_serial_connected')\n"
    "    && has('__bloodrgb_serial_write') && has('__bloodrgb_serial_read');\n"
    "  const call = (name, args, dflt) => {\n"
    "    try {\n"
    "      if (typeof globalThis[name] === 'function') {\n"
    "        const v = globalThis[name].apply(null, args || []);\n"
    "        return v === undefined || v === null ? dflt : v;\n"
    "      }\n"
    "    } catch (e) {}\n"
    "    return dflt;\n"
    "  };\n"
    "  const num = (v, d) => { const n = Number(v); return Number.isFinite(n) ? n : d; };\n"
    "  // ---- plugin VID/PID port selection (SignalRGB host behavior) ----\n"
    "  // normId: finite number, or a string accepted by Number() (decimal\n"
    "  // '22306' or hex '0x5722'); null when invalid.\n"
    "  const normId = (v) => {\n"
    "    if (typeof v === 'number') return Number.isFinite(v) ? Math.trunc(v) : null;\n"
    "    if (typeof v === 'string') {\n"
    "      const s = v.trim();\n"
    "      if (!s) return null;\n"
    "      const n = Number(s);\n"
    "      return Number.isFinite(n) ? Math.trunc(n) : null;\n"
    "    }\n"
    "    return null;\n"
    "  };\n"
    "  // collectIds: accepts a number, string, array (nested) or plain object;\n"
    "  // object values are tried first, then keys (e.g. {0x5722:'Turzx'}).\n"
    "  const collectIds = (v, out, depth) => {\n"
    "    if (v === undefined || v === null || depth > 4) return;\n"
    "    const n = normId(v);\n"
    "    if (n !== null) { out.push(n); return; }\n"
    "    if (Array.isArray(v)) {\n"
    "      for (let i = 0; i < v.length; i++) collectIds(v[i], out, depth + 1);\n"
    "      return;\n"
    "    }\n"
    "    if (typeof v === 'object') {\n"
    "      let vals = [];\n"
    "      try { vals = Object.values(v); } catch (e) { vals = []; }\n"
    "      const before = out.length;\n"
    "      for (let i = 0; i < vals.length; i++) collectIds(vals[i], out, depth + 1);\n"
    "      if (out.length === before) {\n"
    "        let keys = [];\n"
    "        try { keys = Object.keys(v); } catch (e) { keys = []; }\n"
    "        for (let i = 0; i < keys.length; i++) collectIds(keys[i], out, depth + 1);\n"
    "      }\n"
    "    }\n"
    "  };\n"
    "  const idList = (v) => {\n"
    "    const raw = [];\n"
    "    collectIds(v, raw, 0);\n"
    "    const out = [];\n"
    "    for (let i = 0; i < raw.length; i++) if (out.indexOf(raw[i]) < 0) out.push(raw[i]);\n"
    "    return out;\n"
    "  };\n"
    "  const portNameOf = (p) => {\n"
    "    if (typeof p === 'string') return p;\n"
    "    if (!p || typeof p !== 'object') return '';\n"
    "    return String(p.portName === undefined || p.portName === null ? '' : p.portName);\n"
    "  };\n"
    "  // pickPortName(ports, vid, pidValue): first port whose vendorId is in the\n"
    "  // VendorId list and whose productId is in the ProductId list (each filter\n"
    "  // only applies when non-empty); falls back to the first port when no\n"
    "  // filter is set or nothing matches; '' when there are no ports.\n"
    "  const pickPortName = (ports, vidRaw, pidRaw) => {\n"
    "    const list = Array.isArray(ports) ? ports : [];\n"
    "    if (list.length === 0) return '';\n"
    "    const vids = idList(vidRaw);\n"
    "    const pids = idList(pidRaw);\n"
    "    const useVid = vids.length > 0;\n"
    "    const usePid = pids.length > 0;\n"
    "    if (!useVid && !usePid) return portNameOf(list[0]);\n"
    "    for (let i = 0; i < list.length; i++) {\n"
    "      const p = list[i];\n"
    "      if (!p || typeof p !== 'object') continue;\n"
    "      const pv = normId(p.vendorId);\n"
    "      const pp = normId(p.productId);\n"
    "      if (useVid && (pv === null || vids.indexOf(pv) < 0)) continue;\n"
    "      if (usePid && (pp === null || pids.indexOf(pp) < 0)) continue;\n"
    "      const nm = portNameOf(p);\n"
    "      if (nm) return nm;\n"
    "    }\n"
    "    return portNameOf(list[0]);\n"
    "  };\n"
    "  globalThis.__bloodrgb_serial_pick = pickPortName;\n"
    "  // Plugin exports are read lazily (the serial module evaluates before the\n"
    "  // plugin namespace is installed): exported VendorId()/ProductId() are\n"
    "  // called when functions, used directly otherwise; throws -> undefined.\n"
    "  const readExport = (name) => {\n"
    "    try {\n"
    "      const ex = globalThis.__resign_exports;\n"
    "      if (!ex || (typeof ex !== 'object' && typeof ex !== 'function')) return undefined;\n"
    "      const f = ex[name];\n"
    "      if (typeof f === 'function') return f();\n"
    "      return f;\n"
    "    } catch (e) { return undefined; }\n"
    "  };\n"
    "  const pluginVidPid = () => [readExport('VendorId'), readExport('ProductId')];\n"
    "  // Test-only port list override (array of port-info objects or names, set\n"
    "  // via rjs_serial_set_ports_json); absent = real C enumeration.\n"
    "  const overridePorts = () => {\n"
    "    try {\n"
    "      const o = globalThis.__bloodrgb_serial_ports_override;\n"
    "      return Array.isArray(o) ? o : null;\n"
    "    } catch (e) { return null; }\n"
    "  };\n"
    "  const portNames = () => {\n"
    "    const ov = overridePorts();\n"
    "    if (ov) {\n"
    "      const out = [];\n"
    "      for (let i = 0; i < ov.length; i++) { const nm = portNameOf(ov[i]); if (nm) out.push(nm); }\n"
    "      return out;\n"
    "    }\n"
    "    const a = call('__bloodrgb_serial_ports', [], []);\n"
    "    return Array.isArray(a) ? a.map((x) => String(x)) : [];\n"
    "  };\n"
    "  // Framing codes match serial_open_ex: stop 0=One, 1=OneAndHalf, 2=Two;\n"
    "  // parity 0=None, 1=Odd, 2=Even, 3=Mark, 4=Space.\n"
    "  const stopCode = (v) => {\n"
    "    if (typeof v === 'number') {\n"
    "      if (Math.abs(v - 1.5) < 0.01) return 1;\n"
    "      if (v >= 2) return 2;\n"
    "      return 0;\n"
    "    }\n"
    "    const s = String(v === undefined || v === null ? '' : v).toLowerCase().replace(/[\\s_-]/g, '');\n"
    "    if (s === '2' || s === 'two' || s === 'twostopbits' || s === '2stopbits') return 2;\n"
    "    if (s === '1.5' || s === '15' || s === 'oneandhalf' || s === 'oneandahalf' || s === 'oneandhalfstopbits' || s === 'onepointfive' || s === 'onehalf') return 1;\n"
    "    return 0;\n"
    "  };\n"
    "  const parityCode = (v) => {\n"
    "    if (typeof v === 'number') { const n = v | 0; return n >= 0 && n <= 4 ? n : 0; }\n"
    "    const s = String(v === undefined || v === null ? '' : v).toLowerCase().trim();\n"
    "    if (s === 'odd' || s === '1') return 1;\n"
    "    if (s === 'even' || s === '2') return 2;\n"
    "    if (s === 'mark' || s === '3') return 3;\n"
    "    if (s === 'space' || s === '4') return 4;\n"
    "    return 0;\n"
    "  };\n"
    "  const serial = {\n"
    "    availablePorts() {\n"
    "      const ps = portNames();\n"
    "      const out = [];\n"
    "      for (const name of ps) out.push(serial.getDeviceInfo(name));\n"
    "      return out;\n"
    "    },\n"
    "    connect(options) {\n"
    "      const o = (options && typeof options === 'object') ? options : {};\n"
    "      const copy = {};\n"
    "      for (const k of Object.keys(o)) copy[k] = o[k];\n"
    "      st.options = copy;\n"
    "      let port = '';\n"
    "      for (const f of [o.portName, o.port, o.name, o.path, o.comPort]) {\n"
    "        if (typeof f === 'string' && f.length > 0) { port = f; break; }\n"
    "      }\n"
    "      let picked = '';\n"
    "      if (!port) {\n"
    "        const infos = serial.availablePorts();\n"
    "        const vp = pluginVidPid();\n"
    "        picked = pickPortName(infos, vp[0], vp[1]);\n"
    "        port = picked;\n"
    "      }\n"
    "      st.picked = picked;\n"
    "      st.requested = port;\n"
    "      const baud = Math.max(1, num(o.baudRate, 115200) | 0);\n"
    "      let bits = num(o.dataBits, 8) | 0;\n"
    "      if (bits < 5 || bits > 8) bits = 8;\n"
    "      const sc = stopCode(o.stopBits);\n"
    "      const pc = parityCode(o.parity);\n"
    "      if (!port || !bridge) { st.connected = false; st.port = ''; return false; }\n"
    "      try { globalThis.__bloodrgb_serial_disconnect(); } catch (e) {}\n"
    "      let ok = false;\n"
    "      try { ok = Number(globalThis.__bloodrgb_serial_open(port, baud, bits, sc, pc)) === 1; } catch (e) { ok = false; }\n"
    "      st.port = ok ? port : '';\n"
    "      st.connected = ok;\n"
    "      return ok;\n"
    "    },\n"
    "    disconnect() {\n"
    "      try { if (has('__bloodrgb_serial_disconnect')) globalThis.__bloodrgb_serial_disconnect(); } catch (e) {}\n"
    "      st.connected = false;\n"
    "      st.port = '';\n"
    "      return true;\n"
    "    },\n"
    "    isConnected() {\n"
    "      if (bridge) {\n"
    "        try { return Number(globalThis.__bloodrgb_serial_connected()) === 1; } catch (e) {}\n"
    "      }\n"
    "      return !!st.connected;\n"
    "    },\n"
    "    write(data) {\n"
    "      st.writes += 1;\n"
    "      st.lastWrite = Array.isArray(data) ? data.slice(0, 64) : data;\n"
    "      if (!serial.isConnected()) return false;\n"
    "      if (!has('__bloodrgb_serial_write')) return false;\n"
    "      try { return Number(globalThis.__bloodrgb_serial_write(data)) >= 0; } catch (e) { return false; }\n"
    "    },\n"
    "    read(length) {\n"
    "      st.reads += 1;\n"
    "      if (!serial.isConnected()) return [];\n"
    "      if (!has('__bloodrgb_serial_read')) return [];\n"
    "      try {\n"
    "        const v = globalThis.__bloodrgb_serial_read(Number(length) | 0);\n"
    "        return Array.isArray(v) ? v : [];\n"
    "      } catch (e) { return []; }\n"
    "    },\n"
    "    getDeviceInfo(portName) {\n"
    "      let target = '';\n"
    "      if (typeof portName === 'string' && portName.length > 0) target = portName;\n"
    "      else if (st.port) target = String(st.port);\n"
    "      else {\n"
    "        const infos = serial.availablePorts();\n"
    "        const vp = pluginVidPid();\n"
    "        target = pickPortName(infos, vp[0], vp[1]);\n"
    "      }\n"
    "      const base = { portName: target, vendorId: 0, productId: 0, manufacturer: '', product: '', serialNumber: '', deviceId: '' };\n"
    "      if (!target) return base;\n"
    "      let info = null;\n"
    "      const ov = overridePorts();\n"
    "      if (ov) {\n"
    "        for (let i = 0; i < ov.length; i++) {\n"
    "          const p = ov[i];\n"
    "          if (p && typeof p === 'object' && portNameOf(p) === target) { info = p; break; }\n"
    "        }\n"
    "      }\n"
    "      if (!info && has('__bloodrgb_serial_info')) {\n"
    "        try { info = globalThis.__bloodrgb_serial_info(target); } catch (e) { info = null; }\n"
    "      }\n"
    "      if (!info || typeof info !== 'object') return base;\n"
    "      return {\n"
    "        portName: String(info.portName || target),\n"
    "        vendorId: num(info.vendorId, 0) | 0,\n"
    "        productId: num(info.productId, 0) | 0,\n"
    "        manufacturer: String(info.manufacturer || ''),\n"
    "        product: String(info.product || ''),\n"
    "        serialNumber: String(info.serialNumber || ''),\n"
    "        deviceId: String(info.deviceId || info.serialNumber || ''),\n"
    "      };\n"
    "    },\n"
    "  };\n"
    "  // Host serial state snapshot for tests: the connected port, the last port\n"
    "  // requested by connect(), the last VID/PID auto-pick, override presence.\n"
    "  globalThis.__bloodrgb_serial_state = () => JSON.stringify({\n"
    "    connected: serial.isConnected(),\n"
    "    port: String(st.port || ''),\n"
    "    requested: String(st.requested || ''),\n"
    "    picked: String(st.picked || ''),\n"
    "    override: !!overridePorts(),\n"
    "  });\n"
    "  return serial;\n"
    "})()";


static const char *DESCRIBE_JS =
    "(() => {\n"
    "  const E = globalThis.__resign_exports || {};\n"
    "  const call = (n, d) => { try { const f = E[n]; return typeof f === 'function' ? f() : d; } catch (e) { return d; } };\n"
    "  const asArr = (v) => Array.isArray(v) ? v : (v === undefined || v === null ? [] : [v]);\n"
    "  const str = (v) => typeof v === 'string' ? v : (v === undefined || v === null ? '' : String(v));\n"
    "  const size = call('Size', [0, 0]);\n"
    "  const dpos = call('DefaultPosition', [0, 0]);\n"
    "  const out = {\n"
    "    name: str(call('Name', '')),\n"
    "    publisher: str(call('Publisher', '')),\n"
    "    vendor_ids: asArr(call('VendorId', 0)).map(x => x | 0),\n"
    "    product_ids: asArr(call('ProductId', 0)).map(x => x | 0),\n"
    "    io_type: str(call('Type', 'HID')),\n"
    "    size: Array.isArray(size) ? [size[0] | 0, size[1] | 0] : [0, 0],\n"
    "    led_names: asArr(call('LedNames', [])).map(x => String(x)),\n"
    "    led_positions: asArr(call('LedPositions', [])).map(p => Array.isArray(p) ? [p[0] | 0, p[1] | 0] : [0, 0]),\n"
    "    default_position: Array.isArray(dpos) ? [dpos[0] | 0, dpos[1] | 0] : [0, 0],\n"
    "    default_scale: Number(call('DefaultScale', 1)) || 1,\n"
    "    documentation: str(call('Documentation', '')),\n"
    "    image_url: str(call('ImageUrl', '')),\n"
    "    device_type: str(call('DeviceType', '')),\n"
    "    param_count: asArr(call('ControllableParameters', [])).length,\n"
    "    has_validate: typeof E.Validate === 'function',\n"
    "    has_initialize: typeof E.Initialize === 'function',\n"
    "    has_render: typeof E.Render === 'function',\n"
    "    has_shutdown: typeof E.Shutdown === 'function'\n"
    "  };\n"
    "  return JSON.stringify(out);\n"
    "})()";

// ---------------------------------------------------------------- builtin modules

typedef struct RjsModuleSpec {
    const char *name;      // module specifier without the .js suffix
    const char *source;    // JS expression evaluating to the default export object
    const char *named[10]; // NULL-terminated list of named exports (properties of the object)
} RjsModuleSpec;

static const RjsModuleSpec RJS_MODULES[] = {
    { "@SignalRGB/Errors", MOD_ERRORS_JS, { "Assert", "globalContext", "ContextError", NULL } },
    { "@SignalRGB/DeviceDiscovery", MOD_DISCOVERY_JS, { "foundVirtualDevice", "getFoundDevices", "clear", NULL } },
    { "@SignalRGB/lcd", MOD_LCD_JS, { "initialize", "getFrame", "isInitialized", "getSize", "state", "reset", NULL } },
    { "@SignalRGB/permissions", MOD_PERMISSIONS_JS, { "setCallback", "permissions", "getCallback", "update", NULL } },
    { "@SignalRGB/systeminfo", MOD_SYSTEMINFO_JS, { "GetMotherboardInfo", "GetBiosInfo", "GetRamInfo", "GetCpuInfo", "GetGpuInfo", "GetComputerName", NULL } },
    { "@SignalRGB/serial", MOD_SERIAL_JS, { "availablePorts", "connect", "disconnect", "isConnected", "write", "read", "getDeviceInfo", NULL } },
};
#define RJS_MODULE_COUNT ((int)(sizeof(RJS_MODULES) / sizeof(RJS_MODULES[0])))

static const RjsModuleSpec *rjs_find_module_spec(const char *name) {
    if (!name) return NULL;
    for (int i = 0; i < RJS_MODULE_COUNT; i++) {
        const char *spec = RJS_MODULES[i].name;
        size_t n = strlen(spec);
        if (strncmp(name, spec, n) != 0) continue;
        if (name[n] == 0) return &RJS_MODULES[i];
        if (strcmp(name + n, ".js") == 0) return &RJS_MODULES[i];
    }
    return NULL;
}

// C module init: binds the pre-built module object (see rjs_init_module_registry)
// to the module's default and named exports.
static int rjs_module_init(JSContext *ctx, JSModuleDef *m) {
    JSAtom atom = JS_GetModuleName(ctx, m);
    const char *name = JS_AtomToCString(ctx, atom);
    JS_FreeAtom(ctx, atom);
    if (!name) return -1;
    const RjsModuleSpec *spec = rjs_find_module_spec(name);
    JSValue obj = JS_UNDEFINED;
    if (spec) {
        JSValue g = JS_GetGlobalObject(ctx);
        JSValue reg = JS_GetPropertyStr(ctx, g, "__bloodrgbModules");
        obj = JS_GetPropertyStr(ctx, reg, spec->name);
        JS_FreeValue(ctx, reg);
        JS_FreeValue(ctx, g);
    }
    if (!JS_IsObject(obj)) {
        JS_FreeValue(ctx, obj);
        obj = JS_NewObject(ctx);
    }
    if (spec) {
        for (int i = 0; spec->named[i]; i++) {
            JSValue v = JS_GetPropertyStr(ctx, obj, spec->named[i]);
            if (JS_IsException(v)) {
                JS_FreeValue(ctx, obj);
                JS_FreeCString(ctx, name);
                return -1;
            }
            if (JS_SetModuleExport(ctx, m, spec->named[i], v) < 0) {
                JS_FreeValue(ctx, obj);
                JS_FreeCString(ctx, name);
                return -1;
            }
        }
    }
    JS_FreeCString(ctx, name);
    if (JS_SetModuleExport(ctx, m, "default", obj) < 0) return -1;
    return 0;
}

static int rjs_register_module(RjsHost *h, const char *name) {
    JSModuleDef *m = JS_NewCModule(h->ctx, name, rjs_module_init);
    if (!m) return -1;
    if (JS_AddModuleExport(h->ctx, m, "default") < 0) return -1;
    const RjsModuleSpec *spec = rjs_find_module_spec(name);
    if (spec) {
        for (int i = 0; spec->named[i]; i++) {
            if (JS_AddModuleExport(h->ctx, m, spec->named[i]) < 0) return -1;
        }
    }
    return 0;
}

static void rjs_register_builtin_modules(RjsHost *h) {
    for (int i = 0; i < RJS_MODULE_COUNT; i++) {
        char with_js[128];
        rjs_register_module(h, RJS_MODULES[i].name);
        snprintf(with_js, sizeof with_js, "%s.js", RJS_MODULES[i].name);
        rjs_register_module(h, with_js);
    }
}

// Evaluates every module factory once and stores the resulting objects on
// globalThis.__bloodrgbModules so C module init can bind them cheaply.
static void rjs_init_module_registry(RjsHost *h) {
    JSValue g = JS_GetGlobalObject(h->ctx);
    JSValue reg = JS_NewObject(h->ctx);
    for (int i = 0; i < RJS_MODULE_COUNT; i++) {
        JSValue obj = JS_Eval(h->ctx, RJS_MODULES[i].source, strlen(RJS_MODULES[i].source),
                              RJS_MODULES[i].name, JS_EVAL_TYPE_GLOBAL);
        if (JS_IsException(obj)) {
            capture_exception(h);
            obj = JS_NewObject(h->ctx);
        }
        JS_SetPropertyStr(h->ctx, reg, RJS_MODULES[i].name, obj);
    }
    JS_SetPropertyStr(h->ctx, g, "__bloodrgbModules", reg);
    JS_FreeValue(h->ctx, g);
}

// Fallback loader: answers any other "@SignalRGB/*" specifier with an empty module.
static JSModuleDef *rjs_module_loader(JSContext *ctx, const char *module_name, void *opaque) {
    (void)opaque;
    if (module_name && strncmp(module_name, "@SignalRGB/", 11) == 0) {
        JSModuleDef *m = JS_NewCModule(ctx, module_name, rjs_module_init);
        if (!m) return NULL;
        if (JS_AddModuleExport(ctx, m, "default") < 0) return NULL;
        return m;
    }
    if (module_name && module_name[0]) {
        FILE *f = fopen(module_name, "rb");
        if (f) {
            if (fseek(f, 0, SEEK_END) == 0) {
                long sz = ftell(f);
                if (sz >= 0 && fseek(f, 0, SEEK_SET) == 0) {
                    char *buf = (char *)malloc((size_t)sz + 1);
                    if (buf) {
                        size_t rd = fread(buf, 1, (size_t)sz, f);
                        buf[rd] = 0;
                        fclose(f);
                        JSValue fv = JS_Eval(ctx, buf, rd, module_name, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
                        free(buf);
                        if (JS_IsException(fv)) return NULL;
                        JSModuleDef *m = JS_VALUE_GET_PTR(fv);
                        JS_FreeValue(ctx, fv);
                        return m;
                    }
                }
            }
            fclose(f);
        }
    }
    JS_ThrowReferenceError(ctx, "could not load module '%s'", module_name ? module_name : "");
    return NULL;
}

// ---------------------------------------------------------------- lifecycle

static JSValue rjs_json_from_c(JSContext *ctx, int32_t (*fn)(char *, size_t), const char *label) {
    char buf[8192];
    int32_t n = fn(buf, sizeof buf);
    if (n > 0) {
        JSValue v = JS_ParseJSON(ctx, buf, (size_t)n, label);
        if (!JS_IsException(v)) return v;
        JS_FreeValue(ctx, JS_GetException(ctx));
    }
    return JS_UNDEFINED;
}

static JSValue js_host_sys_info(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val; (void)argc; (void)argv;
    return rjs_json_from_c(ctx, sys_info_json, "sysInfo");
}

static JSValue js_host_motherboard_json(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val; (void)argc; (void)argv;
    return rjs_json_from_c(ctx, prov_motherboard_json, "motherboard");
}

static JSValue js_host_bios_json(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val; (void)argc; (void)argv;
    return rjs_json_from_c(ctx, prov_bios_json, "bios");
}

static JSValue js_host_ram_json(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val; (void)argc; (void)argv;
    return rjs_json_from_c(ctx, prov_ram_json, "ram");
}

static JSValue js_host_gpu_names_json(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val; (void)argc; (void)argv;
    return rjs_json_from_c(ctx, prov_gpu_names_json, "gpuNames");
}

// ---------------------------------------------------------------- serial bridge

// __bloodrgb_serial_ports() -> JS array of COM port names ([] when enumeration fails).
static JSValue js_host_serial_ports(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val; (void)argc; (void)argv;
    JSValue v = rjs_json_from_c(ctx, serial_list_json, "serialPorts");
    if (!JS_IsArray(v)) {
        JS_FreeValue(ctx, v);
        return JS_NewArray(ctx);
    }
    return v;
}

// __bloodrgb_serial_info(port?) -> device info object from serial_port_info_json, or undefined.
static JSValue js_host_serial_info(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    RjsHost *h = (RjsHost *)JS_GetContextOpaque(ctx);
    char port[64];
    port[0] = 0;
    if (argc > 0 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        const char *s = JS_ToCString(ctx, argv[0]);
        if (s) {
            snprintf(port, sizeof port, "%s", s);
            JS_FreeCString(ctx, s);
        }
    }
    if (!port[0] && h) snprintf(port, sizeof port, "%s", h->serial_port);
    if (!port[0]) return JS_UNDEFINED;
    char buf[1024];
    int32_t n = serial_port_info_json(port, buf, (int32_t)sizeof buf);
    if (n > 0) {
        JSValue v = JS_ParseJSON(ctx, buf, (size_t)n, "serialInfo");
        if (!JS_IsException(v)) return v;
        JS_FreeValue(ctx, JS_GetException(ctx));
    }
    return JS_UNDEFINED;
}

// __bloodrgb_serial_open(port, baud, dataBits, stopBitsCode, parityCode) -> 1 open, 0 failed.
// Closes any previously open handle first. The open port name is kept for __bloodrgb_serial_info().
static JSValue js_host_serial_open(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    RjsHost *h = (RjsHost *)JS_GetContextOpaque(ctx);
    if (!h) return JS_NewInt32(ctx, 0);
    int32_t baud = 115200, data_bits = 8, stop_bits = 0, parity = 0;
    if (argc > 1) JS_ToInt32(ctx, &baud, argv[1]);
    if (argc > 2) JS_ToInt32(ctx, &data_bits, argv[2]);
    if (argc > 3) JS_ToInt32(ctx, &stop_bits, argv[3]);
    if (argc > 4) JS_ToInt32(ctx, &parity, argv[4]);
    const char *port = NULL;
    if (argc > 0) port = JS_ToCString(ctx, argv[0]);
    int ok = 0;
    if (port && port[0]) {
        if (h->serial_handle) {
            serial_close(h->serial_handle);
            h->serial_handle = 0;
            h->serial_port[0] = 0;
        }
        int64_t hh = serial_open_ex(port, baud, data_bits, stop_bits, parity);
        if (hh != 0) {
            h->serial_handle = hh;
            snprintf(h->serial_port, sizeof h->serial_port, "%s", port);
            ok = 1;
        }
    }
    if (port) JS_FreeCString(ctx, port);
    return JS_NewInt32(ctx, ok);
}

// __bloodrgb_serial_disconnect() -> 1 (closes the open handle, if any).
static JSValue js_host_serial_disconnect(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val; (void)argc; (void)argv;
    RjsHost *h = (RjsHost *)JS_GetContextOpaque(ctx);
    if (h && h->serial_handle) {
        serial_close(h->serial_handle);
        h->serial_handle = 0;
    }
    if (h) h->serial_port[0] = 0;
    return JS_NewInt32(ctx, 1);
}

// __bloodrgb_serial_connected() -> 1 when a port handle is open, else 0.
static JSValue js_host_serial_connected(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val; (void)argc; (void)argv;
    RjsHost *h = (RjsHost *)JS_GetContextOpaque(ctx);
    return JS_NewInt32(ctx, (h && h->serial_handle) ? 1 : 0);
}

// __bloodrgb_serial_write(bytesArray) -> bytes written, negative on error.
static JSValue js_host_serial_write(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    RjsHost *h = (RjsHost *)JS_GetContextOpaque(ctx);
    if (!h || !h->serial_handle || argc < 1) return JS_NewInt32(ctx, -1);
    uint8_t buf[8192];
    memset(buf, 0, sizeof buf);
    int32_t n = js_bytes_into(ctx, argv[0], buf, 8192);
    int32_t rc = serial_write(h->serial_handle, buf, (size_t)n);
    return JS_NewInt32(ctx, rc);
}

// __bloodrgb_serial_read(length) -> JS array of the bytes actually read ([] when none or closed).
// Waits at most 100 ms for data.
static JSValue js_host_serial_read(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    RjsHost *h = (RjsHost *)JS_GetContextOpaque(ctx);
    int32_t len = 64;
    if (argc > 0) JS_ToInt32(ctx, &len, argv[0]);
    if (len <= 0) return JS_NewArray(ctx);
    if (len > 8192) len = 8192;
    if (!h || !h->serial_handle) return JS_NewArray(ctx);
    uint8_t buf[8192];
    memset(buf, 0, sizeof buf);
    int32_t got = serial_read(h->serial_handle, buf, (size_t)len, 100);
    if (got < 0) got = 0;
    if (got > len) got = len;
    return js_array_of_len(ctx, buf, got);
}

// ---------------------------------------------------------------- rawusb bridge

// __bloodrgb_rawusb_control(type, request, value, index, data, len, timeout)
// -> JS array of the bytes read for IN requests (type & 0x80), [] for OUT,
// when unbound, or on error. `len` defaults to the data array length and is
// capped at 8192 bytes; `timeout` defaults to 1000 ms.
static JSValue js_host_rawusb_control(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    RjsHost *h = (RjsHost *)JS_GetContextOpaque(ctx);
    if (!h || !h->rawusb) return JS_NewArray(ctx);
    int32_t type = 0, request = 0, value = 0, index = 0, len = 0, timeout = 1000;
    if (argc > 0) JS_ToInt32(ctx, &type, argv[0]);
    if (argc > 1) JS_ToInt32(ctx, &request, argv[1]);
    if (argc > 2) JS_ToInt32(ctx, &value, argv[2]);
    if (argc > 3) JS_ToInt32(ctx, &index, argv[3]);
    if (argc > 6 && !JS_IsUndefined(argv[6]) && !JS_IsNull(argv[6])) JS_ToInt32(ctx, &timeout, argv[6]);
    uint8_t buf[8192];
    memset(buf, 0, sizeof buf);
    int32_t data_len = (argc > 4) ? js_array_len(ctx, argv[4]) : 0;
    if (data_len > 8192) data_len = 8192;
    if (argc > 5 && !JS_IsUndefined(argv[5]) && !JS_IsNull(argv[5])) {
        JS_ToInt32(ctx, &len, argv[5]);
    } else {
        len = data_len;
    }
    if (len <= 0) len = data_len;
    if (len < 0) len = 0;
    if (len > 8192) len = 8192;
    if (argc > 4) js_bytes_into(ctx, argv[4], buf, len);
    if ((type & 0x80) != 0) {
        uint8_t out[8192];
        memset(out, 0, sizeof out);
        int32_t got = rusb_control_transfer(h->rawusb, type, request, value, index, buf, len, timeout, out, 8192);
        if (got < 0) got = 0;
        if (got > len) got = len;
        return js_array_of_len(ctx, out, got);
    }
    int32_t rc = rusb_control_transfer(h->rawusb, type, request, value, index, buf, len, timeout, NULL, 0);
    (void)rc;
    return JS_NewArray(ctx);
}

// __bloodrgb_rawusb_bulk(endpoint, data, len, timeout) -> JS array of the
// bytes read for IN endpoints (0x80 set), [] for OUT endpoints, when unbound,
// or on error. `len` defaults to the data array length; transfers are capped
// at 8192 bytes; `timeout` defaults to 1000 ms.
static JSValue js_host_rawusb_bulk(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    RjsHost *h = (RjsHost *)JS_GetContextOpaque(ctx);
    if (!h || !h->rawusb) return JS_NewArray(ctx);
    int32_t endpoint = 0, len = 0, timeout = 1000;
    if (argc > 0) JS_ToInt32(ctx, &endpoint, argv[0]);
    if (argc > 3 && !JS_IsUndefined(argv[3]) && !JS_IsNull(argv[3])) JS_ToInt32(ctx, &timeout, argv[3]);
    uint8_t buf[8192];
    memset(buf, 0, sizeof buf);
    int32_t data_len = (argc > 1) ? js_array_len(ctx, argv[1]) : 0;
    if (data_len > 8192) data_len = 8192;
    if (argc > 2 && !JS_IsUndefined(argv[2]) && !JS_IsNull(argv[2])) {
        JS_ToInt32(ctx, &len, argv[2]);
    } else {
        len = data_len;
    }
    if (len <= 0) len = data_len;
    if (len < 0) len = 0;
    if (len > 8192) len = 8192;
    if ((endpoint & 0x80) != 0) {
        uint8_t out[8192];
        memset(out, 0, sizeof out);
        int32_t got = rusb_bulk_transfer(h->rawusb, endpoint, buf, len, timeout, out, 8192);
        if (got < 0) got = 0;
        if (got > len) got = len;
        return js_array_of_len(ctx, out, got);
    }
    if (argc > 1) js_bytes_into(ctx, argv[1], buf, len);
    int32_t rc = rusb_bulk_transfer(h->rawusb, endpoint, buf, len, timeout, NULL, 0);
    (void)rc;
    return JS_NewArray(ctx);
}

static JSValue js_host_motherboard_name(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val; (void)argc; (void)argv;
    char buf[1024];
    int32_t n = prov_motherboard_json(buf, sizeof buf);
    if (n > 0) {
        JSValue v = JS_ParseJSON(ctx, buf, (size_t)n, "motherboard");
        if (!JS_IsException(v)) {
            JSValue prod = JS_GetPropertyStr(ctx, v, "product");
            JS_FreeValue(ctx, v);
            return prod;
        }
        JS_FreeValue(ctx, JS_GetException(ctx));
    }
    return JS_NewString(ctx, "");
}

static JSValue js_host_battery_level(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    RjsHost *h = (RjsHost *)JS_GetContextOpaque(ctx);
    int32_t v = 0;
    if (argc > 0 && JS_ToInt32(ctx, &v, argv[0]) == 0 && h) h->battery_level = v;
    return JS_UNDEFINED;
}

static JSValue js_host_battery_state(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    RjsHost *h = (RjsHost *)JS_GetContextOpaque(ctx);
    int32_t v = 0;
    if (argc > 0 && JS_ToInt32(ctx, &v, argv[0]) == 0 && h) h->battery_state = v;
    return JS_UNDEFINED;
}

static JSValue js_host_hid_info(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val; (void)argc; (void)argv;
    RjsHost *h = (RjsHost *)JS_GetContextOpaque(ctx);
    char buf[256];
    if (h && h->hid) {
        int32_t n = hid_caps_json(h->hid, buf, (int32_t)sizeof buf);
        if (n > 0) {
            JSValue v = JS_ParseJSON(ctx, buf, (size_t)n, "hidInfo");
            if (!JS_IsException(v)) return v;
            JS_FreeValue(ctx, JS_GetException(ctx));
        }
    }
    const char *dflt = "{\"featureLength\":64,\"readLength\":64,\"writeLength\":64}";
    return JS_ParseJSON(ctx, dflt, strlen(dflt), "hidInfo");
}

static JSValue js_host_hid_endpoints(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val; (void)argc; (void)argv;
    RjsHost *h = (RjsHost *)JS_GetContextOpaque(ctx);
    JSValue list = JS_NewArray(ctx);
    for (int32_t i = 0; h && i < h->ep_n; i++) {
        JSValue e = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, e, "interface", JS_NewInt32(ctx, h->eps[i].interface_no));
        JS_SetPropertyStr(ctx, e, "usage", JS_NewInt32(ctx, h->eps[i].usage));
        JS_SetPropertyStr(ctx, e, "usage_page", JS_NewInt32(ctx, h->eps[i].usage_page));
        JS_SetPropertyStr(ctx, e, "collection", JS_NewInt32(ctx, h->eps[i].collection));
        JS_SetPropertyUint32(ctx, list, (uint32_t)i, e);
    }
    return list;
}

// The product name of the connected device; "" when simulated.
static JSValue js_host_product(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val; (void)argc; (void)argv;
    RjsHost *h = (RjsHost *)JS_GetContextOpaque(ctx);
    char name[512] = "";
    if (h && h->hid) hid_product(h->hid, name, sizeof name);
    return JS_NewString(ctx, name);
}

int64_t rjs_new(void) {
    RjsHost *h = (RjsHost *)calloc(1, sizeof(RjsHost));
    if (!h) return 0;
    h->rt = JS_NewRuntime();
    if (!h->rt) {
        free(h);
        return 0;
    }
    h->ctx = JS_NewContext(h->rt);
    if (!h->ctx) {
        JS_FreeRuntime(h->rt);
        free(h);
        return 0;
    }
    JS_SetContextOpaque(h->ctx, h);
    h->battery_level = -1;
    h->battery_state = -1;
    h->ns = JS_UNDEFINED;
    JS_SetModuleLoaderFunc(h->rt, NULL, rjs_module_loader, h);
    rjs_register_builtin_modules(h);

    JSValue g = JS_GetGlobalObject(h->ctx);
    JSValue dev = JS_NewObject(h->ctx);
#define ADDFN(name, fn, len) JS_SetPropertyStr(h->ctx, dev, name, JS_NewCFunction(h->ctx, fn, name, len))
    ADDFN("color", js_device_color, 2);
    ADDFN("write", js_device_write, 2);
    ADDFN("send_report", js_device_send_report, 2);
    ADDFN("read", js_device_read, 3);
    ADDFN("get_report", js_device_get_report, 2);
    ADDFN("pause", js_device_pause, 1);
    ADDFN("set_endpoint", js_device_set_endpoint, 3);
    ADDFN("getLastReadSize", js_device_get_last_read_size, 0);
    ADDFN("productId", js_device_product_id, 0);
    ADDFN("vendorId", js_device_vendor_id, 0);
    ADDFN("createColorArray", js_device_create_color_array, 4);
    ADDFN("clearReadBuffer", js_device_clear_read_buffer, 0);
    ADDFN("__canvasSize", js_device_canvas_size, 0);
#undef ADDFN
    JS_SetPropertyStr(h->ctx, g, "device", dev);
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_http", JS_NewCFunction(h->ctx, js_host_http, "__bloodrgb_http", 5));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_udp", JS_NewCFunction(h->ctx, js_host_udp, "__bloodrgb_udp", 3));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_hid_info", JS_NewCFunction(h->ctx, js_host_hid_info, "__bloodrgb_hid_info", 0));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_hid_endpoints", JS_NewCFunction(h->ctx, js_host_hid_endpoints, "__bloodrgb_hid_endpoints", 0));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_battery_level", JS_NewCFunction(h->ctx, js_host_battery_level, "__bloodrgb_battery_level", 1));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_battery_state", JS_NewCFunction(h->ctx, js_host_battery_state, "__bloodrgb_battery_state", 1));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_motherboard_name", JS_NewCFunction(h->ctx, js_host_motherboard_name, "__bloodrgb_motherboard_name", 0));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_sys_info", JS_NewCFunction(h->ctx, js_host_sys_info, "__bloodrgb_sys_info", 0));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_motherboard", JS_NewCFunction(h->ctx, js_host_motherboard_json, "__bloodrgb_motherboard", 0));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_bios", JS_NewCFunction(h->ctx, js_host_bios_json, "__bloodrgb_bios", 0));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_ram", JS_NewCFunction(h->ctx, js_host_ram_json, "__bloodrgb_ram", 0));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_gpu_names", JS_NewCFunction(h->ctx, js_host_gpu_names_json, "__bloodrgb_gpu_names", 0));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_product", JS_NewCFunction(h->ctx, js_host_product, "__bloodrgb_product", 0));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_size", JS_NewCFunction(h->ctx, js_bloodrgb_size, "__bloodrgb_size", 2));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_image", JS_NewCFunction(h->ctx, js_host_image, "__bloodrgb_image", 11));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_flat_image", JS_NewCFunction(h->ctx, js_host_flat_image, "__bloodrgb_flat_image", 4));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_serial_ports", JS_NewCFunction(h->ctx, js_host_serial_ports, "__bloodrgb_serial_ports", 0));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_serial_info", JS_NewCFunction(h->ctx, js_host_serial_info, "__bloodrgb_serial_info", 1));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_serial_open", JS_NewCFunction(h->ctx, js_host_serial_open, "__bloodrgb_serial_open", 5));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_serial_disconnect", JS_NewCFunction(h->ctx, js_host_serial_disconnect, "__bloodrgb_serial_disconnect", 0));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_serial_connected", JS_NewCFunction(h->ctx, js_host_serial_connected, "__bloodrgb_serial_connected", 0));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_serial_write", JS_NewCFunction(h->ctx, js_host_serial_write, "__bloodrgb_serial_write", 1));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_serial_read", JS_NewCFunction(h->ctx, js_host_serial_read, "__bloodrgb_serial_read", 1));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_rawusb_control", JS_NewCFunction(h->ctx, js_host_rawusb_control, "__bloodrgb_rawusb_control", 7));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_rawusb_bulk", JS_NewCFunction(h->ctx, js_host_rawusb_bulk, "__bloodrgb_rawusb_bulk", 4));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_bus_identity", JS_NewCFunction(h->ctx, js_host_bus_identity, "__bloodrgb_bus_identity", 0));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_bus_available", JS_NewCFunction(h->ctx, js_host_bus_available, "__bloodrgb_bus_available", 0));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_bus_kind", JS_NewCFunction(h->ctx, js_host_bus_kind, "__bloodrgb_bus_kind", 0));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_bus_port", JS_NewCFunction(h->ctx, js_host_bus_port, "__bloodrgb_bus_port", 0));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_bus_set_port", JS_NewCFunction(h->ctx, js_host_bus_set_port, "__bloodrgb_bus_set_port", 1));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_bus_read_byte", JS_NewCFunction(h->ctx, js_host_bus_read_byte, "__bloodrgb_bus_read_byte", 2));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_bus_write_byte", JS_NewCFunction(h->ctx, js_host_bus_write_byte, "__bloodrgb_bus_write_byte", 3));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_bus_read_word", JS_NewCFunction(h->ctx, js_host_bus_read_word, "__bloodrgb_bus_read_word", 2));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_bus_write_word", JS_NewCFunction(h->ctx, js_host_bus_write_word, "__bloodrgb_bus_write_word", 3));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_bus_write_quick", JS_NewCFunction(h->ctx, js_host_bus_write_quick, "__bloodrgb_bus_write_quick", 1));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_bus_read_byte_noreg", JS_NewCFunction(h->ctx, js_host_bus_read_byte_noreg, "__bloodrgb_bus_read_byte_noreg", 1));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_bus_read_block", JS_NewCFunction(h->ctx, js_host_bus_read_block, "__bloodrgb_bus_read_block", 3));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_bus_read_block_noreg", JS_NewCFunction(h->ctx, js_host_bus_read_block_noreg, "__bloodrgb_bus_read_block_noreg", 2));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_bus_write_block", JS_NewCFunction(h->ctx, js_host_bus_write_block, "__bloodrgb_bus_write_block", 3));
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_bus_write_block_noreg", JS_NewCFunction(h->ctx, js_host_bus_write_block_noreg, "__bloodrgb_bus_write_block_noreg", 2));
    JS_FreeValue(h->ctx, g);

    JSValue bv = JS_Eval(h->ctx, BOOTSTRAP_JS, strlen(BOOTSTRAP_JS), "<bootstrap>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(bv)) capture_exception(h);
    JS_FreeValue(h->ctx, bv);
    JSValue bsv = JS_Eval(h->ctx, BUS_SHIM_JS, strlen(BUS_SHIM_JS), "<bus-shim>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(bsv)) capture_exception(h);
    JS_FreeValue(h->ctx, bsv);
    rjs_init_module_registry(h);
    return (int64_t)(intptr_t)h;
}

void rjs_free(int64_t hh) {
    if (!hh) return;
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    if (h->worker) {
        rjs_sync(h);
        InterlockedExchange(&h->quit, 1);
        SetEvent(h->kick);
        WaitForSingleObject(h->worker, INFINITE);
        CloseHandle(h->worker);
    }
    if (h->kick) CloseHandle(h->kick);
    if (h->idle) CloseHandle(h->idle);
    rjs_hid_close(h);
    if (h->serial_handle) {
        serial_close(h->serial_handle);
        h->serial_handle = 0;
    }
    if (h->rawusb) {
        rusb_close(h->rawusb);
        h->rawusb = 0;
    }
    // This may be another thread than the one that made it.
    if (h->rt) JS_UpdateStackTop(h->rt);
    if (h->ctx) {
        if (h->has_ns) JS_FreeValue(h->ctx, h->ns);
        JS_FreeContext(h->ctx);
    }
    if (h->rt) JS_FreeRuntime(h->rt);
    free(h->canvas);
    free(h->screen);
    free(h);
}

int32_t rjs_error(int64_t hh, char *out, int32_t cap) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    if (!h || !out || cap <= 0) return -1;
    size_t n = strlen(h->err);
    if ((int32_t)n + 1 > cap) n = (size_t)(cap - 1);
    memcpy(out, h->err, n);
    out[n] = 0;
    return (int32_t)n;
}

int32_t rjs_load(int64_t hh, const char *filename, const char *source, size_t len) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    if (!h || !source) return -1;
    set_err(h, "");
    if (h->has_ns) {
        JS_FreeValue(h->ctx, h->ns);
        h->has_ns = 0;
        h->ns = JS_UNDEFINED;
    }
    JSValue v = JS_Eval(h->ctx, source, len, filename ? filename : "<plugin>",
                        JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(v)) {
        capture_exception(h);
        return -1;
    }
    JSModuleDef *m = (JSModuleDef *)JS_VALUE_GET_PTR(v);
    JSValue r = JS_EvalFunction(h->ctx, v);
    if (JS_IsException(r)) {
        capture_exception(h);
        return -2;
    }
    JS_FreeValue(h->ctx, r);
    JSValue ns = JS_GetModuleNamespace(h->ctx, m);
    if (JS_IsException(ns)) {
        capture_exception(h);
        return -3;
    }
    h->ns = ns;
    h->has_ns = 1;
    JSValue g = JS_GetGlobalObject(h->ctx);
    JS_SetPropertyStr(h->ctx, g, "__resign_exports", JS_DupValue(h->ctx, ns));
    JS_FreeValue(h->ctx, g);
    return 0;
}

static int32_t copy_js_string(RjsHost *h, JSValue val, char *out, int32_t cap) {
    const char *s = JS_ToCString(h->ctx, val);
    if (!s) return -1;
    size_t n = strlen(s);
    int32_t rc;
    if ((int32_t)n + 1 > cap) {
        rc = -(int32_t)(n + 1);
    } else {
        memcpy(out, s, n + 1);
        rc = (int32_t)n;
    }
    JS_FreeCString(h->ctx, s);
    return rc;
}

int32_t rjs_describe(int64_t hh, char *out, int32_t cap) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    if (!h || !out || cap <= 0) return -1;
    if (!h->has_ns) {
        set_err(h, "no plugin loaded");
        return -1;
    }
    set_err(h, "");
    JSValue v = JS_Eval(h->ctx, DESCRIBE_JS, strlen(DESCRIBE_JS), "<describe>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(v)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, v);
        return -1;
    }
    int32_t rc = copy_js_string(h, v, out, cap);
    JS_FreeValue(h->ctx, v);
    return rc;
}

static int32_t rjs_call_now(RjsHost *h, const char *fn, char *out, int32_t cap) {
    if (!h->has_ns) {
        set_err(h, "no plugin loaded");
        return -1;
    }
    set_err(h, "");
    JSValue f = JS_GetPropertyStr(h->ctx, h->ns, fn);
    if (JS_IsException(f)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, f);
        return -2;
    }
    if (!JS_IsFunction(h->ctx, f)) {
        JS_FreeValue(h->ctx, f);
        set_err(h, "export is not a function");
        return -3;
    }
    JSValue res = JS_Call(h->ctx, f, h->ns, 0, NULL);
    JS_FreeValue(h->ctx, f);
    if (JS_IsException(res)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, res);
        return -4;
    }
    JSValue json = JS_JSONStringify(h->ctx, res, JS_UNDEFINED, JS_UNDEFINED);
    JS_FreeValue(h->ctx, res);
    if (JS_IsException(json)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, json);
        return -5;
    }
    int32_t rc = copy_js_string(h, json, out, cap);
    JS_FreeValue(h->ctx, json);
    return rc;
}

int32_t rjs_call(int64_t hh, const char *fn, char *out, int32_t cap) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    if (!h || !fn || !out || cap <= 0) return -1;
    rjs_sync(h);
    return rjs_call_now(h, fn, out, cap);
}

// GPU plugins share one NVAPI port, so their background calls take turns.
static SRWLOCK g_gpu_turn = SRWLOCK_INIT;
// Memory sticks share one SMBus. A plugin's whole call takes its turn, so what it writes
// in several steps is not mixed with another stick's.
static SRWLOCK g_smbus_turn = SRWLOCK_INIT;

static DWORD WINAPI rjs_worker(LPVOID arg) {
    RjsHost *h = (RjsHost *)arg;
    char out[4096];
    for (;;) {
        WaitForSingleObject(h->kick, INFINITE);
        if (h->quit) return 0;
        JS_UpdateStackTop(h->rt);
        SRWLOCK *turn = h->gpu_bus ? &g_gpu_turn : h->smbus ? &g_smbus_turn : NULL;
        if (turn) AcquireSRWLockExclusive(turn);
        rjs_call_now(h, h->start_fn, out, sizeof out);
        if (turn) ReleaseSRWLockExclusive(turn);
        SetEvent(h->idle);
    }
}

// Calls the plugin's `fn` on the host's own thread and returns at once: 1 when started,
// 0 while the previous call is still running. Without a thread it is called here.
int32_t rjs_start(int64_t hh, const char *fn) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    if (!h || !fn || strlen(fn) >= sizeof h->start_fn) return -1;
    if (!h->worker) {
        if (!h->kick) h->kick = CreateEventW(NULL, FALSE, FALSE, NULL);
        if (!h->idle) h->idle = CreateEventW(NULL, TRUE, TRUE, NULL);
        // Like the main thread, room for QuickJS's own 1 MiB limit and the C below it.
        if (h->kick && h->idle)
            h->worker = CreateThread(NULL, 8u << 20, rjs_worker, h, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
        if (!h->worker) {
            char out[4096];
            rjs_call_now(h, fn, out, sizeof out);
            return 1;
        }
    }
    if (WaitForSingleObject(h->idle, 0) != WAIT_OBJECT_0) return 0;
    snprintf(h->start_fn, sizeof h->start_fn, "%s", fn);
    ResetEvent(h->idle);
    SetEvent(h->kick);
    return 1;
}

// 1 while a background call is running.
int32_t rjs_busy(int64_t hh) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    return h && h->worker && WaitForSingleObject(h->idle, 0) != WAIT_OBJECT_0;
}

// Waits for the background call, if any.
void rjs_wait(int64_t hh) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    if (h) rjs_sync(h);
}

// rjs_scan_bus_json(h, out, cap): calls the loaded plugin's exported
// `Scan(bus)` with the global `bus` object (undefined when absent) and copies
// JSON.stringify(result) into out. Return contract: byte length of the JSON
// text (>= 0); -(needed bytes incl. NUL) when out is too small; -1 invalid
// h/out/no plugin loaded; -2 no Scan export or it is not a function; -3 Scan
// threw (message captured in h->err); -4 the result could not be serialized.
// A Scan returning undefined writes "[]" (2 bytes).
int32_t rjs_scan_bus_json(int64_t hh, char *out, int32_t cap) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    if (!h || !out || cap <= 0) return -1;
    out[0] = 0;
    if (!h->has_ns) {
        set_err(h, "no plugin loaded");
        return -1;
    }
    set_err(h, "");
    JSValue f = JS_GetPropertyStr(h->ctx, h->ns, "Scan");
    if (JS_IsException(f)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, f);
        return -1;
    }
    if (!JS_IsFunction(h->ctx, f)) {
        JS_FreeValue(h->ctx, f);
        set_err(h, "no Scan export");
        return -2;
    }
    JSValue g = JS_GetGlobalObject(h->ctx);
    JSValue bus = JS_GetPropertyStr(h->ctx, g, "bus");
    JS_FreeValue(h->ctx, g);
    if (JS_IsException(bus)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, bus);
        JS_FreeValue(h->ctx, f);
        return -1;
    }
    JSValue args[1] = { bus };
    JSValue res = JS_Call(h->ctx, f, h->ns, 1, args);
    JS_FreeValue(h->ctx, bus);
    JS_FreeValue(h->ctx, f);
    if (JS_IsException(res)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, res);
        return -3;
    }
    JSValue json = JS_JSONStringify(h->ctx, res, JS_UNDEFINED, JS_UNDEFINED);
    JS_FreeValue(h->ctx, res);
    if (JS_IsException(json)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, json);
        return -4;
    }
    if (JS_IsUndefined(json)) {
        JS_FreeValue(h->ctx, json);
        if (cap < 3) return -3;
        out[0] = '[';
        out[1] = ']';
        out[2] = 0;
        return 2;
    }
    int32_t rc = copy_js_string(h, json, out, cap);
    JS_FreeValue(h->ctx, json);
    return rc;
}

// rjs_bus_bind(h, addr): invokes globalThis.__bloodrgb_bus_bind(addr) in the
// host context. addr > 0 binds the JS bus to that 7-bit SMBus address
// (GetAddress() returns addr, Type() returns "Fixed"); addr <= 0 unbinds
// (GetAddress() 0, Type() "Free"). Returns 0 on success, -1 invalid h,
// -2 the bridge is not installed, -3 the bridge threw (h->err set).
int32_t rjs_bus_bind(int64_t hh, int32_t addr) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    if (!h) return -1;
    set_err(h, "");
    JSValue g = JS_GetGlobalObject(h->ctx);
    JSValue f = JS_GetPropertyStr(h->ctx, g, "__bloodrgb_bus_bind");
    JS_FreeValue(h->ctx, g);
    if (JS_IsException(f)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, f);
        return -1;
    }
    if (!JS_IsFunction(h->ctx, f)) {
        JS_FreeValue(h->ctx, f);
        set_err(h, "__bloodrgb_bus_bind is not installed");
        return -2;
    }
    JSValue arg = JS_NewInt32(h->ctx, addr);
    JSValue res = JS_Call(h->ctx, f, JS_UNDEFINED, 1, &arg);
    JS_FreeValue(h->ctx, arg);
    JS_FreeValue(h->ctx, f);
    if (JS_IsException(res)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, res);
        return -3;
    }
    JS_FreeValue(h->ctx, res);
    h->smbus = 1;
    return 0;
}

// rjs_bus_set_gpu(h, gpu_index, port_id): switches the host's JS `bus` global
// into an NVIDIA GPU FreeAddressBus (NvidiaI2CBus) mode. gpu_index < 0 clears
// GPU mode (back to the PawnIO system bus). port_id >= 0 selects that portId
// with bIsPortIdSet = 1; -1 selects the default port 1/1;
// -2 leaves the port unset (0/0). Identity/PCI ids are read from NVAPI and
// every bus transaction is routed to the GPU communication port through the
// private NvAPI_I2CReadEx/WriteEx transport. Returns 0 on success, a negative
// NVAPI/local status when the GPU is unavailable/out of range, -1 invalid h,
// -9001 invalid port_id.
int32_t rjs_bus_set_gpu(int64_t hh, int32_t gpu_index, int32_t port_id) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    if (!h) return -1;
    set_err(h, "");
    if (gpu_index < 0) {
        h->gpu_bus = 0;
        h->gpu_index = -1;
        h->gpu_port = 1;
        h->gpu_port_set = 1;
        h->gpu_vendor = 0;
        h->gpu_device = 0;
        h->gpu_sub_vendor = 0;
        h->gpu_sub_device = 0;
        h->gpu_bus_id = 0;
        h->gpu_name[0] = 0;
        return 0;
    }
    if (port_id < -2 || port_id > 255) return -9001;
    uint32_t v = 0, d = 0, sv = 0, sd = 0, bid = 0;
    char name[64];
    name[0] = 0;
    int32_t st = nvbus_gpu_identity(gpu_index, &v, &d, &sv, &sd, &bid, name, (int32_t)sizeof name);
    if (st != 0) return st;
    h->gpu_bus = 1;
    h->gpu_index = gpu_index;
    h->gpu_vendor = v;
    h->gpu_device = d;
    h->gpu_sub_vendor = sv;
    h->gpu_sub_device = sd;
    h->gpu_bus_id = bid;
    memcpy(h->gpu_name, name, sizeof h->gpu_name);
    h->gpu_name[sizeof h->gpu_name - 1] = 0;
    if (port_id >= 0) {
        h->gpu_port = port_id;
        h->gpu_port_set = 1;
    } else if (port_id == -1) {
        h->gpu_port = 1;
        h->gpu_port_set = 1;
    } else {
        h->gpu_port = 0;
        h->gpu_port_set = 0;
    }
    return 0;
}

// rjs_bus_state_json(h, out, cap): copies the JSON string returned by
// globalThis.__bloodrgb_bus_state(): {bound,address,kind,available,lockDepth,
// calls,logs}. Byte length, -(needed) on a small buffer, negative on error
// (invalid h/out, bridge missing/threw).
int32_t rjs_bus_state_json(int64_t hh, char *out, int32_t cap) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    if (!h || !out || cap <= 0) return -1;
    out[0] = 0;
    set_err(h, "");
    JSValue g = JS_GetGlobalObject(h->ctx);
    JSValue f = JS_GetPropertyStr(h->ctx, g, "__bloodrgb_bus_state");
    JS_FreeValue(h->ctx, g);
    if (JS_IsException(f)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, f);
        return -1;
    }
    if (!JS_IsFunction(h->ctx, f)) {
        JS_FreeValue(h->ctx, f);
        set_err(h, "__bloodrgb_bus_state is not installed");
        return -1;
    }
    JSValue res = JS_Call(h->ctx, f, JS_UNDEFINED, 0, NULL);
    JS_FreeValue(h->ctx, f);
    if (JS_IsException(res)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, res);
        return -2;
    }
    int32_t rc = copy_js_string(h, res, out, cap);
    JS_FreeValue(h->ctx, res);
    return rc;
}

// ---------------------------------------------------------------- serial matching test hooks

// Reads a plugin export value, calling it when it is a function. A missing
// export or a thrown exception is reported as undefined (no filter).
static JSValue rjs_plugin_export_value(RjsHost *h, const char *name) {
    if (!h || !h->has_ns || !name) return JS_UNDEFINED;
    JSValue f = JS_GetPropertyStr(h->ctx, h->ns, name);
    if (JS_IsException(f)) {
        JS_FreeValue(h->ctx, JS_GetException(h->ctx));
        return JS_UNDEFINED;
    }
    if (JS_IsUndefined(f) || JS_IsNull(f)) {
        JS_FreeValue(h->ctx, f);
        return JS_UNDEFINED;
    }
    if (!JS_IsFunction(h->ctx, f)) return f;
    JSValue res = JS_Call(h->ctx, f, JS_UNDEFINED, 0, NULL);
    JS_FreeValue(h->ctx, f);
    if (JS_IsException(res)) {
        JS_FreeValue(h->ctx, JS_GetException(h->ctx));
        return JS_UNDEFINED;
    }
    return res;
}

// Calls globalThis.__bloodrgb_serial_pick(ports, VendorId(), ProductId()) in
// the host context and copies the chosen port name into out.
static int32_t rjs_serial_pick_call(RjsHost *h, JSValueConst ports, char *out, int32_t cap) {
    JSValue g = JS_GetGlobalObject(h->ctx);
    JSValue pick = JS_GetPropertyStr(h->ctx, g, "__bloodrgb_serial_pick");
    JS_FreeValue(h->ctx, g);
    if (JS_IsException(pick)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, pick);
        return -1;
    }
    if (!JS_IsFunction(h->ctx, pick)) {
        JS_FreeValue(h->ctx, pick);
        set_err(h, "__bloodrgb_serial_pick is not installed");
        return -1;
    }
    JSValue vid = rjs_plugin_export_value(h, "VendorId");
    JSValue pid = rjs_plugin_export_value(h, "ProductId");
    JSValue args[3] = { ports, vid, pid };
    JSValue res = JS_Call(h->ctx, pick, JS_UNDEFINED, 3, args);
    JS_FreeValue(h->ctx, vid);
    JS_FreeValue(h->ctx, pid);
    JS_FreeValue(h->ctx, pick);
    if (JS_IsException(res)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, res);
        return -2;
    }
    int32_t rc = copy_js_string(h, res, out, cap);
    JS_FreeValue(h->ctx, res);
    return rc;
}

// rjs_serial_choose(h, ports_json, out, cap): runs the @SignalRGB/serial
// VID/PID picker against a synthetic JSON array of port-info objects
// ({portName, vendorId, productId}) using the loaded plugin's exported
// VendorId()/ProductId(). Returns the chosen port name length (0 = "" when no
// ports), negative when h is invalid / no plugin / JSON is not an array; the
// chosen name is written NUL-terminated into out. Same picker as connect().
int32_t rjs_serial_choose(int64_t hh, const char *ports_json, char *out, int32_t cap) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    if (!h || !out || cap <= 0) return -1;
    out[0] = 0;
    if (!h->has_ns) {
        set_err(h, "no plugin loaded");
        return -1;
    }
    set_err(h, "");
    if (!ports_json || !ports_json[0]) {
        set_err(h, "ports JSON is empty");
        return -2;
    }
    JSValue ports = JS_ParseJSON(h->ctx, ports_json, strlen(ports_json), "serialPorts");
    if (JS_IsException(ports)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, ports);
        return -2;
    }
    if (!JS_IsArray(ports)) {
        JS_FreeValue(h->ctx, ports);
        set_err(h, "ports JSON is not an array");
        return -3;
    }
    int32_t rc = rjs_serial_pick_call(h, ports, out, cap);
    JS_FreeValue(h->ctx, ports);
    return rc;
}

// rjs_serial_set_ports_json(h, json): test-only override of the port list used
// by the serial shim's availablePorts()/connect()/getDeviceInfo() paths.
// `json` must be a JSON array of port-info objects (or port names); "" / "null"
// clears the override back to the real C enumeration. 0 on success, negative
// on invalid JSON or non-array. Setting [] means "no ports".
int32_t rjs_serial_set_ports_json(int64_t hh, const char *json) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    if (!h) return -1;
    JSValue g = JS_GetGlobalObject(h->ctx);
    if (!json || !json[0] || strcmp(json, "null") == 0) {
        JS_SetPropertyStr(h->ctx, g, "__bloodrgb_serial_ports_override", JS_UNDEFINED);
        JS_FreeValue(h->ctx, g);
        return 0;
    }
    set_err(h, "");
    JSValue v = JS_ParseJSON(h->ctx, json, strlen(json), "serialPortsOverride");
    if (JS_IsException(v)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, v);
        JS_FreeValue(h->ctx, g);
        return -2;
    }
    if (!JS_IsArray(v)) {
        JS_FreeValue(h->ctx, v);
        JS_FreeValue(h->ctx, g);
        set_err(h, "ports override JSON is not an array");
        return -3;
    }
    JS_SetPropertyStr(h->ctx, g, "__bloodrgb_serial_ports_override", v);
    JS_FreeValue(h->ctx, g);
    return 0;
}

// rjs_serial_state_json(h, out, cap): JSON snapshot of the host serial state:
// {"connected","port","requested","picked","override"} (see the shim).
int32_t rjs_serial_state_json(int64_t hh, char *out, int32_t cap) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    if (!h || !out || cap <= 0) return -1;
    set_err(h, "");
    JSValue g = JS_GetGlobalObject(h->ctx);
    JSValue f = JS_GetPropertyStr(h->ctx, g, "__bloodrgb_serial_state");
    JS_FreeValue(h->ctx, g);
    if (JS_IsException(f)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, f);
        return -1;
    }
    if (!JS_IsFunction(h->ctx, f)) {
        JS_FreeValue(h->ctx, f);
        set_err(h, "__bloodrgb_serial_state is not installed");
        return -1;
    }
    JSValue res = JS_Call(h->ctx, f, JS_UNDEFINED, 0, NULL);
    JS_FreeValue(h->ctx, f);
    if (JS_IsException(res)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, res);
        return -2;
    }
    int32_t rc = copy_js_string(h, res, out, cap);
    JS_FreeValue(h->ctx, res);
    return rc;
}

int32_t rjs_validate(int64_t hh, int32_t iface, int32_t usage, int32_t usage_page) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    if (!h || !h->has_ns) return -1;
    set_err(h, "");
    JSValue f = JS_GetPropertyStr(h->ctx, h->ns, "Validate");
    if (JS_IsException(f)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, f);
        return -1;
    }
    if (!JS_IsFunction(h->ctx, f)) {
        JS_FreeValue(h->ctx, f);
        return 1; // no Validate export: accept the endpoint
    }
    JSValue obj = JS_NewObject(h->ctx);
    JS_SetPropertyStr(h->ctx, obj, "interface", JS_NewInt32(h->ctx, iface));
    JS_SetPropertyStr(h->ctx, obj, "usage", JS_NewInt32(h->ctx, usage));
    JS_SetPropertyStr(h->ctx, obj, "usage_page", JS_NewInt32(h->ctx, usage_page));
    JSValue args[1] = {obj};
    JSValue res = JS_Call(h->ctx, f, h->ns, 1, args);
    JS_FreeValue(h->ctx, obj);
    JS_FreeValue(h->ctx, f);
    if (JS_IsException(res)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, res);
        return -1;
    }
    int b = JS_ToBool(h->ctx, res);
    JS_FreeValue(h->ctx, res);
    return b < 0 ? -1 : (b ? 1 : 0);
}

void rjs_set_param(int64_t hh, const char *name, const char *json_literal) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    if (!h || !name || !json_literal) return;
    rjs_sync(h);
    JSValue v = JS_ParseJSON(h->ctx, json_literal, strlen(json_literal), name);
    if (JS_IsException(v)) {
        JSValue e = JS_GetException(h->ctx);
        JS_FreeValue(h->ctx, e);
        return;
    }
    JSValue arg = JS_DupValue(h->ctx, v);
    JSValue g = JS_GetGlobalObject(h->ctx);
    JS_SetPropertyStr(h->ctx, g, name, v);
    JS_FreeValue(h->ctx, g);
    // Live parameter change: call export on<name>Changed(value) if it exists.
    if (h->has_ns) {
        char cb[256];
        snprintf(cb, sizeof cb, "on%sChanged", name);
        JSValue f = JS_GetPropertyStr(h->ctx, h->ns, cb);
        if (JS_IsException(f)) {
            JSValue e = JS_GetException(h->ctx);
            JS_FreeValue(h->ctx, e);
        } else {
            if (JS_IsFunction(h->ctx, f)) {
                JSValue res = JS_Call(h->ctx, f, h->ns, 1, &arg);
                if (JS_IsException(res)) {
                    // Callback failures are ignored by the host; clear the pending exception.
                    JSValue e = JS_GetException(h->ctx);
                    JS_FreeValue(h->ctx, e);
                }
                JS_FreeValue(h->ctx, res);
            }
            JS_FreeValue(h->ctx, f);
        }
    }
    JS_FreeValue(h->ctx, arg);
}

// Gives the plugin's LCD this picture instead of the canvas; w = 0 takes it back.
void rjs_set_screen(int64_t hh, const uint8_t *rgb, size_t len, int32_t w, int32_t hgt) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    if (!h) return;
    rjs_sync(h);
    size_t n = w > 0 && hgt > 0 ? (size_t)w * (size_t)hgt * 3 : 0;
    uint8_t *p = n && rgb && len >= n ? (uint8_t *)malloc(n) : NULL;
    if (n && !p) return;
    if (p) memcpy(p, rgb, n);
    free(h->screen);
    h->screen = p;
    h->sw = w;
    h->sh = hgt;
}

// Width << 16 | height of the picture the plugin asked for last, 0 before it did.
int32_t rjs_screen_size(int64_t hh) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    if (!h) return 0;
    rjs_sync(h);
    return h->want_w << 16 | h->want_h;
}

// Width << 16 | height the plugin gave device.setSize, 0 before it did.
int32_t rjs_device_size(int64_t hh) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    if (!h) return 0;
    rjs_sync(h);
    return h->size_w << 16 | h->size_h;
}

void rjs_set_canvas(int64_t hh, const uint8_t *rgb, size_t len, int32_t w, int32_t hgt) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    if (!h || !rgb || w <= 0 || hgt <= 0) return;
    rjs_sync(h);
    size_t n = (size_t)w * (size_t)hgt * 3;
    if (len < n) return;
    uint8_t *nb = (uint8_t *)malloc(n);
    if (!nb) return;
    memcpy(nb, rgb, n);
    free(h->canvas);
    h->canvas = nb;
    h->cw = w;
    h->ch = hgt;
}

// Binds the host's HID handle (device.write / send_report / read / get_report
// go through h->hid only). Closes any previous HID handle but leaves the
// raw-USB handle untouched: both handles are independent so a hybrid plugin can
// hold a HID write handle and a WinUSB control/bulk handle at once (see
// rjs_bind_both). Returns 0 on success (empty path = simulated HID), negative on
// hid_open failure.
int32_t rjs_bind_device(int64_t hh, const char *path, int32_t vendor_id, int32_t product_id) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    if (!h) return -1;
    h->vendor_id = vendor_id;
    h->product_id = product_id;
    rjs_hid_close(h);
    if (!path || !path[0]) return 0; // simulated device (writes are counted, nothing is sent)
    h->hid = rjs_hid_open(h, path);
    if (!h->hid) {
        set_err(h, "hid_open failed");
        return -2;
    }
    return 0;
}

// Binds the host's raw-USB (WinUSB) handle (device.control_transfer and
// device.bulk_transfer go through h->rawusb only). Closes any previous raw-USB
// handle but leaves the HID handle untouched: the two handles are independent.
// Returns 0 on success, negative on failure (empty path -> -2, WinUSB
// unavailable / device not WinUSB-bound -> -3).
int32_t rjs_bind_rawusb(int64_t hh, const char *path) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    if (!h) return -1;
    if (h->rawusb) {
        rusb_close(h->rawusb);
        h->rawusb = 0;
    }
    if (!path || !path[0]) {
        set_err(h, "rawusb path empty");
        return -2;
    }
    int64_t rh = rusb_open(path);
    if (!rh) {
        set_err(h, "rusb_open failed");
        return -3;
    }
    h->rawusb = rh;
    return 0;
}

// Binds (or rebinds) both independent handles of one host in a single call:
//   hid_path non-empty -> open HID for device.write/send_report/read
//                         (hid_open failure returns -2)
//   raw_path non-empty -> open WinUSB raw-USB for device.control_transfer /
//                         bulk_transfer (rusb_open failure returns -3 and
//                         closes any HID opened just above)
// Either path may be empty to skip that handle ("" + "" = simulated dual host).
// Prior hid/rawusb handles are closed first; vid/pid are always stored. The
// error string is cleared on success. Returns 0 when every requested open
// succeeds (or nothing was requested).
int32_t rjs_bind_both(int64_t hh, const char *hid_path, const char *raw_path, int32_t vendor_id, int32_t product_id) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    if (!h) return -1;
    h->vendor_id = vendor_id;
    h->product_id = product_id;
    rjs_hid_close(h);
    if (h->rawusb) {
        rusb_close(h->rawusb);
        h->rawusb = 0;
    }
    const char *hp = hid_path ? hid_path : "";
    const char *rp = raw_path ? raw_path : "";
    if (hp[0]) {
        h->hid = rjs_hid_open(h, hp);
        if (!h->hid) {
            set_err(h, "hid_open failed");
            return -2;
        }
    }
    if (rp[0]) {
        int64_t rh = rusb_open(rp);
        if (!rh) {
            rjs_hid_close(h);
            set_err(h, "rusb_open failed");
            return -3;
        }
        h->rawusb = rh;
    }
    set_err(h, "");
    return 0;
}

void rjs_unbind_device(int64_t hh) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    if (!h) return;
    rjs_hid_close(h);
    if (h->rawusb) {
        rusb_close(h->rawusb);
        h->rawusb = 0;
    }
}

uint64_t rjs_write_count(int64_t hh) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    return h ? h->write_count : 0;
}

// How many of the writes the device refused.
uint64_t rjs_write_fails(int64_t hh) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    return h ? h->write_fails : 0;
}

uint64_t rjs_read_count(int64_t hh) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    return h ? h->read_count : 0;
}

int32_t rjs_has_device(int64_t hh) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    return h && (h->hid || h->rawusb) ? 1 : 0;
}

int32_t rjs_battery_level(int64_t hh) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    return h ? h->battery_level : -1;
}

int32_t rjs_battery_state(int64_t hh) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    return h ? h->battery_state : -1;
}

static const char *APPLY_DEFAULTS_JS =
    "(() => {\n"
    "  const E = globalThis.__resign_exports || {};\n"
    "  let ps = [];\n"
    "  try { if (typeof E.ControllableParameters === 'function') ps = E.ControllableParameters() || []; } catch (e) {}\n"
    "  if (!Array.isArray(ps)) ps = [];\n"
    "  for (const p of ps) {\n"
    "    if (p && typeof p.property === 'string') {\n"
    "      try {\n"
    "        let v = p.default;\n"
    "        if (p.type === 'number' || p.type === 'hue') v = Number(v);\n"
    "        else if (p.type === 'boolean') v = (v === true || v === 'true' || v === 1 || v === '1');\n"
    "        globalThis[p.property] = v;\n"
    "      } catch (e) {}\n"
    "    }\n"
    "  }\n"
    "  return ps.length;\n"
    "})()";

// Sets each ControllableParameters property's default as a global, like SignalRGB does at load.
int32_t rjs_apply_defaults(int64_t hh) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    if (!h || !h->has_ns) return -1;
    JSValue v = JS_Eval(h->ctx, APPLY_DEFAULTS_JS, strlen(APPLY_DEFAULTS_JS), "<defaults>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(v)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, v);
        return -1;
    }
    int32_t n = 0;
    JS_ToInt32(h->ctx, &n, v);
    JS_FreeValue(h->ctx, v);
    return n;
}

// ---------------------------------------------------------------- service plugins

// Creates the plugin's DiscoveryService instance: a fresh JS object with
// DiscoveryService() called with `this` bound to it (WLED/WLC install
// forceDiscover/forceDelete/prepareDiscovery/Update on `this`), then installs
// that object as the global `discovery`. Returns 1 when an instance was
// created, 0 when the plugin has no DiscoveryService export, negative on error
// (message captured in h->err).
int32_t rjs_service_setup(int64_t hh) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    if (!h || !h->has_ns) return -1;
    set_err(h, "");
    JSValue f = JS_GetPropertyStr(h->ctx, h->ns, "DiscoveryService");
    if (JS_IsException(f)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, f);
        return -2;
    }
    if (!JS_IsFunction(h->ctx, f)) {
        JS_FreeValue(h->ctx, f);
        set_err(h, "no DiscoveryService export");
        return 0;
    }
    JSValue obj = JS_NewObject(h->ctx);
    if (JS_IsException(obj)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, f);
        return -3;
    }
    JSValue res = JS_Call(h->ctx, f, obj, 0, NULL);
    JS_FreeValue(h->ctx, f);
    if (JS_IsException(res)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, res);
        JS_FreeValue(h->ctx, obj);
        return -4;
    }
    JS_FreeValue(h->ctx, res);
    JSValue g = JS_GetGlobalObject(h->ctx);
    JS_SetPropertyStr(h->ctx, g, "discovery", obj);
    JS_FreeValue(h->ctx, g);
    return 1;
}

// Calls discovery.forceDiscover(ip) on the instance installed by
// rjs_service_setup (WLED/WLC forced-IP probe through XmlHttp/XMLHttpRequest).
// Returns 0 on success, negative when discovery/forceDiscover is missing or
// the call threw (message captured in h->err).
int32_t rjs_service_force_discover(int64_t hh, const char *ip) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    if (!h || !ip) return -1;
    set_err(h, "");
    JSValue g = JS_GetGlobalObject(h->ctx);
    JSValue disc = JS_GetPropertyStr(h->ctx, g, "discovery");
    JS_FreeValue(h->ctx, g);
    if (JS_IsException(disc)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, disc);
        return -2;
    }
    if (!JS_IsObject(disc)) {
        JS_FreeValue(h->ctx, disc);
        set_err(h, "no discovery instance");
        return -3;
    }
    JSValue f = JS_GetPropertyStr(h->ctx, disc, "forceDiscover");
    if (JS_IsException(f)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, f);
        JS_FreeValue(h->ctx, disc);
        return -4;
    }
    if (!JS_IsFunction(h->ctx, f)) {
        JS_FreeValue(h->ctx, f);
        JS_FreeValue(h->ctx, disc);
        set_err(h, "forceDiscover is not a function");
        return -5;
    }
    JSValue arg = JS_NewString(h->ctx, ip);
    JSValue res = JS_Call(h->ctx, f, disc, 1, &arg);
    JS_FreeValue(h->ctx, arg);
    JS_FreeValue(h->ctx, f);
    JS_FreeValue(h->ctx, disc);
    if (JS_IsException(res)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, res);
        return -6;
    }
    JS_FreeValue(h->ctx, res);
    return 0;
}

// JSON.stringify(global service.controllers) copied into out. Returns the byte
// length, -(needed bytes incl. NUL) when out is too small, negative on error.
int32_t rjs_service_controllers_json(int64_t hh, char *out, int32_t cap) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    if (!h || !out || cap <= 0) return -1;
    set_err(h, "");
    JSValue g = JS_GetGlobalObject(h->ctx);
    JSValue svc = JS_GetPropertyStr(h->ctx, g, "service");
    JS_FreeValue(h->ctx, g);
    if (JS_IsException(svc)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, svc);
        return -2;
    }
    JSValue arr = JS_GetPropertyStr(h->ctx, svc, "controllers");
    JS_FreeValue(h->ctx, svc);
    if (JS_IsException(arr)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, arr);
        return -3;
    }
    JSValue json = JS_JSONStringify(h->ctx, arr, JS_UNDEFINED, JS_UNDEFINED);
    JS_FreeValue(h->ctx, arr);
    if (JS_IsException(json)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, json);
        return -4;
    }
    if (JS_IsUndefined(json)) {
        JS_FreeValue(h->ctx, json);
        set_err(h, "service.controllers is not serializable");
        return -5;
    }
    int32_t rc = copy_js_string(h, json, out, cap);
    JS_FreeValue(h->ctx, json);
    return rc;
}

// Parses controller JSON into an object and assigns it as the global
// `controller` consumed by network service plugin Initialize/Render/Shutdown.
// Returns 0 on success, negative on parse failure (h->err captures the message
// and the global is left untouched).
int32_t rjs_set_controller_json(int64_t hh, const char *controller_json) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    if (!h || !controller_json) return -1;
    set_err(h, "");
    JSValue v = JS_ParseJSON(h->ctx, controller_json, strlen(controller_json), "controller");
    if (JS_IsException(v)) {
        capture_exception(h);
        JS_FreeValue(h->ctx, v);
        return -2;
    }
    JSValue g = JS_GetGlobalObject(h->ctx);
    JS_SetPropertyStr(h->ctx, g, "controller", v);
    JS_FreeValue(h->ctx, g);
    return 0;
}

// Number of successful __bloodrgb_udp sends made through this host (udp.send
// calls whose sendto returned >= 0).
uint64_t rjs_udp_count(int64_t hh) {
    RjsHost *h = (RjsHost *)(intptr_t)hh;
    return h ? h->udp_count : 0;
}
