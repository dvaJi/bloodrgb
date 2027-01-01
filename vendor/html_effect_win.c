// html_effect_win.c - SignalRGB HTML effect renderer: a canvas-2D subset on QuickJS.
//
// Each effect owns one QuickJS runtime/context, a RGBA8 raster framebuffer sized
// from the effect's <canvas> (default 320x200, capped 1024x1024, cleared to
// transparent black) and a small JS shim (BOOTSTRAP_JS) exposing the browser
// objects the shipped effects use: globalThis/window.requestAnimationFrame,
// console, document.getElementById, ImageData, Uint8ClampedArray (native to
// QuickJS) and a 2D context whose style/state properties forward to C state
// through accessors (or native functions). All raster work happens in C.
//
// Exports (flat C ABI, handles are int64):
//   int64_t htmlfx_new(const char *script, const char *props_json, int32_t w, int32_t h)
//   int32_t htmlfx_frame(int64_t h, uint8_t *out_rgb, size_t out_len, int32_t w, int32_t hh)
//   int32_t htmlfx_set_prop(int64_t h, const char *name, const char *json_literal)
//   int32_t htmlfx_error(int64_t h, char *out, size_t cap)
//   void    htmlfx_free(int64_t h)
//
// Implemented canvas-2D subset (v2, WS-AB):
//  - Styles: fillStyle/strokeStyle accept CSS colors (hex/named/rgb/rgba/hsl/hsla)
//    and CanvasGradient objects created by createLinearGradient /
//    createRadialGradient with addColorStop(offset, color) (stops sorted by
//    offset; interpolation is straight RGBA, consistent with the straight-alpha
//    compositing below; empty gradients are transparent). Gradient coordinates
//    are in user space and are transformed by the current transform at paint
//    time. Linear gradients project each pixel centre onto (x0,y0)->(x1,y1)
//    and clamp t to 0..1. Radial gradients solve the two-circle quadratic
//    (|p-c(t)| = r(t)) and pick the larger real root clamped to 0..1; if no real
//    root exists (or the quadratic is degenerate) they fall back to
//    clamp((dist(p,c1)-r0)/(r1-r0)). Radii are scaled by sqrt(|det(CTM)|) and
//    inner/outer centres are transformed by the CTM (approximation for
//    non-uniform scales). globalAlpha multiplies the source alpha per pixel.
//  - Text: ctx.font parses CSS shorthand (style keywords / numeric weight /
//    size with px|pt|pc|in|cm|mm|em|rem|% / family list, first family used);
//    textAlign (left/start/center/right/end), textBaseline (alphabetic/top/
//    hanging/middle/bottom/ideographic), fillText(text,x,y[,maxWidth]),
//    strokeText(...), measureText(text)->{width}. Glyphs are rasterized by GDI+
//    loaded dynamically with LoadLibraryA("gdiplus.dll") + GetProcAddress
//    (no link library); unavailable GDI+ degrades fillText/strokeText to a
//    no-op and measureText to a 0.6*size-per-char approximation. Text is drawn
//    into a 32bpp premultiplied (PARGB) bitmap with an opaque white brush, then
//    locked with GdipBitmapLockBits and composited using the glyph coverage
//    alpha times the current fillStyle/strokeStyle (solid or gradient) and
//    globalAlpha. The CTM's translation/scale is applied to the text anchor and
//    em size (scale = sqrt(|det(CTM)|)); rotation/shear of glyphs is ignored.
//    Font families and fonts are cached per host; maxWidth shrinks the em size
//    uniformly as an approximation. GDI+ startup is process-lifetime and never
//    shut down. measureText ignores the current transform (CSS pixels).
//  - Paths & strokes: full path model of points in user space grouped into
//    subpaths: beginPath, moveTo, lineTo, rect (closed 4-point subpath), arc
//    (ellipse-parameterized flattened, 24 segments per full turn), ellipse,
//    arcTo (approximated as lineTo(x1,y1)), quadraticCurveTo / bezierCurveTo
//    (16 flattened steps), closePath. fill([rule]) runs a scanline polygon
//    rasterizer with nonzero winding by default (fill('evenodd') uses even-odd)
//    at pixel centres, implicitly closing each subpath; no antialiasing.
//    stroke() rasterizes each flattened segment directly as a thick line of
//    lineWidth * sqrt(|det(CTM)|) using exact distance-to-segment coverage:
//    butt caps are the segment rectangle, round caps add endpoint disks, square
//    caps extend the segment by half the width; joined interior vertices use
//    lineJoin (round -> round cap, miter/square -> square extension, bevel ->
//    butt). Segments are composited independently, so semi-transparent joins
//    can accumulate alpha. All path points are stored in user space and the
//    transform current at fill()/stroke() time is applied (identical to the
//    previous rect behavior when the transform does not change between adding
//    and painting). clip() is a no-op.
//  - fillRect/clearRect keep the axis-aligned fast path when CTM has b == c ==
//    0 (translate + scale only, edges snapped with floor(x+0.5), no AA); other
//    transforms use a 4-corner scanline polygon. strokeRect strokes the
//    rectangle with strokeStyle and lineWidth (centered on the edges, unlike
//    the old 1px inset fillStyle border).
//  - drawImage accepts ImageData-like objects (width/height/data, typed array
//    or plain array) or the canvas itself / objects with a __htmlfxCanvas
//    property (source is a snapshot of the framebuffer). Destination can be
//    transformed (general inverse-mapped nearest-neighbour sampling) with
//    globalAlpha and source alpha blending. new Image()/img.onload are not
//    implemented; unsupported drawImage sources are no-ops.
//  - getImageData returns actual straight RGBA8 pixels from the framebuffer
//    (out-of-canvas pixels are zero/transparent); putImageData remains a raw
//    copy with no transform/alpha/blending.
//  - Optional extras: ellipse, roundRect (rect without rounding), setLineDash/
//    getLineDash no-ops, lineDashOffset, createPattern returns null, clip noop.
//  - Framebuffer persists across frames (like a real canvas); htmlfx_frame
//    samples it nearest-neighbour and premultiplies RGB over black.
//  - Deliberate limits: no CSS layout/transforms, no path antialiasing, no
//    shadows/blend modes/filters/globalCompositeOperation, no image loading,
//    no rotation of text glyphs, radial gradient approximation for
//    non-uniform transforms, text uses the first font family only.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>

#include <windows.h>

#include "quickjs.h"

#define HTMLFX_MAX_DIM 1024
#define HTMLFX_MAX_STACK 32
#define HTMLFX_MAX_PATH 256
#define HTMLFX_MAX_CALLBACKS_PER_FRAME 8
#define HTMLFX_MAX_PTS 8192
#define HTMLFX_MAX_SUB 256
#define HTMLFX_MAX_STOPS 16
#define HTMLFX_MAX_FAM 16
#define HTMLFX_MAX_FONTC 16
#define HTMLFX_PI 3.14159265358979323846

#define PARGB32 0x000E200Bu // PixelFormat32bppPARGB
#define GP_UNIT_PIXEL 2

typedef struct GradientStop {
    double off;
    uint8_t r, g, b, a;
} GradientStop;

typedef struct Gradient {
    int32_t kind; // 0 linear, 1 radial
    double x0, y0, x1, y1, r0, r1;
    int32_t nstops;
    GradientStop stops[HTMLFX_MAX_STOPS];
    int32_t refs;
} Gradient;

typedef struct {
    double a, b, c, d, e, f;
    uint8_t fr, fg, fb, fa;
    char fill_str[64];
    Gradient *fill_grad;
    uint8_t sr, sg, sb, sa;
    char stroke_str[64];
    Gradient *stroke_grad;
    double global_alpha;
    double line_width;
    int32_t line_cap;  // 0 butt, 1 round, 2 square
    int32_t line_join; // 0 miter, 1 round, 2 bevel
    double font_size;
    int32_t font_bold, font_italic;
    char font_family[64];
    char font_str[96];
    int32_t text_align;    // 0 left/start, 1 right/end, 2 center
    // Pixels that may change, x0 <= x < x1: the box around every clip() path.
    int32_t clip_x0, clip_y0, clip_x1, clip_y1;
    int32_t text_baseline; // 0 alphabetic,1 top,2 hanging,3 middle,4 bottom,5 ideographic
} GState;

typedef struct PathPt {
    double x, y;
} PathPt;

typedef struct PathSub {
    int32_t start;
    int32_t count;
    int32_t closed;
} PathSub;

typedef struct FamEnt {
    char name[64];
    void *family;
} FamEnt;

typedef struct FontEnt {
    void *family;
    float size;
    int32_t style;
    void *font;
} FontEnt;

// GDI+ flat API function pointers (loaded dynamically).
typedef struct GdiPlusApi {
    int32_t ready;
    int32_t tried;
    int (WINAPI *startup)(uintptr_t *, const void *, void *);
    int (WINAPI *create_bmp)(int, int, int, int, void *, void **);
    int (WINAPI *get_gfx)(void *, void **);
    int (WINAPI *create_family)(const uint16_t *, void *, void **);
    int (WINAPI *create_font)(void *, float, int, int, void **);
    int (WINAPI *create_solid_fill)(uint32_t, void **);
    int (WINAPI *draw_string)(void *, const uint16_t *, int, void *, const void *, const void *, void *);
    int (WINAPI *measure_string)(void *, const uint16_t *, int, void *, const void *, const void *, void *, int *, int *);
    int (WINAPI *set_text_hint)(void *, int);
    int (WINAPI *dispose_image)(void *);
    int (WINAPI *delete_gfx)(void *);
    int (WINAPI *delete_font)(void *);
    int (WINAPI *delete_family)(void *);
    int (WINAPI *delete_brush)(void *);
    int (WINAPI *lock_bits)(void *, const void *, uint32_t, int, void *);
    int (WINAPI *unlock_bits)(void *, void *);
    int (WINAPI *create_path)(int, void **);
    int (WINAPI *add_path_string)(void *, const uint16_t *, int, const void *, int, float, const void *, const void *);
    int (WINAPI *create_pen)(uint32_t, float, int, void **);
    int (WINAPI *draw_path)(void *, void *, void *);
    int (WINAPI *delete_path)(void *);
    int (WINAPI *delete_pen)(void *);
} GdiPlusApi;

static GdiPlusApi g_gapi;
static volatile LONG g_gapi_lock = 0;

typedef struct {
    float X, Y, Width, Height;
} FxRectF;

typedef struct {
    int32_t X, Y, Width, Height;
} FxRectI;

typedef struct {
    uint32_t Width, Height;
    int32_t Stride;
    int32_t PixelFormat;
    void *Scan0;
    uintptr_t Reserved;
} FxBitmapData;

typedef struct {
    uint32_t GdiplusVersion;
    void *DebugEventCallback;
    int32_t SuppressBackgroundThread;
    int32_t SuppressExternalCodecs;
} FxGdiStartupInput;

typedef struct HtmlFx {
    JSRuntime *rt;
    JSContext *ctx;
    int32_t w, h;
    uint8_t *fb; // RGBA8 straight alpha, w*h*4
    GState st;
    GState stack[HTMLFX_MAX_STACK];
    int32_t sp;
    PathPt path_pts[HTMLFX_MAX_PTS];
    int32_t path_npts;
    PathSub path_subs[HTMLFX_MAX_SUB];
    int32_t path_nsubs;
    int32_t path_cur;
    char err[1024];
    uint32_t frame_no;
    JSClassID grad_class_id;
    // GDI+ host-local caches/scratch
    void *meas_bmp;
    void *meas_gfx;
    FamEnt fam_cache[HTMLFX_MAX_FAM];
    int32_t fam_n;
    FontEnt font_cache[HTMLFX_MAX_FONTC];
    int32_t font_n;
    char *held; // the current path while a Path2D is drawn: points, then subpaths
    int32_t held_npts, held_nsubs, held_cur;
    int32_t demo; // engine.audio is made up: this run is for a still picture
    int32_t hears; // engine.audio was read since htmlfx_hears
    double level, density; // what engine.audio gives, see htmlfx_sound
    uint8_t freq[200];
} HtmlFx;

// ------------------------------------------------------------------ helpers

static void htmlfx_set_err(HtmlFx *h, const char *msg) {
    if (!h) return;
    snprintf(h->err, sizeof h->err, "%s", msg ? msg : "");
}

static void htmlfx_capture_exception(HtmlFx *h) {
    if (!h || !h->ctx) return;
    JSValue e = JS_GetException(h->ctx);
    const char *s = JS_ToCString(h->ctx, e);
    htmlfx_set_err(h, s ? s : "exception");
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
        JSValue v = JS_GetPropertyUint32(ctx, val, (uint32_t)i);
        int32_t b = 0;
        if (!JS_IsUndefined(v) && !JS_IsNull(v)) JS_ToInt32(ctx, &b, v);
        JS_FreeValue(ctx, v);
        out[i] = (uint8_t)b;
    }
    return n;
}

static uint8_t js_prop_u8(JSContext *ctx, JSValueConst obj, size_t idx) {
    JSValue v = JS_GetPropertyUint32(ctx, obj, (uint32_t)idx);
    int32_t b = 0;
    if (!JS_IsUndefined(v) && !JS_IsNull(v)) JS_ToInt32(ctx, &b, v);
    JS_FreeValue(ctx, v);
    if (b < 0) b = 0;
    if (b > 255) b = 255;
    return (uint8_t)b;
}

static double arg_num(JSContext *ctx, int argc, JSValueConst *argv, int i, double dflt) {
    if (i >= argc) return dflt;
    double d = dflt;
    if (JS_ToFloat64(ctx, &d, argv[i]) != 0) return dflt;
    if (!isfinite(d)) return dflt;
    return d;
}

// ------------------------------------------------------------------ colors

static int hexv(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

typedef struct {
    double v;
    int pct;
} ColorComp;

static int parse_comp(const char **pp, ColorComp *out) {
    const char *p = *pp;
    while (*p == ' ' || *p == '\t' || *p == ',' || *p == '/' || *p == '\n' || *p == '\r') p++;
    if (*p == 0 || *p == ')') { *pp = p; return 0; }
    int neg = 0;
    if (*p == '+' || *p == '-') { neg = (*p == '-'); p++; }
    int any = 0;
    double v = 0.0;
    while (*p >= '0' && *p <= '9') { v = v * 10.0 + (double)(*p - '0'); p++; any = 1; }
    if (*p == '.') {
        p++;
        double scale = 0.1;
        while (*p >= '0' && *p <= '9') { v += (double)(*p - '0') * scale; scale *= 0.1; p++; any = 1; }
    }
    if (!any) { *pp = p; return 0; }
    if (neg) v = -v;
    int pct = 0;
    if (*p == '%') { pct = 1; p++; }
    // Swallow unit suffixes (deg, rad, turn, ...) without interpreting them.
    while ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z')) p++;
    out->v = v;
    out->pct = pct;
    *pp = p;
    return 1;
}

static uint8_t clamp_u8(double v) {
    if (!(v > 0.0)) return 0;
    if (v >= 255.0) return 255;
    return (uint8_t)(v + 0.5);
}

// Parses a CSS color string into RGBA8. Returns 1 on success, 0 when invalid
// (callers keep the previous style on 0).
static int parse_css_color(const char *s, uint8_t *ro, uint8_t *go, uint8_t *bo, uint8_t *ao) {
    if (!s) return 0;
    char buf[128];
    size_t n = 0;
    while (*s && (unsigned char)*s <= ' ') s++;
    while (*s && n + 1 < sizeof buf) {
        unsigned char c = (unsigned char)*s++;
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
        buf[n++] = (char)c;
    }
    while (n > 0 && (unsigned char)buf[n - 1] <= ' ') n--;
    buf[n] = 0;
    if (n == 0) return 0;

    if (buf[0] == '#') {
        size_t len = n - 1;
        const char *p = buf + 1;
        if (len == 3 || len == 4) {
            int r = hexv(p[0]), g = hexv(p[1]), b = hexv(p[2]);
            int a = (len == 4) ? hexv(p[3]) : 15;
            if (r < 0 || g < 0 || b < 0 || a < 0) return 0;
            *ro = (uint8_t)(r * 17);
            *go = (uint8_t)(g * 17);
            *bo = (uint8_t)(b * 17);
            *ao = (uint8_t)(a * 17);
            return 1;
        }
        if (len == 6 || len == 8) {
            int v[8];
            for (size_t i = 0; i < len; i++) {
                v[i] = hexv(p[i]);
                if (v[i] < 0) return 0;
            }
            *ro = (uint8_t)(v[0] * 16 + v[1]);
            *go = (uint8_t)(v[2] * 16 + v[3]);
            *bo = (uint8_t)(v[4] * 16 + v[5]);
            *ao = (len == 8) ? (uint8_t)(v[6] * 16 + v[7]) : 255;
            return 1;
        }
        return 0;
    }

    static const struct {
        const char *name;
        uint8_t r, g, b, a;
    } NAMED[] = {
        { "black", 0, 0, 0, 255 },
        { "white", 255, 255, 255, 255 },
        { "red", 255, 0, 0, 255 },
        { "green", 0, 128, 0, 255 },
        { "lime", 0, 255, 0, 255 },
        { "blue", 0, 0, 255, 255 },
        { "yellow", 255, 255, 0, 255 },
        { "cyan", 0, 255, 255, 255 },
        { "aqua", 0, 255, 255, 255 },
        { "magenta", 255, 0, 255, 255 },
        { "fuchsia", 255, 0, 255, 255 },
        { "gray", 128, 128, 128, 255 },
        { "grey", 128, 128, 128, 255 },
        { "silver", 192, 192, 192, 255 },
        { "maroon", 128, 0, 0, 255 },
        { "olive", 128, 128, 0, 255 },
        { "teal", 0, 128, 128, 255 },
        { "navy", 0, 0, 128, 255 },
        { "orange", 255, 165, 0, 255 },
        { "purple", 128, 0, 128, 255 },
        { "pink", 255, 192, 203, 255 },
        { "gold", 255, 215, 0, 255 },
        { "violet", 238, 130, 238, 255 },
        { "brown", 165, 42, 42, 255 },
        { "transparent", 0, 0, 0, 0 },
    };
    for (size_t i = 0; i < sizeof NAMED / sizeof NAMED[0]; i++) {
        if (strcmp(buf, NAMED[i].name) == 0) {
            *ro = NAMED[i].r;
            *go = NAMED[i].g;
            *bo = NAMED[i].b;
            *ao = NAMED[i].a;
            return 1;
        }
    }

    const char *lp = strchr(buf, '(');
    if (!lp) return 0;
    char fn[16];
    size_t fnlen = (size_t)(lp - buf);
    while (fnlen > 0 && buf[fnlen - 1] == ' ') fnlen--;
    if (fnlen >= sizeof fn) return 0;
    memcpy(fn, buf, fnlen);
    fn[fnlen] = 0;
    const char *p = lp + 1;
    ColorComp c[4];
    int nc = 0;
    while (nc < 4) {
        ColorComp cc;
        if (!parse_comp(&p, &cc)) break;
        c[nc++] = cc;
    }
    if (strcmp(fn, "rgb") == 0 || strcmp(fn, "rgba") == 0) {
        if (nc < 3) return 0;
        double v[3];
        for (int i = 0; i < 3; i++) v[i] = c[i].pct ? c[i].v * 255.0 / 100.0 : c[i].v;
        double a = 1.0;
        if (nc >= 4) a = c[3].pct ? c[3].v / 100.0 : c[3].v;
        if (a < 0.0) a = 0.0;
        if (a > 1.0) a = 1.0;
        *ro = clamp_u8(v[0]);
        *go = clamp_u8(v[1]);
        *bo = clamp_u8(v[2]);
        *ao = clamp_u8(a * 255.0);
        return 1;
    }
    if (strcmp(fn, "hsl") == 0 || strcmp(fn, "hsla") == 0) {
        if (nc < 3) return 0;
        double hh = fmod(c[0].v, 360.0);
        if (hh < 0.0) hh += 360.0;
        double ss = c[1].v / 100.0;
        double ll = c[2].v / 100.0;
        if (ss < 0.0) ss = 0.0;
        if (ss > 1.0) ss = 1.0;
        if (ll < 0.0) ll = 0.0;
        if (ll > 1.0) ll = 1.0;
        double a = 1.0;
        if (nc >= 4) a = c[3].pct ? c[3].v / 100.0 : c[3].v;
        if (a < 0.0) a = 0.0;
        if (a > 1.0) a = 1.0;
        double cc = (1.0 - fabs(2.0 * ll - 1.0)) * ss;
        double hp = hh / 60.0;
        double x = cc * (1.0 - fabs(fmod(hp, 2.0) - 1.0));
        double r1 = 0.0, g1 = 0.0, b1 = 0.0;
        if (hp < 1.0) { r1 = cc; g1 = x; b1 = 0.0; }
        else if (hp < 2.0) { r1 = x; g1 = cc; b1 = 0.0; }
        else if (hp < 3.0) { r1 = 0.0; g1 = cc; b1 = x; }
        else if (hp < 4.0) { r1 = 0.0; g1 = x; b1 = cc; }
        else if (hp < 5.0) { r1 = x; g1 = 0.0; b1 = cc; }
        else { r1 = cc; g1 = 0.0; b1 = x; }
        double m = ll - cc / 2.0;
        *ro = clamp_u8((r1 + m) * 255.0);
        *go = clamp_u8((g1 + m) * 255.0);
        *bo = clamp_u8((b1 + m) * 255.0);
        *ao = clamp_u8(a * 255.0);
        return 1;
    }
    return 0;
}

// ------------------------------------------------------------------ gradients

static void grad_ref(Gradient *g) {
    if (g) g->refs++;
}

static void grad_unref(Gradient *g) {
    if (!g) return;
    g->refs--;
    if (g->refs <= 0) free(g);
}

static void htmlfx_grad_finalizer(JSRuntime *rt, JSValueConst val) {
    (void)rt;
    JSClassID cid = 0;
    Gradient *g = (Gradient *)JS_GetAnyOpaque(val, &cid);
    if (g) grad_unref(g);
}

static const JSClassDef htmlfx_grad_class = {
    "CanvasGradient", htmlfx_grad_finalizer, NULL, NULL, NULL
};

static void grad_sample(const Gradient *g, double t, uint8_t *ro, uint8_t *go, uint8_t *bo, uint8_t *ao) {
    int32_t ns = g->nstops;
    if (ns <= 0) {
        *ro = 0; *go = 0; *bo = 0; *ao = 0;
        return;
    }
    if (t < 0.0) t = 0.0;
    if (t > 1.0) t = 1.0;
    if (t <= g->stops[0].off) {
        *ro = g->stops[0].r; *go = g->stops[0].g; *bo = g->stops[0].b; *ao = g->stops[0].a;
        return;
    }
    int32_t i = 0;
    while (i + 1 < ns && g->stops[i + 1].off <= t) i++;
    if (i + 1 >= ns) {
        *ro = g->stops[ns - 1].r; *go = g->stops[ns - 1].g;
        *bo = g->stops[ns - 1].b; *ao = g->stops[ns - 1].a;
        return;
    }
    double o0 = g->stops[i].off, o1 = g->stops[i + 1].off;
    double f = (o1 > o0) ? (t - o0) / (o1 - o0) : 1.0;
    if (f < 0.0) f = 0.0;
    if (f > 1.0) f = 1.0;
    double r = g->stops[i].r + (g->stops[i + 1].r - g->stops[i].r) * f;
    double gg = g->stops[i].g + (g->stops[i + 1].g - g->stops[i].g) * f;
    double b = g->stops[i].b + (g->stops[i + 1].b - g->stops[i].b) * f;
    double a = g->stops[i].a + (g->stops[i + 1].a - g->stops[i].a) * f;
    *ro = clamp_u8(r);
    *go = clamp_u8(gg);
    *bo = clamp_u8(b);
    *ao = clamp_u8(a);
}

static void grad_eval_device(HtmlFx *h, const Gradient *g, double px, double py,
                             uint8_t *ro, uint8_t *go, uint8_t *bo, uint8_t *ao) {
    GState *s = &h->st;
    double det = s->a * s->d - s->b * s->c;
    double scale = sqrt(fabs(det));
    double cx0 = s->a * g->x0 + s->c * g->y0 + s->e;
    double cy0 = s->b * g->x0 + s->d * g->y0 + s->f;
    double t = 0.0;
    if (g->kind == 0) {
        double cx1 = s->a * g->x1 + s->c * g->y1 + s->e;
        double cy1 = s->b * g->x1 + s->d * g->y1 + s->f;
        double dx = cx1 - cx0, dy = cy1 - cy0;
        double len2 = dx * dx + dy * dy;
        if (len2 > 1e-12) t = ((px - cx0) * dx + (py - cy0) * dy) / len2;
    } else {
        double cx1 = s->a * g->x1 + s->c * g->y1 + s->e;
        double cy1 = s->b * g->x1 + s->d * g->y1 + s->f;
        double r0 = g->r0 * scale, r1 = g->r1 * scale;
        double ux = px - cx0, uy = py - cy0;
        double dx = cx1 - cx0, dy = cy1 - cy0;
        double dr = r1 - r0;
        double A = dx * dx + dy * dy - dr * dr;
        double B = -2.0 * (ux * dx + uy * dy + r0 * dr);
        double C = ux * ux + uy * uy - r0 * r0;
        int has = 0;
        double tfound = 0.0;
        if (fabs(A) < 1e-12) {
            if (fabs(B) > 1e-12) {
                double tv = -C / B;
                if (tv >= 0.0) { tfound = tv; has = 1; }
            }
        } else {
            double disc = B * B - 4.0 * A * C;
            if (disc >= 0.0) {
                double sq = sqrt(disc);
                double r1r = (-B - sq) / (2.0 * A);
                double r2r = (-B + sq) / (2.0 * A);
                double mx = r1r > r2r ? r1r : r2r;
                tfound = mx >= 0.0 ? mx : 0.0;
                has = 1;
            }
        }
        if (has) {
            t = tfound;
        } else {
            double dist = sqrt((px - cx1) * (px - cx1) + (py - cy1) * (py - cy1));
            if (fabs(r1 - r0) > 1e-9) t = (dist - r0) / (r1 - r0);
            else t = 0.0;
        }
    }
    if (t < 0.0) t = 0.0;
    if (t > 1.0) t = 1.0;
    grad_sample(g, t, ro, go, bo, ao);
}

// ------------------------------------------------------------------ GDI+ dynamic loader & caches

static void gapi_load_impl(void) {
    HMODULE hm = LoadLibraryA("gdiplus.dll");
    if (!hm) return;
#define GF(field, name) g_gapi.field = (void *)GetProcAddress(hm, name)
    GF(startup, "GdiplusStartup");
    GF(create_bmp, "GdipCreateBitmapFromScan0");
    GF(get_gfx, "GdipGetImageGraphicsContext");
    GF(create_family, "GdipCreateFontFamilyFromName");
    GF(create_font, "GdipCreateFont");
    GF(create_solid_fill, "GdipCreateSolidFill");
    GF(draw_string, "GdipDrawString");
    GF(measure_string, "GdipMeasureString");
    GF(set_text_hint, "GdipSetTextRenderingHint");
    GF(dispose_image, "GdipDisposeImage");
    GF(delete_gfx, "GdipDeleteGraphics");
    GF(delete_font, "GdipDeleteFont");
    GF(delete_family, "GdipDeleteFontFamily");
    GF(delete_brush, "GdipDeleteBrush");
    GF(lock_bits, "GdipBitmapLockBits");
    GF(unlock_bits, "GdipBitmapUnlockBits");
    GF(create_path, "GdipCreatePath");
    GF(add_path_string, "GdipAddPathString");
    GF(create_pen, "GdipCreatePen1");
    GF(draw_path, "GdipDrawPath");
    GF(delete_path, "GdipDeletePath");
    GF(delete_pen, "GdipDeletePen");
#undef GF
    if (!g_gapi.startup || !g_gapi.create_bmp || !g_gapi.get_gfx || !g_gapi.create_family ||
        !g_gapi.create_font || !g_gapi.create_solid_fill || !g_gapi.draw_string ||
        !g_gapi.measure_string || !g_gapi.set_text_hint || !g_gapi.dispose_image ||
        !g_gapi.delete_gfx || !g_gapi.delete_font || !g_gapi.delete_family ||
        !g_gapi.delete_brush || !g_gapi.lock_bits || !g_gapi.unlock_bits) {
        return;
    }
    FxGdiStartupInput si;
    memset(&si, 0, sizeof si);
    si.GdiplusVersion = 1;
    uintptr_t tok = 0;
    if (g_gapi.startup(&tok, &si, NULL) != 0) return;
    // Never shut GDI+ down: process-lifetime token.
    g_gapi.ready = 1;
}

static int gdip_ensure(void) {
    if (g_gapi.ready) return 1;
    if (g_gapi.tried) return 0;
    LONG v = InterlockedCompareExchange(&g_gapi_lock, 1, 0);
    if (v == 0) {
        gapi_load_impl();
        g_gapi.tried = 1;
        InterlockedExchange(&g_gapi_lock, 2);
    } else {
        while (InterlockedCompareExchange(&g_gapi_lock, 2, 2) != 2) Sleep(0);
        if (!g_gapi.tried && !g_gapi.ready) {
            // Another thread failed or lost the race; try once more if it
            // never marked tried (defensive).
            if (InterlockedCompareExchange(&g_gapi_lock, 1, 2) == 2) {
                gapi_load_impl();
                g_gapi.tried = 1;
                InterlockedExchange(&g_gapi_lock, 2);
            }
        }
    }
    return g_gapi.ready;
}

static int utf8_count_chars(const char *s) {
    int n = 0;
    if (!s) return 0;
    while (*s) {
        unsigned char c = (unsigned char)*s;
        if ((c & 0xC0u) != 0x80u) n++;
        s++;
    }
    return n;
}

static uint16_t *utf8_to_wide(const char *s, int *out_len) {
    *out_len = 0;
    if (!s) return NULL;
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 1) return NULL;
    uint16_t *w = (uint16_t *)malloc((size_t)n * sizeof(uint16_t));
    if (!w) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, s, -1, (WCHAR *)w, n) <= 0) {
        free(w);
        return NULL;
    }
    *out_len = n - 1;
    return w;
}

static const char *gdi_family_alias(const char *name) {
    if (!name || !name[0]) return "Arial";
    char low[64];
    size_t n = strlen(name);
    if (n >= sizeof low) n = sizeof low - 1;
    for (size_t i = 0; i < n; i++) {
        char c = name[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        low[i] = c;
    }
    low[n] = 0;
    while (n > 0 && (unsigned char)low[n - 1] <= ' ') { low[--n] = 0; }
    if (strcmp(low, "sans-serif") == 0 || strcmp(low, "sans serif") == 0 || strcmp(low, "system-ui") == 0)
        return "Arial";
    if (strcmp(low, "serif") == 0) return "Times New Roman";
    if (strcmp(low, "monospace") == 0) return "Courier New";
    if (strcmp(low, "cursive") == 0) return "Comic Sans MS";
    if (strcmp(low, "fantasy") == 0) return "Impact";
    return name;
}

static void *gdip_get_family(HtmlFx *h, const char *name) {
    if (!gdip_ensure()) return NULL;
    const char *alias = gdi_family_alias(name);
    for (int32_t i = 0; i < h->fam_n; i++) {
        if (strcmp(h->fam_cache[i].name, alias) == 0) return h->fam_cache[i].family;
    }
    if (h->fam_n >= HTMLFX_MAX_FAM) return NULL;
    int wlen = 0;
    uint16_t *w = utf8_to_wide(alias, &wlen);
    void *fam = NULL;
    int st = -1;
    if (w) {
        st = g_gapi.create_family(w, NULL, &fam);
        free(w);
    }
    if (st != 0 || !fam) {
        fam = NULL;
        uint16_t fallback[] = { 'A', 'r', 'i', 'a', 'l', 0 };
        if (g_gapi.create_family(fallback, NULL, &fam) != 0 || !fam) return NULL;
        snprintf(h->fam_cache[h->fam_n].name, sizeof h->fam_cache[0].name, "%s", "Arial");
        h->fam_cache[h->fam_n].family = fam;
        h->fam_n++;
        return fam;
    }
    snprintf(h->fam_cache[h->fam_n].name, sizeof h->fam_cache[0].name, "%s", alias);
    h->fam_cache[h->fam_n].family = fam;
    h->fam_n++;
    return fam;
}

static void *gdip_get_font(HtmlFx *h, const char *family, double px, int32_t style) {
    void *fam = gdip_get_family(h, family);
    if (!fam) return NULL;
    if (!(px > 0.25)) px = 10.0;
    if (px > 2048.0) px = 2048.0;
    float fsize = (float)px;
    for (int32_t i = 0; i < h->font_n; i++) {
        FontEnt *e = &h->font_cache[i];
        if (e->family == fam && e->style == style && fabsf(e->size - fsize) < 0.01f) return e->font;
    }
    void *font = NULL;
    int st = g_gapi.create_font(fam, fsize, style, GP_UNIT_PIXEL, &font);
    if (st != 0 || !font) {
        font = NULL;
        st = g_gapi.create_font(fam, fsize, 0, GP_UNIT_PIXEL, &font);
        if (st != 0 || !font) return NULL;
        style = 0;
    }
    if (h->font_n < HTMLFX_MAX_FONTC) {
        FontEnt *e = &h->font_cache[h->font_n++];
        e->family = fam;
        e->size = fsize;
        e->style = style;
        e->font = font;
        return font;
    }
    // Cache full: evict entry 0.
    if (h->font_cache[0].font) g_gapi.delete_font(h->font_cache[0].font);
    h->font_cache[0].family = fam;
    h->font_cache[0].size = fsize;
    h->font_cache[0].style = style;
    h->font_cache[0].font = font;
    return font;
}

static void *gdip_measure_gfx(HtmlFx *h) {
    if (h->meas_gfx) return h->meas_gfx;
    if (!gdip_ensure()) return NULL;
    void *bmp = NULL;
    if (g_gapi.create_bmp(4, 4, 16, PARGB32, NULL, &bmp) != 0 || !bmp) return NULL;
    void *gfx = NULL;
    if (g_gapi.get_gfx(bmp, &gfx) != 0 || !gfx) {
        g_gapi.dispose_image(bmp);
        return NULL;
    }
    if (g_gapi.set_text_hint) g_gapi.set_text_hint(gfx, 4 /* AntiAlias */);
    h->meas_bmp = bmp;
    h->meas_gfx = gfx;
    return gfx;
}

static int gdip_measure_wide(HtmlFx *h, const uint16_t *wide, int wlen, const char *family,
                             double px, int32_t style, double *out_w, double *out_h) {
    if (!gdip_ensure()) return 0;
    void *gfx = gdip_measure_gfx(h);
    if (!gfx) return 0;
    void *font = gdip_get_font(h, family, px, style);
    if (!font) return 0;
    FxRectF layout;
    layout.X = 0.0f; layout.Y = 0.0f; layout.Width = 8192.0f; layout.Height = 8192.0f;
    FxRectF box;
    box.X = 0; box.Y = 0; box.Width = 0; box.Height = 0;
    int cp = 0, lines = 0;
    int st = g_gapi.measure_string(gfx, wide, wlen, font, &layout, NULL, &box, &cp, &lines);
    if (st != 0) return 0;
    *out_w = (double)box.Width;
    *out_h = (double)box.Height;
    return 1;
}

static void gdip_free_host(HtmlFx *h) {
    for (int32_t i = 0; i < h->font_n; i++) {
        if (h->font_cache[i].font && g_gapi.delete_font) g_gapi.delete_font(h->font_cache[i].font);
    }
    h->font_n = 0;
    for (int32_t i = 0; i < h->fam_n; i++) {
        if (h->fam_cache[i].family && g_gapi.delete_family) g_gapi.delete_family(h->fam_cache[i].family);
    }
    h->fam_n = 0;
    if (h->meas_gfx && g_gapi.delete_gfx) g_gapi.delete_gfx(h->meas_gfx);
    h->meas_gfx = NULL;
    if (h->meas_bmp && g_gapi.dispose_image) g_gapi.dispose_image(h->meas_bmp);
    h->meas_bmp = NULL;
}

// ------------------------------------------------------------------ raster

static void gstate_retain(GState *s) {
    if (s->fill_grad) grad_ref(s->fill_grad);
    if (s->stroke_grad) grad_ref(s->stroke_grad);
}

static void gstate_release_grads(GState *s) {
    if (s->fill_grad) {
        grad_unref(s->fill_grad);
        s->fill_grad = NULL;
    }
    if (s->stroke_grad) {
        grad_unref(s->stroke_grad);
        s->stroke_grad = NULL;
    }
}

static void state_init(GState *s) {
    memset(s, 0, sizeof *s);
    s->a = 1.0;
    s->d = 1.0;
    s->fr = 0;
    s->fg = 0;
    s->fb = 0;
    s->fa = 255;
    snprintf(s->fill_str, sizeof s->fill_str, "%s", "#000000");
    s->sr = 0;
    s->sg = 0;
    s->sb = 0;
    s->sa = 255;
    snprintf(s->stroke_str, sizeof s->stroke_str, "%s", "#000000");
    s->global_alpha = 1.0;
    s->line_width = 1.0;
    s->line_cap = 0;
    s->line_join = 0;
    s->font_size = 10.0;
    s->font_bold = 0;
    s->font_italic = 0;
    snprintf(s->font_family, sizeof s->font_family, "%s", "sans-serif");
    snprintf(s->font_str, sizeof s->font_str, "%s", "10px sans-serif");
    s->text_align = 0;
    s->text_baseline = 0;
    s->clip_x1 = s->clip_y1 = HTMLFX_MAX_DIM;
}

static inline void blend_px(HtmlFx *h, int32_t x, int32_t y, uint8_t sr, uint8_t sg, uint8_t sb,
                            uint8_t sa8, double galpha) {
    if (x < h->st.clip_x0 || y < h->st.clip_y0 || x >= h->st.clip_x1 || y >= h->st.clip_y1) return;
    if (x < 0 || y < 0 || x >= h->w || y >= h->h) return;
    double sa = ((double)sa8 / 255.0) * galpha;
    if (sa <= 0.0) return;
    if (sa > 1.0) sa = 1.0;
    uint8_t *p = h->fb + ((size_t)y * (size_t)h->w + (size_t)x) * 4;
    double da = (double)p[3] / 255.0;
    double oa = sa + da * (1.0 - sa);
    if (oa <= 0.0) {
        p[0] = 0; p[1] = 0; p[2] = 0; p[3] = 0;
        return;
    }
    double wdst = da * (1.0 - sa);
    double r = ((double)sr * sa + (double)p[0] * wdst) / oa;
    double g = ((double)sg * sa + (double)p[1] * wdst) / oa;
    double b = ((double)sb * sa + (double)p[2] * wdst) / oa;
    p[0] = clamp_u8(r);
    p[1] = clamp_u8(g);
    p[2] = clamp_u8(b);
    p[3] = clamp_u8(oa * 255.0);
}

static inline void clear_px(HtmlFx *h, int32_t x, int32_t y) {
    if (x < h->st.clip_x0 || y < h->st.clip_y0 || x >= h->st.clip_x1 || y >= h->st.clip_y1) return;
    if (x < 0 || y < 0 || x >= h->w || y >= h->h) return;
    uint8_t *p = h->fb + ((size_t)y * (size_t)h->w + (size_t)x) * 4;
    p[0] = 0; p[1] = 0; p[2] = 0; p[3] = 0;
}

// Color of the current fill (stroke_mode=0) or stroke (stroke_mode=1) style at
// device pixel centre (px, py); solid colors ignore px/py, gradients evaluate.
static inline void style_color_at(HtmlFx *h, int32_t stroke_mode, double px, double py,
                                  uint8_t *r, uint8_t *g, uint8_t *b, uint8_t *a) {
    GState *s = &h->st;
    Gradient *grad = stroke_mode ? s->stroke_grad : s->fill_grad;
    if (grad) {
        grad_eval_device(h, grad, px, py, r, g, b, a);
    } else if (stroke_mode) {
        *r = s->sr; *g = s->sg; *b = s->sb; *a = s->sa;
    } else {
        *r = s->fr; *g = s->fg; *b = s->fb; *a = s->fa;
    }
}

static inline void blend_style_px(HtmlFx *h, int32_t x, int32_t y, int32_t stroke_mode) {
    uint8_t r, g, b, a;
    style_color_at(h, stroke_mode, (double)x + 0.5, (double)y + 0.5, &r, &g, &b, &a);
    blend_px(h, x, y, r, g, b, a, h->st.global_alpha);
}

static void raster_rect_aa(HtmlFx *h, double x0, double y0, double x1, double y1, int clear) {
    if (x1 < x0) { double t = x0; x0 = x1; x1 = t; }
    if (y1 < y0) { double t = y0; y0 = y1; y1 = t; }
    int32_t ix0 = (int32_t)floor(x0 + 0.5);
    int32_t ix1 = (int32_t)floor(x1 + 0.5);
    int32_t iy0 = (int32_t)floor(y0 + 0.5);
    int32_t iy1 = (int32_t)floor(y1 + 0.5);
    if (ix0 < 0) ix0 = 0;
    if (iy0 < 0) iy0 = 0;
    if (ix1 > h->w) ix1 = h->w;
    if (iy1 > h->h) iy1 = h->h;
    if (ix0 >= ix1 || iy0 >= iy1) return;
    if (clear) {
        for (int32_t y = iy0; y < iy1; y++)
            for (int32_t x = ix0; x < ix1; x++)
                clear_px(h, x, y);
    } else if (h->st.fill_grad) {
        for (int32_t y = iy0; y < iy1; y++)
            for (int32_t x = ix0; x < ix1; x++)
                blend_style_px(h, x, y, 0);
    } else {
        for (int32_t y = iy0; y < iy1; y++)
            for (int32_t x = ix0; x < ix1; x++)
                blend_px(h, x, y, h->st.fr, h->st.fg, h->st.fb, h->st.fa, h->st.global_alpha);
    }
}

// Even-odd scanline fill of a simple polygon sampled at pixel centers (used by
// rotated/sheared fillRect and clearRect).
static void raster_poly(HtmlFx *h, const double *xs, const double *ys, int n, int clear) {
    double miny = ys[0], maxy = ys[0];
    for (int i = 1; i < n; i++) {
        if (ys[i] < miny) miny = ys[i];
        if (ys[i] > maxy) maxy = ys[i];
    }
    int32_t iy0 = (int32_t)floor(miny);
    int32_t iy1 = (int32_t)ceil(maxy);
    if (iy0 < 0) iy0 = 0;
    if (iy1 > h->h) iy1 = h->h;
    double xints[16];
    for (int32_t y = iy0; y < iy1; y++) {
        double sy = (double)y + 0.5;
        int ni = 0;
        for (int i = 0; i < n && ni < 16; i++) {
            int j = (i + 1) % n;
            double y1 = ys[i], y2 = ys[j];
            if ((y1 <= sy && y2 > sy) || (y2 <= sy && y1 > sy)) {
                double t = (sy - y1) / (y2 - y1);
                xints[ni++] = xs[i] + t * (xs[j] - xs[i]);
            }
        }
        for (int a = 1; a < ni; a++) {
            double v = xints[a];
            int b = a - 1;
            while (b >= 0 && xints[b] > v) { xints[b + 1] = xints[b]; b--; }
            xints[b + 1] = v;
        }
        for (int k = 0; k + 1 < ni; k += 2) {
            double xa = xints[k], xb = xints[k + 1];
            int32_t px0 = (int32_t)ceil(xa - 0.5);
            int32_t px1 = (int32_t)ceil(xb - 0.5);
            if (px0 < 0) px0 = 0;
            if (px1 > h->w) px1 = h->w;
            for (int32_t x = px0; x < px1; x++) {
                if (clear) clear_px(h, x, y);
                else blend_style_px(h, x, y, 0);
            }
        }
    }
}

static void rect_transformed(HtmlFx *h, double x, double y, double w, double hh, int clear) {
    GState *s = &h->st;
    if (s->b == 0.0 && s->c == 0.0) {
        double x0 = s->a * x + s->e;
        double x1 = s->a * (x + w) + s->e;
        double y0 = s->d * y + s->f;
        double y1 = s->d * (y + hh) + s->f;
        raster_rect_aa(h, x0, y0, x1, y1, clear);
    } else {
        double cx[4], cy[4];
        double px[4] = { x, x + w, x + w, x };
        double py[4] = { y, y, y + hh, y + hh };
        for (int i = 0; i < 4; i++) {
            cx[i] = s->a * px[i] + s->c * py[i] + s->e;
            cy[i] = s->b * px[i] + s->d * py[i] + s->f;
        }
        raster_poly(h, cx, cy, 4, clear);
    }
}

// ------------------------------------------------------------------ path model

static void path_reset(HtmlFx *h) {
    h->path_npts = 0;
    h->path_nsubs = 0;
    h->path_cur = -1;
}

static int32_t path_new_sub(HtmlFx *h) {
    if (h->path_nsubs >= HTMLFX_MAX_SUB) return -1;
    int32_t idx = h->path_nsubs++;
    h->path_subs[idx].start = h->path_npts;
    h->path_subs[idx].count = 0;
    h->path_subs[idx].closed = 0;
    h->path_cur = idx;
    return idx;
}

static void path_push_pt(HtmlFx *h, double x, double y) {
    if (h->path_cur < 0) return;
    if (h->path_npts >= HTMLFX_MAX_PTS) return;
    if (h->path_subs[h->path_cur].count == 0) h->path_subs[h->path_cur].start = h->path_npts;
    h->path_pts[h->path_npts].x = x;
    h->path_pts[h->path_npts].y = y;
    h->path_npts++;
    h->path_subs[h->path_cur].count++;
}

static int path_current_open(HtmlFx *h, double *x, double *y) {
    if (h->path_cur < 0) return 0;
    PathSub *sp = &h->path_subs[h->path_cur];
    if (sp->closed || sp->count <= 0) return 0;
    int32_t pi = h->path_npts - 1;
    if (pi < sp->start) return 0;
    *x = h->path_pts[pi].x;
    *y = h->path_pts[pi].y;
    return 1;
}

static void path_move_to(HtmlFx *h, double x, double y) {
    int32_t idx = path_new_sub(h);
    if (idx >= 0 && h->path_cur == idx) path_push_pt(h, x, y);
}

static void path_line_to(HtmlFx *h, double x, double y) {
    if (h->path_cur < 0) {
        path_move_to(h, x, y);
        return;
    }
    PathSub *sp = &h->path_subs[h->path_cur];
    if (sp->count <= 0) {
        path_push_pt(h, x, y);
        return;
    }
    if (sp->closed) {
        double sx = h->path_pts[sp->start].x;
        double sy = h->path_pts[sp->start].y;
        int32_t idx = path_new_sub(h);
        if (idx >= 0) {
            path_push_pt(h, sx, sy);
            path_push_pt(h, x, y);
        }
        return;
    }
    path_push_pt(h, x, y);
}

static void path_close(HtmlFx *h) {
    if (h->path_cur < 0) return;
    PathSub *sp = &h->path_subs[h->path_cur];
    if (sp->count > 0) sp->closed = 1;
}

static void path_rect(HtmlFx *h, double x, double y, double w, double hh) {
    int32_t idx = path_new_sub(h);
    if (idx < 0) return;
    path_push_pt(h, x, y);
    path_push_pt(h, x + w, y);
    path_push_pt(h, x + w, y + hh);
    path_push_pt(h, x, y + hh);
    h->path_subs[idx].closed = 1;
}

static double arc_delta(double start, double end, int ccw) {
    double tau = 2.0 * HTMLFX_PI;
    double da = end - start;
    if (!ccw) {
        if (da >= tau) da = tau;
        else {
            da = fmod(da, tau);
            if (da < 0.0) da += tau;
        }
    } else {
        if (da <= -tau) da = -tau;
        else {
            da = fmod(da, tau);
            if (da > 0.0) da -= tau;
        }
    }
    return da;
}

static void path_arc(HtmlFx *h, double cx, double cy, double r, double start, double end, int ccw) {
    if (!(r > 0.0)) return;
    double da = arc_delta(start, end, ccw);
    double sx = cx + r * cos(start);
    double sy = cy + r * sin(start);
    double curx = 0.0, cury = 0.0;
    if (path_current_open(h, &curx, &cury)) {
        path_line_to(h, sx, sy);
    } else {
        path_move_to(h, sx, sy);
    }
    int steps = 0;
    if (fabs(da) > 1e-12) {
        steps = (int)ceil(fabs(da) / (2.0 * HTMLFX_PI) * 24.0);
        if (steps < 1) steps = 1;
        if (steps > 128) steps = 128;
    }
    for (int i = 1; i <= steps; i++) {
        double a = start + da * (double)i / (double)steps;
        path_push_pt(h, cx + r * cos(a), cy + r * sin(a));
    }
}

static void path_ellipse(HtmlFx *h, double cx, double cy, double rx, double ry, double rot,
                         double start, double end, int ccw) {
    if (!(rx > 0.0) || !(ry > 0.0)) return;
    double da = arc_delta(start, end, ccw);
    double cr = cos(rot), sr = sin(rot);
    double cs = cos(start), sn = sin(start);
    double sx = cx + rx * cr * cs - ry * sr * sn;
    double sy = cy + rx * sr * cs + ry * cr * sn;
    double curx = 0.0, cury = 0.0;
    if (path_current_open(h, &curx, &cury)) path_line_to(h, sx, sy);
    else path_move_to(h, sx, sy);
    int steps = 0;
    if (fabs(da) > 1e-12) {
        steps = (int)ceil(fabs(da) / (2.0 * HTMLFX_PI) * 24.0);
        if (steps < 1) steps = 1;
        if (steps > 128) steps = 128;
    }
    for (int i = 1; i <= steps; i++) {
        double a = start + da * (double)i / (double)steps;
        double ca = cos(a), sa = sin(a);
        path_push_pt(h, cx + rx * cr * ca - ry * sr * sa,
                     cy + rx * sr * ca + ry * cr * sa);
    }
}

static void path_quadratic(HtmlFx *h, double cpx, double cpy, double x, double y) {
    double x0 = 0.0, y0 = 0.0;
    if (!path_current_open(h, &x0, &y0)) {
        if (h->path_cur >= 0 && h->path_subs[h->path_cur].count > 0) {
            PathSub *sp = &h->path_subs[h->path_cur];
            x0 = h->path_pts[sp->start].x;
            y0 = h->path_pts[sp->start].y;
            int32_t idx = path_new_sub(h);
            if (idx < 0) return;
            path_push_pt(h, x0, y0);
        } else {
            path_move_to(h, cpx, cpy);
            x0 = cpx; y0 = cpy;
        }
    }
    int steps = 16;
    for (int i = 1; i <= steps; i++) {
        double t = (double)i / (double)steps;
        double u = 1.0 - t;
        double px = u * u * x0 + 2.0 * u * t * cpx + t * t * x;
        double py = u * u * y0 + 2.0 * u * t * cpy + t * t * y;
        path_push_pt(h, px, py);
    }
}

static void path_bezier(HtmlFx *h, double c1x, double c1y, double c2x, double c2y, double x, double y) {
    double x0 = 0.0, y0 = 0.0;
    if (!path_current_open(h, &x0, &y0)) {
        if (h->path_cur >= 0 && h->path_subs[h->path_cur].count > 0) {
            PathSub *sp = &h->path_subs[h->path_cur];
            x0 = h->path_pts[sp->start].x;
            y0 = h->path_pts[sp->start].y;
            int32_t idx = path_new_sub(h);
            if (idx < 0) return;
            path_push_pt(h, x0, y0);
        } else {
            path_move_to(h, c1x, c1y);
            x0 = c1x; y0 = c1y;
        }
    }
    int steps = 16;
    for (int i = 1; i <= steps; i++) {
        double t = (double)i / (double)steps;
        double u = 1.0 - t;
        double px = u * u * u * x0 + 3.0 * u * u * t * c1x + 3.0 * u * t * t * c2x + t * t * t * x;
        double py = u * u * u * y0 + 3.0 * u * u * t * c1y + 3.0 * u * t * t * c2y + t * t * t * y;
        path_push_pt(h, px, py);
    }
}

// Scanline polygon fill of all subpaths with nonzero winding (or even-odd when
// requested). Each subpath is implicitly closed. Pixel centers, no AA.
static void fill_path(HtmlFx *h, int evenodd) {
    int32_t npts = h->path_npts;
    int32_t nsubs = h->path_nsubs;
    if (npts <= 0 || nsubs <= 0) return;
    PathPt *dev = (PathPt *)malloc((size_t)npts * sizeof(PathPt));
    double *xints = (double *)malloc((size_t)npts * sizeof(double));
    int *dirs = (int *)malloc((size_t)npts * sizeof(int));
    if (!dev || !xints || !dirs) {
        free(dev); free(xints); free(dirs);
        return;
    }
    GState *s = &h->st;
    double miny = 1e300, maxy = -1e300;
    for (int32_t i = 0; i < npts; i++) {
        double x = h->path_pts[i].x, y = h->path_pts[i].y;
        double dx = s->a * x + s->c * y + s->e;
        double dy = s->b * x + s->d * y + s->f;
        dev[i].x = dx;
        dev[i].y = dy;
        if (dy < miny) miny = dy;
        if (dy > maxy) maxy = dy;
    }
    int32_t iy0 = (int32_t)floor(miny);
    int32_t iy1 = (int32_t)ceil(maxy);
    if (iy0 < 0) iy0 = 0;
    if (iy1 > h->h) iy1 = h->h;
    for (int32_t y = iy0; y < iy1; y++) {
        double sy = (double)y + 0.5;
        int ni = 0;
        for (int32_t q = 0; q < nsubs; q++) {
            PathSub *sp = &h->path_subs[q];
            int32_t cnt = sp->count;
            if (cnt < 2) continue;
            if (sp->start < 0 || sp->start + cnt > npts) continue;
            for (int32_t i = 0; i < cnt && ni < npts; i++) {
                int32_t j = (i + 1) % cnt;
                double x1 = dev[sp->start + i].x, y1 = dev[sp->start + i].y;
                double x2 = dev[sp->start + j].x, y2 = dev[sp->start + j].y;
                if ((y1 <= sy && y2 > sy) || (y2 <= sy && y1 > sy)) {
                    double t = (sy - y1) / (y2 - y1);
                    xints[ni] = x1 + t * (x2 - x1);
                    dirs[ni] = (y2 > y1) ? 1 : -1;
                    ni++;
                }
            }
        }
        for (int a = 1; a < ni; a++) {
            double vx = xints[a];
            int vd = dirs[a];
            int b = a - 1;
            while (b >= 0 && xints[b] > vx) {
                xints[b + 1] = xints[b];
                dirs[b + 1] = dirs[b];
                b--;
            }
            xints[b + 1] = vx;
            dirs[b + 1] = vd;
        }
        int w = 0;
        for (int k = 0; k + 1 < ni; k++) {
            w += dirs[k];
            int inside = evenodd ? ((w & 1) != 0) : (w != 0);
            if (!inside) continue;
            double xa = xints[k], xb = xints[k + 1];
            if (xb <= xa) continue;
            int32_t px0 = (int32_t)ceil(xa - 0.5);
            int32_t px1 = (int32_t)ceil(xb - 0.5);
            if (px0 < 0) px0 = 0;
            if (px1 > h->w) px1 = h->w;
            for (int32_t x = px0; x < px1; x++) blend_style_px(h, x, y, 0);
        }
    }
    free(dev);
    free(xints);
    free(dirs);
}

// Stroke a single device-space segment between (x0,y0) and (x1,y1).
// cap style: 0 butt, 1 round, 2 square.
static void stroke_segment(HtmlFx *h, double x0, double y0, double x1, double y1,
                           int32_t cap0, int32_t cap1, double hw) {
    if (!(hw > 0.0)) return;
    double dx = x1 - x0, dy = y1 - y0;
    double len = sqrt(dx * dx + dy * dy);
    double minx = (x0 < x1 ? x0 : x1) - hw - 1.0;
    double maxx = (x0 > x1 ? x0 : x1) + hw + 1.0;
    double miny = (y0 < y1 ? y0 : y1) - hw - 1.0;
    double maxy = (y0 > y1 ? y0 : y1) + hw + 1.0;
    int32_t ix0 = (int32_t)floor(minx);
    int32_t ix1 = (int32_t)ceil(maxx);
    int32_t iy0 = (int32_t)floor(miny);
    int32_t iy1 = (int32_t)ceil(maxy);
    if (ix0 < 0) ix0 = 0;
    if (iy0 < 0) iy0 = 0;
    if (ix1 > h->w) ix1 = h->w;
    if (iy1 > h->h) iy1 = h->h;
    if (ix0 >= ix1 || iy0 >= iy1) return;

    if (len < 1e-9) {
        if (cap0 == 0 && cap1 == 0) return;
        int round = (cap0 == 1 || cap1 == 1);
        for (int32_t y = iy0; y < iy1; y++) {
            double py = (double)y + 0.5;
            for (int32_t x = ix0; x < ix1; x++) {
                double px = (double)x + 0.5;
                double rx = px - x0, ry = py - y0;
                int inside;
                if (round) inside = (rx * rx + ry * ry <= hw * hw + 1e-9);
                else inside = (fabs(rx) <= hw + 1e-9 && fabs(ry) <= hw + 1e-9);
                if (inside) blend_style_px(h, x, y, 1);
            }
        }
        return;
    }
    double ux = dx / len, uy = dy / len;
    for (int32_t y = iy0; y < iy1; y++) {
        double py = (double)y + 0.5;
        for (int32_t x = ix0; x < ix1; x++) {
            double px = (double)x + 0.5;
            double rx = px - x0, ry = py - y0;
            double along = rx * ux + ry * uy;
            double perp = fabs(-rx * uy + ry * ux);
            int inside = 0;
            if (along >= 0.0 && along <= len) {
                if (perp <= hw + 1e-9) inside = 1;
            } else if (along < 0.0) {
                if (cap0 == 1) {
                    if (rx * rx + ry * ry <= hw * hw + 1e-9) inside = 1;
                } else if (cap0 == 2) {
                    if (along >= -hw - 1e-9 && perp <= hw + 1e-9) inside = 1;
                }
            } else {
                double qx = px - x1, qy = py - y1;
                if (cap1 == 1) {
                    if (qx * qx + qy * qy <= hw * hw + 1e-9) inside = 1;
                } else if (cap1 == 2) {
                    if (along <= len + hw + 1e-9 && perp <= hw + 1e-9) inside = 1;
                }
            }
            if (inside) blend_style_px(h, x, y, 1);
        }
    }
}

static int32_t join_cap_of(int32_t line_join) {
    if (line_join == 1) return 1; // round
    if (line_join == 2) return 0; // bevel -> butt
    return 2;                     // miter -> square approximation
}

static void stroke_path(HtmlFx *h) {
    int32_t npts = h->path_npts;
    int32_t nsubs = h->path_nsubs;
    if (npts <= 0 || nsubs <= 0) return;
    GState *s = &h->st;
    double det = s->a * s->d - s->b * s->c;
    double scale = sqrt(fabs(det));
    if (!(scale > 0.0)) return;
    double hw = s->line_width * scale * 0.5;
    if (!(hw > 0.0)) return;
    PathPt *dev = (PathPt *)malloc((size_t)npts * sizeof(PathPt));
    if (!dev) return;
    for (int32_t i = 0; i < npts; i++) {
        double x = h->path_pts[i].x, y = h->path_pts[i].y;
        dev[i].x = s->a * x + s->c * y + s->e;
        dev[i].y = s->b * x + s->d * y + s->f;
    }
    for (int32_t q = 0; q < nsubs; q++) {
        PathSub *sp = &h->path_subs[q];
        int32_t cnt = sp->count;
        if (cnt < 1) continue;
        if (sp->start < 0 || sp->start + cnt > npts) continue;
        if (cnt == 1) {
            if (s->line_cap != 0) {
                int32_t c = s->line_cap;
                stroke_segment(h, dev[sp->start].x, dev[sp->start].y,
                               dev[sp->start].x, dev[sp->start].y, c, c, hw);
            }
            continue;
        }
        int32_t segs = sp->closed ? cnt : cnt - 1;
        for (int32_t k = 0; k < segs; k++) {
            int32_t i0 = k, i1 = (k + 1) % cnt;
            int conn0 = sp->closed || k > 0;
            int conn1 = sp->closed || (k + 1 < cnt - 1);
            int32_t cap0 = conn0 ? join_cap_of(s->line_join) : s->line_cap;
            int32_t cap1 = conn1 ? join_cap_of(s->line_join) : s->line_cap;
            stroke_segment(h, dev[sp->start + i0].x, dev[sp->start + i0].y,
                           dev[sp->start + i1].x, dev[sp->start + i1].y, cap0, cap1, hw);
        }
    }
    free(dev);
}

static void stroke_rect_path(HtmlFx *h, double x, double y, double w, double hh) {
    if (w <= 0.0 || hh <= 0.0) return;
    GState *s = &h->st;
    double det = s->a * s->d - s->b * s->c;
    double scale = sqrt(fabs(det));
    if (!(scale > 0.0)) return;
    double hw = s->line_width * scale * 0.5;
    if (!(hw > 0.0)) return;
    double px[4] = { x, x + w, x + w, x };
    double py[4] = { y, y, y + hh, y + hh };
    double dx[4], dy[4];
    for (int i = 0; i < 4; i++) {
        dx[i] = s->a * px[i] + s->c * py[i] + s->e;
        dy[i] = s->b * px[i] + s->d * py[i] + s->f;
    }
    int32_t jc = join_cap_of(s->line_join);
    for (int k = 0; k < 4; k++) {
        int k2 = (k + 1) & 3;
        stroke_segment(h, dx[k], dy[k], dx[k2], dy[k2], jc, jc, hw);
    }
}

// ------------------------------------------------------------------ text

static void composite_argb_bitmap(HtmlFx *h, const uint8_t *bits, int32_t bw, int32_t bh,
                                  int32_t stride, int32_t dx0, int32_t dy0, int32_t stroke_mode) {
    for (int32_t py = 0; py < bh; py++) {
        int32_t ty = dy0 + py;
        if (ty < 0 || ty >= h->h) continue;
        const uint8_t *row = bits + (size_t)py * (size_t)stride;
        for (int32_t px = 0; px < bw; px++) {
            int32_t tx = dx0 + px;
            if (tx < 0 || tx >= h->w) continue;
            uint8_t a = row[px * 4 + 3];
            if (!a) continue;
            uint8_t sr, sg, sb, sa;
            style_color_at(h, stroke_mode, (double)tx + 0.5, (double)ty + 0.5, &sr, &sg, &sb, &sa);
            if (!sa) continue;
            uint32_t fa = ((uint32_t)sa * (uint32_t)a + 127u) / 255u;
            if (!fa) continue;
            blend_px(h, tx, ty, sr, sg, sb, (uint8_t)fa, h->st.global_alpha);
        }
    }
}

static void draw_text_impl(HtmlFx *h, const char *text, double x, double y,
                           double max_width, int32_t stroked) {
    if (!text || !text[0]) return;
    if (!gdip_ensure()) return;
    GState *s = &h->st;
    double det = s->a * s->d - s->b * s->c;
    double scale = sqrt(fabs(det));
    if (!(scale > 0.0)) return;
    double dx = s->a * x + s->c * y + s->e;
    double dy = s->b * x + s->d * y + s->f;
    double font_px = s->font_size * scale;
    if (!(font_px > 0.25)) return;
    if (font_px > 2048.0) font_px = 2048.0;
    int32_t style = (s->font_bold ? 1 : 0) | (s->font_italic ? 2 : 0);
    int wlen = 0;
    uint16_t *wide = utf8_to_wide(text, &wlen);
    if (!wide || wlen <= 0) { free(wide); return; }

    double w = 0.0, ht = 0.0;
    int ok = gdip_measure_wide(h, wide, wlen, s->font_family, font_px, style, &w, &ht);
    if (!ok || !(w > 0.0) || !(ht > 0.0)) {
        w = (double)utf8_count_chars(text) * font_px * 0.6;
        ht = font_px * 1.2;
    }
    if (max_width > 0.0 && w > max_width * scale && w > 0.0) {
        double f = (max_width * scale) / w;
        double nsize = font_px * f;
        if (!(nsize > 0.25)) { free(wide); return; }
        font_px = nsize > 2048.0 ? 2048.0 : nsize;
        double w2 = 0.0, ht2 = 0.0;
        if (gdip_measure_wide(h, wide, wlen, s->font_family, font_px, style, &w2, &ht2) &&
            w2 > 0.0 && ht2 > 0.0) {
            w = w2; ht = ht2;
        } else {
            w = max_width * scale;
            ht = font_px * 1.2;
        }
    }
    double align_off = 0.0;
    if (s->text_align == 2) align_off = -w * 0.5;
    else if (s->text_align == 1) align_off = -w;
    double base_off = 0.0;
    switch (s->text_baseline) {
        case 1: case 2: base_off = 0.0; break;
        case 3: base_off = ht * 0.5; break;
        case 4: case 5: base_off = ht; break;
        default: base_off = ht * 0.8; break;
    }
    double anchor_x = dx + align_off;
    double anchor_y = dy - base_off;
    int32_t pad = 3;
    int32_t bw = (int32_t)ceil(w) + pad * 2;
    int32_t bh = (int32_t)ceil(ht) + pad * 2;
    if (bw <= 0 || bh <= 0) { free(wide); return; }
    if (bw > 4096 || bh > 4096) { free(wide); return; }
    int32_t dest_x = (int32_t)floor(anchor_x + 0.5) - pad;
    int32_t dest_y = (int32_t)floor(anchor_y + 0.5) - pad;

    void *bmp = NULL, *gfx = NULL, *brush = NULL, *path = NULL, *pen = NULL;
    int st = g_gapi.create_bmp(bw, bh, bw * 4, PARGB32, NULL, &bmp);
    if (st != 0 || !bmp) { free(wide); return; }
    st = g_gapi.get_gfx(bmp, &gfx);
    if (st != 0 || !gfx) goto cleanup;
    if (g_gapi.set_text_hint) g_gapi.set_text_hint(gfx, 4 /* AntiAlias */);
    FxRectF layout;
    layout.X = (float)pad;
    layout.Y = (float)pad;
    layout.Width = 8192.0f;
    layout.Height = 8192.0f;
    if (!stroked) {
        void *font = gdip_get_font(h, s->font_family, font_px, style);
        if (!font) goto cleanup;
        if (g_gapi.create_solid_fill(0xFFFFFFFFu, &brush) != 0 || !brush) goto cleanup;
        if (g_gapi.draw_string(gfx, wide, wlen, font, &layout, NULL, brush) != 0) goto cleanup;
    } else {
        int drew = 0;
        if (g_gapi.create_path && g_gapi.add_path_string && g_gapi.create_pen &&
            g_gapi.draw_path && g_gapi.delete_path && g_gapi.delete_pen) {
            void *fam = gdip_get_family(h, s->font_family);
            if (fam && g_gapi.create_path(0, &path) == 0 && path) {
                if (g_gapi.add_path_string(path, wide, wlen, fam, style, (float)font_px,
                                           &layout, NULL) == 0) {
                    double lw = s->line_width * scale;
                    if (!(lw > 0.0)) lw = 1.0;
                    if (g_gapi.create_pen(0xFFFFFFFFu, (float)lw, GP_UNIT_PIXEL, &pen) == 0 && pen) {
                        if (g_gapi.draw_path(gfx, pen, path) == 0) drew = 1;
                    }
                }
            }
        }
        if (!drew) {
            void *font = gdip_get_font(h, s->font_family, font_px, style);
            if (!font) goto cleanup;
            if (g_gapi.create_solid_fill(0xFFFFFFFFu, &brush) != 0 || !brush) goto cleanup;
            if (g_gapi.draw_string(gfx, wide, wlen, font, &layout, NULL, brush) != 0) goto cleanup;
        }
    }
    {
        FxRectI lr;
        lr.X = 0; lr.Y = 0; lr.Width = bw; lr.Height = bh;
        FxBitmapData bd;
        memset(&bd, 0, sizeof bd);
        if (g_gapi.lock_bits(bmp, &lr, 1 /* Read */, PARGB32, &bd) == 0 && bd.Scan0) {
            composite_argb_bitmap(h, (const uint8_t *)bd.Scan0, bw, bh, bd.Stride,
                                  dest_x, dest_y, stroked);
            g_gapi.unlock_bits(bmp, &bd);
        }
    }
cleanup:
    if (pen && g_gapi.delete_pen) g_gapi.delete_pen(pen);
    if (path && g_gapi.delete_path) g_gapi.delete_path(path);
    if (brush) g_gapi.delete_brush(brush);
    if (gfx) g_gapi.delete_gfx(gfx);
    if (bmp) g_gapi.dispose_image(bmp);
    free(wide);
}

// ------------------------------------------------------------------ font shorthand parser

static void str_copy_trim(const char *s, size_t start, size_t end, char *out, size_t cap) {
    while (start < end && (unsigned char)s[start] <= ' ') start++;
    while (end > start && (unsigned char)s[end - 1] <= ' ') end--;
    size_t n = end - start;
    if (n >= cap) n = cap - 1;
    memcpy(out, s + start, n);
    out[n] = 0;
}

static int ci_eq(const char *a, const char *b) {
    while (*a && *b) {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
        a++; b++;
    }
    return *a == 0 && *b == 0;
}

static void parse_font_css(const char *s, double *out_size, int32_t *out_bold, int32_t *out_italic,
                           char *out_family, size_t famcap, char *out_norm, size_t normcap) {
    double size = 10.0;
    int32_t bold = 0, italic = 0;
    char family[64];
    snprintf(family, sizeof family, "%s", "sans-serif");
    if (out_norm && normcap) {
        if (!s) s = "";
        size_t len = strlen(s);
        str_copy_trim(s, 0, len, out_norm, normcap);
    }
    if (!s) s = "";
    const char *p = s;
    while (*p && (unsigned char)*p <= ' ') p++;
    while (*p) {
        while (*p && (unsigned char)*p <= ' ') p++;
        if (!*p) break;
        const char *tok = p;
        while (*p && (unsigned char)*p > ' ') p++;
        size_t tlen = (size_t)(p - tok);
        int starts_num = (*tok >= '0' && *tok <= '9') ||
                         (*tok == '.' && tlen > 1 && tok[1] >= '0' && tok[1] <= '9');
        if (starts_num) {
            const char *q = tok;
            const char *tend = tok + tlen;
            double val = 0.0;
            int any = 0;
            while (q < tend && *q >= '0' && *q <= '9') { val = val * 10.0 + (double)(*q - '0'); q++; any = 1; }
            if (q < tend && *q == '.') {
                q++;
                double sc = 0.1;
                while (q < tend && *q >= '0' && *q <= '9') { val += (double)(*q - '0') * sc; sc *= 0.1; q++; any = 1; }
            }
            if (!any) { continue; }
            int has_unit = (q < tend && ((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z')));
            if (!has_unit && q == tend && val >= 100.0 && val <= 900.0) {
                bold = (val >= 600.0) ? 1 : 0;
                continue;
            }
            double px = val;
            if (has_unit) {
                char unit[8];
                int k = 0;
                const char *u = q;
                while (u < tend && ((*u >= 'a' && *u <= 'z') || (*u >= 'A' && *u <= 'Z')) && k < 7) {
                    char c = *u++;
                    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
                    unit[k++] = c;
                }
                unit[k] = 0;
                if (strcmp(unit, "pt") == 0) px = val * 96.0 / 72.0;
                else if (strcmp(unit, "pc") == 0) px = val * 16.0;
                else if (strcmp(unit, "in") == 0) px = val * 96.0;
                else if (strcmp(unit, "cm") == 0) px = val * 96.0 / 2.54;
                else if (strcmp(unit, "mm") == 0) px = val * 96.0 / 25.4;
                else if (strcmp(unit, "em") == 0 || strcmp(unit, "rem") == 0) px = val * 16.0;
                else if (strcmp(unit, "%") == 0) px = val * 16.0 / 100.0;
            }
            if (px > 0.1) size = px;
            // Rest of the shorthand is the font family list; take the first.
            while (*p && (unsigned char)*p <= ' ') p++;
            const char *qq = p;
            while (*qq && (unsigned char)*qq <= ' ') qq++;
            char fam[64];
            size_t fl = 0;
            if (*qq == '\'' || *qq == '"') {
                char quote = *qq++;
                const char *fs = qq;
                while (*qq && *qq != quote) qq++;
                str_copy_trim(fs, 0, (size_t)(qq - fs), fam, sizeof fam);
                fl = strlen(fam);
            } else {
                const char *fs = qq;
                while (*qq && *qq != ',') qq++;
                const char *fe = qq;
                str_copy_trim(fs, 0, (size_t)(fe - fs), fam, sizeof fam);
                fl = strlen(fam);
            }
            if (fl == 0) snprintf(fam, sizeof fam, "%s", "sans-serif");
            snprintf(family, sizeof family, "%s", fam);
            break;
        }
        char low[32];
        size_t l = tlen < sizeof low - 1 ? tlen : sizeof low - 1;
        for (size_t i = 0; i < l; i++) {
            char c = tok[i];
            if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
            low[i] = c;
        }
        low[l] = 0;
        if (ci_eq(low, "bold") || ci_eq(low, "bolder")) bold = 1;
        else if (ci_eq(low, "italic") || ci_eq(low, "oblique")) italic = 1;
        else if (ci_eq(low, "lighter") || ci_eq(low, "normal")) {
            if (ci_eq(low, "normal")) { /* leave other flags untouched */ }
            else bold = 0;
        }
    }
    *out_size = size;
    *out_bold = bold;
    *out_italic = italic;
    if (out_family) snprintf(out_family, famcap, "%s", family);
}

// ------------------------------------------------------------------ JS natives

static HtmlFx *fx_of(JSContext *ctx) {
    return (HtmlFx *)JS_GetContextOpaque(ctx);
}

static JSValue js_fx_canvas_w(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th; (void)argc; (void)argv;
    HtmlFx *h = fx_of(ctx);
    return JS_NewInt32(ctx, h ? h->w : 0);
}

static JSValue js_fx_canvas_h(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th; (void)argc; (void)argv;
    HtmlFx *h = fx_of(ctx);
    return JS_NewInt32(ctx, h ? h->h : 0);
}

static JSValue set_style_common(JSContext *ctx, HtmlFx *h, JSValueConst v, int32_t stroke_mode) {
    if (!h) return JS_NewInt32(ctx, 0);
    GState *s = &h->st;
    if (JS_IsString(v)) {
        const char *str = JS_ToCString(ctx, v);
        if (!str) return JS_NewInt32(ctx, 0);
        uint8_t r = 0, g = 0, b = 0, a = 0;
        int ok = parse_css_color(str, &r, &g, &b, &a);
        if (ok) {
            if (stroke_mode) {
                if (s->stroke_grad) { grad_unref(s->stroke_grad); s->stroke_grad = NULL; }
                s->sr = r; s->sg = g; s->sb = b; s->sa = a;
                snprintf(s->stroke_str, sizeof s->stroke_str, "%s", str);
            } else {
                if (s->fill_grad) { grad_unref(s->fill_grad); s->fill_grad = NULL; }
                s->fr = r; s->fg = g; s->fb = b; s->fa = a;
                snprintf(s->fill_str, sizeof s->fill_str, "%s", str);
            }
        }
        JS_FreeCString(ctx, str);
        return JS_NewInt32(ctx, ok);
    }
    if (JS_IsObject(v)) {
        Gradient *g = (Gradient *)JS_GetOpaque(v, h->grad_class_id);
        if (g) {
            grad_ref(g);
            if (stroke_mode) {
                if (s->stroke_grad) grad_unref(s->stroke_grad);
                s->stroke_grad = g;
                snprintf(s->stroke_str, sizeof s->stroke_str, "%s",
                         g->kind ? "radial-gradient" : "linear-gradient");
            } else {
                if (s->fill_grad) grad_unref(s->fill_grad);
                s->fill_grad = g;
                snprintf(s->fill_str, sizeof s->fill_str, "%s",
                         g->kind ? "radial-gradient" : "linear-gradient");
            }
            return JS_NewInt32(ctx, 1);
        }
    }
    return JS_NewInt32(ctx, 0);
}

static JSValue js_fx_set_fill_style(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h || argc < 1) return JS_NewInt32(ctx, 0);
    return set_style_common(ctx, h, argv[0], 0);
}

static JSValue js_fx_get_fill_style(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th; (void)argc; (void)argv;
    HtmlFx *h = fx_of(ctx);
    return JS_NewString(ctx, h ? h->st.fill_str : "#000000");
}

static JSValue js_fx_set_stroke_style(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h || argc < 1) return JS_NewInt32(ctx, 0);
    return set_style_common(ctx, h, argv[0], 1);
}

static JSValue js_fx_get_stroke_style(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th; (void)argc; (void)argv;
    HtmlFx *h = fx_of(ctx);
    return JS_NewString(ctx, h ? h->st.stroke_str : "#000000");
}

static JSValue js_fx_set_global_alpha(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h) return JS_UNDEFINED;
    double a = arg_num(ctx, argc, argv, 0, 1.0);
    if (!(a >= 0.0)) a = 0.0;
    if (a > 1.0) a = 1.0;
    h->st.global_alpha = a;
    return JS_UNDEFINED;
}

static JSValue js_fx_get_global_alpha(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th; (void)argc; (void)argv;
    HtmlFx *h = fx_of(ctx);
    return JS_NewFloat64(ctx, h ? h->st.global_alpha : 1.0);
}

static JSValue js_fx_set_line_width(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h) return JS_UNDEFINED;
    double w = arg_num(ctx, argc, argv, 0, -1.0);
    if (w > 0.0 && isfinite(w)) h->st.line_width = w;
    return JS_UNDEFINED;
}

static JSValue js_fx_get_line_width(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th; (void)argc; (void)argv;
    HtmlFx *h = fx_of(ctx);
    return JS_NewFloat64(ctx, h ? h->st.line_width : 1.0);
}

static JSValue js_fx_set_line_cap(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h || argc < 1) return JS_UNDEFINED;
    const char *s = JS_ToCString(ctx, argv[0]);
    if (!s) return JS_UNDEFINED;
    char low[32];
    size_t n = strlen(s);
    if (n >= sizeof low) n = sizeof low - 1;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        low[i] = c;
    }
    low[n] = 0;
    while (n > 0 && (unsigned char)low[n - 1] <= ' ') low[--n] = 0;
    if (strcmp(low, "butt") == 0) h->st.line_cap = 0;
    else if (strcmp(low, "round") == 0) h->st.line_cap = 1;
    else if (strcmp(low, "square") == 0) h->st.line_cap = 2;
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}

static JSValue js_fx_get_line_cap(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th; (void)argc; (void)argv;
    HtmlFx *h = fx_of(ctx);
    int32_t c = h ? h->st.line_cap : 0;
    return JS_NewString(ctx, c == 1 ? "round" : (c == 2 ? "square" : "butt"));
}

static JSValue js_fx_set_line_join(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h || argc < 1) return JS_UNDEFINED;
    const char *s = JS_ToCString(ctx, argv[0]);
    if (!s) return JS_UNDEFINED;
    char low[32];
    size_t n = strlen(s);
    if (n >= sizeof low) n = sizeof low - 1;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        low[i] = c;
    }
    low[n] = 0;
    while (n > 0 && (unsigned char)low[n - 1] <= ' ') low[--n] = 0;
    if (strcmp(low, "miter") == 0) h->st.line_join = 0;
    else if (strcmp(low, "round") == 0) h->st.line_join = 1;
    else if (strcmp(low, "bevel") == 0) h->st.line_join = 2;
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}

static JSValue js_fx_get_line_join(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th; (void)argc; (void)argv;
    HtmlFx *h = fx_of(ctx);
    int32_t j = h ? h->st.line_join : 0;
    return JS_NewString(ctx, j == 1 ? "round" : (j == 2 ? "bevel" : "miter"));
}

static JSValue js_fx_set_font(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h || argc < 1) return JS_UNDEFINED;
    const char *s = JS_ToCString(ctx, argv[0]);
    if (!s) return JS_UNDEFINED;
    double size = 10.0;
    int32_t bold = 0, italic = 0;
    char family[64];
    char norm[96];
    parse_font_css(s, &size, &bold, &italic, family, sizeof family, norm, sizeof norm);
    if (norm[0] == 0) snprintf(norm, sizeof norm, "%s", "10px sans-serif");
    h->st.font_size = size;
    h->st.font_bold = bold;
    h->st.font_italic = italic;
    snprintf(h->st.font_family, sizeof h->st.font_family, "%s", family);
    snprintf(h->st.font_str, sizeof h->st.font_str, "%s", norm);
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}

static JSValue js_fx_get_font(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th; (void)argc; (void)argv;
    HtmlFx *h = fx_of(ctx);
    return JS_NewString(ctx, h ? h->st.font_str : "10px sans-serif");
}

static JSValue js_fx_set_text_align(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h || argc < 1) return JS_UNDEFINED;
    const char *s = JS_ToCString(ctx, argv[0]);
    if (!s) return JS_UNDEFINED;
    char low[32];
    size_t n = strlen(s);
    if (n >= sizeof low) n = sizeof low - 1;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        low[i] = c;
    }
    low[n] = 0;
    while (n > 0 && (unsigned char)low[n - 1] <= ' ') low[--n] = 0;
    if (strcmp(low, "left") == 0 || strcmp(low, "start") == 0) h->st.text_align = 0;
    else if (strcmp(low, "right") == 0 || strcmp(low, "end") == 0) h->st.text_align = 1;
    else if (strcmp(low, "center") == 0) h->st.text_align = 2;
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}

static JSValue js_fx_get_text_align(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th; (void)argc; (void)argv;
    HtmlFx *h = fx_of(ctx);
    int32_t a = h ? h->st.text_align : 0;
    return JS_NewString(ctx, a == 2 ? "center" : (a == 1 ? "right" : "left"));
}

static JSValue js_fx_set_text_baseline(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h || argc < 1) return JS_UNDEFINED;
    const char *s = JS_ToCString(ctx, argv[0]);
    if (!s) return JS_UNDEFINED;
    char low[32];
    size_t n = strlen(s);
    if (n >= sizeof low) n = sizeof low - 1;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        low[i] = c;
    }
    low[n] = 0;
    while (n > 0 && (unsigned char)low[n - 1] <= ' ') low[--n] = 0;
    if (strcmp(low, "alphabetic") == 0) h->st.text_baseline = 0;
    else if (strcmp(low, "top") == 0) h->st.text_baseline = 1;
    else if (strcmp(low, "hanging") == 0) h->st.text_baseline = 2;
    else if (strcmp(low, "middle") == 0) h->st.text_baseline = 3;
    else if (strcmp(low, "bottom") == 0) h->st.text_baseline = 4;
    else if (strcmp(low, "ideographic") == 0) h->st.text_baseline = 5;
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}

static JSValue js_fx_get_text_baseline(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th; (void)argc; (void)argv;
    HtmlFx *h = fx_of(ctx);
    static const char *names[] = { "alphabetic", "top", "hanging", "middle", "bottom", "ideographic" };
    int32_t b = h ? h->st.text_baseline : 0;
    if (b < 0 || b > 5) b = 0;
    return JS_NewString(ctx, names[b]);
}

static JSValue js_fx_fill_rect(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h) return JS_UNDEFINED;
    double x = arg_num(ctx, argc, argv, 0, 0.0);
    double y = arg_num(ctx, argc, argv, 1, 0.0);
    double w = arg_num(ctx, argc, argv, 2, 0.0);
    double hh = arg_num(ctx, argc, argv, 3, 0.0);
    rect_transformed(h, x, y, w, hh, 0);
    return JS_UNDEFINED;
}

static JSValue js_fx_clear_rect(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h) return JS_UNDEFINED;
    double x = arg_num(ctx, argc, argv, 0, 0.0);
    double y = arg_num(ctx, argc, argv, 1, 0.0);
    double w = arg_num(ctx, argc, argv, 2, 0.0);
    double hh = arg_num(ctx, argc, argv, 3, 0.0);
    rect_transformed(h, x, y, w, hh, 1);
    return JS_UNDEFINED;
}

static JSValue js_fx_stroke_rect(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h) return JS_UNDEFINED;
    double x = arg_num(ctx, argc, argv, 0, 0.0);
    double y = arg_num(ctx, argc, argv, 1, 0.0);
    double w = arg_num(ctx, argc, argv, 2, 0.0);
    double hh = arg_num(ctx, argc, argv, 3, 0.0);
    stroke_rect_path(h, x, y, w, hh);
    return JS_UNDEFINED;
}

static JSValue js_fx_begin_path(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th; (void)argc; (void)argv;
    HtmlFx *h = fx_of(ctx);
    if (h) path_reset(h);
    return JS_UNDEFINED;
}

static JSValue js_fx_rect(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h) return JS_UNDEFINED;
    double x = arg_num(ctx, argc, argv, 0, 0.0);
    double y = arg_num(ctx, argc, argv, 1, 0.0);
    double w = arg_num(ctx, argc, argv, 2, 0.0);
    double hh = arg_num(ctx, argc, argv, 3, 0.0);
    path_rect(h, x, y, w, hh);
    return JS_UNDEFINED;
}

static JSValue js_fx_move_to(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h) return JS_UNDEFINED;
    path_move_to(h, arg_num(ctx, argc, argv, 0, 0.0), arg_num(ctx, argc, argv, 1, 0.0));
    return JS_UNDEFINED;
}

static JSValue js_fx_line_to(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h) return JS_UNDEFINED;
    path_line_to(h, arg_num(ctx, argc, argv, 0, 0.0), arg_num(ctx, argc, argv, 1, 0.0));
    return JS_UNDEFINED;
}

static JSValue js_fx_close_path(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th; (void)argc; (void)argv;
    HtmlFx *h = fx_of(ctx);
    if (h) path_close(h);
    return JS_UNDEFINED;
}

static JSValue js_fx_arc(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h) return JS_UNDEFINED;
    double x = arg_num(ctx, argc, argv, 0, 0.0);
    double y = arg_num(ctx, argc, argv, 1, 0.0);
    double r = arg_num(ctx, argc, argv, 2, 0.0);
    double s = arg_num(ctx, argc, argv, 3, 0.0);
    double e = arg_num(ctx, argc, argv, 4, 0.0);
    int ccw = arg_num(ctx, argc, argv, 5, 0.0) != 0.0 ? 1 : 0;
    path_arc(h, x, y, r, s, e, ccw);
    return JS_UNDEFINED;
}

static JSValue js_fx_arc_to(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h) return JS_UNDEFINED;
    double x1 = arg_num(ctx, argc, argv, 0, 0.0);
    double y1 = arg_num(ctx, argc, argv, 1, 0.0);
    // Approximation: treat as a lineTo to the first control point.
    path_line_to(h, x1, y1);
    return JS_UNDEFINED;
}

static JSValue js_fx_quadratic_curve_to(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h) return JS_UNDEFINED;
    double cpx = arg_num(ctx, argc, argv, 0, 0.0);
    double cpy = arg_num(ctx, argc, argv, 1, 0.0);
    double x = arg_num(ctx, argc, argv, 2, 0.0);
    double y = arg_num(ctx, argc, argv, 3, 0.0);
    path_quadratic(h, cpx, cpy, x, y);
    return JS_UNDEFINED;
}

static JSValue js_fx_bezier_curve_to(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h) return JS_UNDEFINED;
    double c1x = arg_num(ctx, argc, argv, 0, 0.0);
    double c1y = arg_num(ctx, argc, argv, 1, 0.0);
    double c2x = arg_num(ctx, argc, argv, 2, 0.0);
    double c2y = arg_num(ctx, argc, argv, 3, 0.0);
    double x = arg_num(ctx, argc, argv, 4, 0.0);
    double y = arg_num(ctx, argc, argv, 5, 0.0);
    path_bezier(h, c1x, c1y, c2x, c2y, x, y);
    return JS_UNDEFINED;
}

static JSValue js_fx_ellipse(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h) return JS_UNDEFINED;
    double x = arg_num(ctx, argc, argv, 0, 0.0);
    double y = arg_num(ctx, argc, argv, 1, 0.0);
    double rx = arg_num(ctx, argc, argv, 2, 0.0);
    double ry = arg_num(ctx, argc, argv, 3, 0.0);
    double rot = arg_num(ctx, argc, argv, 4, 0.0);
    double s = arg_num(ctx, argc, argv, 5, 0.0);
    double e = arg_num(ctx, argc, argv, 6, 0.0);
    int ccw = arg_num(ctx, argc, argv, 7, 0.0) != 0.0 ? 1 : 0;
    path_ellipse(h, x, y, rx, ry, rot, s, e, ccw);
    return JS_UNDEFINED;
}

static JSValue js_fx_fill(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h) return JS_UNDEFINED;
    int evenodd = 0;
    if (argc > 0) {
        double r = arg_num(ctx, argc, argv, 0, 0.0);
        evenodd = (r != 0.0);
    }
    fill_path(h, evenodd);
    return JS_UNDEFINED;
}

static JSValue js_fx_stroke(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th; (void)argc; (void)argv;
    HtmlFx *h = fx_of(ctx);
    if (h) stroke_path(h);
    return JS_UNDEFINED;
}

// __htmlfx_hold_path(1) puts the current path aside and starts an empty one;
// __htmlfx_hold_path(0) brings it back. For drawing a Path2D.
static JSValue js_fx_hold_path(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h) return JS_UNDEFINED;
    if (arg_num(ctx, argc, argv, 0, 0.0) != 0.0) {
        size_t pts = (size_t)h->path_npts * sizeof(PathPt), subs = (size_t)h->path_nsubs * sizeof(PathSub);
        free(h->held);
        h->held = (char *)malloc(pts + subs + 1u);
        if (!h->held) return JS_UNDEFINED;
        memcpy(h->held, h->path_pts, pts);
        memcpy(h->held + pts, h->path_subs, subs);
        h->held_npts = h->path_npts;
        h->held_nsubs = h->path_nsubs;
        h->held_cur = h->path_cur;
        path_reset(h);
    } else if (h->held) {
        size_t pts = (size_t)h->held_npts * sizeof(PathPt);
        memcpy(h->path_pts, h->held, pts);
        memcpy(h->path_subs, h->held + pts, (size_t)h->held_nsubs * sizeof(PathSub));
        h->path_npts = h->held_npts;
        h->path_nsubs = h->held_nsubs;
        h->path_cur = h->held_cur;
        free(h->held);
        h->held = NULL;
    }
    return JS_UNDEFINED;
}

// __htmlfx_clip(): from now on only the box around the current path is drawn in.
static JSValue js_fx_clip(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th; (void)argc; (void)argv;
    HtmlFx *h = fx_of(ctx);
    if (!h) return JS_UNDEFINED;
    GState *s = &h->st;
    double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
    for (int32_t i = 0; i < h->path_npts; i++) {
        double x = h->path_pts[i].x, y = h->path_pts[i].y;
        double dx = s->a * x + s->c * y + s->e, dy = s->b * x + s->d * y + s->f;
        if (!(fabs(dx) < 1e8) || !(fabs(dy) < 1e8)) return JS_UNDEFINED;
        x0 = fmin(x0, dx); x1 = fmax(x1, dx);
        y0 = fmin(y0, dy); y1 = fmax(y1, dy);
    }
    if (x0 > x1) x0 = y0 = x1 = y1 = 0.0; // an empty path leaves nothing
    int32_t cx0 = (int32_t)floor(x0 + 0.5), cy0 = (int32_t)floor(y0 + 0.5);
    int32_t cx1 = (int32_t)floor(x1 + 0.5), cy1 = (int32_t)floor(y1 + 0.5);
    if (cx0 > s->clip_x0) s->clip_x0 = cx0;
    if (cy0 > s->clip_y0) s->clip_y0 = cy0;
    if (cx1 < s->clip_x1) s->clip_x1 = cx1;
    if (cy1 < s->clip_y1) s->clip_y1 = cy1;
    return JS_UNDEFINED;
}

// __htmlfx_get_transform() -> [a, b, c, d, e, f]
static JSValue js_fx_get_transform(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th; (void)argc; (void)argv;
    HtmlFx *h = fx_of(ctx);
    JSValue a = JS_NewArray(ctx);
    if (!h) return a;
    const double m[6] = {h->st.a, h->st.b, h->st.c, h->st.d, h->st.e, h->st.f};
    for (uint32_t i = 0; i < 6u; i++) JS_SetPropertyUint32(ctx, a, i, JS_NewFloat64(ctx, m[i]));
    return a;
}

static JSValue js_fx_save(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th; (void)argc; (void)argv;
    HtmlFx *h = fx_of(ctx);
    if (!h) return JS_UNDEFINED;
    if (h->sp < HTMLFX_MAX_STACK) {
        GState copy = h->st;
        gstate_retain(&copy);
        h->stack[h->sp++] = copy;
    }
    return JS_UNDEFINED;
}

static JSValue js_fx_restore(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th; (void)argc; (void)argv;
    HtmlFx *h = fx_of(ctx);
    if (!h) return JS_UNDEFINED;
    if (h->sp > 0) {
        gstate_release_grads(&h->st);
        h->st = h->stack[--h->sp];
    }
    return JS_UNDEFINED;
}

static JSValue js_fx_translate(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h) return JS_UNDEFINED;
    double tx = arg_num(ctx, argc, argv, 0, 0.0);
    double ty = arg_num(ctx, argc, argv, 1, 0.0);
    GState *s = &h->st;
    s->e += s->a * tx + s->c * ty;
    s->f += s->b * tx + s->d * ty;
    return JS_UNDEFINED;
}

static JSValue js_fx_scale(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h) return JS_UNDEFINED;
    double sx = arg_num(ctx, argc, argv, 0, 1.0);
    double sy = arg_num(ctx, argc, argv, 1, 1.0);
    GState *s = &h->st;
    s->a *= sx;
    s->b *= sx;
    s->c *= sy;
    s->d *= sy;
    return JS_UNDEFINED;
}

static JSValue js_fx_rotate(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h) return JS_UNDEFINED;
    double ang = arg_num(ctx, argc, argv, 0, 0.0);
    double cs = cos(ang), sn = sin(ang);
    GState *s = &h->st;
    double na = s->a * cs + s->c * sn;
    double nb = s->b * cs + s->d * sn;
    double nc = -s->a * sn + s->c * cs;
    double nd = -s->b * sn + s->d * cs;
    s->a = na; s->b = nb; s->c = nc; s->d = nd;
    return JS_UNDEFINED;
}

static JSValue js_fx_transform(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h) return JS_UNDEFINED;
    double a2 = arg_num(ctx, argc, argv, 0, 1.0);
    double b2 = arg_num(ctx, argc, argv, 1, 0.0);
    double c2 = arg_num(ctx, argc, argv, 2, 0.0);
    double d2 = arg_num(ctx, argc, argv, 3, 1.0);
    double e2 = arg_num(ctx, argc, argv, 4, 0.0);
    double f2 = arg_num(ctx, argc, argv, 5, 0.0);
    GState *s = &h->st;
    double na = s->a * a2 + s->c * b2;
    double nb = s->b * a2 + s->d * b2;
    double nc = s->a * c2 + s->c * d2;
    double nd = s->b * c2 + s->d * d2;
    double ne = s->a * e2 + s->c * f2 + s->e;
    double nf = s->b * e2 + s->d * f2 + s->f;
    s->a = na; s->b = nb; s->c = nc; s->d = nd; s->e = ne; s->f = nf;
    return JS_UNDEFINED;
}

static JSValue js_fx_set_transform(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h) return JS_UNDEFINED;
    GState *s = &h->st;
    s->a = arg_num(ctx, argc, argv, 0, 1.0);
    s->b = arg_num(ctx, argc, argv, 1, 0.0);
    s->c = arg_num(ctx, argc, argv, 2, 0.0);
    s->d = arg_num(ctx, argc, argv, 3, 1.0);
    s->e = arg_num(ctx, argc, argv, 4, 0.0);
    s->f = arg_num(ctx, argc, argv, 5, 0.0);
    return JS_UNDEFINED;
}

static JSValue js_fx_reset_transform(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th; (void)argc; (void)argv;
    HtmlFx *h = fx_of(ctx);
    if (!h) return JS_UNDEFINED;
    h->st.a = 1.0; h->st.b = 0.0; h->st.c = 0.0; h->st.d = 1.0; h->st.e = 0.0; h->st.f = 0.0;
    return JS_UNDEFINED;
}

// __htmlfx_put_image_data(data, w, h, dx, dy): raw RGBA8 copy, no transform,
// no globalAlpha, no blending. `data` is a Uint8ClampedArray/Uint8Array (fast
// path) or a plain JS array.
static JSValue js_fx_put_image_data(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h || argc < 1) return JS_UNDEFINED;
    int32_t dw = 0, dh = 0, dx = 0, dy = 0;
    if (argc > 1) JS_ToInt32(ctx, &dw, argv[1]);
    if (argc > 2) JS_ToInt32(ctx, &dh, argv[2]);
    if (argc > 3) JS_ToInt32(ctx, &dx, argv[3]);
    if (argc > 4) JS_ToInt32(ctx, &dy, argv[4]);
    if (dw <= 0 || dh <= 0) return JS_UNDEFINED;
    if (dw > HTMLFX_MAX_DIM || dh > HTMLFX_MAX_DIM) return JS_UNDEFINED;

    const uint8_t *src = NULL;
    size_t src_len = 0;
    JSValue ab = JS_UNDEFINED;
    if (JS_GetTypedArrayType(argv[0]) >= 0) {
        size_t boff = 0, blen = 0, bpe = 1;
        ab = JS_GetTypedArrayBuffer(ctx, argv[0], &boff, &blen, &bpe);
        if (!JS_IsUndefined(ab) && !JS_IsException(ab)) {
            size_t sz = 0;
            uint8_t *p = JS_GetArrayBuffer(ctx, &sz, ab);
            if (p && bpe == 1 && boff <= sz && blen <= sz - boff) {
                src = p + boff;
                src_len = blen;
            }
        } else {
            JS_FreeValue(ctx, ab);
            ab = JS_UNDEFINED;
        }
    }

    for (int32_t y = 0; y < dh; y++) {
        int32_t ty = dy + y;
        if (ty < 0 || ty >= h->h) continue;
        for (int32_t x = 0; x < dw; x++) {
            int32_t tx = dx + x;
            if (tx < 0 || tx >= h->w) continue;
            size_t si = ((size_t)y * (size_t)dw + (size_t)x) * 4;
            uint8_t r = 0, g = 0, b = 0, a = 0;
            if (src) {
                if (si + 3 < src_len) {
                    r = src[si]; g = src[si + 1]; b = src[si + 2]; a = src[si + 3];
                }
            } else {
                r = js_prop_u8(ctx, argv[0], si);
                g = js_prop_u8(ctx, argv[0], si + 1);
                b = js_prop_u8(ctx, argv[0], si + 2);
                a = js_prop_u8(ctx, argv[0], si + 3);
            }
            uint8_t *p = h->fb + ((size_t)ty * (size_t)h->w + (size_t)tx) * 4;
            p[0] = r; p[1] = g; p[2] = b; p[3] = a;
        }
    }
    JS_FreeValue(ctx, ab);
    return JS_UNDEFINED;
}

static JSValue js_fx_get_image_data(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h || argc < 5) return JS_UNDEFINED;
    int32_t gx = (int32_t)arg_num(ctx, argc, argv, 0, 0.0);
    int32_t gy = (int32_t)arg_num(ctx, argc, argv, 1, 0.0);
    int32_t gw = (int32_t)arg_num(ctx, argc, argv, 2, 0.0);
    int32_t gh = (int32_t)arg_num(ctx, argc, argv, 3, 0.0);
    if (gw <= 0 || gh <= 0) return JS_UNDEFINED;
    if (gw > 8192 || gh > 8192) return JS_UNDEFINED;
    if (JS_GetTypedArrayType(argv[4]) < 0) return JS_UNDEFINED;
    size_t boff = 0, blen = 0, bpe = 1;
    JSValue ab = JS_GetTypedArrayBuffer(ctx, argv[4], &boff, &blen, &bpe);
    if (JS_IsUndefined(ab) || JS_IsException(ab) || bpe != 1) {
        JS_FreeValue(ctx, ab);
        return JS_UNDEFINED;
    }
    size_t sz = 0;
    uint8_t *p = JS_GetArrayBuffer(ctx, &sz, ab);
    if (!p || boff > sz || blen > sz - boff) {
        JS_FreeValue(ctx, ab);
        return JS_UNDEFINED;
    }
    uint8_t *out = p + boff;
    size_t need = (size_t)gw * (size_t)gh * 4u;
    if (blen < need) need = blen;
    for (int32_t y = 0; y < gh; y++) {
        int32_t sy = gy + y;
        for (int32_t x = 0; x < gw; x++) {
            int32_t sx = gx + x;
            size_t oi = ((size_t)y * (size_t)gw + (size_t)x) * 4u;
            if (oi + 3 >= need) continue;
            if (sx >= 0 && sy >= 0 && sx < h->w && sy < h->h) {
                const uint8_t *src = h->fb + ((size_t)sy * (size_t)h->w + (size_t)sx) * 4u;
                out[oi] = src[0]; out[oi + 1] = src[1]; out[oi + 2] = src[2]; out[oi + 3] = src[3];
            } else {
                out[oi] = 0; out[oi + 1] = 0; out[oi + 2] = 0; out[oi + 3] = 0;
            }
        }
    }
    JS_FreeValue(ctx, ab);
    return JS_UNDEFINED;
}

static JSValue js_fx_draw_image(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h || argc < 1) return JS_UNDEFINED;
    if (!JS_IsObject(argv[0])) return JS_UNDEFINED;

    // Identify source: canvas-like (__htmlfxCanvas property) or ImageData-like.
    int32_t src_is_canvas = 0;
    JSValue cvref = JS_GetPropertyStr(ctx, argv[0], "__htmlfxCanvas");
    if (!JS_IsUndefined(cvref) && !JS_IsNull(cvref)) src_is_canvas = 1;
    JS_FreeValue(ctx, cvref);

    int32_t src_w = 0, src_h = 0;
    const uint8_t *src = NULL;
    size_t src_len = 0;
    uint8_t *snap = NULL;
    uint8_t *plain_buf = NULL;
    JSValue ab = JS_UNDEFINED;
    JSValue dv = JS_UNDEFINED;

    if (src_is_canvas) {
        src_w = h->w;
        src_h = h->h;
        size_t n = (size_t)src_w * (size_t)src_h * 4u;
        snap = (uint8_t *)malloc(n);
        if (!snap) return JS_UNDEFINED;
        memcpy(snap, h->fb, n);
        src = snap;
        src_len = n;
    } else {
        JSValue wv = JS_GetPropertyStr(ctx, argv[0], "width");
        JSValue hv = JS_GetPropertyStr(ctx, argv[0], "height");
        JS_ToInt32(ctx, &src_w, wv);
        JS_ToInt32(ctx, &src_h, hv);
        JS_FreeValue(ctx, wv);
        JS_FreeValue(ctx, hv);
        if (src_w <= 0 || src_h <= 0 || src_w > 4096 || src_h > 4096) return JS_UNDEFINED;
        dv = JS_GetPropertyStr(ctx, argv[0], "data");
        if (JS_IsUndefined(dv) || JS_IsNull(dv)) {
            JS_FreeValue(ctx, dv);
            return JS_UNDEFINED;
        }
        if (JS_GetTypedArrayType(dv) >= 0) {
            size_t boff = 0, blen = 0, bpe = 1;
            ab = JS_GetTypedArrayBuffer(ctx, dv, &boff, &blen, &bpe);
            if (!JS_IsUndefined(ab) && !JS_IsException(ab)) {
                size_t sz = 0;
                uint8_t *p = JS_GetArrayBuffer(ctx, &sz, ab);
                if (p && bpe == 1 && boff <= sz && blen <= sz - boff) {
                    src = p + boff;
                    src_len = blen;
                }
            } else {
                JS_FreeValue(ctx, ab);
                ab = JS_UNDEFINED;
            }
        }
        if (!src) {
            // Plain JS array fallback: snapshot into a straight RGBA buffer.
            size_t n = (size_t)src_w * (size_t)src_h * 4u;
            plain_buf = (uint8_t *)malloc(n);
            if (!plain_buf) {
                JS_FreeValue(ctx, dv);
                return JS_UNDEFINED;
            }
            int32_t got = js_bytes_into(ctx, dv, plain_buf, (int32_t)(n > 0x7FFFFFFF ? 0x7FFFFFFF : n));
            if ((size_t)got < n) memset(plain_buf + got, 0, n - (size_t)got);
            src = plain_buf;
            src_len = n;
        }
    }
    if (!src || !src_w || !src_h) {
        free(snap);
        free(plain_buf);
        JS_FreeValue(ctx, dv);
        JS_FreeValue(ctx, ab);
        return JS_UNDEFINED;
    }

    double dx = arg_num(ctx, argc, argv, 1, 0.0);
    double dy = arg_num(ctx, argc, argv, 2, 0.0);
    double dw = arg_num(ctx, argc, argv, 3, -1.0);
    double dh = arg_num(ctx, argc, argv, 4, -1.0);
    double sx = arg_num(ctx, argc, argv, 5, 0.0);
    double sy = arg_num(ctx, argc, argv, 6, 0.0);
    double sw = arg_num(ctx, argc, argv, 7, -1.0);
    double sh = arg_num(ctx, argc, argv, 8, -1.0);
    if (sw < 0.0) { sx = 0.0; sy = 0.0; sw = (double)src_w; sh = (double)src_h; }
    if (sh < 0.0) sh = (double)src_h - sy;
    if (dw < 0.0 || dh < 0.0) { dw = sw; dh = sh; }
    if (sx < 0.0) { sw += sx; sx = 0.0; }
    if (sy < 0.0) { sh += sy; sy = 0.0; }
    if (sx >= (double)src_w || sy >= (double)src_h) goto done;
    if (sx + sw > (double)src_w) sw = (double)src_w - sx;
    if (sy + sh > (double)src_h) sh = (double)src_h - sy;
    if (sw <= 0.0 || sh <= 0.0 || dw <= 0.0 || dh <= 0.0) goto done;

    GState *s = &h->st;
    double det = s->a * s->d - s->b * s->c;
    if (!(fabs(det) > 1e-12)) goto done;
    double corners_x[4] = { dx, dx + dw, dx + dw, dx };
    double corners_y[4] = { dy, dy, dy + dh, dy + dh };
    double minx = 1e300, maxx = -1e300, miny = 1e300, maxy = -1e300;
    for (int i = 0; i < 4; i++) {
        double px = s->a * corners_x[i] + s->c * corners_y[i] + s->e;
        double py = s->b * corners_x[i] + s->d * corners_y[i] + s->f;
        if (px < minx) minx = px;
        if (px > maxx) maxx = px;
        if (py < miny) miny = py;
        if (py > maxy) maxy = py;
    }
    int32_t ix0 = (int32_t)floor(minx);
    int32_t ix1 = (int32_t)ceil(maxx);
    int32_t iy0 = (int32_t)floor(miny);
    int32_t iy1 = (int32_t)ceil(maxy);
    if (ix0 < 0) ix0 = 0;
    if (iy0 < 0) iy0 = 0;
    if (ix1 > h->w) ix1 = h->w;
    if (iy1 > h->h) iy1 = h->h;
    if (ix0 >= ix1 || iy0 >= iy1) goto done;
    double invdet = 1.0 / det;
    for (int32_t y = iy0; y < iy1; y++) {
        double py = (double)y + 0.5;
        for (int32_t x = ix0; x < ix1; x++) {
            double px = (double)x + 0.5;
            double vx = px - s->e;
            double vy = py - s->f;
            double ux = (s->d * vx - s->b * vy) * invdet;
            double uy = (-s->c * vx + s->a * vy) * invdet;
            if (ux < dx || ux >= dx + dw || uy < dy || uy >= dy + dh) continue;
            double fx = (ux - dx) / dw;
            double fy = (uy - dy) / dh;
            int32_t su = (int32_t)floor(fx * sw);
            int32_t sv = (int32_t)floor(fy * sh);
            if (su < 0) su = 0;
            if (sv < 0) sv = 0;
            if (su >= (int32_t)sw) su = (int32_t)sw - 1;
            if (sv >= (int32_t)sh) sv = (int32_t)sh - 1;
            int32_t ssx = (int32_t)sx + su;
            int32_t ssy = (int32_t)sy + sv;
            if (ssx < 0 || ssy < 0 || ssx >= src_w || ssy >= src_h) continue;
            size_t si = ((size_t)ssy * (size_t)src_w + (size_t)ssx) * 4u;
            uint8_t r = 0, g = 0, b = 0, a = 0;
            if (src && si + 3 < src_len) {
                r = src[si]; g = src[si + 1]; b = src[si + 2]; a = src[si + 3];
            }
            blend_px(h, x, y, r, g, b, a, s->global_alpha);
        }
    }

done:
    free(snap);
    free(plain_buf);
    if (!JS_IsUndefined(dv)) JS_FreeValue(ctx, dv);
    if (!JS_IsUndefined(ab)) JS_FreeValue(ctx, ab);
    return JS_UNDEFINED;
}

static JSValue js_grad_add_color_stop(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    HtmlFx *h = fx_of(ctx);
    if (!h) return JS_UNDEFINED;
    Gradient *g = (Gradient *)JS_GetOpaque(th, h->grad_class_id);
    if (!g) return JS_UNDEFINED;
    if (argc < 2) return JS_UNDEFINED;
    double off = arg_num(ctx, argc, argv, 0, 0.0);
    if (!(off >= 0.0)) off = 0.0;
    if (off > 1.0) off = 1.0;
    const char *s = JS_ToCString(ctx, argv[1]);
    if (!s) return JS_UNDEFINED;
    uint8_t r = 0, gg = 0, b = 0, a = 0;
    int ok = parse_css_color(s, &r, &gg, &b, &a);
    JS_FreeCString(ctx, s);
    if (!ok) return JS_UNDEFINED;
    if (g->nstops >= HTMLFX_MAX_STOPS) return JS_UNDEFINED;
    int32_t idx = g->nstops++;
    g->stops[idx].off = off;
    g->stops[idx].r = r;
    g->stops[idx].g = gg;
    g->stops[idx].b = b;
    g->stops[idx].a = a;
    // Keep stops sorted by offset (stable insertion sort).
    int32_t i = idx;
    GradientStop tmp = g->stops[idx];
    while (i > 0 && g->stops[i - 1].off > tmp.off) {
        g->stops[i] = g->stops[i - 1];
        i--;
    }
    g->stops[i] = tmp;
    return JS_UNDEFINED;
}

static JSValue js_fx_create_gradient(JSContext *ctx, HtmlFx *h, int32_t kind, double x0, double y0,
                                     double r0, double x1, double y1, double r1) {
    if (!h) return JS_UNDEFINED;
    Gradient *g = (Gradient *)calloc(1, sizeof(Gradient));
    if (!g) return JS_UNDEFINED;
    g->kind = kind;
    g->x0 = x0; g->y0 = y0; g->x1 = x1; g->y1 = y1;
    g->r0 = r0; g->r1 = r1;
    g->refs = 1;
    JSValue obj = JS_NewObjectClass(ctx, h->grad_class_id);
    if (JS_IsException(obj) || !JS_IsObject(obj)) {
        JS_FreeValue(ctx, obj);
        free(g);
        return JS_UNDEFINED;
    }
    if (JS_SetOpaque(obj, g) < 0) {
        JS_FreeValue(ctx, obj);
        free(g);
        return JS_UNDEFINED;
    }
    JS_SetPropertyStr(ctx, obj, "addColorStop",
                      JS_NewCFunction(ctx, js_grad_add_color_stop, "addColorStop", 2));
    return obj;
}

static JSValue js_fx_create_linear_gradient(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    double x0 = arg_num(ctx, argc, argv, 0, 0.0);
    double y0 = arg_num(ctx, argc, argv, 1, 0.0);
    double x1 = arg_num(ctx, argc, argv, 2, 0.0);
    double y1 = arg_num(ctx, argc, argv, 3, 0.0);
    return js_fx_create_gradient(ctx, h, 0, x0, y0, 0.0, x1, y1, 0.0);
}

static JSValue js_fx_create_radial_gradient(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    double x0 = arg_num(ctx, argc, argv, 0, 0.0);
    double y0 = arg_num(ctx, argc, argv, 1, 0.0);
    double r0 = arg_num(ctx, argc, argv, 2, 0.0);
    double x1 = arg_num(ctx, argc, argv, 3, 0.0);
    double y1 = arg_num(ctx, argc, argv, 4, 0.0);
    double r1 = arg_num(ctx, argc, argv, 5, 0.0);
    return js_fx_create_gradient(ctx, h, 1, x0, y0, r0, x1, y1, r1);
}

static JSValue js_fx_fill_text(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h || argc < 3) return JS_UNDEFINED;
    const char *s = JS_ToCString(ctx, argv[0]);
    if (!s) return JS_UNDEFINED;
    double x = arg_num(ctx, argc, argv, 1, 0.0);
    double y = arg_num(ctx, argc, argv, 2, 0.0);
    double mw = argc > 3 ? arg_num(ctx, argc, argv, 3, -1.0) : -1.0;
    draw_text_impl(h, s, x, y, mw, 0);
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}

static JSValue js_fx_stroke_text(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h || argc < 3) return JS_UNDEFINED;
    const char *s = JS_ToCString(ctx, argv[0]);
    if (!s) return JS_UNDEFINED;
    double x = arg_num(ctx, argc, argv, 1, 0.0);
    double y = arg_num(ctx, argc, argv, 2, 0.0);
    double mw = argc > 3 ? arg_num(ctx, argc, argv, 3, -1.0) : -1.0;
    draw_text_impl(h, s, x, y, mw, 1);
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}

static JSValue js_fx_measure_text(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = fx_of(ctx);
    if (!h || argc < 1) return JS_NewFloat64(ctx, 0.0);
    const char *s = JS_ToCString(ctx, argv[0]);
    if (!s) return JS_NewFloat64(ctx, 0.0);
    double w = 0.0;
    int nchars = utf8_count_chars(s);
    if (nchars > 0) {
        int32_t style = (h->st.font_bold ? 1 : 0) | (h->st.font_italic ? 2 : 0);
        int wlen = 0;
        uint16_t *wide = utf8_to_wide(s, &wlen);
        double ww = 0.0, hh = 0.0;
        if (wide && wlen > 0 && gdip_measure_wide(h, wide, wlen, h->st.font_family,
                                                   h->st.font_size, style, &ww, &hh) && ww > 0.0) {
            w = ww;
        } else {
            w = (double)nchars * h->st.font_size * 0.6;
        }
        free(wide);
        if (!(w > 0.0)) w = (double)nchars * h->st.font_size * 0.6;
    }
    JS_FreeCString(ctx, s);
    return JS_NewFloat64(ctx, w);
}

// ------------------------------------------------------------------ engine.audio

// What html_effect_frame heard for the coming frame (sound.blood).
void htmlfx_sound(int64_t hh, double level, double density, const uint8_t *freq, size_t n) {
    HtmlFx *h = (HtmlFx *)(intptr_t)hh;
    if (!h) return;
    h->level = level;
    h->density = density;
    memset(h->freq, 0, sizeof h->freq);
    memcpy(h->freq, freq, n < sizeof h->freq ? n : sizeof h->freq);
}

// Whether the effect asked for the sound since the last call.
int32_t htmlfx_hears(int64_t hh) {
    HtmlFx *h = (HtmlFx *)(intptr_t)hh;
    int32_t yes = h ? h->hears : 0;
    if (h) h->hears = 0;
    return yes;
}

// __htmlfx_audio(0 level | 1 density | 2 frequencies)
static JSValue js_fx_audio(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    HtmlFx *h = (HtmlFx *)JS_GetContextOpaque(ctx);
    int32_t what = 0;
    double level = -8.0, density = 0.3;
    uint8_t freq[200] = {0};
    if (argc > 0) JS_ToInt32(ctx, &what, argv[0]);
    if (h && h->demo) {
        // Still pictures show a made-up chord, and nobody listens for them.
        for (int i = 0; i < 200; i++) freq[i] = (uint8_t)(110.0 * exp(-i / 40.0) * (0.55 + 0.45 * cos(i * 0.9)));
    } else if (h) {
        h->hears = 1;
        level = h->level;
        density = h->density;
        memcpy(freq, h->freq, sizeof freq);
    }
    if (what == 0) return JS_NewFloat64(ctx, level);
    if (what == 1) return JS_NewFloat64(ctx, density);
    JSValue a = JS_NewArray(ctx);
    for (uint32_t i = 0; i < 200u; i++) JS_SetPropertyUint32(ctx, a, i, JS_NewInt32(ctx, freq[i]));
    return a;
}

void htmlfx_demo_sound(int64_t hh) {
    HtmlFx *h = (HtmlFx *)(intptr_t)hh;
    if (h) h->demo = 1;
}

// ------------------------------------------------------------------ bootstrap JS

static const char HTMLFX_BOOTSTRAP_JS[] =
    "(() => {\n"
    "  const G = globalThis;\n"
    "  const noop = function () {};\n"
    "  G.console = { log: noop, warn: noop, error: noop, info: noop, debug: noop, clear: noop, trace: noop, dir: noop };\n"
    "  if (!Array.isArray(G.__htmlfxRaf)) G.__htmlfxRaf = [];\n"
    "  G.requestAnimationFrame = function (cb) {\n"
    "    if (typeof cb === 'function' && G.__htmlfxRaf.length < 64) G.__htmlfxRaf.push(cb);\n"
    "    return G.__htmlfxRaf.length;\n"
    "  };\n"
    "  G.cancelAnimationFrame = noop;\n"
    "  G.setTimeout = function () { return 0; };\n"
    "  G.clearTimeout = noop;\n"
    "  G.setInterval = function () { return 0; };\n"
    "  G.clearInterval = noop;\n"
    "  G.setLineDash = noop;\n"
    "  G.alert = noop;\n"
    "  G.engine = { audio: {\n"
    "    get level() { return G.__htmlfx_audio(0); },\n"
    "    get density() { return G.__htmlfx_audio(1); },\n"
    "    get freq() { return G.__htmlfx_audio(2); },\n"
    "  } };\n"
    "  G.window = G;\n"
    "  G.self = G;\n"
    "\n"
    "  class ImageData {\n"
    "    constructor(a, b, c) {\n"
    "      if (typeof a === 'number') {\n"
    "        const w = Math.max(0, a | 0);\n"
    "        const h = Math.max(0, b | 0);\n"
    "        this.width = w;\n"
    "        this.height = h;\n"
    "        this.data = new Uint8ClampedArray(w * h * 4);\n"
    "      } else {\n"
    "        let len = 0;\n"
    "        try { len = (a && typeof a.length === 'number') ? (a.length | 0) : 0; } catch (e) { len = 0; }\n"
    "        if (len < 0) len = 0;\n"
    "        const arr = new Uint8ClampedArray(len);\n"
    "        for (let i = 0; i < len; i++) {\n"
    "          let v = 0;\n"
    "          try { v = a[i]; } catch (e) { v = 0; }\n"
    "          arr[i] = v;\n"
    "        }\n"
    "        this.data = arr;\n"
    "        this.width = (b | 0);\n"
    "        this.height = (c | 0);\n"
    "      }\n"
    "    }\n"
    "  }\n"
    "  G.ImageData = ImageData;\n"
    "\n"
    "  const ctx = {};\n"
    "  Object.defineProperty(ctx, 'fillStyle', {\n"
    "    get: function () { return G.__htmlfx_get_fill_style(); },\n"
    "    set: function (v) {\n"
    "      try { G.__htmlfx_set_fill_style(v); } catch (e) {}\n"
    "    },\n"
    "    enumerable: true, configurable: true,\n"
    "  });\n"
    "  Object.defineProperty(ctx, 'strokeStyle', {\n"
    "    get: function () { return G.__htmlfx_get_stroke_style(); },\n"
    "    set: function (v) {\n"
    "      try { G.__htmlfx_set_stroke_style(v); } catch (e) {}\n"
    "    },\n"
    "    enumerable: true, configurable: true,\n"
    "  });\n"
    "  Object.defineProperty(ctx, 'globalAlpha', {\n"
    "    get: function () { return G.__htmlfx_get_global_alpha(); },\n"
    "    set: function (v) {\n"
    "      let n = Number(v);\n"
    "      if (!(n >= 0)) n = 0;\n"
    "      if (n > 1) n = 1;\n"
    "      G.__htmlfx_set_global_alpha(n);\n"
    "    },\n"
    "    enumerable: true, configurable: true,\n"
    "  });\n"
    "  Object.defineProperty(ctx, 'lineWidth', {\n"
    "    get: function () { return G.__htmlfx_get_line_width(); },\n"
    "    set: function (v) { let n = Number(v); if (n > 0 && isFinite(n)) G.__htmlfx_set_line_width(n); },\n"
    "    enumerable: true, configurable: true,\n"
    "  });\n"
    "  Object.defineProperty(ctx, 'lineCap', {\n"
    "    get: function () { return G.__htmlfx_get_line_cap(); },\n"
    "    set: function (v) { try { G.__htmlfx_set_line_cap(String(v)); } catch (e) {} },\n"
    "    enumerable: true, configurable: true,\n"
    "  });\n"
    "  Object.defineProperty(ctx, 'lineJoin', {\n"
    "    get: function () { return G.__htmlfx_get_line_join(); },\n"
    "    set: function (v) { try { G.__htmlfx_set_line_join(String(v)); } catch (e) {} },\n"
    "    enumerable: true, configurable: true,\n"
    "  });\n"
    "  Object.defineProperty(ctx, 'font', {\n"
    "    get: function () { return G.__htmlfx_get_font(); },\n"
    "    set: function (v) { try { G.__htmlfx_set_font(String(v)); } catch (e) {} },\n"
    "    enumerable: true, configurable: true,\n"
    "  });\n"
    "  Object.defineProperty(ctx, 'textAlign', {\n"
    "    get: function () { return G.__htmlfx_get_text_align(); },\n"
    "    set: function (v) { try { G.__htmlfx_set_text_align(String(v)); } catch (e) {} },\n"
    "    enumerable: true, configurable: true,\n"
    "  });\n"
    "  Object.defineProperty(ctx, 'textBaseline', {\n"
    "    get: function () { return G.__htmlfx_get_text_baseline(); },\n"
    "    set: function (v) { try { G.__htmlfx_set_text_baseline(String(v)); } catch (e) {} },\n"
    "    enumerable: true, configurable: true,\n"
    "  });\n"
    "  ctx.lineDashOffset = 0;\n"
    "  ctx.beginPath = function () { G.__htmlfx_begin_path(); };\n"
    "  ctx.rect = function (x, y, w, h) { G.__htmlfx_rect(+x || 0, +y || 0, +w || 0, +h || 0); };\n"
    "  ctx.roundRect = function (x, y, w, h) { G.__htmlfx_rect(+x || 0, +y || 0, +w || 0, +h || 0); };\n"
    "  ctx.moveTo = function (x, y) { G.__htmlfx_move_to(+x || 0, +y || 0); };\n"
    "  ctx.lineTo = function (x, y) { G.__htmlfx_line_to(+x || 0, +y || 0); };\n"
    "  ctx.closePath = function () { G.__htmlfx_close_path(); };\n"
    "  ctx.arc = function (x, y, r, s, e, ccw) { G.__htmlfx_arc(+x || 0, +y || 0, +r || 0, +s || 0, +e || 0, ccw ? 1 : 0); };\n"
    "  ctx.ellipse = function (x, y, rx, ry, rot, s, e, ccw) { G.__htmlfx_ellipse(+x || 0, +y || 0, +rx || 0, +ry || 0, +rot || 0, +s || 0, +e || 0, ccw ? 1 : 0); };\n"
    "  ctx.arcTo = function (x1, y1, x2, y2, r) { G.__htmlfx_arc_to(+x1 || 0, +y1 || 0, +x2 || 0, +y2 || 0, +r || 0); };\n"
    "  ctx.quadraticCurveTo = function (cpx, cpy, x, y) { G.__htmlfx_quadratic_curve_to(+cpx || 0, +cpy || 0, +x || 0, +y || 0); };\n"
    "  ctx.bezierCurveTo = function (c1x, c1y, c2x, c2y, x, y) { G.__htmlfx_bezier_curve_to(+c1x || 0, +c1y || 0, +c2x || 0, +c2y || 0, +x || 0, +y || 0); };\n"
    "  // A Path2D keeps its calls and repeats them on the canvas to be drawn.\n"
    "  class Path2D {\n"
    "    constructor(p) { this.calls = p instanceof Path2D ? p.calls.slice() : []; }\n"
    "    addPath(p) { if (p instanceof Path2D) for (const c of p.calls.slice()) this.calls.push(c); }\n"
    "  }\n"
    "  for (const n of ['rect', 'roundRect', 'moveTo', 'lineTo', 'closePath', 'arc', 'ellipse', 'arcTo', 'quadraticCurveTo', 'bezierCurveTo']) {\n"
    "    Path2D.prototype[n] = function (...a) { this.calls.push([n, a]); };\n"
    "  }\n"
    "  G.Path2D = Path2D;\n"
    "  const withPath = function (p, draw) {\n"
    "    G.__htmlfx_hold_path(1);\n"
    "    try { for (const [n, a] of p.calls) ctx[n](...a); draw(); } finally { G.__htmlfx_hold_path(0); }\n"
    "  };\n"
    "  ctx.fill = function (path, rule) {\n"
    "    if (!(path instanceof Path2D)) { G.__htmlfx_fill(path === 'evenodd' ? 1 : 0); return; }\n"
    "    withPath(path, function () { G.__htmlfx_fill(rule === 'evenodd' ? 1 : 0); });\n"
    "  };\n"
    "  ctx.stroke = function (path) {\n"
    "    if (path instanceof Path2D) withPath(path, function () { G.__htmlfx_stroke(); });\n"
    "    else G.__htmlfx_stroke();\n"
    "  };\n"
    "  ctx.clip = function (path) {\n"
    "    if (path instanceof Path2D) withPath(path, function () { G.__htmlfx_clip(); });\n"
    "    else G.__htmlfx_clip();\n"
    "  };\n"
    "  ctx.fillRect = function (x, y, w, h) { G.__htmlfx_fill_rect(+x || 0, +y || 0, +w || 0, +h || 0); };\n"
    "  ctx.clearRect = function (x, y, w, h) { G.__htmlfx_clear_rect(+x || 0, +y || 0, +w || 0, +h || 0); };\n"
    "  ctx.strokeRect = function (x, y, w, h) { G.__htmlfx_stroke_rect(+x || 0, +y || 0, +w || 0, +h || 0); };\n"
    "  ctx.save = function () { G.__htmlfx_save(); };\n"
    "  ctx.restore = function () { G.__htmlfx_restore(); };\n"
    "  ctx.translate = function (x, y) { G.__htmlfx_translate(+x || 0, +y || 0); };\n"
    "  ctx.scale = function (x, y) { G.__htmlfx_scale(+x || 0, +y || 0); };\n"
    "  ctx.rotate = function (a) { G.__htmlfx_rotate(+a || 0); };\n"
    "  ctx.transform = function (a, b, c, d, e, f) { G.__htmlfx_transform(+a || 0, +b || 0, +c || 0, +d || 0, +e || 0, +f || 0); };\n"
    "  // The flat matrix: a..f under both of their names.\n"
    "  class DOMMatrix {\n"
    "    constructor(m) {\n"
    "      const v = m && m.length === 6 ? m : m && m.length === 16 ? [m[0], m[1], m[4], m[5], m[12], m[13]] : [1, 0, 0, 1, 0, 0];\n"
    "      [this.a, this.b, this.c, this.d, this.e, this.f] = v;\n"
    "    }\n"
    "  }\n"
    "  for (const [name, key] of [['m11', 'a'], ['m12', 'b'], ['m21', 'c'], ['m22', 'd'], ['m41', 'e'], ['m42', 'f']]) {\n"
    "    Object.defineProperty(DOMMatrix.prototype, name, { get() { return this[key]; }, set(v) { this[key] = v; } });\n"
    "  }\n"
    "  G.DOMMatrix = DOMMatrix;\n"
    "  ctx.getTransform = function () { return new DOMMatrix(G.__htmlfx_get_transform()); };\n"
    "  ctx.setTransform = function (a, b, c, d, e, f) {\n"
    "    if (a && typeof a === 'object') { ctx.setTransform(a.a, a.b, a.c, a.d, a.e, a.f); return; }\n"
    "    if (a === undefined) { G.__htmlfx_reset_transform(); return; }\n"
    "    G.__htmlfx_set_transform(+a || 0, +b || 0, +c || 0, +d || 0, +e || 0, +f || 0);\n"
    "  };\n"
    "  ctx.resetTransform = function () { G.__htmlfx_reset_transform(); };\n"
    "  ctx.putImageData = function (img, dx, dy) {\n"
    "    if (!img) return;\n"
    "    G.__htmlfx_put_image_data(img.data, (img.width | 0), (img.height | 0), (dx | 0), (dy | 0));\n"
    "  };\n"
    "  ctx.getImageData = function (x, y, w, h) {\n"
    "    const ww = Math.max(0, w | 0);\n"
    "    const hh = Math.max(0, h | 0);\n"
    "    const img = new ImageData(ww, hh);\n"
    "    if (ww > 0 && hh > 0) G.__htmlfx_get_image_data((x | 0), (y | 0), ww, hh, img.data);\n"
    "    return img;\n"
    "  };\n"
    "  ctx.fillText = function (text, x, y, maxWidth) {\n"
    "    G.__htmlfx_fill_text(String(text), +x || 0, +y || 0, maxWidth === undefined ? -1 : (+maxWidth || 0));\n"
    "  };\n"
    "  ctx.strokeText = function (text, x, y, maxWidth) {\n"
    "    G.__htmlfx_stroke_text(String(text), +x || 0, +y || 0, maxWidth === undefined ? -1 : (+maxWidth || 0));\n"
    "  };\n"
    "  ctx.measureText = function (text) {\n"
    "    return { width: G.__htmlfx_measure_text(String(text)), actualBoundingBoxAscent: 0, actualBoundingBoxDescent: 0 };\n"
    "  };\n"
    "  ctx.createLinearGradient = function (x0, y0, x1, y1) {\n"
    "    return G.__htmlfx_create_linear_gradient(+x0 || 0, +y0 || 0, +x1 || 0, +y1 || 0);\n"
    "  };\n"
    "  ctx.createRadialGradient = function (x0, y0, r0, x1, y1, r1) {\n"
    "    return G.__htmlfx_create_radial_gradient(+x0 || 0, +y0 || 0, +r0 || 0, +x1 || 0, +y1 || 0, +r1 || 0);\n"
    "  };\n"
    "  ctx.createPattern = function () { return null; };\n"
    "  ctx.setLineDash = noop;\n"
    "  ctx.getLineDash = function () { return []; };\n"
    "  ctx.drawImage = function (img, dx, dy, dw, dh, sx, sy, sw, sh) {\n"
    "    if (!img) return;\n"
    "    G.__htmlfx_draw_image(img, +dx || 0, +dy || 0,\n"
    "      dw === undefined ? -1 : (+dw || 0), dh === undefined ? -1 : (+dh || 0),\n"
    "      sx === undefined ? 0 : (+sx || 0), sy === undefined ? 0 : (+sy || 0),\n"
    "      sw === undefined ? -1 : (+sw || 0), sh === undefined ? -1 : (+sh || 0));\n"
    "  };\n"
    "\n"
    "  const canvas = {\n"
    "    id: 'exCanvas',\n"
    "    width: G.__htmlfx_canvas_w(),\n"
    "    height: G.__htmlfx_canvas_h(),\n"
    "    style: {},\n"
    "    getContext: function (kind) { return ctx; },\n"
    "    toDataURL: function () { return ''; },\n"
    "    addEventListener: noop,\n"
    "    removeEventListener: noop,\n"
    "    parentElement: {\n"
    "      style: {},\n"
    "      classList: { add: noop, remove: noop, toggle: noop, contains: function () { return false; } },\n"
    "      appendChild: noop,\n"
    "    },\n"
    "  };\n"
    "  canvas.__htmlfxCanvas = canvas;\n"
    "  ctx.canvas = canvas;\n"
    "  G.document = {\n"
    "    getElementById: function (id) { return canvas; },\n"
    "    querySelector: function (sel) { return canvas; },\n"
    "    querySelectorAll: function (sel) { return [canvas]; },\n"
    "    createElement: function (tag) { return canvas; },\n"
    "    addEventListener: noop,\n"
    "    removeEventListener: noop,\n"
    "    body: { style: {}, appendChild: noop },\n"
    "  };\n"
    "  G.__htmlfxCanvas = canvas;\n"
    "  G.__htmlfxCtx = ctx;\n"
    "})()";

// ------------------------------------------------------------------ lifecycle

static void install_natives(HtmlFx *h) {
    JSContext *ctx = h->ctx;
    JSValue g = JS_GetGlobalObject(ctx);
#define ADDFN(name, fn, len) JS_SetPropertyStr(ctx, g, name, JS_NewCFunction(ctx, fn, name, len))
    ADDFN("__htmlfx_canvas_w", js_fx_canvas_w, 0);
    ADDFN("__htmlfx_canvas_h", js_fx_canvas_h, 0);
    ADDFN("__htmlfx_set_fill_style", js_fx_set_fill_style, 1);
    ADDFN("__htmlfx_get_fill_style", js_fx_get_fill_style, 0);
    ADDFN("__htmlfx_set_stroke_style", js_fx_set_stroke_style, 1);
    ADDFN("__htmlfx_get_stroke_style", js_fx_get_stroke_style, 0);
    ADDFN("__htmlfx_set_global_alpha", js_fx_set_global_alpha, 1);
    ADDFN("__htmlfx_get_global_alpha", js_fx_get_global_alpha, 0);
    ADDFN("__htmlfx_set_line_width", js_fx_set_line_width, 1);
    ADDFN("__htmlfx_get_line_width", js_fx_get_line_width, 0);
    ADDFN("__htmlfx_set_line_cap", js_fx_set_line_cap, 1);
    ADDFN("__htmlfx_get_line_cap", js_fx_get_line_cap, 0);
    ADDFN("__htmlfx_set_line_join", js_fx_set_line_join, 1);
    ADDFN("__htmlfx_get_line_join", js_fx_get_line_join, 0);
    ADDFN("__htmlfx_set_font", js_fx_set_font, 1);
    ADDFN("__htmlfx_get_font", js_fx_get_font, 0);
    ADDFN("__htmlfx_set_text_align", js_fx_set_text_align, 1);
    ADDFN("__htmlfx_get_text_align", js_fx_get_text_align, 0);
    ADDFN("__htmlfx_set_text_baseline", js_fx_set_text_baseline, 1);
    ADDFN("__htmlfx_get_text_baseline", js_fx_get_text_baseline, 0);
    ADDFN("__htmlfx_fill_rect", js_fx_fill_rect, 4);
    ADDFN("__htmlfx_clear_rect", js_fx_clear_rect, 4);
    ADDFN("__htmlfx_stroke_rect", js_fx_stroke_rect, 4);
    ADDFN("__htmlfx_begin_path", js_fx_begin_path, 0);
    ADDFN("__htmlfx_rect", js_fx_rect, 4);
    ADDFN("__htmlfx_move_to", js_fx_move_to, 2);
    ADDFN("__htmlfx_line_to", js_fx_line_to, 2);
    ADDFN("__htmlfx_close_path", js_fx_close_path, 0);
    ADDFN("__htmlfx_arc", js_fx_arc, 6);
    ADDFN("__htmlfx_arc_to", js_fx_arc_to, 5);
    ADDFN("__htmlfx_quadratic_curve_to", js_fx_quadratic_curve_to, 4);
    ADDFN("__htmlfx_bezier_curve_to", js_fx_bezier_curve_to, 6);
    ADDFN("__htmlfx_ellipse", js_fx_ellipse, 8);
    ADDFN("__htmlfx_fill", js_fx_fill, 1);
    ADDFN("__htmlfx_stroke", js_fx_stroke, 0);
    ADDFN("__htmlfx_save", js_fx_save, 0);
    ADDFN("__htmlfx_restore", js_fx_restore, 0);
    ADDFN("__htmlfx_translate", js_fx_translate, 2);
    ADDFN("__htmlfx_scale", js_fx_scale, 2);
    ADDFN("__htmlfx_rotate", js_fx_rotate, 1);
    ADDFN("__htmlfx_transform", js_fx_transform, 6);
    ADDFN("__htmlfx_set_transform", js_fx_set_transform, 6);
    ADDFN("__htmlfx_reset_transform", js_fx_reset_transform, 0);
    ADDFN("__htmlfx_put_image_data", js_fx_put_image_data, 5);
    ADDFN("__htmlfx_get_image_data", js_fx_get_image_data, 5);
    ADDFN("__htmlfx_draw_image", js_fx_draw_image, 9);
    ADDFN("__htmlfx_fill_text", js_fx_fill_text, 4);
    ADDFN("__htmlfx_stroke_text", js_fx_stroke_text, 4);
    ADDFN("__htmlfx_audio", js_fx_audio, 1);
    ADDFN("__htmlfx_hold_path", js_fx_hold_path, 1);
    ADDFN("__htmlfx_clip", js_fx_clip, 0);
    ADDFN("__htmlfx_get_transform", js_fx_get_transform, 0);
    ADDFN("__htmlfx_measure_text", js_fx_measure_text, 1);
    ADDFN("__htmlfx_create_linear_gradient", js_fx_create_linear_gradient, 4);
    ADDFN("__htmlfx_create_radial_gradient", js_fx_create_radial_gradient, 6);
#undef ADDFN
    JS_FreeValue(ctx, g);
}

static void htmlfx_call_changed(HtmlFx *h, const char *name) {
    if (!h || !h->ctx || !name || !name[0]) return;
    if (strlen(name) > 200) return;
    char cb[256];
    snprintf(cb, sizeof cb, "on%sChanged", name);
    JSValue g = JS_GetGlobalObject(h->ctx);
    JSValue f = JS_GetPropertyStr(h->ctx, g, cb);
    JS_FreeValue(h->ctx, g);
    if (JS_IsException(f)) {
        htmlfx_capture_exception(h);
        JS_FreeValue(h->ctx, f);
        return;
    }
    if (JS_IsFunction(h->ctx, f)) {
        JSValue r = JS_Call(h->ctx, f, JS_UNDEFINED, 0, NULL);
        if (JS_IsException(r)) htmlfx_capture_exception(h);
        JS_FreeValue(h->ctx, r);
    }
    JS_FreeValue(h->ctx, f);
}

int64_t htmlfx_new(const char *script, const char *props_json, int32_t width, int32_t height) {
    HtmlFx *h = (HtmlFx *)calloc(1, sizeof(HtmlFx));
    if (!h) return 0;
    if (width <= 0) width = 320;
    if (height <= 0) height = 200;
    if (width > HTMLFX_MAX_DIM) width = HTMLFX_MAX_DIM;
    if (height > HTMLFX_MAX_DIM) height = HTMLFX_MAX_DIM;
    h->w = width;
    h->h = height;
    h->level = -100.0; // nothing heard yet
    h->fb = (uint8_t *)calloc((size_t)width * (size_t)height * 4u, 1);
    if (!h->fb) {
        free(h);
        return 0;
    }
    state_init(&h->st);
    h->path_cur = -1;
    h->rt = JS_NewRuntime();
    if (!h->rt) {
        free(h->fb);
        free(h);
        return 0;
    }
    JS_SetMemoryLimit(h->rt, 64u * 1024u * 1024u);
    JSClassID cid = 0;
    cid = JS_NewClassID(h->rt, &cid);
    h->grad_class_id = cid;
    JS_NewClass(h->rt, cid, &htmlfx_grad_class);
    h->ctx = JS_NewContext(h->rt);
    if (!h->ctx) {
        JS_FreeRuntime(h->rt);
        free(h->fb);
        free(h);
        return 0;
    }
    JS_SetContextOpaque(h->ctx, h);
    install_natives(h);
    JSValue bv = JS_Eval(h->ctx, HTMLFX_BOOTSTRAP_JS, strlen(HTMLFX_BOOTSTRAP_JS), "<htmlfx-bootstrap>",
                         JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(bv)) htmlfx_capture_exception(h);
    JS_FreeValue(h->ctx, bv);

    // 1) Parse the flat props JSON and install each key as a global.
    char keys[64][64];
    int nkeys = 0;
    if (props_json && props_json[0]) {
        JSValue po = JS_ParseJSON(h->ctx, props_json, strlen(props_json), "props");
        if (JS_IsException(po)) {
            htmlfx_capture_exception(h);
            po = JS_UNDEFINED;
        }
        if (JS_IsObject(po)) {
            JSPropertyEnum *tab = NULL;
            uint32_t len = 0;
            if (JS_GetOwnPropertyNames(h->ctx, &tab, &len, po, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) == 0) {
                for (uint32_t i = 0; i < len && nkeys < 64; i++) {
                    const char *k = JS_AtomToCString(h->ctx, tab[i].atom);
                    if (!k) continue;
                    JSValue v = JS_GetProperty(h->ctx, po, tab[i].atom);
                    if (!JS_IsException(v)) {
                        JSValue g = JS_GetGlobalObject(h->ctx);
                        JS_SetPropertyStr(h->ctx, g, k, JS_DupValue(h->ctx, v));
                        JS_FreeValue(h->ctx, g);
                        JS_FreeValue(h->ctx, v);
                        if (strlen(k) < sizeof keys[0]) {
                            snprintf(keys[nkeys], sizeof keys[0], "%s", k);
                            nkeys++;
                        }
                    } else {
                        JS_FreeValue(h->ctx, v);
                        JSValue e = JS_GetException(h->ctx);
                        JS_FreeValue(h->ctx, e);
                    }
                    JS_FreeCString(h->ctx, k);
                }
                JS_FreePropertyEnum(h->ctx, tab, len);
            }
        }
        JS_FreeValue(h->ctx, po);
    }

    // 2) Evaluate the effect script (global code, filename "effect.html").
    if (script && script[0]) {
        JSValue sv = JS_Eval(h->ctx, script, strlen(script), "effect.html", JS_EVAL_TYPE_GLOBAL);
        if (JS_IsException(sv)) htmlfx_capture_exception(h);
        JS_FreeValue(h->ctx, sv);
    }

    // 3) Call on<key>Changed() for each prop (script-defined handlers now exist).
    for (int i = 0; i < nkeys; i++) {
        htmlfx_call_changed(h, keys[i]);
    }
    return (int64_t)(intptr_t)h;
}

int32_t htmlfx_set_prop(int64_t hh, const char *name, const char *json_literal) {
    HtmlFx *h = (HtmlFx *)(intptr_t)hh;
    if (!h || !h->ctx || !name || !name[0] || !json_literal) return -1;
    JSValue v = JS_ParseJSON(h->ctx, json_literal, strlen(json_literal), name);
    if (JS_IsException(v)) {
        htmlfx_capture_exception(h);
        return -2;
    }
    JSValue g = JS_GetGlobalObject(h->ctx);
    JS_SetPropertyStr(h->ctx, g, name, JS_DupValue(h->ctx, v));
    JS_FreeValue(h->ctx, g);
    JS_FreeValue(h->ctx, v);
    htmlfx_call_changed(h, name);
    return 0;
}

int32_t htmlfx_frame(int64_t hh, uint8_t *out_rgb, size_t out_len, int32_t w, int32_t hh2) {
    HtmlFx *h = (HtmlFx *)(intptr_t)hh;
    if (!h || !h->ctx || !h->fb) return -1;
    if (!out_rgb) return -2;
    if (w <= 0 || hh2 <= 0 || w > 4096 || hh2 > 4096) return -3;
    size_t need = (size_t)w * (size_t)hh2 * 3u;
    if (out_len < need) return -4;

    // Snapshot the rAF queue, install a fresh one for callbacks to re-queue
    // into, then run at most HTMLFX_MAX_CALLBACKS_PER_FRAME callbacks.
    JSValue g = JS_GetGlobalObject(h->ctx);
    JSValue q = JS_GetPropertyStr(h->ctx, g, "__htmlfxRaf");
    JSValue nq = JS_NewArray(h->ctx);
    JS_SetPropertyStr(h->ctx, g, "__htmlfxRaf", nq);
    JS_FreeValue(h->ctx, g);
    int32_t n = JS_IsArray(q) ? js_array_len(h->ctx, q) : 0;
    if (n > HTMLFX_MAX_CALLBACKS_PER_FRAME) n = HTMLFX_MAX_CALLBACKS_PER_FRAME;
    for (int32_t i = 0; i < n; i++) {
        JSValue cb = JS_GetPropertyUint32(h->ctx, q, (uint32_t)i);
        if (JS_IsFunction(h->ctx, cb)) {
            JSValue r = JS_Call(h->ctx, cb, JS_UNDEFINED, 0, NULL);
            if (JS_IsException(r)) htmlfx_capture_exception(h);
            JS_FreeValue(h->ctx, r);
        }
        JS_FreeValue(h->ctx, cb);
    }
    JS_FreeValue(h->ctx, q);

    // Nearest-neighbour sample of the RGBA framebuffer, premultiplied over black.
    size_t k = 0;
    for (int32_t y = 0; y < hh2; y++) {
        int32_t sy = (int32_t)(((int64_t)y * (int64_t)h->h) / (int64_t)hh2);
        if (sy < 0) sy = 0;
        if (sy >= h->h) sy = h->h - 1;
        for (int32_t x = 0; x < w; x++) {
            int32_t sx = (int32_t)(((int64_t)x * (int64_t)h->w) / (int64_t)w);
            if (sx < 0) sx = 0;
            if (sx >= h->w) sx = h->w - 1;
            const uint8_t *p = h->fb + ((size_t)sy * (size_t)h->w + (size_t)sx) * 4;
            uint32_t a = p[3];
            out_rgb[k++] = (uint8_t)(((uint32_t)p[0] * a + 127u) / 255u);
            out_rgb[k++] = (uint8_t)(((uint32_t)p[1] * a + 127u) / 255u);
            out_rgb[k++] = (uint8_t)(((uint32_t)p[2] * a + 127u) / 255u);
        }
    }
    h->frame_no++;
    return 0;
}

int32_t htmlfx_error(int64_t hh, char *out, size_t cap) {
    HtmlFx *h = (HtmlFx *)(intptr_t)hh;
    if (!h || !out || cap == 0u) return -1;
    size_t n = strlen(h->err);
    if (n + 1u > cap) n = cap - 1u;
    memcpy(out, h->err, n);
    out[n] = 0;
    return (int32_t)n;
}

void htmlfx_free(int64_t hh) {
    if (!hh) return;
    HtmlFx *h = (HtmlFx *)(intptr_t)hh;
    // Release C-side gradient references before the JS finalizers run.
    gstate_release_grads(&h->st);
    for (int32_t i = 0; i < h->sp; i++) gstate_release_grads(&h->stack[i]);
    h->sp = 0;
    gdip_free_host(h);
    if (h->ctx) JS_FreeContext(h->ctx);
    if (h->rt) JS_FreeRuntime(h->rt);
    free(h->held);
    free(h->fb);
    free(h);
}
