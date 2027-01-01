// audio_win.c - what the PC is playing, for HTML effects (engine.audio).
// WASAPI loopback of the default playback device: no microphone, nothing stored. A
// thread listens only while somebody asks (audio_hear) and ends AUDIO_IDLE_MS later.
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <objbase.h>
#include <mmreg.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

#define AUDIO_N 1024      // samples looked at: 47 Hz per value at 48 kHz
#define AUDIO_BANDS 200
#define AUDIO_IDLE_MS 3000
#define AUDIO_QUIET_MS 80 // loopback sends nothing at all while nothing plays
#define AUDIO_TAU 6.28318530717958647692

static const GUID AUDIO_CLSID_ENUM = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
static const GUID AUDIO_IID_ENUM = {0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
static const GUID AUDIO_IID_CLIENT = {0x1CB9AD4C, 0xDBFA, 0x4C32, {0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2}};
static const GUID AUDIO_IID_CAPTURE = {0xC8ADBD64, 0xE71E, 0x48A0, {0xA4, 0xDE, 0x18, 0x5C, 0x39, 0x5C, 0xD3, 0x17}};

typedef struct {
    double level;   // dB, -100 (nothing) .. just under 0
    double density; // 0 a pure tone .. 1 noise
    uint8_t freq[AUDIO_BANDS];
} AudioHeard;

static SRWLOCK g_lock = SRWLOCK_INIT; // guards everything below
static AudioHeard g_heard = {-100.0, 0.0, {0}};
static ULONGLONG g_asked;
static int g_listening;
static int g_fed; // tests gave the sound: do not listen

// Level, density and frequencies of AUDIO_N samples (-1..1).
static void audio_analyse(const float *in, AudioHeard *out) {
    double re[AUDIO_N], im[AUDIO_N], sum = 0.0;
    memset(out, 0, sizeof *out);
    for (int i = 0; i < AUDIO_N; i++) {
        sum += (double)in[i] * in[i];
        re[i] = in[i] * (0.5 - 0.5 * cos(AUDIO_TAU * i / AUDIO_N));
        im[i] = 0.0;
    }
    // A full-scale tone is 0 dB. Effects take 0 for "no data", so stay under it.
    double db = sum > 0.0 ? 10.0 * log10(2.0 * sum / AUDIO_N) : -100.0;
    out->level = db < -100.0 ? -100.0 : db > -0.01 ? -0.01 : db;
    if (sum <= 0.0) return;
    for (int i = 1, j = 0; i < AUDIO_N; i++) {
        int bit = AUDIO_N >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            double t = re[i];
            re[i] = re[j];
            re[j] = t;
        }
    }
    for (int len = 2; len <= AUDIO_N; len <<= 1) {
        for (int k = 0; k < len / 2; k++) {
            double wr = cos(AUDIO_TAU * k / len), wi = -sin(AUDIO_TAU * k / len);
            for (int a = k; a < AUDIO_N; a += len) {
                int b = a + len / 2;
                double xr = re[b] * wr - im[b] * wi, xi = re[b] * wi + im[b] * wr;
                re[b] = re[a] - xr;
                im[b] = im[a] - xi;
                re[a] += xr;
                im[a] += xi;
            }
        }
    }
    double logs = 0.0, powers = 0.0;
    for (int i = 0; i < AUDIO_BANDS; i++) {
        double power = re[i] * re[i] + im[i] * im[i];
        // Effects read these as signed or unsigned bytes: 127 is the most both agree on.
        double v = 255.0 * sqrt(power) * 4.0 / AUDIO_N;
        out->freq[i] = (uint8_t)(v > 127.0 ? 127.0 : v + 0.5);
        logs += log(power + 1e-12);
        powers += power + 1e-12;
    }
    // Spectral flatness; white noise measures 0.56 in a single window.
    double flat = exp(logs / AUDIO_BANDS) / (powers / AUDIO_BANDS) / 0.56;
    out->density = flat > 1.0 ? 1.0 : flat;
}

static void audio_publish(const AudioHeard *a) {
    AcquireSRWLockExclusive(&g_lock);
    if (!g_fed) g_heard = *a;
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
    // 96 and 192 kHz come down to about 48 kHz, so values keep their frequency.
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
            AudioHeard a;
            for (int i = 0; i < AUDIO_N; i++) line[i] = ring[(at + i) % AUDIO_N];
            audio_analyse(line, &a);
            audio_publish(&a);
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
        const AudioHeard none = {-100.0, 0.0, {0}};
        if (en) audio_listen(en);
        audio_publish(&none);
        Sleep(200); // the device went away: look for the new default one
    }
    if (en) IMMDeviceEnumerator_Release(en);
    if (SUCCEEDED(co)) CoUninitialize();
    return 0;
}

// What is playing right now; starts to listen on the first call. `freq` takes
// AUDIO_BANDS bytes. Never waits for the sound device.
void audio_hear(double *level, double *density, uint8_t *freq) {
    int start = 0;
    AcquireSRWLockExclusive(&g_lock);
    g_asked = GetTickCount64();
    if (!g_listening && !g_fed) {
        // The last sound may be minutes old.
        g_heard = (AudioHeard){-100.0, 0.0, {0}};
        g_listening = start = 1;
    }
    if (level) *level = g_heard.level;
    if (density) *density = g_heard.density;
    if (freq) memcpy(freq, g_heard.freq, AUDIO_BANDS);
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

// For tests: hear these 16-bit samples (the first AUDIO_N, 48 kHz) from now on instead
// of the PC. No samples goes back to listening.
void audio_feed(const int16_t *samples, size_t n) {
    float line[AUDIO_N] = {0};
    AudioHeard a;
    for (size_t i = 0; i < n && i < AUDIO_N; i++) line[i] = (float)samples[i] / 32768.0f;
    audio_analyse(line, &a);
    AcquireSRWLockExclusive(&g_lock);
    g_fed = n > 0;
    g_heard = a;
    ReleaseSRWLockExclusive(&g_lock);
}
