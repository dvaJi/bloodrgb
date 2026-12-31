// splash_win.c - animated Win32 GDI splash window shown before the main UI window (prefix splash_*).
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdint.h>
#include <string.h>
#include <math.h>

#define SPLASH_CLASS L"BloodRgbSplashWnd"
#define SPLASH_W 420
#define SPLASH_H 220

static int64_t g_elapsed = 0;
static int64_t g_duration = 0;

static void splash_paint(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    if (!dc) return;
    RECT rc;
    GetClientRect(hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    HBRUSH bg = CreateSolidBrush(RGB(16, 16, 20));
    FillRect(dc, &rc, bg);
    DeleteObject(bg);

    double p = g_duration > 0 ? (double)g_elapsed / (double)g_duration : 1.0;
    if (p < 0.0) p = 0.0;
    if (p > 1.0) p = 1.0;

    int segs = 64;
    int bar_y = h - 46;
    int bar_h = 10;
    int bar_x = 30;
    int bar_w = w - 60;
    double phase = (double)g_elapsed / 700.0;
    for (int i = 0; i < segs; i++) {
        double hdeg = fmod((phase + (double)i / (double)segs) * 360.0, 360.0);
        double c = 0.85;
        double x = c * (1.0 - fabs(fmod(hdeg / 60.0, 2.0) - 1.0));
        double r = 0.0, g = 0.0, b = 0.0;
        if (hdeg < 60.0) { r = c; g = x; }
        else if (hdeg < 120.0) { r = x; g = c; }
        else if (hdeg < 180.0) { g = c; b = x; }
        else if (hdeg < 240.0) { g = x; b = c; }
        else if (hdeg < 300.0) { r = x; b = c; }
        else { r = c; b = x; }
        int px0 = bar_x + (bar_w * i) / segs;
        int px1 = bar_x + (bar_w * (i + 1)) / segs;
        RECT sr = { px0, bar_y, px1, bar_y + bar_h };
        HBRUSH br = CreateSolidBrush(RGB((int)(r * 255.0), (int)(g * 255.0), (int)(b * 255.0)));
        FillRect(dc, &sr, br);
        DeleteObject(br);
    }
    int fill_w = (int)(bar_w * p);
    RECT pr = { bar_x + fill_w, bar_y, bar_x + bar_w, bar_y + bar_h };
    HBRUSH dark = CreateSolidBrush(RGB(16, 16, 20));
    FillRect(dc, &pr, dark);
    DeleteObject(dark);

    HFONT font = CreateFontW(-34, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    HFONT old = (HFONT)SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(240, 240, 246));
    RECT tr = { 0, 40, w, 100 };
    DrawTextW(dc, L"bloodrgb", -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    HFONT font2 = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    SelectObject(dc, font2);
    SetTextColor(dc, RGB(150, 150, 165));
    RECT sr2 = { 0, 96, w, 124 };
    DrawTextW(dc, L"free  \u00B7  local  \u00B7  in Blood", -1, &sr2, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, old);
    DeleteObject(font);
    DeleteObject(font2);
    EndPaint(hwnd, &ps);
}

static LRESULT CALLBACK splash_wndproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    (void)wparam;
    (void)lparam;
    if (msg == WM_PAINT) {
        splash_paint(hwnd);
        return 0;
    }
    if (msg == WM_ERASEBKGND) return 1;
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

// Shows the animated splash for duration_ms milliseconds (message-pumped), then closes it.
// Returns 1 when shown, 0 when skipped (duration <= 0, BLOODRGB_NO_SPLASH set, or window failed).
int32_t splash_show(int32_t duration_ms) {
    if (duration_ms <= 0) return 0;
    char env[8];
    if (GetEnvironmentVariableA("BLOODRGB_NO_SPLASH", env, (DWORD)sizeof(env)) > 0) return 0;
    HINSTANCE inst = GetModuleHandleA(NULL);
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = (UINT)sizeof(wc);
    wc.lpfnWndProc = splash_wndproc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = SPLASH_CLASS;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return 0;
    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);
    int x = (sw - SPLASH_W) / 2;
    int y = (sh - SPLASH_H) / 2;
    HWND hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, SPLASH_CLASS, L"bloodrgb",
        WS_POPUP | WS_VISIBLE, x, y, SPLASH_W, SPLASH_H, NULL, NULL, inst, NULL);
    if (!hwnd) return 0;
    g_duration = (int64_t)duration_ms;
    g_elapsed = 0;
    ULONGLONG start = GetTickCount64();
    for (;;) {
        MSG msg;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        int64_t elapsed = (int64_t)(GetTickCount64() - start);
        if (elapsed >= (int64_t)duration_ms) break;
        g_elapsed = elapsed;
        InvalidateRect(hwnd, NULL, FALSE);
        UpdateWindow(hwnd);
        Sleep(16);
    }
    DestroyWindow(hwnd);
    return 1;
}
