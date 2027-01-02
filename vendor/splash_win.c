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

static ULONGLONG g_started = 0;
static HANDLE g_splash_thread = NULL;
static HANDLE g_splash_stop = NULL; // set when the window is there

void font_load_gdi(void); // fonts_win.c

#define SPLASH_BG RGB(10, 10, 10)
#define SPLASH_RED RGB(220, 31, 58)

static void splash_fill(HDC dc, int x0, int y0, int x1, int y1, COLORREF color) {
    RECT r = { x0, y0, x1, y1 };
    HBRUSH b = CreateSolidBrush(color);
    FillRect(dc, &r, b);
    DeleteObject(b);
}

// The bloodrgb mark's drop (assets/icon.svg), `h` pixels high with its top left at
// (x, y), over a `gap` wide rim of the background.
static void splash_drop(HDC dc, double x, double y, double h, double gap, COLORREF color) {
    enum { SS = 8 }; // samples per pixel side: plain GDI has no smooth edges
    double r = h / 2.95, cx = x + r, cy = y + h - r, tip = y;
    double sn = r / (cy - tip);              // sine of half the tip's angle
    double cs = sqrt(1.0 - sn * sn);
    double join = cy - r * sn;               // where the sides meet the belly
    for (int py = (int)(y - gap) - 1; py <= (int)(y + h + gap) + 1; py++) {
        for (int px = (int)(x - gap) - 1; px <= (int)(x + 2 * r + gap) + 1; px++) {
            int in = 0, rim = 0;
            for (int s = 0; s < SS * SS; s++) {
                double sx = px + (s % SS + 0.5) / SS, sy = py + (s / SS + 0.5) / SS;
                double belly = sqrt((sx - cx) * (sx - cx) + (sy - cy) * (sy - cy)) - r;
                double side = fabs(sx - cx) * cs - (sy - tip) * sn;
                double d = sy < join && side < belly ? side : belly;
                if (d <= 0) in++;
                else if (d <= gap) rim++;
            }
            if (!in && !rim) continue;
            COLORREF under = GetPixel(dc, px, py);
            int rest = SS * SS - in - rim, n = SS * SS;
            SetPixelV(dc, px, py, RGB(
                (GetRValue(color) * in + GetRValue(SPLASH_BG) * rim + GetRValue(under) * rest) / n,
                (GetGValue(color) * in + GetGValue(SPLASH_BG) * rim + GetGValue(under) * rest) / n,
                (GetBValue(color) * in + GetBValue(SPLASH_BG) * rim + GetBValue(under) * rest) / n));
        }
    }
}

// Slanted lines through the bar (x0..x1, y0..y1), as on blood-lang.org.
static void splash_hatch(HDC dc, int x0, int y0, int x1, int y1, COLORREF color) {
    if (x1 <= x0) return;
    int saved = SaveDC(dc);
    IntersectClipRect(dc, x0, y0, x1, y1);
    HPEN pen = CreatePen(PS_SOLID, 1, color);
    SelectObject(dc, pen);
    int h = y1 - y0;
    for (int x = x0 - h - (x0 % 5); x < x1; x += 5) {
        MoveToEx(dc, x, y1, NULL);
        LineTo(dc, x + h, y0);
    }
    RestoreDC(dc, saved);
    DeleteObject(pen);
}

static void splash_paint(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC screen = BeginPaint(hwnd, &ps);
    if (!screen) return;
    RECT rc;
    GetClientRect(hwnd, &rc);
    int w = rc.right;
    int h = rc.bottom;
    // Drawn off screen first: the frame repaints 60 times a second.
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, w, h);
    HGDIOBJ old_bmp = SelectObject(dc, bmp);
    splash_fill(dc, 0, 0, w, h, SPLASH_BG);

    // How long loading takes is not known, so the bar slows down and never looks finished.
    double p = 1.0 - exp(-(double)(GetTickCount64() - g_started) / 900.0);

    HFONT word = CreateFontW(-52, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Anton");
    HFONT text = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, FIXED_PITCH | FF_MODERN, L"OpenMono Kinky");
    HGDIOBJ old = SelectObject(dc, word);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, SPLASH_RED);
    RECT tr = { 90, 34, w, 114 };
    DrawTextW(dc, L"BLOODRGB", -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    splash_drop(dc, 46, 49, 49, 0.0, RGB(47, 107, 255));
    splash_drop(dc, 39, 49, 49, 1.6, RGB(34, 197, 94));
    splash_drop(dc, 32, 49, 49, 1.6, SPLASH_RED);

    SelectObject(dc, text);
    SetTextColor(dc, RGB(138, 138, 138));
    RECT sr = { 32, 116, w, 142 };
    DrawTextW(dc, L"free, local, written in Blood.", -1, &sr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    int x0 = 32, x1 = w - 32, y0 = h - 44, y1 = h - 32;
    int at = x0 + (int)((x1 - x0) * p);
    splash_hatch(dc, at, y0, x1, y1, RGB(58, 58, 58));
    splash_fill(dc, x0, y0, at, y1, SPLASH_RED);
    splash_hatch(dc, x0, y0, at, y1, RGB(136, 22, 39));

    SelectObject(dc, old);
    DeleteObject(word);
    DeleteObject(text);
    BitBlt(screen, 0, 0, w, h, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old_bmp);
    DeleteObject(bmp);
    DeleteDC(dc);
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

static DWORD WINAPI splash_thread(LPVOID param) {
    (void)param;
    font_load_gdi();
    HINSTANCE inst = GetModuleHandleA(NULL);
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = (UINT)sizeof(wc);
    wc.lpfnWndProc = splash_wndproc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = SPLASH_CLASS;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return 0;
    int x = (GetSystemMetrics(SM_CXSCREEN) - SPLASH_W) / 2;
    int y = (GetSystemMetrics(SM_CYSCREEN) - SPLASH_H) / 2;
    g_started = GetTickCount64();
    HWND hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, SPLASH_CLASS, L"bloodrgb",
        WS_POPUP | WS_VISIBLE, x, y, SPLASH_W, SPLASH_H, NULL, NULL, inst, NULL);
    if (!hwnd) return 0;
    do {
        MSG msg;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        InvalidateRect(hwnd, NULL, FALSE);
        UpdateWindow(hwnd);
    } while (WaitForSingleObject(g_splash_stop, 16) == WAIT_TIMEOUT);
    DestroyWindow(hwnd);
    return 0;
}

// Shows the splash from a thread of its own until splash_end. Returns 1 when it started.
int32_t splash_begin(void) {
    if (g_splash_thread) return 1;
    g_splash_stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!g_splash_stop) return 0;
    g_splash_thread = CreateThread(NULL, 0, splash_thread, NULL, 0, NULL);
    if (g_splash_thread) return 1;
    CloseHandle(g_splash_stop);
    g_splash_stop = NULL;
    return 0;
}

// Takes the splash away; does nothing when it is not shown.
void splash_end(void) {
    if (!g_splash_thread) return;
    SetEvent(g_splash_stop);
    WaitForSingleObject(g_splash_thread, 2000);
    CloseHandle(g_splash_thread);
    g_splash_thread = NULL;
    CloseHandle(g_splash_stop);
    g_splash_stop = NULL;
}
