// tray_win.c - Windows notification-area tray icon with a hidden message window (prefix tray_*).
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include <stdint.h>
#include <string.h>

#define TRAY_CLASS L"BloodRgbTrayWnd"
#define TRAY_MSG (WM_APP + 41)
#define TRAY_CMD_SHOW 1
#define TRAY_CMD_EXIT 2

static HANDLE g_thread = NULL;
static DWORD g_thread_id = 0;
static HWND g_hwnd = NULL;
static HICON g_icon = NULL;
static DWORD g_owner = 0;            // thread whose message loop an event wakes
static UINT g_msg_taskbar = 0;       // the taskbar was (re)created: add the icon again
static UINT g_msg_show = 0;          // a second bloodrgb was started (app_win.c)
static UINT g_msg_quit = 0;          // the installer wants to replace or remove the program
static wchar_t g_tip[128] = L"bloodrgb";
static volatile LONG g_ready = 0; // 1 running, 2 failed
static volatile LONG g_event = 0; // 0 none, 1 show, 2 exit

static void tray_push(int code) {
    InterlockedExchange(&g_event, (LONG)code);
    if (g_owner) PostThreadMessageW(g_owner, WM_NULL, 0, 0);
}

static void tray_fill_nid(NOTIFYICONDATAW *nid, HWND hwnd, const wchar_t *tip);

static LRESULT CALLBACK tray_wndproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (msg == g_msg_taskbar && g_msg_taskbar) {
        NOTIFYICONDATAW nid;
        tray_fill_nid(&nid, hwnd, g_tip);
        Shell_NotifyIconW(NIM_ADD, &nid);
        return 0;
    }
    if (msg == g_msg_show && g_msg_show) {
        tray_push(1);
        return 0;
    }
    if (msg == g_msg_quit && g_msg_quit) {
        tray_push(2);
        return 0;
    }
    if (msg == TRAY_MSG) {
        UINT ev = (UINT)(lparam & 0xFFFF);
        if (ev == WM_RBUTTONUP || ev == WM_CONTEXTMENU) {
            POINT pt;
            GetCursorPos(&pt);
            HMENU menu = CreatePopupMenu();
            if (menu) {
                AppendMenuW(menu, MF_STRING, TRAY_CMD_SHOW, L"Show bloodrgb");
                SetMenuDefaultItem(menu, TRAY_CMD_SHOW, FALSE);
                AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
                AppendMenuW(menu, MF_STRING, TRAY_CMD_EXIT, L"Exit");
                SetForegroundWindow(hwnd);
                int cmd = (int)TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, NULL);
                PostMessageW(hwnd, WM_NULL, 0, 0);
                DestroyMenu(menu);
                if (cmd == TRAY_CMD_SHOW) tray_push(1);
                else if (cmd == TRAY_CMD_EXIT) tray_push(2);
            }
        } else if (ev == WM_LBUTTONUP || ev == WM_LBUTTONDBLCLK) {
            tray_push(1);
        }
        return 0;
    }
    if (msg == WM_CLOSE) {
        DestroyWindow(hwnd);
        return 0;
    }
    if (msg == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    if (msg == WM_ENDSESSION) {
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

static void tray_copy_w(wchar_t *dst, const wchar_t *src, size_t cap) {
    size_t i = 0;
    if (cap == 0) return;
    while (i + 1 < cap && src[i]) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

static void tray_fill_nid(NOTIFYICONDATAW *nid, HWND hwnd, const wchar_t *tip) {
    memset(nid, 0, sizeof(*nid));
    nid->cbSize = sizeof(*nid);
    nid->hWnd = hwnd;
    nid->uID = 1;
    nid->uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid->uCallbackMessage = TRAY_MSG;
    nid->hIcon = g_icon;
    if (tip) {
        tray_copy_w(nid->szTip, tip, 128);
    } else {
        tray_copy_w(nid->szTip, L"bloodrgb", 128);
    }
}

static DWORD WINAPI tray_thread(LPVOID param) {
    (void)param;
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = tray_wndproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = TRAY_CLASS;
    RegisterClassExW(&wc);
    g_msg_taskbar = RegisterWindowMessageW(L"TaskbarCreated");
    g_msg_show = RegisterWindowMessageW(L"bloodrgb.show");
    g_msg_quit = RegisterWindowMessageW(L"bloodrgb.quit");

    g_hwnd = CreateWindowExW(0, TRAY_CLASS, L"bloodrgb", WS_OVERLAPPED, 0, 0, 0, 0,
                             NULL, NULL, wc.hInstance, NULL);
    if (!g_hwnd) {
        InterlockedExchange(&g_ready, 2);
        return 0;
    }
    // The program's own icon (assets/bloodrgb.ico, resource 1) at the tray's size.
    HICON own = (HICON)LoadImageW(wc.hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);
    g_icon = own ? own : LoadIconA(NULL, IDI_APPLICATION);
    NOTIFYICONDATAW nid;
    tray_fill_nid(&nid, g_hwnd, L"bloodrgb");
    // At sign-in bloodrgb can be ahead of the taskbar; then TaskbarCreated adds the icon.
    if (!Shell_NotifyIconW(NIM_ADD, &nid) && FindWindowW(L"Shell_TrayWnd", NULL)) {
        DestroyWindow(g_hwnd);
        g_hwnd = NULL;
        if (own) DestroyIcon(own);
        g_icon = NULL;
        InterlockedExchange(&g_ready, 2);
        return 0;
    }
    InterlockedExchange(&g_ready, 1);

    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    Shell_NotifyIconW(NIM_DELETE, &nid);
    if (own) DestroyIcon(own);
    g_icon = NULL;
    if (g_hwnd) {
        DestroyWindow(g_hwnd);
        g_hwnd = NULL;
    }
    return 0;
}

int32_t tray_start(void) {
    if (InterlockedCompareExchange(&g_ready, 1, 1) == 1) return 1;
    InterlockedExchange(&g_ready, 0);
    InterlockedExchange(&g_event, 0);
    g_owner = GetCurrentThreadId();
    g_thread = CreateThread(NULL, 0, tray_thread, NULL, 0, &g_thread_id);
    if (!g_thread) return 0;
    for (int i = 0; i < 100; i++) {
        LONG r = InterlockedCompareExchange(&g_ready, 0, 0);
        if (r == 1) return 1;
        if (r == 2) {
            WaitForSingleObject(g_thread, 500);
            CloseHandle(g_thread);
            g_thread = NULL;
            return 0;
        }
        Sleep(10);
    }
    return 0;
}

int32_t tray_poll_event(void) {
    LONG v = InterlockedExchange(&g_event, 0);
    return (int32_t)v;
}

int32_t tray_set_tip(const char *tip) {
    if (!g_hwnd || InterlockedCompareExchange(&g_ready, 0, 0) != 1) return 0;
    wchar_t wtip[128];
    wtip[0] = 0;
    if (tip && tip[0]) MultiByteToWideChar(CP_UTF8, 0, tip, -1, wtip, 128);
    if (!wtip[0]) tray_copy_w(wtip, L"bloodrgb", 128);
    wtip[127] = 0;
    NOTIFYICONDATAW nid;
    memset(&nid, 0, sizeof nid);
    nid.cbSize = sizeof nid;
    nid.hWnd = g_hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_TIP;
    tray_copy_w(g_tip, wtip, 128);
    tray_copy_w(nid.szTip, wtip, 128);
    return Shell_NotifyIconW(NIM_MODIFY, &nid) ? 1 : 0;
}

int32_t tray_hint(const char *title, const char *text) {
    if (!g_hwnd || InterlockedCompareExchange(&g_ready, 0, 0) != 1) return 0;
    NOTIFYICONDATAW nid;
    memset(&nid, 0, sizeof nid);
    nid.cbSize = sizeof nid;
    nid.hWnd = g_hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_INFO | NIIF_NOSOUND;
    if (title) MultiByteToWideChar(CP_UTF8, 0, title, -1, nid.szInfoTitle, 64);
    if (text) MultiByteToWideChar(CP_UTF8, 0, text, -1, nid.szInfo, 256);
    return Shell_NotifyIconW(NIM_MODIFY, &nid) ? 1 : 0;
}

void tray_stop(void) {
    if (g_hwnd) PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
    if (g_thread) {
        WaitForSingleObject(g_thread, 1000);
        CloseHandle(g_thread);
        g_thread = NULL;
        g_thread_id = 0;
    }
    InterlockedExchange(&g_ready, 0);
    InterlockedExchange(&g_event, 0);
    g_hwnd = NULL;
}
