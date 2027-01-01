// image_enc.c - baseline JPEG (4:4:4, the standard Huffman tables of ITU T.81 annex K) and
// 24-bit BMP, the two formats LCD plugins ask for.
#include "image_enc.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint8_t *p;
    size_t n, cap;
    int bad;
    uint32_t bits;
    int nbits;
} Out;

static void put(Out *o, int b) {
    if (o->n == o->cap) {
        size_t cap = o->cap ? o->cap * 2 : 32768;
        uint8_t *p = (uint8_t *)realloc(o->p, cap);
        if (!p) {
            o->bad = 1;
            return;
        }
        o->p = p;
        o->cap = cap;
    }
    o->p[o->n++] = (uint8_t)b;
}

static void put16(Out *o, int v) {
    put(o, v >> 8);
    put(o, v);
}

// Entropy-coded bits, most significant first; a 0xFF byte is followed by a 0.
static void put_bits(Out *o, uint32_t v, int n) {
    o->bits = (o->bits << n) | (v & ((1u << n) - 1u));
    o->nbits += n;
    while (o->nbits >= 8) {
        int b = (int)((o->bits >> (o->nbits - 8)) & 0xFF);
        put(o, b);
        if (b == 0xFF) put(o, 0);
        o->nbits -= 8;
    }
}

static const uint8_t ZIGZAG[64] = {
    0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};
static const uint8_t QUANT[2][64] = {
    {16, 11, 10, 16, 24, 40, 51, 61, 12, 12, 14, 19, 26, 58, 60, 55, 14, 13, 16, 24, 40, 57, 69, 56, 14, 17, 22, 29, 51, 87, 80, 62,
     18, 22, 37, 56, 68, 109, 103, 77, 24, 35, 55, 64, 81, 104, 113, 92, 49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99},
    {17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99, 24, 26, 56, 99, 99, 99, 99, 99, 47, 66, 99, 99, 99, 99, 99, 99,
     99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99}};
// Codes per length (1..16) and the symbols, for luma DC, luma AC, chroma DC, chroma AC.
static const uint8_t HUFF_LEN[4][16] = {
    {0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0},
    {0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7D},
    {0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0},
    {0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77}};
static const uint8_t DC_SYM[12] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
static const uint8_t AC_SYM[2][162] = {
    {0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xA1, 0x08,
     0x23, 0x42, 0xB1, 0xC1, 0x15, 0x52, 0xD1, 0xF0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0A, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x25, 0x26, 0x27, 0x28,
     0x29, 0x2A, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59,
     0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
     0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6,
     0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE1, 0xE2,
     0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA},
    {0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91,
     0xA1, 0xB1, 0xC1, 0x09, 0x23, 0x33, 0x52, 0xF0, 0x15, 0x62, 0x72, 0xD1, 0x0A, 0x16, 0x24, 0x34, 0xE1, 0x25, 0xF1, 0x17, 0x18, 0x19, 0x1A, 0x26,
     0x27, 0x28, 0x29, 0x2A, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58,
     0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
     0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4,
     0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA,
     0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA}};

typedef struct {
    uint16_t code[256];
    uint8_t len[256];
} Huff;

static const uint8_t *huff_syms(int t) { return t % 2 ? AC_SYM[t / 2] : DC_SYM; }

static int huff_count(int t) {
    int n = 0;
    for (int i = 0; i < 16; i++) n += HUFF_LEN[t][i];
    return n;
}

static void huff_build(int t, Huff *h) {
    memset(h, 0, sizeof *h);
    const uint8_t *sym = huff_syms(t);
    int code = 0, k = 0;
    for (int l = 1; l <= 16; l++, code <<= 1)
        for (int i = 0; i < HUFF_LEN[t][l - 1]; i++, k++) {
            h->code[sym[k]] = (uint16_t)code++;
            h->len[sym[k]] = (uint8_t)l;
        }
}

// How many bits `v` needs, and those bits (negative values as one's complement).
static int magnitude(int v, uint32_t *bits) {
    int a = v < 0 ? -v : v, n = 0;
    while (a >> n) n++;
    *bits = (uint32_t)(v < 0 ? v - 1 : v);
    return n;
}

static void block(Out *o, const float *px, const float (*cosine)[8], const uint8_t *q, int *dc, const Huff *hdc, const Huff *hac) {
    float tmp[64];
    int z[64];
    for (int y = 0; y < 8; y++)
        for (int u = 0; u < 8; u++) {
            float s = 0;
            for (int x = 0; x < 8; x++) s += px[y * 8 + x] * cosine[u][x];
            tmp[y * 8 + u] = s;
        }
    for (int i = 0; i < 64; i++) {
        int u = ZIGZAG[i] % 8, v = ZIGZAG[i] / 8;
        float s = 0;
        for (int y = 0; y < 8; y++) s += tmp[y * 8 + u] * cosine[v][y];
        z[i] = (int)lroundf(s / (float)q[ZIGZAG[i]]);
    }
    uint32_t bits;
    int n = magnitude(z[0] - *dc, &bits);
    *dc = z[0];
    put_bits(o, hdc->code[n], hdc->len[n]);
    if (n) put_bits(o, bits, n);
    int run = 0;
    for (int i = 1; i < 64; i++) {
        if (!z[i]) {
            run++;
            continue;
        }
        for (; run > 15; run -= 16) put_bits(o, hac->code[0xF0], hac->len[0xF0]);
        n = magnitude(z[i], &bits);
        put_bits(o, hac->code[run << 4 | n], hac->len[run << 4 | n]);
        put_bits(o, bits, n);
        run = 0;
    }
    if (run) put_bits(o, hac->code[0], hac->len[0]);
}

uint8_t *img_jpeg(const uint8_t *rgb, int w, int h, int quality, size_t *len) {
    *len = 0;
    if (!rgb || w <= 0 || h <= 0 || w > 65535 || h > 65535) return NULL;
    if (quality < 1) quality = 1;
    if (quality > 100) quality = 100;
    int scale = quality < 50 ? 5000 / quality : 200 - quality * 2;
    uint8_t q[2][64];
    for (int t = 0; t < 2; t++)
        for (int i = 0; i < 64; i++) {
            int v = (QUANT[t][i] * scale + 50) / 100;
            q[t][i] = (uint8_t)(v < 1 ? 1 : v > 255 ? 255 : v);
        }
    float cosine[8][8];
    for (int u = 0; u < 8; u++)
        for (int x = 0; x < 8; x++)
            cosine[u][x] = (float)(cos((2 * x + 1) * u * 3.14159265358979323846 / 16) * (u ? 0.5 : 0.35355339059327373));

    Out o = {0};
    static const uint8_t HEAD[] = {0xFF, 0xD8, 0xFF, 0xE0, 0, 16, 'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1, 0, 1, 0, 0};
    for (size_t i = 0; i < sizeof HEAD; i++) put(&o, HEAD[i]);
    for (int t = 0; t < 2; t++) {
        put16(&o, 0xFFDB);
        put16(&o, 67);
        put(&o, t);
        for (int i = 0; i < 64; i++) put(&o, q[t][ZIGZAG[i]]);
    }
    put16(&o, 0xFFC0);
    put16(&o, 17);
    put(&o, 8);
    put16(&o, h);
    put16(&o, w);
    put(&o, 3);
    for (int c = 0; c < 3; c++) {
        put(&o, c + 1);
        put(&o, 0x11);
        put(&o, c > 0);
    }
    Huff huff[4];
    for (int t = 0; t < 4; t++) {
        huff_build(t, &huff[t]);
        int n = huff_count(t);
        put16(&o, 0xFFC4);
        put16(&o, 19 + n);
        put(&o, (t % 2) << 4 | t / 2);
        for (int i = 0; i < 16; i++) put(&o, HUFF_LEN[t][i]);
        for (int i = 0; i < n; i++) put(&o, huff_syms(t)[i]);
    }
    put16(&o, 0xFFDA);
    put16(&o, 12);
    put(&o, 3);
    for (int c = 0; c < 3; c++) {
        put(&o, c + 1);
        put(&o, c ? 0x11 : 0);
    }
    put(&o, 0);
    put(&o, 63);
    put(&o, 0);

    int dc[3] = {0, 0, 0};
    for (int by = 0; by < h; by += 8)
        for (int bx = 0; bx < w; bx += 8) {
            float px[3][64];
            for (int i = 0; i < 64; i++) {
                // Blocks past the edge repeat the last pixel.
                int x = bx + i % 8, y = by + i / 8;
                if (x >= w) x = w - 1;
                if (y >= h) y = h - 1;
                const uint8_t *p = rgb + ((size_t)y * (size_t)w + (size_t)x) * 3;
                float r = p[0], g = p[1], b = p[2];
                px[0][i] = 0.299f * r + 0.587f * g + 0.114f * b - 128.0f;
                px[1][i] = -0.168736f * r - 0.331264f * g + 0.5f * b;
                px[2][i] = 0.5f * r - 0.418688f * g - 0.081312f * b;
            }
            for (int c = 0; c < 3; c++) block(&o, px[c], (const float (*)[8])cosine, q[c > 0], &dc[c], &huff[c ? 2 : 0], &huff[c ? 3 : 1]);
        }
    if (o.nbits) put_bits(&o, 0x7F, 8 - o.nbits);
    put16(&o, 0xFFD9);
    if (o.bad) {
        free(o.p);
        return NULL;
    }
    *len = o.n;
    return o.p;
}

static void le32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}

uint8_t *img_bmp(const uint8_t *rgb, int w, int h, size_t *len) {
    *len = 0;
    if (!rgb || w <= 0 || h <= 0) return NULL;
    size_t row = ((size_t)w * 3 + 3) & ~(size_t)3, n = 54 + row * (size_t)h;
    uint8_t *out = (uint8_t *)calloc(1, n);
    if (!out) return NULL;
    out[0] = 'B';
    out[1] = 'M';
    le32(out + 2, (uint32_t)n);
    le32(out + 10, 54);
    le32(out + 14, 40);
    le32(out + 18, (uint32_t)w);
    le32(out + 22, (uint32_t)h);
    out[26] = 1;
    out[28] = 24;
    le32(out + 34, (uint32_t)(row * (size_t)h));
    // The last row comes first.
    for (int y = 0; y < h; y++) {
        const uint8_t *s = rgb + (size_t)(h - 1 - y) * (size_t)w * 3;
        uint8_t *d = out + 54 + (size_t)y * row;
        for (int x = 0; x < w; x++) {
            d[x * 3] = s[x * 3 + 2];
            d[x * 3 + 1] = s[x * 3 + 1];
            d[x * 3 + 2] = s[x * 3];
        }
    }
    *len = n;
    return out;
}
