// macro_win.c - SignalRGB Macroscripts (Actions/Inputs) host on QuickJS + Win32 input probes.
// Owner: WS-D (macros). Every symbol named from Blood starts with `macro_`.
//
// A Macroscripts module is an ES module exporting `Action()` or `Input()`:
//   export function Action() {
//     this.Name = "..."; this.Description = "..."; this.Options = [ ... ];
//     this.onExecute = function () { system.action("effect/apply/" + this.SelectedEffect); };
//   }
// The host binds a fresh object as `this` (a module namespace cannot take assignments),
// calls the constructor, applies the Options defaults to the instance (SignalRGB does the
// same before running an action) and then calls `onExecute` with the instance as `this`.
//
// JSON contract (UTF-8, NUL-terminated, functions return the byte length excluding NUL;
// a negative return is an error, or `-(needed)` when the caller buffer is too small):
//   macro_list_json(dir, out, cap)
//     -> [ {"file":"<dir>\\<name>.js","kind":"action"|"input","name":...,
//           "description":...,"options":<raw JSON array from obj.Options>}, ... ]
//   macro_execute_json(file, out, cap)
//     -> [ "<action url>", ... ]   (the URLs passed to system.action(url))
//   macro_foreground_name(out, cap) -> basename of the foreground process exe (e.g. "explorer.exe")
//   macro_idle_ms() -> milliseconds since the last user input
//   macro_key_down(vk) -> 1 when virtual-key `vk` (1..254) is held down, else 0
//   macro_mouse_down(button) -> 1 when mouse button 0..4 (L, R, M, X1, X2) is held down, else 0
//   macro_is_locked() -> 1 when the Windows session appears locked (input desktop is not "Default")
//   macro_last_error(out, cap) -> text of the last error raised by a macro_* call
// Event-driven Input API (persistent per-(file, options) Input() instances):
//   macro_input_event_json(file, event_json, out, cap)
//     -> {"fired":bool,"error":"..."}  (calls onApplication if it is a function)
//   macro_input_event_json_opts(file, opts_json, event_json, out, cap)
//   macro_input_key_json(file, key_event_json, out, cap)
//     -> {"fired":bool,"consumed":bool,"sent":["Back Space",...],"error":"..."} (calls onKey)
//   macro_input_key_json_opts(file, opts_json, key_event_json, out, cap)
//   macro_input_mouse_json(file, event_json, out, cap)
//     -> {"fired":bool,"error":"..."}  (calls onMouse; same InputEventOut shape as onApplication)
//   macro_input_mouse_json_opts(file, opts_json, event_json, out, cap)
//   macro_input_lcd_json(file, event_json, out, cap)
//     -> {"fired":bool,"error":"..."}  (calls onLcdInput)
//   macro_input_lcd_json_opts(file, opts_json, event_json, out, cap)
//   macro_input_reset_sessions() -> number of cached Input() instances dropped (all handlers)
//   macro_pressed_keys_json(out, cap) -> [vk,...] currently held (VK 0x08..0xFE)
//   macro_vk_name(vk, shift, out, cap) -> SignalRGB key name ("" when unknown)
//   macro_window_title(out, cap) -> UTF-8 foreground window caption (0 when none)
//   macro_send_key(name) -> 1 when SendInput accepted the key press, else 0
//
// The JS host provides the globals the shipped scripts touch: `system` (action/action URLs
// are recorded; delay/openUrl/openApplication/getForegroundExplorerPath/prompt/cycleWindow/
// elevateWindow are safe no-ops), `signalrgb` (effect/brightness/canvas/playlist/device/shuffle
// calls are translated into action URLs), `keys`, `block`, and `console`.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <wchar.h>

#include "quickjs.h"

#define MACRO_MAX_URLS 64
#define MACRO_MAX_SENT 64
#define MACRO_ERR_CAP 1024

typedef struct MacroCtx {
    char *urls[MACRO_MAX_URLS];
    int url_count;
    int fired;
    char *sends[MACRO_MAX_SENT];
    int send_count;
    char err[MACRO_ERR_CAP];
} MacroCtx;

static char g_macro_last_error[MACRO_ERR_CAP] = "";

static void macro_set_error(const char *msg) {
    snprintf(g_macro_last_error, sizeof g_macro_last_error, "%s", msg ? msg : "");
}

static char *macro_strdup(const char *s) {
    size_t n = strlen(s);
    char *p = (char *)malloc(n + 1);
    if (p) memcpy(p, s, n + 1);
    return p;
}

// ------------------------------------------------------------------ string buffer

typedef struct SBuf {
    char *p;
    size_t len, cap;
} SBuf;

static void sb_init(SBuf *b) {
    b->p = (char *)malloc(256);
    b->len = 0;
    b->cap = b->p ? 256 : 0;
    if (b->p) b->p[0] = 0;
}

static void sb_reserve(SBuf *b, size_t extra) {
    if (!b->p) return;
    if (b->len + extra + 1 <= b->cap) return;
    size_t ncap = b->cap ? b->cap : 256;
    while (ncap < b->len + extra + 1) ncap *= 2;
    char *np = (char *)realloc(b->p, ncap);
    if (!np) {
        free(b->p);
        b->p = NULL;
        b->len = 0;
        b->cap = 0;
        return;
    }
    b->p = np;
    b->cap = ncap;
}

static void sb_putn(SBuf *b, const char *s, size_t n) {
    if (!b->p) return;
    sb_reserve(b, n);
    if (!b->p) return;
    memcpy(b->p + b->len, s, n);
    b->len += n;
    b->p[b->len] = 0;
}

static void sb_puts(SBuf *b, const char *s) {
    if (s) sb_putn(b, s, strlen(s));
}

static void sb_putc(SBuf *b, char c) { sb_putn(b, &c, 1); }

static void sb_free(SBuf *b) {
    free(b->p);
    b->p = NULL;
    b->len = 0;
    b->cap = 0;
}

static void sb_json_str(SBuf *b, const char *s) {
    sb_putc(b, '"');
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
            unsigned char c = *p;
            switch (c) {
                case '"': sb_puts(b, "\\\""); break;
                case '\\': sb_puts(b, "\\\\"); break;
                case '\n': sb_puts(b, "\\n"); break;
                case '\r': sb_puts(b, "\\r"); break;
                case '\t': sb_puts(b, "\\t"); break;
                case '\b': sb_puts(b, "\\b"); break;
                case '\f': sb_puts(b, "\\f"); break;
                default:
                    if (c < 0x20) {
                        char tmp[8];
                        snprintf(tmp, sizeof tmp, "\\u%04x", (unsigned)c);
                        sb_puts(b, tmp);
                    } else {
                        sb_putc(b, (char)c);
                    }
            }
        }
    }
    sb_putc(b, '"');
}

// ------------------------------------------------------------------ QuickJS helpers

static void macro_clear_exception(JSContext *ctx) {
    JSValue e = JS_GetException(ctx);
    JS_FreeValue(ctx, e);
}

static void macro_capture_exception(JSContext *ctx, MacroCtx *mc) {
    JSValue e = JS_GetException(ctx);
    const char *s = JS_ToCString(ctx, e);
    snprintf(mc->err, sizeof mc->err, "%s", s ? s : "javascript exception");
    if (s) JS_FreeCString(ctx, s);
    JS_FreeValue(ctx, e);
    macro_set_error(mc->err);
}

static JSValue macro_js_record(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    MacroCtx *mc = (MacroCtx *)JS_GetContextOpaque(ctx);
    if (mc && argc > 0) {
        const char *s = JS_ToCString(ctx, argv[0]);
        if (s) {
            if (mc->url_count < MACRO_MAX_URLS) {
                char *copy = macro_strdup(s);
                if (copy) mc->urls[mc->url_count++] = copy;
            }
            JS_FreeCString(ctx, s);
        }
    }
    return JS_UNDEFINED;
}

// block.trigger() sets the current evaluation's `fired` flag (onApplication / onKey).
static JSValue macro_js_trigger(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th; (void)argc; (void)argv;
    MacroCtx *mc = (MacroCtx *)JS_GetContextOpaque(ctx);
    if (mc) mc->fired = 1;
    return JS_UNDEFINED;
}

// keys.press(name) records the key names a script asks the host to inject.
static JSValue macro_js_key_send(JSContext *ctx, JSValueConst th, int argc, JSValueConst *argv) {
    (void)th;
    MacroCtx *mc = (MacroCtx *)JS_GetContextOpaque(ctx);
    if (mc && argc > 0) {
        const char *s = JS_ToCString(ctx, argv[0]);
        if (s) {
            if (mc->send_count < MACRO_MAX_SENT) {
                char *copy = macro_strdup(s);
                if (copy) mc->sends[mc->send_count++] = copy;
            }
            JS_FreeCString(ctx, s);
        }
    }
    return JS_UNDEFINED;
}

// Globals the shipped Macroscripts use. `system.action(url)` is recorded; every other
// system.* / signalrgb.* call is either recorded as the action URL it stands for or stubbed.
// What the app told scripts about itself (macro_set_state), as JSON; "" before it did.
static char g_macro_state[16384];

void macro_set_state(const char *json) {
    size_t n = json ? strlen(json) : 0;
    if (n >= sizeof g_macro_state) return;
    memcpy(g_macro_state, json ? json : "", n);
    g_macro_state[n] = 0;
}

static const char *MACRO_BOOTSTRAP_JS =
    "globalThis.console = { log(){}, warn(){}, error(){}, info(){}, debug(){}, trace(){} };\n"
    "const __macroRec = globalThis.__macro_record;\n"
    "const __macroFired = globalThis.__macro_trigger;\n"
    "const __macroSend = globalThis.__macro_key_send;\n"
    "globalThis.system = {\n"
    "  action(u) { __macroRec(String(u)); },\n"
    "  delay(ms) {},\n"
    "  openUrl(u) {},\n"
    "  openApplication(a, b, c) {},\n"
    "  getForegroundExplorerPath() { return ''; },\n"
    "  prompt(o) {},\n"
    "  cycleWindow(s) {},\n"
    "  elevateWindow(s) {}\n"
    "};\n"
    "globalThis.keys = { press(c) { __macroSend(String(c)); }, paste(t) {} };\n"
    "globalThis.mouse = { click(b) {}, press(b) {}, release(b) {}, move(x, y) {} };\n"
    "globalThis.block = { trigger() { __macroFired(); } };\n"
    "const __app = () => { try { return JSON.parse(globalThis.__macroState) || {}; } catch (e) { return {}; } };\n"
    "globalThis.signalrgb = {\n"
    "  SelectNextEffect() { __macroRec('effect/next'); },\n"
    "  SelectPreviousEffect() { __macroRec('effect/previous'); },\n"
    "  LastEffectName() { return String(__app().effect || ''); },\n"
    "  SetGlobalBrightness(v) { __macroRec('brightness/set/' + Math.trunc(Number(v) || 0)); },\n"
    "  IncrementGlobalBrightness(v) { __macroRec('brightness/increment/' + Math.trunc(Number(v) || 0)); },\n"
    "  ApplyEffectPreset(e, p) { __macroRec('effect/preset/' + String(e) + '/' + String(p)); },\n"
    "  SetCanvasPauseState(p) { __macroRec('canvas/pause/' + (p ? 'true' : 'false')); },\n"
    "  GetCanvasPauseState() { return !!globalThis.__canvasPaused; },\n"
    "  SetDeviceEnabled(n, e) { __macroRec('device/enabled/' + String(n) + '/' + (e ? 'true' : 'false')); },\n"
    "  GetDeviceEnabled(n) { return !(__app().off || []).includes(String(n)); },\n"
    "  SetEffectShuffle(b) { __macroRec('effect/shuffle/' + (b ? 'true' : 'false')); },\n"
    "  EffectShuffle() { return !!__app().shuffle; },\n"
    "  StartPlaylist(n) { __macroRec('playlist/play/' + String(n)); },\n"
    "  StopPlaylist() { __macroRec('playlist/stop'); }\n"
    "};\n";

static JSContext *macro_new_context(JSRuntime **rt_out, MacroCtx *mc) {
    *rt_out = NULL;
    JSRuntime *rt = JS_NewRuntime();
    if (!rt) return NULL;
    JSContext *ctx = JS_NewContext(rt);
    if (!ctx) {
        JS_FreeRuntime(rt);
        return NULL;
    }
    JS_SetContextOpaque(ctx, mc);
    JSValue g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "__macroState", JS_NewString(ctx, g_macro_state));
    JS_SetPropertyStr(ctx, g, "__macro_record",
                      JS_NewCFunction(ctx, macro_js_record, "__macro_record", 1));
    JS_SetPropertyStr(ctx, g, "__macro_trigger",
                      JS_NewCFunction(ctx, macro_js_trigger, "__macro_trigger", 0));
    JS_SetPropertyStr(ctx, g, "__macro_key_send",
                      JS_NewCFunction(ctx, macro_js_key_send, "__macro_key_send", 1));
    JS_FreeValue(ctx, g);
    JSValue v = JS_Eval(ctx, MACRO_BOOTSTRAP_JS, strlen(MACRO_BOOTSTRAP_JS), "<macro-bootstrap>",
                        JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(v)) {
        macro_capture_exception(ctx, mc);
        JS_FreeValue(ctx, v);
        JS_FreeContext(ctx);
        JS_FreeRuntime(rt);
        return NULL;
    }
    JS_FreeValue(ctx, v);
    *rt_out = rt;
    return ctx;
}

// Evaluates `src` as an ES module; on success hands back the module namespace.
static int macro_eval_module(JSContext *ctx, const char *filename, const char *src, size_t len,
                             JSValue *ns_out) {
    JSValue v = JS_Eval(ctx, src, len, filename, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(v)) return -1;
    JSModuleDef *m = (JSModuleDef *)JS_VALUE_GET_PTR(v);
    JSValue r = JS_EvalFunction(ctx, v);
    if (JS_IsException(r)) {
        JS_FreeValue(ctx, r);
        return -2;
    }
    JS_FreeValue(ctx, r);
    JSValue ns = JS_GetModuleNamespace(ctx, m);
    if (JS_IsException(ns)) {
        JS_FreeValue(ctx, ns);
        return -3;
    }
    *ns_out = ns;
    return 0;
}

// Finds the exported Action() or Input() constructor.
static int macro_get_ctor(JSContext *ctx, JSValueConst ns, JSValue *fn_out, const char **kind_out) {
    static const char *names[2] = { "Action", "Input" };
    static const char *kinds[2] = { "action", "input" };
    for (int i = 0; i < 2; i++) {
        JSValue f = JS_GetPropertyStr(ctx, ns, names[i]);
        if (JS_IsException(f)) {
            macro_clear_exception(ctx);
            JS_FreeValue(ctx, f);
            continue;
        }
        if (JS_IsFunction(ctx, f)) {
            *fn_out = f;
            *kind_out = kinds[i];
            return 1;
        }
        JS_FreeValue(ctx, f);
    }
    return 0;
}

// Applies `Options[i].default` to the instance for every property the constructor did not set
// (coerced by `type`, like SignalRGB does before an action runs).
static void macro_apply_defaults(JSContext *ctx, JSValueConst obj) {
    JSValue opts = JS_GetPropertyStr(ctx, obj, "Options");
    if (JS_IsException(opts)) {
        macro_clear_exception(ctx);
        return;
    }
    if (!JS_IsArray(opts)) {
        JS_FreeValue(ctx, opts);
        return;
    }
    JSValue lv = JS_GetPropertyStr(ctx, opts, "length");
    int32_t n = 0;
    if (!JS_IsException(lv)) JS_ToInt32(ctx, &n, lv);
    else macro_clear_exception(ctx);
    JS_FreeValue(ctx, lv);
    for (int32_t i = 0; i < n; i++) {
        JSValue o = JS_GetPropertyUint32(ctx, opts, (uint32_t)i);
        if (JS_IsException(o)) {
            macro_clear_exception(ctx);
            continue;
        }
        if (JS_IsObject(o)) {
            JSValue pv = JS_GetPropertyStr(ctx, o, "property");
            const char *prop = NULL;
            if (JS_IsString(pv)) prop = JS_ToCString(ctx, pv);
            if (prop && prop[0]) {
                JSValue cur = JS_GetPropertyStr(ctx, obj, prop);
                int missing = 0;
                if (JS_IsException(cur)) {
                    macro_clear_exception(ctx);
                    missing = 1;
                } else if (JS_IsUndefined(cur)) {
                    missing = 1;
                }
                JS_FreeValue(ctx, cur);
                if (missing) {
                    JSValue dv = JS_GetPropertyStr(ctx, o, "default");
                    if (JS_IsException(dv)) {
                        macro_clear_exception(ctx);
                        dv = JS_UNDEFINED;
                    }
                    if (!JS_IsUndefined(dv) && !JS_IsNull(dv)) {
                        JSValue tv = JS_GetPropertyStr(ctx, o, "type");
                        const char *type = NULL;
                        if (JS_IsString(tv)) type = JS_ToCString(ctx, tv);
                        JSValue coerced = JS_DupValue(ctx, dv);
                        if (type && strcmp(type, "number") == 0) {
                            double d = 0;
                            JS_ToFloat64(ctx, &d, dv);
                            JS_FreeValue(ctx, coerced);
                            coerced = JS_NewFloat64(ctx, d);
                        } else if (type && strcmp(type, "boolean") == 0) {
                            int b = 0;
                            if (JS_IsBool(dv)) {
                                b = JS_ToBool(ctx, dv) > 0;
                            } else if (JS_IsString(dv)) {
                                const char *ds = JS_ToCString(ctx, dv);
                                if (ds) {
                                    b = strcmp(ds, "true") == 0 || strcmp(ds, "1") == 0;
                                    JS_FreeCString(ctx, ds);
                                }
                            } else if (JS_IsNumber(dv)) {
                                double d = 0;
                                JS_ToFloat64(ctx, &d, dv);
                                b = d != 0;
                            }
                            JS_FreeValue(ctx, coerced);
                            coerced = JS_NewBool(ctx, b);
                        }
                        if (type) JS_FreeCString(ctx, type);
                        JS_FreeValue(ctx, tv);
                        JS_SetPropertyStr(ctx, obj, prop, coerced);
                    }
                    JS_FreeValue(ctx, dv);
                }
            }
            if (prop) JS_FreeCString(ctx, prop);
            JS_FreeValue(ctx, pv);
        }
        JS_FreeValue(ctx, o);
    }
    JS_FreeValue(ctx, opts);
}

// Calls Action()/Input() with a fresh object as `this`; returns the instance in *obj_out.
static int macro_instantiate(JSContext *ctx, JSValueConst ns, JSValue *obj_out,
                             const char **kind_out) {
    JSValue fn = JS_UNDEFINED;
    if (!macro_get_ctor(ctx, ns, &fn, kind_out)) return -1;
    JSValue obj = JS_NewObject(ctx);
    JSValue r = JS_Call(ctx, fn, obj, 0, NULL);
    JS_FreeValue(ctx, fn);
    if (JS_IsException(r)) {
        JS_FreeValue(ctx, r);
        JS_FreeValue(ctx, obj);
        return -2;
    }
    JS_FreeValue(ctx, r);
    macro_apply_defaults(ctx, obj);
    *obj_out = obj;
    return 0;
}

static void macro_put_prop_string(JSContext *ctx, SBuf *b, JSValueConst obj, const char *key) {
    JSValue v = JS_GetPropertyStr(ctx, obj, key);
    if (JS_IsException(v)) {
        macro_clear_exception(ctx);
        sb_json_str(b, "");
        return;
    }
    if (JS_IsUndefined(v) || JS_IsNull(v)) {
        sb_json_str(b, "");
    } else {
        const char *s = JS_ToCString(ctx, v);
        sb_json_str(b, s ? s : "");
        if (s) JS_FreeCString(ctx, s);
    }
    JS_FreeValue(ctx, v);
}

static void macro_put_json(JSContext *ctx, SBuf *b, JSValueConst v, const char *fallback) {
    JSValue j = JS_JSONStringify(ctx, v, JS_UNDEFINED, JS_UNDEFINED);
    if (JS_IsException(j)) {
        macro_clear_exception(ctx);
        sb_puts(b, fallback);
        return;
    }
    if (JS_IsUndefined(j) || JS_IsNull(j)) {
        JS_FreeValue(ctx, j);
        sb_puts(b, fallback);
        return;
    }
    const char *s = JS_ToCString(ctx, j);
    if (s) {
        sb_puts(b, s);
        JS_FreeCString(ctx, s);
    } else {
        sb_puts(b, fallback);
    }
    JS_FreeValue(ctx, j);
}

// ------------------------------------------------------------------ paths and files

static wchar_t *macro_utf8_to_wide(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t *w = (wchar_t *)malloc((size_t)n * sizeof(wchar_t));
    if (!w) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n) <= 0) {
        free(w);
        return NULL;
    }
    return w;
}

static char *macro_wide_to_utf8(const wchar_t *w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    if (n <= 0) return NULL;
    char *s = (char *)malloc((size_t)n);
    if (!s) return NULL;
    if (WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL) <= 0) {
        free(s);
        return NULL;
    }
    return s;
}

static char *macro_read_file(const char *path, size_t *out_len) {
    if (out_len) *out_len = 0;
    wchar_t *wpath = macro_utf8_to_wide(path);
    if (!wpath) return NULL;
    FILE *f = _wfopen(wpath, L"rb");
    free(wpath);
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long sz = ftell(f);
    if (sz < 0) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[got] = 0;
    if (out_len) *out_len = got;
    return buf;
}

static int macro_cmp_path(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

// Collects the full paths of every *.js file directly inside `dir`, sorted by name.
static void macro_scan_js(const char *dir, char ***out_paths, int *out_n) {
    *out_paths = NULL;
    *out_n = 0;
    wchar_t *wdir = macro_utf8_to_wide(dir);
    if (!wdir) return;
    size_t dl = wcslen(wdir);
    int has_sep = dl > 0 && (wdir[dl - 1] == L'\\' || wdir[dl - 1] == L'/');
    wchar_t *pat = (wchar_t *)malloc((dl + 16) * sizeof(wchar_t));
    if (!pat) {
        free(wdir);
        return;
    }
    swprintf(pat, dl + 16, L"%ls%ls*.js", wdir, has_sep ? L"" : L"\\");
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    free(pat);
    if (h == INVALID_HANDLE_VALUE) {
        free(wdir);
        return;
    }
    char **paths = NULL;
    int n = 0, cap = 0;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        char *name = macro_wide_to_utf8(fd.cFileName);
        if (!name) continue;
        size_t need = strlen(dir) + strlen(name) + 2;
        char *full = (char *)malloc(need);
        if (!full) {
            free(name);
            continue;
        }
        snprintf(full, need, "%s%s%s", dir, has_sep ? "" : "\\", name);
        free(name);
        if (n == cap) {
            int ncap = cap ? cap * 2 : 16;
            char **np = (char **)realloc(paths, (size_t)ncap * sizeof(char *));
            if (!np) {
                free(full);
                break;
            }
            paths = np;
            cap = ncap;
        }
        paths[n++] = full;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    free(wdir);
    if (n > 1) qsort(paths, (size_t)n, sizeof(char *), macro_cmp_path);
    *out_paths = paths;
    *out_n = n;
}

static int32_t macro_write_out(SBuf *b, char *out, int32_t cap) {
    if (!out || cap <= 0) return -1;
    if ((int64_t)b->len + 1 > (int64_t)cap) return -(int32_t)(b->len + 1);
    if (b->p) memcpy(out, b->p, b->len);
    else out[0] = 0;
    out[b->len] = 0;
    return (int32_t)b->len;
}

// ------------------------------------------------------------------ public C API

int32_t macro_list_json(const char *dir, char *out, int32_t cap) {
    macro_set_error("");
    if (!dir || !out || cap <= 0) {
        macro_set_error("macro_list_json: bad arguments");
        return -1;
    }
    char **paths = NULL;
    int n = 0;
    macro_scan_js(dir, &paths, &n);

    MacroCtx mc;
    memset(&mc, 0, sizeof mc);
    JSRuntime *rt = NULL;
    JSContext *ctx = macro_new_context(&rt, &mc);
    if (!ctx) {
        macro_set_error(mc.err[0] ? mc.err : "macro_list_json: quickjs init failed");
        for (int i = 0; i < n; i++) free(paths[i]);
        free(paths);
        return -2;
    }

    SBuf b;
    sb_init(&b);
    sb_putc(&b, '[');
    int emitted = 0;
    for (int i = 0; i < n; i++) {
        size_t len = 0;
        char *src = macro_read_file(paths[i], &len);
        if (!src) continue;
        JSValue ns = JS_UNDEFINED;
        int erc = macro_eval_module(ctx, paths[i], src, len, &ns);
        free(src);
        if (erc != 0) {
            macro_capture_exception(ctx, &mc);
            continue;
        }
        JSValue obj = JS_UNDEFINED;
        const char *kind = "action";
        int irc = macro_instantiate(ctx, ns, &obj, &kind);
        JS_FreeValue(ctx, ns);
        if (irc != 0) {
            if (irc == -2) macro_capture_exception(ctx, &mc);
            else macro_set_error("macro_list_json: no Action() or Input() export");
            continue;
        }
        if (emitted > 0) sb_putc(&b, ',');
        emitted++;
        sb_puts(&b, "{\"file\":");
        sb_json_str(&b, paths[i]);
        sb_puts(&b, ",\"kind\":");
        sb_json_str(&b, kind);
        sb_puts(&b, ",\"name\":");
        macro_put_prop_string(ctx, &b, obj, "Name");
        sb_puts(&b, ",\"description\":");
        macro_put_prop_string(ctx, &b, obj, "Description");
        sb_puts(&b, ",\"options\":");
        JSValue opts = JS_GetPropertyStr(ctx, obj, "Options");
        if (JS_IsException(opts)) {
            macro_clear_exception(ctx);
            sb_puts(&b, "[]");
        } else {
            macro_put_json(ctx, &b, opts, "[]");
            JS_FreeValue(ctx, opts);
        }
        sb_putc(&b, '}');
        JS_FreeValue(ctx, obj);
    }
    sb_putc(&b, ']');

    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    for (int i = 0; i < n; i++) free(paths[i]);
    free(paths);

    int32_t rc = macro_write_out(&b, out, cap);
    sb_free(&b);
    return rc;
}

static void macro_apply_overrides(JSContext *ctx, JSValueConst obj, const char *opts_json);

// Runs an Action script with `opts_json` (a flat JSON object, may be NULL or empty) over
// its Options defaults. `paused` is what signalrgb.GetCanvasPauseState() answers.
int32_t macro_execute_json_opts(const char *file, const char *opts_json, int32_t paused, char *out, int32_t cap) {
    macro_set_error("");
    if (!file || !out || cap <= 0) {
        macro_set_error("macro_execute_json: bad arguments");
        return -1;
    }
    MacroCtx mc;
    memset(&mc, 0, sizeof mc);
    JSRuntime *rt = NULL;
    JSContext *ctx = macro_new_context(&rt, &mc);
    if (!ctx) {
        macro_set_error(mc.err[0] ? mc.err : "macro_execute_json: quickjs init failed");
        return -2;
    }

    int32_t err = 0;
    size_t len = 0;
    char *src = macro_read_file(file, &len);
    if (!src) {
        macro_set_error("macro_execute_json: cannot read script file");
        err = -3;
    }

    JSValue ns = JS_UNDEFINED;
    if (err == 0) {
        int erc = macro_eval_module(ctx, file, src, len, &ns);
        if (erc != 0) {
            macro_capture_exception(ctx, &mc);
            err = -4;
        }
    }
    free(src);

    JSValue obj = JS_UNDEFINED;
    if (err == 0) {
        const char *kind = "action";
        int irc = macro_instantiate(ctx, ns, &obj, &kind);
        if (irc == -2) {
            macro_capture_exception(ctx, &mc);
            err = -5;
        } else if (irc != 0) {
            macro_set_error("macro_execute_json: no Action() or Input() export");
            err = -6;
        }
    }
    if (!JS_IsUndefined(ns)) JS_FreeValue(ctx, ns);

    if (err == 0) {
        JSValue g = JS_GetGlobalObject(ctx);
        JS_SetPropertyStr(ctx, g, "__canvasPaused", JS_NewBool(ctx, paused != 0));
        JS_FreeValue(ctx, g);
        macro_apply_overrides(ctx, obj, opts_json);
        JSValue on_exec = JS_GetPropertyStr(ctx, obj, "onExecute");
        if (JS_IsException(on_exec)) {
            macro_clear_exception(ctx);
            on_exec = JS_UNDEFINED;
        }
        if (JS_IsFunction(ctx, on_exec)) {
            JSValue r = JS_Call(ctx, on_exec, obj, 0, NULL);
            if (JS_IsException(r)) {
                macro_capture_exception(ctx, &mc);
                err = -7;
            }
            JS_FreeValue(ctx, r);
        }
        JS_FreeValue(ctx, on_exec);
        JS_FreeValue(ctx, obj);
    }

    SBuf b;
    sb_init(&b);
    sb_putc(&b, '[');
    for (int i = 0; i < mc.url_count; i++) {
        if (i > 0) sb_putc(&b, ',');
        sb_json_str(&b, mc.urls[i]);
        free(mc.urls[i]);
        mc.urls[i] = NULL;
    }
    sb_putc(&b, ']');

    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);

    int32_t rc;
    if (err != 0) {
        if (cap >= 3) {
            out[0] = '[';
            out[1] = ']';
            out[2] = 0;
        }
        rc = err;
    } else {
        rc = macro_write_out(&b, out, cap);
    }
    sb_free(&b);
    return rc;
}

int32_t macro_execute_json(const char *file, char *out, int32_t cap) {
    return macro_execute_json_opts(file, NULL, 0, out, cap);
}

int32_t macro_foreground_name(char *out, size_t cap) {
    if (!out || cap == 0) return -1;
    out[0] = 0;
    HWND hwnd = GetForegroundWindow();
    if (!hwnd) hwnd = GetShellWindow();
    DWORD pid = 0;
    if (hwnd) GetWindowThreadProcessId(hwnd, &pid);
    char path[MAX_PATH];
    path[0] = 0;
    if (pid != 0) {
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (h) {
            DWORD sz = (DWORD)sizeof path;
            if (!QueryFullProcessImageNameA(h, 0, path, &sz)) path[0] = 0;
            CloseHandle(h);
        }
    }
    if (!path[0]) {
        // Fall back to our own executable so the probe is never empty in a live session.
        DWORD sz = GetModuleFileNameA(NULL, path, (DWORD)sizeof path);
        if (sz == 0) path[0] = 0;
    }
    const char *base = path;
    for (const char *p = path; *p; p++) {
        if (*p == '\\' || *p == '/') base = p + 1;
    }
    size_t n = strlen(base);
    if ((int64_t)n + 1 > (int64_t)cap) return -(int32_t)(n + 1);
    memcpy(out, base, n + 1);
    return (int32_t)n;
}

uint64_t macro_idle_ms(void) {
    LASTINPUTINFO lii;
    memset(&lii, 0, sizeof lii);
    lii.cbSize = sizeof lii;
    if (!GetLastInputInfo(&lii)) return 0;
    ULONGLONG now = GetTickCount64();
    DWORD diff = (DWORD)now - lii.dwTime; // 32-bit tick subtraction is wrap-safe
    return (uint64_t)diff;
}

// ------------------------------------------------------------------ input probes (polling)

// 1 when virtual-key `vk` is currently held down. Values outside 1..254 have no
// Win32 virtual-key meaning and always report 0.
int32_t macro_key_down(int32_t vk) {
    if (vk < 1 || vk > 254) return 0;
    return (GetAsyncKeyState(vk) & 0x8000) ? 1 : 0;
}

// 1 when mouse button `button` is currently held down:
//   0 = left, 1 = right, 2 = middle, 3 = XButton1, 4 = XButton2; anything else 0.
int32_t macro_mouse_down(int32_t button) {
    int vk;
    switch (button) {
        case 0: vk = VK_LBUTTON; break;
        case 1: vk = VK_RBUTTON; break;
        case 2: vk = VK_MBUTTON; break;
        case 3: vk = VK_XBUTTON1; break;
        case 4: vk = VK_XBUTTON2; break;
        default: return 0;
    }
    return (GetAsyncKeyState(vk) & 0x8000) ? 1 : 0;
}

// Best-effort session lock probe: the input desktop of an unlocked interactive
// session is named "Default"; while locked it is the secure "Winlogon" desktop
// (or OpenInputDesktop is denied). Falls back to LogonUI.exe owning the
// foreground window when the desktop cannot be queried.
int32_t macro_is_locked(void) {
    HDESK desk = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (desk) {
        wchar_t name[64];
        DWORD need = 0;
        BOOL ok = GetUserObjectInformationW(desk, UOI_NAME, name,
                                            (DWORD)sizeof name, &need);
        CloseDesktop(desk);
        if (ok && name[0]) {
            return _wcsicmp(name, L"Default") == 0 ? 0 : 1;
        }
    }
    HWND hwnd = GetForegroundWindow();
    DWORD pid = 0;
    if (hwnd) GetWindowThreadProcessId(hwnd, &pid);
    char path[MAX_PATH];
    path[0] = 0;
    if (pid != 0) {
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (h) {
            DWORD sz = (DWORD)sizeof path;
            if (!QueryFullProcessImageNameA(h, 0, path, &sz)) path[0] = 0;
            CloseHandle(h);
        }
    }
    const char *base = path;
    for (const char *p = path; *p; p++) {
        if (*p == '\\' || *p == '/') base = p + 1;
    }
    return _stricmp(base, "LogonUI.exe") == 0 ? 1 : 0;
}

int32_t macro_last_error(char *out, size_t cap) {
    if (!out || cap == 0) return -1;
    size_t n = strlen(g_macro_last_error);
    if (n + 1 > cap) n = cap - 1;
    memcpy(out, g_macro_last_error, n);
    out[n] = 0;
    return (int32_t)n;
}

// ------------------------------------------------------------------ event-driven input instances
//
// SignalRGB keeps one Input() instance per binding so handlers like Word Typed's
// onKey (a `presses` array in the closure) and System Idle's onApplication
// (`idle` / `currentIdleTime`) keep state across events. The event API below
// caches one QuickJS context + Input() instance per (file, options-json) pair.
// `macro_input_reset_sessions` drops every cached instance (tests and binding
// edits use it to start from a clean constructor state).

#define MACRO_MAX_SESSIONS 16

typedef struct MacroInputSession {
    int used;
    int has_obj;
    unsigned long stamp;
    char *file;
    char *opts;
    JSRuntime *rt;
    JSContext *ctx;
    JSValue obj;
    MacroCtx mc;
} MacroInputSession;

static MacroInputSession g_input_sessions[MACRO_MAX_SESSIONS];
static unsigned long g_input_session_clock = 0;

static void macro_ctx_clear_sends(MacroCtx *mc) {
    for (int i = 0; i < mc->send_count; i++) {
        free(mc->sends[i]);
        mc->sends[i] = NULL;
    }
    mc->send_count = 0;
}

static void macro_ctx_clear_urls(MacroCtx *mc) {
    for (int i = 0; i < mc->url_count; i++) {
        free(mc->urls[i]);
        mc->urls[i] = NULL;
    }
    mc->url_count = 0;
}

static void macro_session_clear(MacroInputSession *s) {
    if (!s->used) return;
    if (s->ctx && s->has_obj) JS_FreeValue(s->ctx, s->obj);
    if (s->ctx) JS_FreeContext(s->ctx);
    if (s->rt) JS_FreeRuntime(s->rt);
    free(s->file);
    free(s->opts);
    macro_ctx_clear_sends(&s->mc);
    macro_ctx_clear_urls(&s->mc);
    memset(s, 0, sizeof *s);
}

// Applies a flat JSON object of option overrides (`{"TargetEffect":"Wave","TriggerOnAny":true}`)
// to the instance after its Options defaults (same own enumerable string keys).
static void macro_apply_overrides(JSContext *ctx, JSValueConst obj, const char *opts_json) {
    if (!opts_json || !opts_json[0]) return;
    JSValue o = JS_ParseJSON(ctx, opts_json, strlen(opts_json), "<macro-opts>");
    if (JS_IsException(o)) {
        macro_clear_exception(ctx);
        JS_FreeValue(ctx, o);
        return;
    }
    if (!JS_IsObject(o)) {
        JS_FreeValue(ctx, o);
        return;
    }
    JSPropertyEnum *tab = NULL;
    uint32_t len = 0;
    if (JS_GetOwnPropertyNames(ctx, &tab, &len, o, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) == 0) {
        for (uint32_t i = 0; i < len; i++) {
            JSValue v = JS_GetProperty(ctx, o, tab[i].atom);
            if (JS_IsException(v)) {
                macro_clear_exception(ctx);
                continue;
            }
            JSValue dup = JS_DupValue(ctx, v);
            if (JS_SetProperty(ctx, obj, tab[i].atom, dup) < 0) {
                macro_clear_exception(ctx);
            }
            JS_FreeValue(ctx, v);
        }
        JS_FreePropertyEnum(ctx, tab, len);
    } else {
        macro_clear_exception(ctx);
    }
    JS_FreeValue(ctx, o);
}

// Finds or opens the cached Input() instance for `file` + `opts_json`, instantiating
// the script exactly like metadata listing does (fresh this object, Input(), Options
// defaults, then overrides). Returns NULL and sets macro_last_error on failure.
static MacroInputSession *macro_session_open(const char *file, const char *opts) {
    const char *o = opts ? opts : "";
    for (int i = 0; i < MACRO_MAX_SESSIONS; i++) {
        MacroInputSession *s = &g_input_sessions[i];
        if (s->used && s->file && s->opts && strcmp(s->file, file) == 0 && strcmp(s->opts, o) == 0) {
            s->stamp = ++g_input_session_clock;
            return s;
        }
    }
    int slot = -1;
    for (int i = 0; i < MACRO_MAX_SESSIONS; i++) {
        if (!g_input_sessions[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        slot = 0;
        for (int i = 1; i < MACRO_MAX_SESSIONS; i++) {
            if (g_input_sessions[i].stamp < g_input_sessions[slot].stamp) slot = i;
        }
        macro_session_clear(&g_input_sessions[slot]);
    }
    MacroInputSession *s = &g_input_sessions[slot];
    memset(s, 0, sizeof *s);
    s->file = macro_strdup(file);
    s->opts = macro_strdup(o);
    s->obj = JS_UNDEFINED;
    s->used = 1;
    s->stamp = ++g_input_session_clock;
    if (!s->file || !s->opts) {
        macro_set_error("macro input: out of memory");
        macro_session_clear(s);
        return NULL;
    }
    s->ctx = macro_new_context(&s->rt, &s->mc);
    if (!s->ctx) {
        macro_set_error(s->mc.err[0] ? s->mc.err : "macro input: quickjs init failed");
        macro_session_clear(s);
        return NULL;
    }
    size_t len = 0;
    char *src = macro_read_file(file, &len);
    if (!src) {
        macro_set_error("macro input: cannot read script file");
        macro_session_clear(s);
        return NULL;
    }
    JSValue ns = JS_UNDEFINED;
    int erc = macro_eval_module(s->ctx, file, src, len, &ns);
    free(src);
    if (erc != 0) {
        macro_capture_exception(s->ctx, &s->mc);
        macro_session_clear(s);
        return NULL;
    }
    JSValue fn = JS_GetPropertyStr(s->ctx, ns, "Input");
    if (JS_IsException(fn)) {
        macro_capture_exception(s->ctx, &s->mc);
        JS_FreeValue(s->ctx, ns);
        macro_session_clear(s);
        return NULL;
    }
    if (!JS_IsFunction(s->ctx, fn)) {
        JS_FreeValue(s->ctx, fn);
        JS_FreeValue(s->ctx, ns);
        macro_set_error("macro input: no Input() export");
        macro_session_clear(s);
        return NULL;
    }
    JSValue obj = JS_NewObject(s->ctx);
    JSValue r = JS_Call(s->ctx, fn, obj, 0, NULL);
    JS_FreeValue(s->ctx, fn);
    JS_FreeValue(s->ctx, ns);
    if (JS_IsException(r)) {
        macro_capture_exception(s->ctx, &s->mc);
        JS_FreeValue(s->ctx, r);
        JS_FreeValue(s->ctx, obj);
        macro_session_clear(s);
        return NULL;
    }
    JS_FreeValue(s->ctx, r);
    macro_apply_defaults(s->ctx, obj);
    macro_apply_overrides(s->ctx, obj, o);
    s->obj = obj;
    s->has_obj = 1;
    return s;
}

// Calls one handler on the cached instance and renders the JSON result.
// key_mode=0: onApplication -> {"fired":bool,"error":"..."}
// key_mode=1: onKey -> {"fired":bool,"consumed":bool,"sent":[...],"error":"..."}
static int32_t macro_input_handler_json(const char *file, const char *opts, const char *handler,
                                        const char *event_json, int key_mode, char *out, int32_t cap) {
    macro_set_error("");
    if (!file || !handler || !event_json || !out || cap <= 0) {
        macro_set_error("macro input: bad arguments");
        return -1;
    }
    int fired = 0;
    int consumed = 0;
    char errtext[MACRO_ERR_CAP];
    errtext[0] = 0;

    MacroInputSession *s = macro_session_open(file, opts);
    if (!s) {
        snprintf(errtext, sizeof errtext, "%s", g_macro_last_error[0] ? g_macro_last_error : "macro input: load failed");
    } else {
        MacroCtx *mc = &s->mc;
        macro_ctx_clear_sends(mc);
        mc->fired = 0;
        mc->err[0] = 0;
        JSValue ev = JS_ParseJSON(s->ctx, event_json, strlen(event_json), "<macro-event>");
        if (JS_IsException(ev)) {
            macro_capture_exception(s->ctx, mc);
            snprintf(errtext, sizeof errtext, "%s", mc->err[0] ? mc->err : "macro input: bad event json");
            JS_FreeValue(s->ctx, ev);
        } else {
            JSValue fn = JS_GetPropertyStr(s->ctx, s->obj, handler);
            if (JS_IsException(fn)) {
                macro_capture_exception(s->ctx, mc);
                snprintf(errtext, sizeof errtext, "%s", mc->err[0] ? mc->err : "macro input: handler read failed");
                fn = JS_UNDEFINED;
            }
            if (JS_IsFunction(s->ctx, fn)) {
                JSValue r = JS_Call(s->ctx, fn, s->obj, 1, &ev);
                if (JS_IsException(r)) {
                    macro_capture_exception(s->ctx, mc);
                    snprintf(errtext, sizeof errtext, "%s", mc->err[0] ? mc->err : "javascript exception");
                } else if (key_mode) {
                    int t = JS_ToBool(s->ctx, r);
                    if (t < 0) {
                        macro_clear_exception(s->ctx);
                    } else {
                        consumed = t > 0 ? 1 : 0;
                    }
                }
                JS_FreeValue(s->ctx, r);
                fired = mc->fired;
            }
            JS_FreeValue(s->ctx, fn);
            JS_FreeValue(s->ctx, ev);
        }
    }

    SBuf b;
    sb_init(&b);
    if (key_mode) {
        sb_puts(&b, "{\"fired\":");
        sb_puts(&b, fired ? "true" : "false");
        sb_puts(&b, ",\"consumed\":");
        sb_puts(&b, consumed ? "true" : "false");
        sb_puts(&b, ",\"sent\":[");
        if (s) {
            for (int i = 0; i < s->mc.send_count; i++) {
                if (i > 0) sb_putc(&b, ',');
                sb_json_str(&b, s->mc.sends[i]);
            }
        }
        sb_puts(&b, "],\"error\":");
        sb_json_str(&b, errtext);
        sb_putc(&b, '}');
    } else {
        sb_puts(&b, "{\"fired\":");
        sb_puts(&b, fired ? "true" : "false");
        sb_puts(&b, ",\"error\":");
        sb_json_str(&b, errtext);
        sb_putc(&b, '}');
    }
    if (s) macro_ctx_clear_sends(&s->mc);
    int32_t rc = macro_write_out(&b, out, cap);
    sb_free(&b);
    return rc;
}

int32_t macro_input_event_json(const char *file, const char *event_json, char *out, int32_t cap) {
    return macro_input_handler_json(file, NULL, "onApplication", event_json, 0, out, cap);
}

int32_t macro_input_event_json_opts(const char *file, const char *opts_json, const char *event_json,
                                    char *out, int32_t cap) {
    return macro_input_handler_json(file, opts_json, "onApplication", event_json, 0, out, cap);
}

int32_t macro_input_key_json(const char *file, const char *key_event_json, char *out, int32_t cap) {
    return macro_input_handler_json(file, NULL, "onKey", key_event_json, 1, out, cap);
}

int32_t macro_input_key_json_opts(const char *file, const char *opts_json, const char *key_event_json,
                                  char *out, int32_t cap) {
    return macro_input_handler_json(file, opts_json, "onKey", key_event_json, 1, out, cap);
}

// Mouse / LCD device events: same persistent instance cache, same InputEventOut
// JSON shape ({"fired":bool,"error":"..."}) as onApplication, because the shipped
// Mouse Clicked and LCD Button/Dial scripts only call block.trigger() and do not
// consume the event (onMouse's eatOrig early-return is commented out upstream).
int32_t macro_input_mouse_json(const char *file, const char *event_json, char *out, int32_t cap) {
    return macro_input_handler_json(file, NULL, "onMouse", event_json, 0, out, cap);
}

int32_t macro_input_mouse_json_opts(const char *file, const char *opts_json, const char *event_json,
                                    char *out, int32_t cap) {
    return macro_input_handler_json(file, opts_json, "onMouse", event_json, 0, out, cap);
}

int32_t macro_input_lcd_json(const char *file, const char *event_json, char *out, int32_t cap) {
    return macro_input_handler_json(file, NULL, "onLcdInput", event_json, 0, out, cap);
}

int32_t macro_input_lcd_json_opts(const char *file, const char *opts_json, const char *event_json,
                                  char *out, int32_t cap) {
    return macro_input_handler_json(file, opts_json, "onLcdInput", event_json, 0, out, cap);
}

// Drops every cached Input() instance. Returns how many were open.
int32_t macro_input_reset_sessions(void) {
    int32_t n = 0;
    for (int i = 0; i < MACRO_MAX_SESSIONS; i++) {
        if (g_input_sessions[i].used) {
            macro_session_clear(&g_input_sessions[i]);
            n++;
        }
    }
    g_input_session_clock = 0;
    return n;
}

// ------------------------------------------------------------------ key names + virtual-key stream

// Writes the SignalRGB key name for (vk, shift) into out; returns 1 when known, 0 otherwise.
// Shifted digits/punctuation follow Word Typed's ShiftModifiedKeys table.
static int macro_vk_lookup_copy(int vk, int shift, char *out, size_t cap) {
    if (!out || cap < 2) return 0;
    out[0] = 0;
    if (vk >= 0x41 && vk <= 0x5A) {
        snprintf(out, cap, "%c", 'A' + (vk - 0x41));
        return 1;
    }
    if (vk >= 0x30 && vk <= 0x39) {
        if (shift) {
            static const char *shifted_digits = ")!@#$%^&*(";
            snprintf(out, cap, "%c", shifted_digits[vk - 0x30]);
        } else {
            snprintf(out, cap, "%c", '0' + (vk - 0x30));
        }
        return 1;
    }
    if (vk >= 0x70 && vk <= 0x87) {
        snprintf(out, cap, "F%d", vk - 0x70 + 1);
        return 1;
    }
    static const struct { int vk; const char *normal; const char *shifted; } punct[] = {
        { 0xBA, ";", ":" }, { 0xBB, "=", "+" }, { 0xBC, ",", "<" }, { 0xBD, "-", "_" },
        { 0xBE, ".", ">" }, { 0xBF, "/", "?" }, { 0xC0, "`", "~" }, { 0xDB, "[", "{" },
        { 0xDC, "\\", "|" }, { 0xDD, "]", "}" }, { 0xDE, "'", "\"" }, { 0, NULL, NULL },
    };
    for (int i = 0; punct[i].vk != 0; i++) {
        if (punct[i].vk == vk) {
            snprintf(out, cap, "%s", shift ? punct[i].shifted : punct[i].normal);
            return 1;
        }
    }
    static const struct { int vk; const char *name; } named[] = {
        { 0x08, "Back Space" }, { 0x09, "Tab" }, { 0x0D, "Enter" }, { 0x1B, "Escape" },
        { 0x10, "Shift" }, { 0x11, "Ctrl" }, { 0x12, "Alt" }, { 0x13, "Pause" },
        { 0x14, "Caps Lock" }, { 0x20, "Space" }, { 0x21, "Page Up" }, { 0x22, "Page Down" },
        { 0x23, "End" }, { 0x24, "Home" }, { 0x25, "Left" }, { 0x26, "Up" },
        { 0x27, "Right" }, { 0x28, "Down" }, { 0x2C, "Print Screen" }, { 0x2D, "Insert" },
        { 0x2E, "Delete" }, { 0x5B, "Left Win" }, { 0x5C, "Right Win" }, { 0x5D, "Menu" },
        { 0x90, "Num Lock" }, { 0x91, "Scroll Lock" }, { 0xA0, "Left Shift" },
        { 0xA1, "Right Shift" }, { 0xA2, "Left Ctrl" }, { 0xA3, "Right Ctrl" },
        { 0xA4, "Left Alt" }, { 0xA5, "Right Alt" }, { 0, NULL },
    };
    for (int i = 0; named[i].vk != 0; i++) {
        if (named[i].vk == vk) {
            snprintf(out, cap, "%s", named[i].name);
            return 1;
        }
    }
    return 0;
}

int32_t macro_vk_name(int32_t vk, int32_t shift, char *out, int32_t cap) {
    if (!out || cap <= 0) return -1;
    out[0] = 0;
    char tmp[64];
    if (!macro_vk_lookup_copy(vk, shift ? 1 : 0, tmp, sizeof tmp)) return 0;
    size_t n = strlen(tmp);
    if ((int64_t)n + 1 > (int64_t)cap) return -(int32_t)(n + 1);
    memcpy(out, tmp, n + 1);
    return (int32_t)n;
}

// JSON array of virtual-key codes currently held down: VK 0x08..0xFE scanned via
// GetAsyncKeyState. Left/right modifier VKs (0xA0..0xA5) are kept raw; the generic
// VK_SHIFT/VK_CONTROL/VK_MENU (0x10..0x12) are skipped to avoid reporting the same
// modifier twice (Windows may mirror a left/right key onto the generic code).
int32_t macro_pressed_keys_json(char *out, int32_t cap) {
    macro_set_error("");
    if (!out || cap <= 0) {
        macro_set_error("macro_pressed_keys_json: bad arguments");
        return -1;
    }
    SBuf b;
    sb_init(&b);
    sb_putc(&b, '[');
    int emitted = 0;
    for (int vk = 0x08; vk <= 0xFE; vk++) {
        if (vk == 0x10 || vk == 0x11 || vk == 0x12) continue;
        if ((GetAsyncKeyState(vk) & 0x8000) != 0) {
            if (emitted > 0) sb_putc(&b, ',');
            emitted++;
            char num[16];
            snprintf(num, sizeof num, "%d", vk);
            sb_puts(&b, num);
        }
    }
    sb_putc(&b, ']');
    int32_t rc = macro_write_out(&b, out, cap);
    sb_free(&b);
    return rc;
}

// Title of the foreground window as UTF-8; 0 when there is no foreground window or
// it has no caption text.
int32_t macro_window_title(char *out, int32_t cap) {
    if (!out || cap <= 0) return -1;
    out[0] = 0;
    HWND hwnd = GetForegroundWindow();
    if (!hwnd) return 0;
    wchar_t wbuf[1024];
    int n = GetWindowTextW(hwnd, wbuf, 1024);
    if (n <= 0) return 0;
    wbuf[1023] = 0;
    char *u = macro_wide_to_utf8(wbuf);
    if (!u) return 0;
    size_t len = strlen(u);
    if ((int64_t)len + 1 > (int64_t)cap) {
        free(u);
        return -(int32_t)(len + 1);
    }
    memcpy(out, u, len + 1);
    free(u);
    return (int32_t)len;
}

// Best-effort key injection through SendInput: looks the SignalRGB key name up in
// the same table as macro_vk_name (case-insensitive) and sends key down + key up,
// wrapping with Left Shift when the name is a shifted symbol. Returns 1 when
// SendInput accepted every event, 0 when unknown or rejected.
int32_t macro_send_key(const char *name) {
    if (!name || !name[0]) return 0;
    int found = -1;
    int need_shift = 0;
    char nb[64];
    for (int vk = 0x08; vk <= 0xFE; vk++) {
        if (vk == 0x10 || vk == 0x11 || vk == 0x12) continue;
        if (macro_vk_lookup_copy(vk, 0, nb, sizeof nb) && _stricmp(nb, name) == 0) {
            found = vk;
            need_shift = 0;
            break;
        }
        if (macro_vk_lookup_copy(vk, 1, nb, sizeof nb) && _stricmp(nb, name) == 0) {
            found = vk;
            need_shift = 1;
            break;
        }
    }
    if (found < 0) return 0;
    INPUT in[4];
    memset(&in, 0, sizeof in);
    UINT n = 0;
    if (need_shift) {
        in[n].type = INPUT_KEYBOARD;
        in[n].ki.wVk = VK_LSHIFT;
        n++;
    }
    in[n].type = INPUT_KEYBOARD;
    in[n].ki.wVk = (WORD)found;
    n++;
    in[n].type = INPUT_KEYBOARD;
    in[n].ki.wVk = (WORD)found;
    in[n].ki.dwFlags = KEYEVENTF_KEYUP;
    n++;
    if (need_shift) {
        in[n].type = INPUT_KEYBOARD;
        in[n].ki.wVk = VK_LSHIFT;
        in[n].ki.dwFlags = KEYEVENTF_KEYUP;
        n++;
    }
    UINT sent = SendInput(n, in, sizeof(INPUT));
    return sent == n ? 1 : 0;
}
