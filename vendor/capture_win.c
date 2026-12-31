// capture_win.c - screen ambience backend for bloodrgb (WS-I).
// GDI monitor capture (capture_screen_count / capture_screen_sample) plus a
// winmm waveIn RMS level probe (capture_audio_level). No external deps: only
// user32 + gdi32 + winmm, all already linked by package.blood.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define CAPTURE_MAX_MONITORS 16

typedef struct {
    RECT rects[CAPTURE_MAX_MONITORS];
    int32_t stored;
    int32_t total;
} capture_enum_state;

static BOOL CALLBACK capture_enum_proc(HMONITOR hm, HDC hdc, LPRECT rect, LPARAM lp) {
    capture_enum_state *st = (capture_enum_state *)lp;
    (void)hm;
    (void)hdc;
    if (st == NULL || rect == NULL) { return TRUE; }
    if (st->stored < CAPTURE_MAX_MONITORS) {
        st->rects[st->stored] = *rect;
        st->stored += 1;
    }
    st->total += 1;
    return TRUE;
}

// Enumerates the desktop monitors into `st` (rects in virtual-screen coords).
// Falls back to the primary monitor's rect when EnumDisplayMonitors yields none.
static void capture_enum_monitors(capture_enum_state *st) {
    st->stored = 0;
    st->total = 0;
    EnumDisplayMonitors(NULL, NULL, capture_enum_proc, (LPARAM)st);
    if (st->total <= 0) {
        int32_t w = (int32_t)GetSystemMetrics(SM_CXSCREEN);
        int32_t h = (int32_t)GetSystemMetrics(SM_CYSCREEN);
        if (w > 0 && h > 0) {
            st->rects[0].left = 0;
            st->rects[0].top = 0;
            st->rects[0].right = w;
            st->rects[0].bottom = h;
            st->stored = 1;
            st->total = 1;
        }
    }
}

// Turns a Win32 error code into a negative return value (-1 when unknown).
static int32_t capture_err(DWORD e) {
    if (e == 0u || e > 0x7fffffffu) { return -1; }
    return -(int32_t)e;
}

// Number of attached display monitors (>= 1 when a desktop exists, 0 otherwise).
int32_t capture_screen_count(void) {
    capture_enum_state st;
    capture_enum_monitors(&st);
    return st.total;
}

// Grabs monitor `index` with GDI and nearest-samples it into `out` as a
// w x h RGB (3 bytes/pixel, row-major, top-down) grid. `len` must be at least
// w*h*3. Returns 0 on success, -1 on bad arguments / unknown monitor, or
// -(GetLastError()) on a GDI failure.
int32_t capture_screen_sample(int32_t index, uint8_t *out, size_t len, int32_t w, int32_t h) {
    if (out == NULL || w <= 0 || h <= 0) { return -1; }
    size_t need = (size_t)w * (size_t)h * 3u;
    if (len < need) { return -1; }

    capture_enum_state st;
    capture_enum_monitors(&st);
    if (index < 0 || index >= st.stored) { return -1; }
    RECT r = st.rects[index];
    int32_t mw = r.right - r.left;
    int32_t mh = r.bottom - r.top;
    if (mw <= 0 || mh <= 0) { return -1; }

    HDC screen = GetDC(NULL);
    if (screen == NULL) { return capture_err(GetLastError()); }
    HDC memdc = CreateCompatibleDC(screen);
    if (memdc == NULL) {
        int32_t e = capture_err(GetLastError());
        ReleaseDC(NULL, screen);
        return e;
    }
    HBITMAP bmp = CreateCompatibleBitmap(screen, mw, mh);
    if (bmp == NULL) {
        int32_t e = capture_err(GetLastError());
        DeleteDC(memdc);
        ReleaseDC(NULL, screen);
        return e;
    }
    HGDIOBJ old = SelectObject(memdc, bmp);
    if (old == NULL || old == HGDI_ERROR) {
        int32_t e = capture_err(GetLastError());
        DeleteObject(bmp);
        DeleteDC(memdc);
        ReleaseDC(NULL, screen);
        return e;
    }
    BOOL blt = BitBlt(memdc, 0, 0, mw, mh, screen, r.left, r.top, SRCCOPY | CAPTUREBLT);
    if (!blt) {
        int32_t e = capture_err(GetLastError());
        SelectObject(memdc, old);
        DeleteObject(bmp);
        DeleteDC(memdc);
        ReleaseDC(NULL, screen);
        return e;
    }
    // The bitmap must not be selected into a DC while GetDIBits reads it.
    SelectObject(memdc, old);

    uint8_t *pixels = (uint8_t *)malloc((size_t)mw * (size_t)mh * 4u);
    if (pixels == NULL) {
        DeleteObject(bmp);
        DeleteDC(memdc);
        ReleaseDC(NULL, screen);
        return -1;
    }
    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = (DWORD)sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = mw;
    bmi.bmiHeader.biHeight = -mh; // negative = top-down rows
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    int lines = GetDIBits(memdc, bmp, 0, (UINT)mh, pixels, &bmi, DIB_RGB_COLORS);
    if (lines == 0) {
        int32_t e = capture_err(GetLastError());
        free(pixels);
        DeleteObject(bmp);
        DeleteDC(memdc);
        ReleaseDC(NULL, screen);
        return e;
    }

    for (int32_t y = 0; y < h; y++) {
        int32_t sy = (int32_t)(((int64_t)y * (int64_t)mh) / (int64_t)h);
        if (sy < 0) { sy = 0; }
        if (sy >= mh) { sy = mh - 1; }
        const uint8_t *row = pixels + (size_t)sy * (size_t)mw * 4u;
        uint8_t *dst = out + (size_t)y * (size_t)w * 3u;
        for (int32_t x = 0; x < w; x++) {
            int32_t sx = (int32_t)(((int64_t)x * (int64_t)mw) / (int64_t)w);
            if (sx < 0) { sx = 0; }
            if (sx >= mw) { sx = mw - 1; }
            const uint8_t *px = row + (size_t)sx * 4u;
            dst[(size_t)x * 3u + 0u] = px[2]; // R (source is BGRA)
            dst[(size_t)x * 3u + 1u] = px[1]; // G
            dst[(size_t)x * 3u + 2u] = px[0]; // B
        }
    }

    free(pixels);
    DeleteObject(bmp);
    DeleteDC(memdc);
    ReleaseDC(NULL, screen);
    return 0;
}

static uint64_t capture_isqrt(uint64_t n) {
    if (n == 0u) { return 0u; }
    uint64_t x = n;
    uint64_t y = (x + 1u) / 2u;
    while (y < x) {
        x = y;
        y = (x + n / x) / 2u;
    }
    return x;
}

// Opens the default recording device at `rate` Hz, mono 16-bit, records a short
// burst and returns its RMS level scaled to 0..255 (-1 when the device cannot
// be opened). When `out_bands` is non-null it also fills 8 logarithmic Goertzel
// band energies (60 Hz .. 3.4 kHz), each 0..255, packed one byte per band.
static int32_t capture_audio_measure(uint32_t rate, uint64_t *out_bands) {
    WAVEFORMATEX wfx;
    memset(&wfx, 0, sizeof(wfx));
    wfx.wFormatTag = WAVE_FORMAT_PCM;
    wfx.nChannels = 1;
    wfx.nSamplesPerSec = rate;
    wfx.wBitsPerSample = 16;
    wfx.nBlockAlign = (WORD)(wfx.nChannels * wfx.wBitsPerSample / 8u);
    wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * (DWORD)wfx.nBlockAlign;
    wfx.cbSize = 0;

    HWAVEIN hwi = NULL;
    MMRESULT mr = waveInOpen(&hwi, WAVE_MAPPER, &wfx, 0, 0, CALLBACK_NULL);
    if (mr != MMSYSERR_NOERROR || hwi == NULL) { return -1; }

    const uint32_t burst_ms = 40u;
    DWORD bytes = (DWORD)(((uint64_t)wfx.nAvgBytesPerSec * (uint64_t)burst_ms) / 1000u);
    if (bytes < 320u) { bytes = 320u; }
    bytes -= bytes % 2u;
    int16_t *buf = (int16_t *)calloc(1, (size_t)bytes);
    if (buf == NULL) {
        waveInClose(hwi);
        return -1;
    }

    WAVEHDR hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.lpData = (LPSTR)buf;
    hdr.dwBufferLength = bytes;

    int32_t result = -1;
    if (out_bands != NULL) { *out_bands = 0u; }
    if (waveInPrepareHeader(hwi, &hdr, sizeof(hdr)) == MMSYSERR_NOERROR) {
        if (waveInAddBuffer(hwi, &hdr, sizeof(hdr)) == MMSYSERR_NOERROR) {
            if (waveInStart(hwi) == MMSYSERR_NOERROR) {
                DWORD t0 = GetTickCount();
                while ((hdr.dwFlags & WHDR_DONE) == 0u) {
                    if (GetTickCount() - t0 > (DWORD)(burst_ms + 120u)) { break; }
                    Sleep(2);
                }
                waveInStop(hwi);
                waveInReset(hwi);
                DWORD recorded = hdr.dwBytesRecorded;
                if (recorded > bytes) { recorded = bytes; }
                size_t samples = (size_t)(recorded / 2u);
                if (samples == 0u) {
                    result = 0;
                } else {
                    uint64_t sum = 0u;
                    for (size_t i = 0; i < samples; i++) {
                        int32_t s = (int32_t)buf[i];
                        sum += (uint64_t)((int64_t)s * (int64_t)s);
                    }
                    uint64_t rms = capture_isqrt(sum / (uint64_t)samples);
                    if (rms > 32768u) { rms = 32768u; }
                    result = (int32_t)((rms * 255u) / 32768u);
                    if (result < 0) { result = 0; }
                    if (result > 255) { result = 255; }
                    if (out_bands != NULL) {
                        static const double band_hz[8] = {
                            60.0, 120.0, 240.0, 480.0, 960.0, 1600.0, 2400.0, 3400.0
                        };
                        const double tau = 6.28318530717958647692;
                        uint64_t packed = 0u;
                        for (int32_t b = 0; b < 8; b++) {
                            double f = band_hz[b];
                            double nyquist = (double)rate * 0.45;
                            if (f > nyquist) { f = nyquist; }
                            double w = tau * f / (double)rate;
                            double coeff = 2.0 * cos(w);
                            double s1 = 0.0;
                            double s2 = 0.0;
                            for (size_t i = 0; i < samples; i++) {
                                double x = (double)buf[i] / 32768.0;
                                double s0 = x + coeff * s1 - s2;
                                s2 = s1;
                                s1 = s0;
                            }
                            double power = s1 * s1 + s2 * s2 - coeff * s1 * s2;
                            if (power < 0.0) { power = 0.0; }
                            double amp = sqrt(power) * 2.0 / (double)samples;
                            if (amp < 0.0) { amp = 0.0; }
                            if (amp > 1.0) { amp = 1.0; }
                            double norm = sqrt(amp);
                            int32_t level_byte = (int32_t)(norm * 255.0);
                            if (level_byte < 0) { level_byte = 0; }
                            if (level_byte > 255) { level_byte = 255; }
                            packed |= ((uint64_t)level_byte) << (8 * b);
                        }
                        *out_bands = packed;
                    }
                }
            }
        }
        waveInUnprepareHeader(hwi, &hdr, sizeof(hdr));
    }

    free(buf);
    waveInClose(hwi);
    return result;
}

static int32_t capture_audio_try(uint32_t rate) {
    return capture_audio_measure(rate, NULL);
}

// RMS level (0..255) of the default recording device; -1 when no device can be
// opened. Never blocks more than ~a few hundred milliseconds.
int32_t capture_audio_level(void) {
    if (waveInGetNumDevs() == 0u) { return -1; }
    int32_t level = capture_audio_try(8000u);
    if (level < 0) { level = capture_audio_try(44100u); }
    if (level < 0) { level = capture_audio_try(48000u); }
    return level;
}

// Eight 0..255 Goertzel band energies packed into a uint64 (band i in byte i),
// or 0 when no recording device can be opened.
uint64_t capture_audio_spectrum(void) {
    if (waveInGetNumDevs() == 0u) { return 0u; }
    uint64_t packed = 0u;
    int32_t level = capture_audio_measure(8000u, &packed);
    if (level < 0) { level = capture_audio_measure(44100u, &packed); }
    if (level < 0) { level = capture_audio_measure(48000u, &packed); }
    return level < 0 ? 0u : packed;
}
