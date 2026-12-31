// fonts_win.c - the window's fonts, compiled into the program (prefix font_*).
// The UI host loads fonts from files, so each one is written out once and reused.
// Licences: vendor/fonts/*-OFL.txt.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static const unsigned char font_text[] = {
#embed "fonts/openmono-kinky-400.ttf"
};
static const unsigned char font_medium[] = {
#embed "fonts/openmono-brand-500.ttf"
};
static const unsigned char font_bold[] = {
#embed "fonts/openmono-brand-700.ttf"
};
static const unsigned char font_cond[] = {
#embed "fonts/openmono-cond-500.ttf"
};
static const unsigned char font_word[] = {
#embed "fonts/anton.ttf"
};

static const struct { const unsigned char *data; DWORD len; } g_fonts[] = {
    { font_text, sizeof font_text },
    { font_medium, sizeof font_medium },
    { font_bold, sizeof font_bold },
    { font_cond, sizeof font_cond },
    { font_word, sizeof font_word },
};

// 1 when the file at `path` holds exactly these bytes.
static int font_same(const WCHAR *path, const unsigned char *data, DWORD len) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    LARGE_INTEGER size;
    int same = 0;
    if (GetFileSizeEx(f, &size) && size.QuadPart == (LONGLONG)len) {
        unsigned char *buf = malloc(len);
        DWORD got = 0;
        if (buf && ReadFile(f, buf, len, &got, NULL) && got == len) same = memcmp(buf, data, len) == 0;
        free(buf);
    }
    CloseHandle(f);
    return same;
}

// Makes the UTF-8 `path` hold font `which`, writing it only when it differs.
// Returns 1 when the file is ready, 0 on failure. The folder must exist.
int32_t font_put(int32_t which, const char *path) {
    if (which < 0 || which >= (int32_t)(sizeof g_fonts / sizeof g_fonts[0]) || !path) return 0;
    WCHAR wpath[1024], tmp[1040];
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wpath, 1024) <= 0) return 0;
    const unsigned char *data = g_fonts[which].data;
    DWORD len = g_fonts[which].len;
    if (font_same(wpath, data, len)) return 1;
    wsprintfW(tmp, L"%s.%lu", wpath, GetCurrentProcessId());
    HANDLE f = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    DWORD put = 0;
    int ok = WriteFile(f, data, len, &put, NULL) && put == len;
    CloseHandle(f);
    if (ok) ok = MoveFileExW(tmp, wpath, MOVEFILE_REPLACE_EXISTING) != 0;
    if (!ok) DeleteFileW(tmp);
    return ok ? 1 : 0;
}

// Makes the text (OpenMono Kinky) and wordmark (Anton) fonts usable by GDI in this
// process, for the splash. Safe to call again.
void font_load_gdi(void) {
    static int done = 0;
    if (done) return;
    done = 1;
    DWORD n = 0;
    AddFontMemResourceEx((void *)font_text, (DWORD)sizeof font_text, NULL, &n);
    AddFontMemResourceEx((void *)font_word, (DWORD)sizeof font_word, NULL, &n);
}
