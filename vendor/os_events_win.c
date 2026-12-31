// os_events_win.c - OS event probes for bloodrgb (WS-T, symbols osev_*).
//
// Two host-side probes that the event-driven Macroscripts Inputs need and that
// cannot be polled statelessly:
//
//   osev_audio_playing - 1 when the default render endpoint is producing sound
//                        (WASAPI IAudioMeterInformation peak > 0.001), 0 when
//                        silent, -1 when COM / WASAPI fails. The COM vtables
//                        are declared by hand here (no C++ or mmdeviceapi.h /
//                        endpointvolume.h headers); ole32 supplies
//                        CoInitializeEx / CoCreateInstance / CoUninitialize.
//   osev_wall_ms       - GetTickCount64(): wall-clock ms since boot, INCLUDING
//                        time the machine spent suspended.
//   osev_unbiased_ms   - QueryUnbiasedInterruptTime() / 10000: interrupt-time
//                        ms since boot, EXCLUDING suspended time.
//                        os_events.blood compares the two deltas to heuristically
//                        detect a resume from sleep (there is no message loop in
//                        the daemon, so sleep cannot be predicted beforehand).
//
// Only ole32 + kernel32 are used, both already in package.blood's libs. Every
// failure path returns -1 / 0 after releasing what it acquired: no exception or
// crash crosses the C ABI.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>

// ole32 entry points (WIN32_LEAN_AND_MEAN hides objbase.h's declarations).
extern HRESULT WINAPI CoInitializeEx(void *pv_reserved, DWORD coinit);
extern HRESULT WINAPI CoCreateInstance(const GUID *rclsid, void *outer, DWORD clsctx, const GUID *riid, void **ppv);
extern void WINAPI CoUninitialize(void);

// Fallback probe from vendor/capture_win.c (winmm waveIn RMS, 0..255, -1 when
// no recording device opens). Only consulted when WASAPI/COM fails; see
// osev_audio_playing_fallback below.
extern int32_t capture_audio_level(void);

#define OSEV_COINIT_MULTITHREADED 0x0u
#define OSEV_CLSCTX_ALL 23u // INPROC_SERVER(1) | INPROC_HANDLER(2) | LOCAL_SERVER(4) | REMOTE_SERVER(16)
#define OSEV_E_RENDER 0     // EDataFlow::eRender
#define OSEV_E_CONSOLE 0    // ERole::eConsole
#define OSEV_PEAK_THRESHOLD 0.001f

// Hand-written GUIDs (mmdeviceapi.h / endpointvolume.h values):
//   CLSID_MMDeviceEnumerator   {BCDE0395-E52F-467C-8E3D-C4579291692E}
//   IID_IMMDeviceEnumerator    {A95664D2-9614-4F35-A746-DE8DB63617E6}
//   IID_IAudioMeterInformation {C02216F6-8C67-4B5B-9D00-D008E73E0064}
static const GUID osev_clsid_mmdevice_enumerator = {
    0xbcde0395u, 0xe52fu, 0x467cu,
    { 0x8eu, 0x3du, 0xc4u, 0x57u, 0x92u, 0x91u, 0x69u, 0x2eu }
};
static const GUID osev_iid_mmdevice_enumerator = {
    0xa95664d2u, 0x9614u, 0x4f35u,
    { 0xa7u, 0x46u, 0xdeu, 0x8du, 0xb6u, 0x36u, 0x17u, 0xe6u }
};
static const GUID osev_iid_audio_meter_information = {
    0xc02216f6u, 0x8c67u, 0x4b5bu,
    { 0x9du, 0x00u, 0xd0u, 0x08u, 0xe7u, 0x3eu, 0x00u, 0x64u }
};

// COM vtable slots (counted from 0; IUnknown is 0 QueryInterface, 1 AddRef,
// 2 Release), verified against the Windows SDK CINTERFACE vtbl structs:
//   IMMDeviceEnumerator (mmdeviceapi.h):
//     3 EnumAudioEndpoints, 4 GetDefaultAudioEndpoint, 5 GetDevice,
//     6 RegisterEndpointNotificationCallback, 7 UnregisterEndpointNotificationCallback
//   IMMDevice (mmdeviceapi.h):
//     3 Activate, 4 OpenPropertyStore, 5 GetId, 6 GetState
//   IAudioMeterInformation (endpointvolume.h):
//     3 GetPeakValue, 4 GetMeteringChannelCount, 5 GetChannelsPeakValues,
//     6 QueryHardwareSupport
// NOTE: IMMDeviceEnumerator::GetDefaultAudioEndpoint is slot 4, not 3
// (EnumAudioEndpoints precedes it); IMMDevice::Activate and
// IAudioMeterInformation::GetPeakValue are slot 3.
#define OSEV_VT_GetDefaultAudioEndpoint 4
#define OSEV_VT_Activate 3
#define OSEV_VT_GetPeakValue 3
#define OSEV_VT_Release 2

typedef HRESULT (WINAPI *osev_release_fn)(void *self);
typedef HRESULT (WINAPI *osev_get_default_endpoint_fn)(void *self, int32_t flow, int32_t role, void **endpoint);
typedef HRESULT (WINAPI *osev_activate_fn)(void *self, const GUID *iid, DWORD clsctx, void *params, void **ppv);
typedef HRESULT (WINAPI *osev_get_peak_fn)(void *self, float *peak);

// First word of any COM interface pointer is its vtable pointer.
static void **osev_vtbl_of(void *obj) {
    if (obj == NULL) { return NULL; }
    return *(void ***)obj;
}

// Calls IUnknown::Release (slot 2) when `obj` is non-null. Never traps.
static void osev_com_release(void *obj) {
    void **vt = osev_vtbl_of(obj);
    if (vt == NULL) { return; }
    osev_release_fn rel = (osev_release_fn)vt[OSEV_VT_Release];
    if (rel != NULL) { (void)rel(obj); }
}

// Last-resort fallback when WASAPI/COM fails: reuse the winmm waveIn RMS probe
// of vendor/capture_win.c (level 0..255, -1 when no recording device opens,
// RMS >= 2 counts as playing). It samples the default RECORDING device, not the
// render endpoint, so it cannot see audio that is only being rendered without a
// microphone hearing it; it exists only so a machine without a usable WASAPI
// meter still gets a best-effort probe. Never returns anything but -1/0/1.
static int32_t osev_audio_playing_fallback(void) {
    int32_t level = capture_audio_level();
    if (level < 0) { return -1; }
    return (level >= 2) ? 1 : 0;
}

// 1 when the default render endpoint's peak meter is above 0.001, 0 when silent,
// -1 when CoInitializeEx / CoCreateInstance / any COM step fails (no audio
// endpoint, COM unavailable, ...). When the COM path fails, the winmm recording
// fallback above is tried before reporting -1. Balanced CoUninitialize; all COM
// objects released.
int32_t osev_audio_playing(void) {
    HRESULT hr = CoInitializeEx(NULL, OSEV_COINIT_MULTITHREADED);
    // S_OK (0) and S_FALSE (1) both mean this thread now holds a COM init that
    // CoUninitialize balances. RPC_E_CHANGED_MODE or a hard failure does not.
    int32_t did_init = (hr == S_OK || hr == S_FALSE) ? 1 : 0;

    int32_t result = -1;
    void *enumerator = NULL;
    void *device = NULL;
    void *meter = NULL;

    hr = CoCreateInstance(&osev_clsid_mmdevice_enumerator, NULL, OSEV_CLSCTX_ALL, &osev_iid_mmdevice_enumerator, &enumerator);
    if (hr >= 0 && enumerator != NULL) {
        void **evt = osev_vtbl_of(enumerator);
        osev_get_default_endpoint_fn get_ep = evt != NULL ? (osev_get_default_endpoint_fn)evt[OSEV_VT_GetDefaultAudioEndpoint] : NULL;
        if (get_ep != NULL) {
            hr = get_ep(enumerator, OSEV_E_RENDER, OSEV_E_CONSOLE, &device);
            if (hr >= 0 && device != NULL) {
                void **dvt = osev_vtbl_of(device);
                osev_activate_fn activate = dvt != NULL ? (osev_activate_fn)dvt[OSEV_VT_Activate] : NULL;
                if (activate != NULL) {
                    hr = activate(device, &osev_iid_audio_meter_information, OSEV_CLSCTX_ALL, NULL, &meter);
                    if (hr >= 0 && meter != NULL) {
                        void **mvt = osev_vtbl_of(meter);
                        osev_get_peak_fn get_peak = mvt != NULL ? (osev_get_peak_fn)mvt[OSEV_VT_GetPeakValue] : NULL;
                        if (get_peak != NULL) {
                            float peak = 0.0f;
                            hr = get_peak(meter, &peak);
                            if (hr >= 0) {
                                result = (peak > OSEV_PEAK_THRESHOLD) ? 1 : 0;
                            }
                        }
                    }
                }
            }
        }
    }

    osev_com_release(meter);
    osev_com_release(device);
    osev_com_release(enumerator);
    if (did_init != 0) { CoUninitialize(); }
    if (result < 0) {
        result = osev_audio_playing_fallback();
    }
    return result;
}

// Wall-clock milliseconds since boot (GetTickCount64, includes suspended time).
uint64_t osev_wall_ms(void) {
    return (uint64_t)GetTickCount64();
}

// Unbiased interrupt-time milliseconds since boot, excluding time the system was
// suspended: QueryUnbiasedInterruptTime returns 100 ns ticks. 0 when the query
// fails.
uint64_t osev_unbiased_ms(void) {
    ULONGLONG u = 0u;
    if (!QueryUnbiasedInterruptTime(&u)) { return 0u; }
    return (uint64_t)(u / 10000u);
}

// ------------------------------------------------------------------ OS notification hooks (WS-Y)
//
// Real suspend/resume/lock/unlock/logoff notifications replacing the clock
// heuristic for those events. A dedicated hook thread is started lazily by
// osev_hooks_start(): it registers the window class "BloodRgbOsEvents"
// (unless already registered), creates one hidden top-level window (style 0,
// never shown - a message-only HWND_MESSAGE window would NOT receive
// WM_WTSSESSION_CHANGE / WM_ENDSESSION broadcasts), registers the notifications
// and runs a GetMessageW/DispatchMessageW loop until stopped.
//
// WindowProc event mapping (pushed as int32 codes into a 32-slot ring):
//   WM_POWERBROADCAST  PBT_APMSUSPEND (0x4)                     -> 1 Suspend
//                      PBT_APMRESUMESUSPEND (0x7) /
//                      PBT_APMRESUMEAUTOMATIC (0x12)             -> 2 Resume
//   WM_WTSSESSION_CHANGE WTS_SESSION_LOCK (0x7)                 -> 3 Lock
//                        WTS_SESSION_UNLOCK (0x8)               -> 4 Unlock
//                        WTS_SESSION_LOGOFF (0x6)               -> 5 Logoff
//   WM_ENDSESSION      wParam != 0                              -> 5 Logoff
//
// WTSRegisterSessionNotification / WTSUnRegisterSessionNotification are loaded
// dynamically from wtsapi32.dll (no wtsapi32 lib in package.blood); when the
// library or an export is missing, the thread continues without session
// notifications and only power broadcasts work.
// RegisterSuspendResumeNotification / UnregisterSuspendResumeNotification are
// loaded dynamically from user32.dll (their declarations need _WIN32_WINNT >=
// 0x0602, package.blood defines 0x0601); both the registration and the plain
// WM_POWERBROADCAST delivery are kept (harmless together).
//
// Exports (all crash-proof, all osev_*):
//   osev_hooks_start()       1 started or already running, 0 failed
//   osev_hooks_running()     1 running, 0 otherwise
//   osev_poll_event()        0 empty, else oldest code 1..5 (pops it)
//   osev_hooks_test_post(c)  posts the REAL Win32 message for code 1..5 to the
//                            hidden window; 1 PostMessageW ok, 0 otherwise
//   osev_hooks_stop()        1 stopped/not running, 0 busy (best effort)

#define OSEV_WM_POWERBROADCAST 0x0218u
#define OSEV_WM_WTSSESSION_CHANGE 0x02B1u
#define OSEV_WM_ENDSESSION 0x0016u
#define OSEV_WM_CLOSE 0x0010u
#define OSEV_WM_DESTROY 0x0002u
#define OSEV_WM_QUIT 0x0012u
#define OSEV_PBT_APMSUSPEND 0x0004u
#define OSEV_PBT_APMRESUMESUSPEND 0x0007u
#define OSEV_PBT_APMRESUMEAUTOMATIC 0x0012u
#define OSEV_WTS_SESSION_LOGOFF 0x0006u
#define OSEV_WTS_SESSION_LOCK 0x0007u
#define OSEV_WTS_SESSION_UNLOCK 0x0008u
#define OSEV_NOTIFY_FOR_THIS_SESSION 0u
#define OSEV_DEVICE_NOTIFY_WINDOW_HANDLE 0u
#define OSEV_HOOK_RING_SLOTS 32

typedef BOOL (WINAPI *osev_wts_register_fn)(HWND hwnd, DWORD flags);
typedef BOOL (WINAPI *osev_wts_unregister_fn)(HWND hwnd);
typedef PVOID (WINAPI *osev_power_register_fn)(HWND hwnd, ULONG flags);
typedef BOOL (WINAPI *osev_power_unregister_fn)(PVOID handle);

// Hook lifecycle state: 0 stopped, 1 claimed by a starting call, 2 running.
static volatile LONG osev_hook_state = 0;
static volatile LONG osev_hook_ready = 0;      // 0 pending, 1 ok, -1 failed
static volatile LONG osev_hook_cs_ready = 0;   // 0 none, 1 initializing, 2 usable
static volatile LONG osev_hook_thread_id = 0;
static CRITICAL_SECTION osev_hook_cs;
static HANDLE osev_hook_thread = NULL;
static HANDLE osev_hook_ready_evt = NULL;
static PVOID volatile osev_hook_hwnd = NULL;
static PVOID volatile osev_hook_power = NULL;
static HMODULE osev_hook_wts_mod = NULL;
static osev_wts_register_fn osev_hook_wts_reg = NULL;
static osev_wts_unregister_fn osev_hook_wts_unreg = NULL;
static osev_power_register_fn osev_hook_power_reg = NULL;
static osev_power_unregister_fn osev_hook_power_unreg = NULL;
static int32_t osev_hook_wts_tried = 0;
static int32_t osev_hook_power_tried = 0;
static int32_t osev_hook_ring[OSEV_HOOK_RING_SLOTS];
static int32_t osev_hook_head = 0;
static int32_t osev_hook_tail = 0;
static int32_t osev_hook_count = 0;
static const wchar_t osev_hook_class_name[] = L"BloodRgbOsEvents";

// Pushes one event code (1..5) into the ring. Called only from the hook
// thread's window procedure (single producer) or while the ring is explicitly
// drained under the same critical section. Drops the oldest slot when full.
static void osev_hook_push(int32_t code) {
    if (code < 1 || code > 5) { return; }
    if (InterlockedCompareExchange(&osev_hook_cs_ready, 0, 0) != 2) { return; }
    EnterCriticalSection(&osev_hook_cs);
    if (osev_hook_count >= OSEV_HOOK_RING_SLOTS) {
        osev_hook_tail = (osev_hook_tail + 1) % OSEV_HOOK_RING_SLOTS;
        if (osev_hook_count > 0) { osev_hook_count -= 1; }
    }
    osev_hook_ring[osev_hook_head] = code;
    osev_hook_head = (osev_hook_head + 1) % OSEV_HOOK_RING_SLOTS;
    osev_hook_count += 1;
    LeaveCriticalSection(&osev_hook_cs);
}

static LRESULT CALLBACK osev_hook_wndproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    (void)lparam;
    if (msg == OSEV_WM_POWERBROADCAST) {
        if (wparam == OSEV_PBT_APMSUSPEND) {
            osev_hook_push(1);
        } else if (wparam == OSEV_PBT_APMRESUMESUSPEND || wparam == OSEV_PBT_APMRESUMEAUTOMATIC) {
            osev_hook_push(2);
        }
        return TRUE;
    }
    if (msg == OSEV_WM_WTSSESSION_CHANGE) {
        if (wparam == OSEV_WTS_SESSION_LOCK) {
            osev_hook_push(3);
        } else if (wparam == OSEV_WTS_SESSION_UNLOCK) {
            osev_hook_push(4);
        } else if (wparam == OSEV_WTS_SESSION_LOGOFF) {
            osev_hook_push(5);
        }
        return 0;
    }
    if (msg == OSEV_WM_ENDSESSION) {
        if (wparam != 0) { osev_hook_push(5); }
        return 0;
    }
    if (msg == OSEV_WM_CLOSE) {
        DestroyWindow(hwnd);
        return 0;
    }
    if (msg == OSEV_WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

// Loads the WTS session-notification entry points from wtsapi32.dll once.
// Missing DLL or exports leave them NULL (hooks still work for power events).
static void osev_hook_load_wts(void) {
    if (osev_hook_wts_tried != 0) { return; }
    osev_hook_wts_tried = 1;
    HMODULE mod = LoadLibraryW(L"wtsapi32.dll");
    if (!mod) { return; }
    osev_wts_register_fn reg = (osev_wts_register_fn)GetProcAddress(mod, "WTSRegisterSessionNotification");
    osev_wts_unregister_fn unreg = (osev_wts_unregister_fn)GetProcAddress(mod, "WTSUnRegisterSessionNotification");
    if (reg && unreg) {
        osev_hook_wts_mod = mod;
        osev_hook_wts_reg = reg;
        osev_hook_wts_unreg = unreg;
    } else {
        FreeLibrary(mod);
    }
}

// Loads RegisterSuspendResumeNotification / UnregisterSuspendResumeNotification
// from user32.dll once; they are optional (NULL when the exports are absent).
static void osev_hook_load_power(void) {
    if (osev_hook_power_tried != 0) { return; }
    osev_hook_power_tried = 1;
    HMODULE mod = GetModuleHandleW(L"user32.dll");
    if (!mod) { mod = LoadLibraryW(L"user32.dll"); }
    if (!mod) { return; }
    osev_hook_power_reg = (osev_power_register_fn)GetProcAddress(mod, "RegisterSuspendResumeNotification");
    osev_hook_power_unreg = (osev_power_unregister_fn)GetProcAddress(mod, "UnregisterSuspendResumeNotification");
}

// Hook thread: class registration, hidden window, notification registration,
// then the message pump until WM_QUIT / WM_CLOSE / PostQuitMessage ends it.
static DWORD WINAPI osev_hook_thread_proc(LPVOID param) {
    (void)param;
    WNDCLASSEXW wc;
    wc.cbSize = sizeof wc;
    wc.style = 0;
    wc.lpfnWndProc = osev_hook_wndproc;
    wc.cbClsExtra = 0;
    wc.cbWndExtra = 0;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hIcon = NULL;
    wc.hCursor = NULL;
    wc.hbrBackground = NULL;
    wc.lpszMenuName = NULL;
    wc.lpszClassName = osev_hook_class_name;
    wc.hIconSm = NULL;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        goto fail;
    }
    HWND hwnd = CreateWindowExW(0u, osev_hook_class_name, L"bloodrgb.os.events", 0u,
                                0, 0, 0, 0, NULL, NULL, wc.hInstance, NULL);
    if (!hwnd) {
        goto fail;
    }
    InterlockedExchangePointer(&osev_hook_hwnd, (PVOID)hwnd);
    if (osev_hook_wts_reg) {
        (void)osev_hook_wts_reg(hwnd, OSEV_NOTIFY_FOR_THIS_SESSION);
    }
    if (osev_hook_power_reg) {
        PVOID pn = osev_hook_power_reg(hwnd, OSEV_DEVICE_NOTIFY_WINDOW_HANDLE);
        if (pn) { InterlockedExchangePointer(&osev_hook_power, pn); }
    }
    InterlockedExchange(&osev_hook_ready, 1);
    if (osev_hook_ready_evt) { SetEvent(osev_hook_ready_evt); }

    MSG msg;
    BOOL gm;
    while ((gm = GetMessageW(&msg, NULL, 0u, 0u)) > 0) {
        DispatchMessageW(&msg);
    }

    // Best-effort teardown before the thread exits.
    PVOID pn = InterlockedExchangePointer(&osev_hook_power, NULL);
    if (pn && osev_hook_power_unreg) { (void)osev_hook_power_unreg(pn); }
    if (osev_hook_wts_unreg) { (void)osev_hook_wts_unreg(hwnd); }
    DestroyWindow(hwnd);
    InterlockedExchangePointer(&osev_hook_hwnd, NULL);
    return 0;

fail:
    InterlockedExchange(&osev_hook_ready, -1);
    if (osev_hook_ready_evt) { SetEvent(osev_hook_ready_evt); }
    return 0;
}

// Starts the hook thread lazily. Idempotent: concurrent or repeated calls
// return 1 once the thread is (or gets) running, 0 when startup fails.
int32_t osev_hooks_start(void) {
    for (;;) {
        LONG cur = InterlockedCompareExchange(&osev_hook_state, 1, 0);
        if (cur == 2) { return 1; }
        if (cur == 0) { break; }
        // cur == 1: another call is starting the thread; wait for the outcome.
        int32_t spins = 0;
        while (spins < 3000) {
            LONG s = InterlockedCompareExchange(&osev_hook_state, 0, 0);
            if (s == 2) { return 1; }
            if (s == 0) { break; }
            Sleep(1);
            spins += 1;
        }
        if (InterlockedCompareExchange(&osev_hook_state, 0, 0) == 1) { return 0; }
    }

    // One-time CRITICAL_SECTION initialization (1 = initializing, 2 = usable).
    LONG cs_cur = InterlockedCompareExchange(&osev_hook_cs_ready, 1, 0);
    if (cs_cur == 0) {
        InitializeCriticalSection(&osev_hook_cs);
        InterlockedExchange(&osev_hook_cs_ready, 2);
    } else if (cs_cur == 1) {
        int32_t spins = 0;
        while (InterlockedCompareExchange(&osev_hook_cs_ready, 0, 0) != 2) {
            Sleep(0);
            spins += 1;
            if (spins >= 3000) {
                InterlockedExchange(&osev_hook_state, 0);
                return 0;
            }
        }
    }

    EnterCriticalSection(&osev_hook_cs);
    osev_hook_head = 0;
    osev_hook_tail = 0;
    osev_hook_count = 0;
    LeaveCriticalSection(&osev_hook_cs);

    InterlockedExchange(&osev_hook_ready, 0);
    InterlockedExchangePointer(&osev_hook_hwnd, NULL);
    InterlockedExchangePointer(&osev_hook_power, NULL);
    osev_hook_load_wts();
    osev_hook_load_power();

    HANDLE evt = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!evt) {
        InterlockedExchange(&osev_hook_state, 0);
        return 0;
    }
    osev_hook_ready_evt = evt;
    DWORD tid = 0;
    HANDLE th = CreateThread(NULL, 0, osev_hook_thread_proc, NULL, 0, &tid);
    if (!th) {
        CloseHandle(evt);
        osev_hook_ready_evt = NULL;
        InterlockedExchange(&osev_hook_state, 0);
        return 0;
    }
    InterlockedExchange(&osev_hook_thread_id, (LONG)tid);
    DWORD waited = WaitForSingleObject(evt, 5000);
    LONG ready = InterlockedCompareExchange(&osev_hook_ready, 0, 0);
    CloseHandle(evt);
    osev_hook_ready_evt = NULL;
    if (waited == WAIT_OBJECT_0 && ready == 1) {
        osev_hook_thread = th;
        InterlockedExchange(&osev_hook_state, 2);
        return 1;
    }
    // Startup failed or timed out: end the thread if it is still alive.
    HWND hwnd = (HWND)InterlockedCompareExchangePointer(&osev_hook_hwnd, NULL, NULL);
    if (hwnd) {
        PostMessageW(hwnd, OSEV_WM_QUIT, 0, 0);
        PostMessageW(hwnd, OSEV_WM_CLOSE, 0, 0);
    }
    WaitForSingleObject(th, 1000);
    CloseHandle(th);
    InterlockedExchangePointer(&osev_hook_hwnd, NULL);
    InterlockedExchange(&osev_hook_thread_id, 0);
    InterlockedExchange(&osev_hook_state, 0);
    return 0;
}

int32_t osev_hooks_running(void) {
    return InterlockedCompareExchange(&osev_hook_state, 0, 0) == 2 ? 1 : 0;
}

// Pops the oldest queued event code (1..5), or 0 when the ring is empty / the
// hooks were never started. Safe to call from any thread.
int32_t osev_poll_event(void) {
    if (InterlockedCompareExchange(&osev_hook_cs_ready, 0, 0) != 2) { return 0; }
    int32_t out = 0;
    EnterCriticalSection(&osev_hook_cs);
    if (osev_hook_count > 0 && osev_hook_tail >= 0 && osev_hook_tail < OSEV_HOOK_RING_SLOTS) {
        out = osev_hook_ring[osev_hook_tail];
        osev_hook_tail = (osev_hook_tail + 1) % OSEV_HOOK_RING_SLOTS;
        osev_hook_count -= 1;
    }
    LeaveCriticalSection(&osev_hook_cs);
    return out;
}

// Test hook: posts the real Win32 message matching `code` to the hidden window
// so the hook thread's WindowProc queues it:
//   1 -> WM_POWERBROADCAST  wParam PBT_APMSUSPEND
//   2 -> WM_POWERBROADCAST  wParam PBT_APMRESUMEAUTOMATIC
//   3 -> WM_WTSSESSION_CHANGE wParam WTS_SESSION_LOCK
//   4 -> WM_WTSSESSION_CHANGE wParam WTS_SESSION_UNLOCK
//   5 -> WM_ENDSESSION      wParam 1
// Returns 1 when PostMessageW succeeds, 0 for an invalid code, when the hooks
// are not running, or when posting fails.
int32_t osev_hooks_test_post(int32_t code) {
    if (code < 1 || code > 5) { return 0; }
    if (InterlockedCompareExchange(&osev_hook_state, 0, 0) != 2) { return 0; }
    HWND hwnd = (HWND)InterlockedCompareExchangePointer(&osev_hook_hwnd, NULL, NULL);
    if (!hwnd) { return 0; }
    BOOL ok = FALSE;
    if (code == 1) {
        ok = PostMessageW(hwnd, OSEV_WM_POWERBROADCAST, OSEV_PBT_APMSUSPEND, 0);
    } else if (code == 2) {
        ok = PostMessageW(hwnd, OSEV_WM_POWERBROADCAST, OSEV_PBT_APMRESUMEAUTOMATIC, 0);
    } else if (code == 3) {
        ok = PostMessageW(hwnd, OSEV_WM_WTSSESSION_CHANGE, OSEV_WTS_SESSION_LOCK, 0);
    } else if (code == 4) {
        ok = PostMessageW(hwnd, OSEV_WM_WTSSESSION_CHANGE, OSEV_WTS_SESSION_UNLOCK, 0);
    } else {
        ok = PostMessageW(hwnd, OSEV_WM_ENDSESSION, 1, 0);
    }
    return ok ? 1 : 0;
}

// Best-effort stop: posts WM_QUIT (plus WM_CLOSE as backup) to the hidden
// window, waits for the hook thread to exit, closes its handle and drains the
// event ring. Returns 1 when stopped or already stopped, 0 when busy starting
// or the thread did not exit in time.
int32_t osev_hooks_stop(void) {
    LONG cur = InterlockedCompareExchange(&osev_hook_state, 0, 2);
    if (cur != 2) {
        return cur == 0 ? 1 : 0;
    }
    HANDLE th = osev_hook_thread;
    osev_hook_thread = NULL;
    HWND hwnd = (HWND)InterlockedExchangePointer(&osev_hook_hwnd, NULL);
    InterlockedExchange(&osev_hook_thread_id, 0);
    if (hwnd) {
        PostMessageW(hwnd, OSEV_WM_QUIT, 0, 0);
        PostMessageW(hwnd, OSEV_WM_CLOSE, 0, 0);
    }
    int32_t exited = 1;
    if (th) {
        exited = 0;
        if (WaitForSingleObject(th, 2000) == WAIT_OBJECT_0) {
            exited = 1;
        } else if (hwnd) {
            PostMessageW(hwnd, OSEV_WM_CLOSE, 0, 0);
            if (WaitForSingleObject(th, 2000) == WAIT_OBJECT_0) { exited = 1; }
        }
        CloseHandle(th);
    }
    if (InterlockedCompareExchange(&osev_hook_cs_ready, 0, 0) == 2) {
        EnterCriticalSection(&osev_hook_cs);
        osev_hook_head = 0;
        osev_hook_tail = 0;
        osev_hook_count = 0;
        LeaveCriticalSection(&osev_hook_cs);
    }
    return exited;
}
