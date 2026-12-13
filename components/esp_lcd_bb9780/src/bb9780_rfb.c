#include "bb9780_rfb.h"

#include <string.h>

#include "bb9780_protocol.h"

const uint8_t bb9780_native_pixfmt[16] = {
    16, 16, 0, 1,    // bpp, depth, big-endian, true colour
    0, 31, 0, 63, 0, 31, // red, green, blue maxima (u16, big-endian)
    11, 5, 0,        // shifts
    0, 0, 0,         // padding
};

bool bb9780_pixfmt_parse(const uint8_t in[16], bb9780_pixfmt_t *out)
{
    bb9780_pixfmt_t f = {
        .bpp = in[0],
        .big_endian = in[2] != 0,
        .rmax = (uint16_t)(in[4] << 8 | in[5]),
        .gmax = (uint16_t)(in[6] << 8 | in[7]),
        .bmax = (uint16_t)(in[8] << 8 | in[9]),
        .rshift = in[10],
        .gshift = in[11],
        .bshift = in[12],
    };
    if (!in[3] || (f.bpp != 8 && f.bpp != 16 && f.bpp != 32) || f.rshift >= f.bpp || f.gshift >= f.bpp ||
        f.bshift >= f.bpp) {
        return false;
    }
    f.rgb565 = f.bpp == 16 && f.rmax == 31 && f.gmax == 63 && f.bmax == 31 && f.rshift == 11 && f.gshift == 5 &&
               f.bshift == 0;
    *out = f;
    return true;
}

// An RGB565 value in format f, as an integer (each channel scaled to its maximum)
static inline uint32_t to_format(const bb9780_pixfmt_t *f, uint16_t v)
{
    if (f->rgb565) {
        return v;
    }
    uint32_t r = (v >> 11) & 31, g = (v >> 5) & 63, b = v & 31;
    return ((r * f->rmax + 15) / 31) << f->rshift | ((g * f->gmax + 31) / 63) << f->gshift |
           ((b * f->bmax + 15) / 31) << f->bshift;
}

// Writes one pixel in format f; returns the bytes written
static inline size_t put(const bb9780_pixfmt_t *f, uint8_t *out, uint16_t v)
{
    uint32_t p = to_format(f, v);
    switch (f->bpp) {
    case 8:
        out[0] = (uint8_t)p;
        return 1;
    case 16:
        if (f->big_endian) {
            out[0] = (uint8_t)(p >> 8);
            out[1] = (uint8_t)p;
        }
        else {
            out[0] = (uint8_t)p;
            out[1] = (uint8_t)(p >> 8);
        }
        return 2;
    default:
        if (f->big_endian) {
            out[0] = (uint8_t)(p >> 24);
            out[1] = (uint8_t)(p >> 16);
            out[2] = (uint8_t)(p >> 8);
            out[3] = (uint8_t)p;
        }
        else {
            out[0] = (uint8_t)p;
            out[1] = (uint8_t)(p >> 8);
            out[2] = (uint8_t)(p >> 16);
            out[3] = (uint8_t)(p >> 24);
        }
        return 4;
    }
}

size_t bb9780_rfb_raw(const bb9780_rect_t *r, const bb9780_pixfmt_t *f, uint8_t *out)
{
    uint8_t *o = out;
    for (int j = 0; j < r->h; j++) {
        const uint16_t *row = r->pixels + (size_t)j * r->stride;
        for (int i = 0; i < r->w; i++) {
            o += put(f, o, row[i] ^ r->xor_mask);
        }
    }
    return (size_t)(o - out);
}

// ---- Hextile ----------------------------------------------------------------

#define HT_RAW 1
#define HT_BG 2
#define HT_FG 4
#define HT_SUBRECTS 8
#define HT_COLOURED 16
#define HT_MAX_COLOURS 8 // tiles with more colours go raw

// Encodes one tile (t: tw*th pixels, rows packed) as background plus
// sub-rectangles of the other colours, greedily grown right then down.
// Returns the size, or 0 if that isn't smaller than `limit` bytes.
static size_t subrect_tile(const bb9780_pixfmt_t *f, const uint16_t *t, int tw, int th, uint16_t bg, bool send_bg,
                           int colours, uint16_t fg, bool *send_fg, uint8_t *out, size_t limit)
{
    const size_t bpp = f->bpp / 8;
    bool coloured = colours > 2;
    uint8_t *o = out + 1;
    uint8_t sub = HT_SUBRECTS | (coloured ? HT_COLOURED : 0);
    if (send_bg) {
        sub |= HT_BG;
        o += put(f, o, bg);
    }
    if (!coloured && *send_fg) {
        sub |= HT_FG;
        o += put(f, o, fg);
    }
    uint8_t *count = o++;
    int n = 0;
    uint8_t used[256] = {0};
    for (int y = 0; y < th; y++) {
        for (int x = 0; x < tw; x++) {
            uint16_t c = t[y * tw + x];
            if (c == bg || used[y * tw + x]) {
                continue;
            }
            // Widest run of this colour, then as many rows of it as match
            int w = 1;
            while (x + w < tw && t[y * tw + x + w] == c && !used[y * tw + x + w]) {
                w++;
            }
            int h = 1;
            for (; y + h < th; h++) {
                int i = 0;
                while (i < w && t[(y + h) * tw + x + i] == c && !used[(y + h) * tw + x + i]) {
                    i++;
                }
                if (i < w) {
                    break;
                }
            }
            for (int j = 0; j < h; j++) {
                memset(&used[(y + j) * tw + x], 1, (size_t)w);
            }
            if (n == 255 || (size_t)(o - out) + (coloured ? bpp : 0) + 2 >= limit) {
                return 0;
            }
            if (coloured) {
                o += put(f, o, c);
            }
            *o++ = (uint8_t)(x << 4 | y);
            *o++ = (uint8_t)((w - 1) << 4 | (h - 1));
            n++;
        }
    }
    *count = (uint8_t)n;
    out[0] = sub;
    if (!coloured) {
        *send_fg = false; // the decoder now has it
    }
    return (size_t)(o - out);
}

size_t bb9780_rfb_hextile(const bb9780_rect_t *r, const bb9780_pixfmt_t *f, uint8_t *out, size_t cap)
{
    const size_t bpp = f->bpp / 8;
    size_t n = 0;
    bool have_bg = false, have_fg = false; // what the decoder carries over from the previous tile
    uint16_t last_bg = 0, last_fg = 0;
    uint16_t t[256];

    for (int ty = 0; ty < r->h; ty += 16) {
        int th = r->h - ty < 16 ? r->h - ty : 16;
        for (int tx = 0; tx < r->w; tx += 16) {
            int tw = r->w - tx < 16 ? r->w - tx : 16;
            size_t raw = 1 + (size_t)tw * th * bpp;
            if (n + raw > cap) {
                return 0;
            }
            // The tile's pixels, and its colours with how often each occurs
            uint16_t col[HT_MAX_COLOURS];
            int cnt[HT_MAX_COLOURS], colours = 0;
            for (int j = 0; j < th; j++) {
                const uint16_t *row = r->pixels + (size_t)(ty + j) * r->stride + tx;
                for (int i = 0; i < tw; i++) {
                    uint16_t v = row[i] ^ r->xor_mask;
                    t[j * tw + i] = v;
                    if (colours > HT_MAX_COLOURS) {
                        continue; // already going raw
                    }
                    int k = 0;
                    while (k < colours && col[k] != v) {
                        k++;
                    }
                    if (k < colours) {
                        cnt[k]++;
                    }
                    else if (colours < HT_MAX_COLOURS) {
                        col[colours] = v;
                        cnt[colours++] = 1;
                    }
                    else {
                        colours = HT_MAX_COLOURS + 1; // too many: raw
                    }
                }
            }

            uint8_t *o = out + n;
            size_t len = 0;
            if (colours == 1) {
                // Solid: just the background, and only if it changed
                bool send_bg = !have_bg || last_bg != col[0];
                o[0] = send_bg ? HT_BG : 0;
                len = 1 + (send_bg ? put(f, o + 1, col[0]) : 0);
                have_bg = true;
                last_bg = col[0];
            }
            else if (colours <= HT_MAX_COLOURS) {
                // The commonest colour is the background
                int b = 0;
                for (int k = 1; k < colours; k++) {
                    b = cnt[k] > cnt[b] ? k : b;
                }
                uint16_t bg = col[b], fg = col[b == 0 ? 1 : 0];
                bool send_bg = !have_bg || last_bg != bg;
                bool send_fg = !have_fg || last_fg != fg;
                len = subrect_tile(f, t, tw, th, bg, send_bg, colours, fg, &send_fg, o, raw);
                if (len) {
                    have_bg = true;
                    last_bg = bg;
                    have_fg = colours == 2; // coloured sub-rectangles leave the foreground undefined
                    last_fg = fg;
                }
            }
            if (len == 0) {
                o[0] = HT_RAW;
                len = 1;
                for (int k = 0; k < tw * th; k++) {
                    len += put(f, o + len, t[k]);
                }
                have_bg = have_fg = false; // raw tiles leave both undefined
            }
            n += len;
        }
    }
    return n;
}

// ---- DES, for the VNC password -----------------------------------------------

static const uint8_t PC1[56] = {57, 49, 41, 33, 25, 17, 9,  1,  58, 50, 42, 34, 26, 18, 10, 2,  59, 51, 43,
                                35, 27, 19, 11, 3,  60, 52, 44, 36, 63, 55, 47, 39, 31, 23, 15, 7,  62, 54,
                                46, 38, 30, 22, 14, 6,  61, 53, 45, 37, 29, 21, 13, 5,  28, 20, 12, 4};
static const uint8_t PC2[48] = {14, 17, 11, 24, 1,  5,  3,  28, 15, 6,  21, 10, 23, 19, 12, 4,
                                26, 8,  16, 7,  27, 20, 13, 2,  41, 52, 31, 37, 47, 55, 30, 40,
                                51, 45, 33, 48, 44, 49, 39, 56, 34, 53, 46, 42, 50, 36, 29, 32};
static const uint8_t SHIFTS[16] = {1, 1, 2, 2, 2, 2, 2, 2, 1, 2, 2, 2, 2, 2, 2, 1};
static const uint8_t IP[64] = {58, 50, 42, 34, 26, 18, 10, 2, 60, 52, 44, 36, 28, 20, 12, 4,
                               62, 54, 46, 38, 30, 22, 14, 6, 64, 56, 48, 40, 32, 24, 16, 8,
                               57, 49, 41, 33, 25, 17, 9,  1, 59, 51, 43, 35, 27, 19, 11, 3,
                               61, 53, 45, 37, 29, 21, 13, 5, 63, 55, 47, 39, 31, 23, 15, 7};
static const uint8_t FP[64] = {40, 8, 48, 16, 56, 24, 64, 32, 39, 7, 47, 15, 55, 23, 63, 31,
                               38, 6, 46, 14, 54, 22, 62, 30, 37, 5, 45, 13, 53, 21, 61, 29,
                               36, 4, 44, 12, 52, 20, 60, 28, 35, 3, 43, 11, 51, 19, 59, 27,
                               34, 2, 42, 10, 50, 18, 58, 26, 33, 1, 41, 9,  49, 17, 57, 25};
static const uint8_t E[48] = {32, 1,  2,  3,  4,  5,  4,  5,  6,  7,  8,  9,  8,  9,  10, 11,
                              12, 13, 12, 13, 14, 15, 16, 17, 16, 17, 18, 19, 20, 21, 20, 21,
                              22, 23, 24, 25, 24, 25, 26, 27, 28, 29, 28, 29, 30, 31, 32, 1};
static const uint8_t P[32] = {16, 7, 20, 21, 29, 12, 28, 17, 1,  15, 23, 26, 5,  18, 31, 10,
                              2,  8, 24, 14, 32, 27, 3,  9,  19, 13, 30, 6,  22, 11, 4,  25};
static const uint8_t S[8][64] = {
    {14, 4,  13, 1, 2,  15, 11, 8,  3,  10, 6,  12, 5,  9,  0, 7, 0, 15, 7,  4,  14, 2,  13, 1,  10, 6, 12, 11,
     9,  5,  3,  8, 4,  1,  14, 8,  13, 6,  2,  11, 15, 12, 9, 7, 3, 10, 5,  0,  15, 12, 8,  2,  4,  9, 1,  7,
     5,  11, 3,  14, 10, 0, 6,  13},
    {15, 1,  8,  14, 6,  11, 3,  4,  9,  7, 2,  13, 12, 0, 5,  10, 3, 13, 4,  7,  15, 2,  8,  14, 12, 0, 1, 10,
     6,  9,  11, 5,  0,  14, 7,  11, 10, 4, 13, 1,  5,  8, 12, 6,  9, 3,  2,  15, 13, 8,  10, 1,  3,  15, 4, 2,
     11, 6,  7,  12, 0,  5,  14, 9},
    {10, 0,  9,  14, 6,  3,  15, 5, 1,  13, 12, 7,  11, 4,  2,  8,  13, 7,  0, 9,  3,  4,  6,  10, 2,  8, 5,  14,
     12, 11, 15, 1,  13, 6,  4,  9, 8,  15, 3,  0,  11, 1,  2,  12, 5,  10, 14, 7, 1, 10, 13, 0,  6,  9, 8,  7,
     4,  15, 14, 3,  11, 5,  2,  12},
    {7,  13, 14, 3, 0,  6,  9,  10, 1,  2,  8, 5,  11, 12, 4,  15, 13, 8, 11, 5,  6,  15, 0,  3,  4,  7, 2,  12,
     1,  10, 14, 9, 10, 6,  9,  0,  12, 11, 7, 13, 15, 1,  3,  14, 5,  2, 8,  4,  3,  15, 0,  6,  10, 1, 13, 8,
     9,  4,  5,  11, 12, 7, 2,  14},
    {2,  12, 4,  1,  7,  10, 11, 6, 8,  5,  3,  15, 13, 0, 14, 9, 14, 11, 2,  12, 4, 7,  13, 1,  5,  0, 15, 10,
     3,  9,  8,  6,  4,  2,  1,  11, 10, 13, 7, 8,  15, 9, 12, 5, 6,  3,  0,  14, 11, 8, 12, 7,  1,  14, 2, 13,
     6,  15, 0,  9,  10, 4,  5,  3},
    {12, 1,  10, 15, 9, 2,  6,  8,  0,  13, 3,  4,  14, 7,  5, 11, 10, 15, 4,  2,  7,  12, 9, 5,  6,  1, 13, 14,
     0,  11, 3,  8,  9, 14, 15, 5,  2,  8,  12, 3,  7,  0,  4, 10, 1,  13, 11, 6,  4,  3,  2, 12, 9,  5, 15, 10,
     11, 14, 1,  7,  6, 0,  8,  13},
    {4,  11, 2,  14, 15, 0, 8,  13, 3,  12, 9, 7,  5,  10, 6,  1, 13, 0,  11, 7,  4, 9,  1,  10, 14, 3, 5, 12,
     2,  15, 8,  6,  1,  4, 11, 13, 12, 3,  7, 14, 10, 15, 6,  8, 0,  5,  9,  2,  6, 11, 13, 8,  1,  4, 10, 7,
     9,  5,  0,  15, 14, 2, 3,  12},
    {13, 2,  8, 4,  6,  15, 11, 1,  10, 9, 3,  14, 5,  0, 12, 7,  1, 15, 13, 8,  10, 3,  7, 4,  12, 5, 6,  11,
     0,  14, 9, 2,  7,  11, 4,  1,  9,  12, 14, 2,  0,  6, 10, 13, 15, 3,  5, 8,  2, 1,  14, 7,  4,  10, 8, 13,
     15, 12, 9, 0,  3,  5,  6,  11},
};

// Bit i of the result (from the left, 1-based as in the standard) is bit table[i] of the in_bits-wide input
static uint64_t permute(uint64_t v, const uint8_t *table, int n, int in_bits)
{
    uint64_t out = 0;
    for (int i = 0; i < n; i++) {
        out = out << 1 | ((v >> (in_bits - table[i])) & 1);
    }
    return out;
}

// The round function: expand, mix in the subkey, S-boxes, permute
static uint32_t des_f(uint32_t r, uint64_t k)
{
    uint64_t e = permute(r, E, 48, 32) ^ k;
    uint32_t s = 0;
    for (int i = 0; i < 8; i++) {
        int six = (int)(e >> (42 - 6 * i)) & 0x3F;
        int row = (six & 0x20) >> 4 | (six & 1);
        int col = (six >> 1) & 0xF;
        s = s << 4 | S[i][row * 16 + col];
    }
    return (uint32_t)permute(s, P, 32, 32);
}

void bb9780_des_encrypt(const uint8_t key[8], const uint8_t in[8], uint8_t out[8])
{
    uint64_t k = 0, b = 0;
    for (int i = 0; i < 8; i++) {
        k = k << 8 | key[i];
        b = b << 8 | in[i];
    }
    // The 16 round keys
    uint64_t cd = permute(k, PC1, 56, 64), sub[16];
    uint32_t c = (uint32_t)(cd >> 28) & 0xFFFFFFF, d = (uint32_t)cd & 0xFFFFFFF;
    for (int i = 0; i < 16; i++) {
        c = ((c << SHIFTS[i]) | (c >> (28 - SHIFTS[i]))) & 0xFFFFFFF;
        d = ((d << SHIFTS[i]) | (d >> (28 - SHIFTS[i]))) & 0xFFFFFFF;
        sub[i] = permute((uint64_t)c << 28 | d, PC2, 48, 56);
    }
    b = permute(b, IP, 64, 64);
    uint32_t l = (uint32_t)(b >> 32), r = (uint32_t)b;
    for (int i = 0; i < 16; i++) {
        uint32_t next = l ^ des_f(r, sub[i]);
        l = r;
        r = next;
    }
    // The halves swap once more after the last round
    uint64_t res = permute((uint64_t)r << 32 | l, FP, 64, 64);
    for (int i = 0; i < 8; i++) {
        out[i] = (uint8_t)(res >> (56 - 8 * i));
    }
}

void bb9780_vnc_auth_response(const char *password, const uint8_t challenge[16], uint8_t out[16])
{
    uint8_t key[8] = {0};
    for (int i = 0; i < 8 && password[i]; i++) {
        uint8_t v = (uint8_t)password[i], rev = 0;
        for (int bit = 0; bit < 8; bit++) {
            rev = (uint8_t)(rev << 1 | ((v >> bit) & 1));
        }
        key[i] = rev;
    }
    bb9780_des_encrypt(key, challenge, out);
    bb9780_des_encrypt(key, challenge + 8, out + 8);
}

// ---- keys ----------------------------------------------------------------------

uint32_t bb9780_keysym_to_key(uint32_t keysym)
{
    switch (keysym) {
    case 0xff08: // BackSpace
        return BB9780_KEY_BACKSPACE;
    case 0xff09: // Tab
        return BB9780_KEY_NEXT;
    case 0xfe20: // ISO_Left_Tab (Shift+Tab)
        return BB9780_KEY_PREV;
    case 0xff0d: // Return
    case 0xff8d: // KP_Enter
        return BB9780_KEY_ENTER;
    case 0xff1b:
        return BB9780_KEY_ESC;
    case 0xffff: // Delete
    case 0xff9f: // KP_Delete
        return BB9780_KEY_DEL;
    case 0xff51: // Left
    case 0xff96:
        return BB9780_KEY_LEFT;
    case 0xff52: // Up
    case 0xff97:
        return BB9780_KEY_UP;
    case 0xff53: // Right
    case 0xff98:
        return BB9780_KEY_RIGHT;
    case 0xff54: // Down
    case 0xff99:
        return BB9780_KEY_DOWN;
    case 0xff50: // Home
    case 0xff95:
        return BB9780_KEY_HOME;
    case 0xff57: // End
    case 0xff9c:
        return BB9780_KEY_END;
    default:
        break;
    }
    // Latin-1 keysyms are the characters; 0x01000000 + code point for the rest of Unicode
    if ((keysym >= 0x20 && keysym <= 0x7e) || (keysym >= 0xa0 && keysym <= 0xff)) {
        return keysym;
    }
    if ((keysym & 0xff000000u) == 0x01000000u && (keysym & 0xffffff) <= 0x10ffff) {
        return keysym & 0xffffff;
    }
    return 0;
}
