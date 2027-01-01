// audio_win.c - the samples of what the PC is playing; sound.blood makes sense of them.
// WASAPI loopback of the default playback device: no microphone, nothing stored. A
// thread listens only while somebody asks (audio_take) and ends AUDIO_IDLE_MS later.
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <objbase.h>
#include <mmreg.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <stdint.h>
#include <string.h>

#define AUDIO_N 1024      // the newest samples, about 48000 a second; SOUND_N
#define AUDIO_IDLE_MS 3000
#define AUDIO_QUIET_MS 80 // loopback sends nothing at all while nothing plays

static const GUID AUDIO_CLSID_ENUM = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
static const GUID AUDIO_IID_ENUM = {0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
static const GUID AUDIO_IID_CLIENT = {0x1CB9AD4C, 0xDBFA, 0x4C32, {0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2}};
static const GUID AUDIO_IID_CAPTURE = {0xC8ADBD64, 0xE71E, 0x48A0, {0xA4, 0xDE, 0x18, 0x5C, 0x39, 0x5C, 0xD3, 0x17}};

static SRWLOCK g_lock = SRWLOCK_INIT; // guards everything below
static float g_heard[AUDIO_N]; // oldest first
static ULONGLONG g_asked;
static int g_listening;
static int g_fed; // tests gave the sound: do not listen

static void audio_publish(const float *line) {
    AcquireSRWLockExclusive(&g_lock);
    if (!g_fed) memcpy(g_heard, line, sizeof g_heard);
    ReleaseSRWLockExclusive(&g_lock);
}

static int audio_wanted(void) {
    AcquireSRWLockExclusive(&g_lock);
    int yes = !g_fed && GetTickCount64() - g_asked < AUDIO_IDLE_MS;
    if (!yes) g_listening = 0;
    ReleaseSRWLockExclusive(&g_lock);
    return yes;
}

// One sample of any format Windows mixes in.
static float audio_sample(const BYTE *p, int bytes, int is_float) {
    if (is_float && bytes == 4) {
        float f;
        memcpy(&f, p, 4);
        return f == f ? f : 0.0f;
    }
    if (bytes == 2) return (float)(int16_t)(p[0] | p[1] << 8) / 32768.0f;
    if (bytes == 3) return (float)((int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24) / 2147483648.0);
    if (bytes == 4) {
        int32_t v;
        memcpy(&v, p, 4);
        return (float)(v / 2147483648.0);
    }
    return 0.0f;
}

static int audio_same_default(IMMDeviceEnumerator *en, const WCHAR *id) {
    IMMDevice *dev = NULL;
    WCHAR *now = NULL;
    int same = 0;
    if (SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eRender, eConsole, &dev))) {
        if (SUCCEEDED(IMMDevice_GetId(dev, &now))) same = wcscmp(now, id) == 0;
        CoTaskMemFree(now);
        IMMDevice_Release(dev);
    }
    return same;
}

// Listens to the default playback device until it changes, fails or nobody asks.
static void audio_listen(IMMDeviceEnumerator *en) {
    IMMDevice *dev = NULL;
    IAudioClient *client = NULL;
    IAudioCaptureClient *cap = NULL;
    WAVEFORMATEX *wf = NULL;
    WCHAR *id = NULL;
    if (FAILED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eRender, eConsole, &dev))) return;
    if (FAILED(IMMDevice_GetId(dev, &id)) ||
        FAILED(IMMDevice_Activate(dev, &AUDIO_IID_CLIENT, CLSCTX_ALL, NULL, (void **)&client)) ||
        FAILED(IAudioClient_GetMixFormat(client, &wf)) || wf->nChannels == 0 || wf->nBlockAlign == 0 ||
        FAILED(IAudioClient_Initialize(client, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 2000000, 0, wf, NULL)) ||
        FAILED(IAudioClient_GetService(client, &AUDIO_IID_CAPTURE, (void **)&cap)) || FAILED(IAudioClient_Start(client))) {
        goto done;
    }
    int is_float = wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
    if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE && wf->cbSize >= 22) {
        is_float = ((WAVEFORMATEXTENSIBLE *)wf)->SubFormat.Data1 == WAVE_FORMAT_IEEE_FLOAT;
    }
    int ch = wf->nChannels, bytes = wf->nBlockAlign / ch;
    // 96 and 192 kHz come down to about 48 kHz, so frequencies stay in place.
    int group = (int)((wf->nSamplesPerSec + 24000u) / 48000u);
    if (group < 1) group = 1;
    float ring[AUDIO_N] = {0}, line[AUDIO_N];
    int at = 0, held = 0;
    double sum = 0.0;
    ULONGLONG last = GetTickCount64(), checked = last;
    while (audio_wanted()) {
        UINT32 waiting = 0;
        int fresh = 0;
        HRESULT hr;
        while (SUCCEEDED(hr = IAudioCaptureClient_GetNextPacketSize(cap, &waiting)) && waiting > 0) {
            BYTE *data = NULL;
            UINT32 frames = 0;
            DWORD flags = 0;
            if (FAILED(hr = IAudioCaptureClient_GetBuffer(cap, &data, &frames, &flags, NULL, NULL))) break;
            for (UINT32 i = 0; i < frames; i++) {
                if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT)) {
                    for (int c = 0; c < ch; c++) sum += audio_sample(data + (size_t)i * wf->nBlockAlign + c * bytes, bytes, is_float);
                }
                if (++held == group) {
                    ring[at] = (float)(sum / (group * ch));
                    at = (at + 1) % AUDIO_N;
                    sum = 0.0;
                    held = 0;
                }
            }
            IAudioCaptureClient_ReleaseBuffer(cap, frames);
            fresh = 1;
        }
        if (FAILED(hr)) break; // unplugged, or its format was changed
        ULONGLONG now = GetTickCount64();
        if (fresh) {
            last = now;
        } else if (now - last > AUDIO_QUIET_MS) {
            memset(ring, 0, sizeof ring);
            fresh = 1;
            last = now;
        }
        if (fresh) {
            for (int i = 0; i < AUDIO_N; i++) line[i] = ring[(at + i) % AUDIO_N];
            audio_publish(line);
        }
        if (now - checked > 1000) {
            checked = now;
            if (!audio_same_default(en, id)) break;
        }
        Sleep(10);
    }
    IAudioClient_Stop(client);
done:
    if (cap) IAudioCaptureClient_Release(cap);
    if (client) IAudioClient_Release(client);
    CoTaskMemFree(wf);
    CoTaskMemFree(id);
    IMMDevice_Release(dev);
}

static DWORD WINAPI audio_thread(LPVOID arg) {
    (void)arg;
    HRESULT co = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    IMMDeviceEnumerator *en = NULL;
    (void)CoCreateInstance(&AUDIO_CLSID_ENUM, NULL, CLSCTX_ALL, &AUDIO_IID_ENUM, (void **)&en);
    while (audio_wanted()) {
        static const float none[AUDIO_N];
        if (en) audio_listen(en);
        audio_publish(none);
        Sleep(200); // the device went away: look for the new default one
    }
    if (en) IMMDeviceEnumerator_Release(en);
    if (SUCCEEDED(co)) CoUninitialize();
    return 0;
}

// The newest AUDIO_N samples (-1..1) of what is playing; starts to listen on the first
// call, which is silent. Never waits for the sound device.
void audio_take(float *out, size_t n) {
    int start = 0;
    AcquireSRWLockExclusive(&g_lock);
    g_asked = GetTickCount64();
    if (!g_listening && !g_fed) {
        memset(g_heard, 0, sizeof g_heard); // the last sound may be minutes old
        g_listening = start = 1;
    }
    memcpy(out, g_heard, (n < AUDIO_N ? n : AUDIO_N) * sizeof *out);
    ReleaseSRWLockExclusive(&g_lock);
    if (!start) return;
    HANDLE t = CreateThread(NULL, 0, audio_thread, NULL, 0, NULL);
    if (t) {
        CloseHandle(t);
        return;
    }
    AcquireSRWLockExclusive(&g_lock);
    g_listening = 0;
    ReleaseSRWLockExclusive(&g_lock);
}

// For tests: hear these 16-bit samples from now on instead of the PC. No samples goes
// back to listening.
void audio_feed(const int16_t *samples, size_t n) {
    AcquireSRWLockExclusive(&g_lock);
    for (size_t i = 0; i < AUDIO_N; i++) g_heard[i] = i < n ? (float)samples[i] / 32768.0f : 0.0f;
    g_fed = n > 0;
    ReleaseSRWLockExclusive(&g_lock);
}
