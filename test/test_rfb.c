// Host tests for the VNC server helpers: DES, pixel formats, Hextile round
// trips in several formats, keysyms. Also writes FramebufferUpdate messages
// (Hextile and the private pack encoding) for the phone's decoder to check
// (VncTest.java stream).
#include "bb9780_codec.h"
#include "bb9780_protocol.h"
#include "bb9780_rfb.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(cond, ...)                                                                                               \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                                \
            printf(__VA_ARGS__);                                                                                       \
            printf("\n");                                                                                              \
            failures++;                                                                                                \
        }                                                                                                              \
    } while (0)

static void hex(const char *s, uint8_t *out)
{
    for (size_t i = 0; s[2 * i]; i++) {
        unsigned v;
        sscanf(s + 2 * i, "%2x", &v);
        out[i] = (uint8_t)v;
    }
}

static void test_des(void)
{
    uint8_t k[8], in[8], want[8], out[8];
    hex("133457799BBCDFF1", k);
    hex("0123456789ABCDEF", in);
    hex("85E813540F0AB405", want);
    bb9780_des_encrypt(k, in, out);
    CHECK(memcmp(out, want, 8) == 0, "DES FIPS example");
    hex("0E329232EA6D0D73", k);
    hex("8787878787878787", in);
    memset(want, 0, 8);
    bb9780_des_encrypt(k, in, out);
    CHECK(memcmp(out, want, 8) == 0, "DES zero vector");
}

static uint32_t rnd_state = 12345;
static uint32_t rnd(void)
{
    rnd_state = rnd_state * 1103515245u + 12345u;
    return rnd_state >> 8;
}

// Reads one pixel of format f
static uint32_t get(const bb9780_pixfmt_t *f, const uint8_t *p)
{
    switch (f->bpp) {
    case 8:
        return p[0];
    case 16:
        return f->big_endian ? (uint32_t)(p[0] << 8 | p[1]) : (uint32_t)(p[1] << 8 | p[0]);
    default:
        return f->big_endian ? (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]
                             : (uint32_t)p[3] << 24 | p[2] << 16 | p[1] << 8 | p[0];
    }
}

// A minimal Hextile decoder into pixel values; false on malformed data
static bool hextile_decode(const bb9780_pixfmt_t *f, const uint8_t *in, size_t len, int w, int h, uint32_t *out)
{
    const size_t bpp = f->bpp / 8;
    size_t o = 0;
    uint32_t bg = 0, fg = 0;
    for (int ty = 0; ty < h; ty += 16) {
        int th = h - ty < 16 ? h - ty : 16;
        for (int tx = 0; tx < w; tx += 16) {
            int tw = w - tx < 16 ? w - tx : 16;
            if (o >= len) {
                return false;
            }
            uint8_t sub = in[o++];
            if (sub & 1) {
                for (int j = 0; j < th; j++) {
                    for (int i = 0; i < tw; i++, o += bpp) {
                        if (o + bpp > len) {
                            return false;
                        }
                        out[(ty + j) * w + tx + i] = get(f, in + o);
                    }
                }
                continue;
            }
            if (sub & 2) {
                bg = get(f, in + o);
                o += bpp;
            }
            if (sub & 4) {
                fg = get(f, in + o);
                o += bpp;
            }
            for (int j = 0; j < th; j++) {
                for (int i = 0; i < tw; i++) {
                    out[(ty + j) * w + tx + i] = bg;
                }
            }
            if (sub & 8) {
                int n = in[o++];
                for (int k = 0; k < n; k++) {
                    uint32_t c = fg;
                    if (sub & 16) {
                        c = get(f, in + o);
                        o += bpp;
                    }
                    int sx = in[o] >> 4, sy = in[o] & 15, sw = (in[o + 1] >> 4) + 1, sh = (in[o + 1] & 15) + 1;
                    o += 2;
                    if (sx + sw > tw || sy + sh > th) {
                        return false;
                    }
                    for (int j = 0; j < sh; j++) {
                        for (int i = 0; i < sw; i++) {
                            out[(ty + sy + j) * w + tx + sx + i] = c;
                        }
                    }
                }
            }
            if (o > len) {
                return false;
            }
        }
    }
    return o == len;
}

// Test images: 0 flat, 1 text-like (two colours), 2 few colours in blocks, 3 noise
static void make_image(uint16_t *px, int w, int h, int kind)
{
    for (int i = 0; i < w * h; i++) {
        int x = i % w, y = i / w;
        switch (kind) {
        case 0:
            px[i] = 0x1234;
            break;
        case 1:
            px[i] = ((x * 7 + y * 3) % 11 < 3 && (y % 12) < 9) ? 0xFFFF : 0x0841;
            break;
        case 2:
            px[i] = (uint16_t)(((x / 5) + (y / 7)) % 5 * 0x3333);
            break;
        default:
            px[i] = (uint16_t)rnd();
            break;
        }
    }
}

static void test_hextile(void)
{
    static const uint8_t formats[][16] = {
        {16, 16, 0, 1, 0, 31, 0, 63, 0, 31, 11, 5, 0},  // RGB565 little-endian
        {16, 16, 1, 1, 0, 31, 0, 63, 0, 31, 11, 5, 0},  // RGB565 big-endian (the phone)
        {32, 24, 0, 1, 0, 255, 0, 255, 0, 255, 16, 8, 0}, // TigerVNC's usual 32-bit
        {32, 24, 1, 1, 0, 255, 0, 255, 0, 255, 0, 8, 16},
        {8, 8, 0, 1, 0, 7, 0, 7, 0, 3, 0, 3, 6},          // BGR233
    };
    static const int sizes[][2] = {{1, 1}, {16, 16}, {17, 5}, {33, 24}, {480, 24}, {3, 40}};
    for (size_t fi = 0; fi < sizeof formats / sizeof formats[0]; fi++) {
        bb9780_pixfmt_t f;
        CHECK(bb9780_pixfmt_parse(formats[fi], &f), "format %zu parses", fi);
        for (size_t si = 0; si < sizeof sizes / sizeof sizes[0]; si++) {
            int w = sizes[si][0], h = sizes[si][1];
            for (int kind = 0; kind < 4; kind++) {
                for (int inv = 0; inv < 2; inv++) {
                    uint16_t *px = malloc((size_t)w * h * 2);
                    make_image(px, w, h, kind);
                    bb9780_rect_t r = {.pixels = px, .stride = (size_t)w, .w = w, .h = h,
                                       .xor_mask = inv ? 0xFFFF : 0};
                    size_t bpp = f.bpp / 8, rawsz = (size_t)w * h * bpp;
                    uint8_t *raw = malloc(rawsz);
                    size_t cap = rawsz + (size_t)((w + 15) / 16) * ((h + 15) / 16);
                    uint8_t *ht = malloc(cap);
                    CHECK(bb9780_rfb_raw(&r, &f, raw) == rawsz, "raw size");
                    size_t n = bb9780_rfb_hextile(&r, &f, ht, cap);
                    CHECK(n > 0 && n <= cap, "hextile fits its bound (fmt %zu %dx%d kind %d)", fi, w, h, kind);
                    uint32_t *dec = malloc((size_t)w * h * 4);
                    bool ok = n > 0 && hextile_decode(&f, ht, n, w, h, dec);
                    CHECK(ok, "hextile decodes (fmt %zu %dx%d kind %d)", fi, w, h, kind);
                    for (int i = 0; ok && i < w * h; i++) {
                        if (dec[i] != get(&f, raw + i * bpp)) {
                            CHECK(false, "hextile pixel %d differs (fmt %zu %dx%d kind %d inv %d)", i, fi, w, h, kind,
                                  inv);
                            break;
                        }
                    }
                    if (kind == 0 && w * h >= 256) {
                        CHECK(n < rawsz / 20, "flat area compresses (%zu of %zu)", n, rawsz);
                    }
                    if (kind == 1 && w * h >= 256) {
                        CHECK(n < rawsz, "two-colour area compresses (%zu of %zu)", n, rawsz);
                    }
                    free(px);
                    free(raw);
                    free(ht);
                    free(dec);
                }
            }
        }
    }
    // Too small a buffer is reported, not overrun
    uint16_t px[256];
    make_image(px, 16, 16, 3);
    bb9780_pixfmt_t f;
    bb9780_pixfmt_parse(bb9780_native_pixfmt, &f);
    CHECK(f.rgb565 && !f.big_endian, "native format is little-endian RGB565");
    bb9780_rect_t r = {.pixels = px, .stride = 16, .w = 16, .h = 16};
    uint8_t small[100];
    CHECK(bb9780_rfb_hextile(&r, &f, small, sizeof small) == 0, "hextile reports overflow");
    // Colour maps aren't supported
    uint8_t cmap[16] = {8, 8, 0, 0};
    CHECK(!bb9780_pixfmt_parse(cmap, &f), "colour map refused");
}

static void test_keysyms(void)
{
    CHECK(bb9780_keysym_to_key('a') == 'a', "letter");
    CHECK(bb9780_keysym_to_key(0xe9) == 0xe9, "Latin-1");
    CHECK(bb9780_keysym_to_key(0x010020ac) == 0x20ac, "Unicode keysym");
    CHECK(bb9780_keysym_to_key(0xff0d) == BB9780_KEY_ENTER, "Return");
    CHECK(bb9780_keysym_to_key(0xff52) == BB9780_KEY_UP, "Up");
    CHECK(bb9780_keysym_to_key(0xff1b) == BB9780_KEY_ESC, "Escape");
    CHECK(bb9780_keysym_to_key(0xffe1) == 0, "Shift ignored");
    CHECK(bb9780_keysym_to_key(0xffbe) == 0, "F1 ignored");
}

// Writes one FramebufferUpdate per test image: u16 w, u16 h, the image as
// big-endian RGB565, u32 message length, then the message (one rectangle,
// Hextile or pack, in big-endian RGB565 as the phone asks)
static void write_vectors(const char *path)
{
    FILE *fp = fopen(path, "wb");
    if (!fp) {
        CHECK(false, "cannot write %s", path);
        return;
    }
    static const uint8_t be565[16] = {16, 16, 1, 1, 0, 31, 0, 63, 0, 31, 11, 5, 0};
    bb9780_pixfmt_t f;
    bb9780_pixfmt_parse(be565, &f);
    static const int sizes[][2] = {{16, 16}, {37, 23}, {480, 24}, {1, 1}};
    int count = 0;
    for (size_t si = 0; si < sizeof sizes / sizeof sizes[0]; si++) {
        int w = sizes[si][0], h = sizes[si][1];
        for (int kind = 0; kind < 4; kind++) {
            for (int enc = 0; enc < 2; enc++) {
                uint16_t *px = malloc((size_t)w * h * 2);
                make_image(px, w, h, kind);
                bb9780_rect_t r = {.pixels = px, .stride = (size_t)w, .w = w, .h = h, .big_endian = true};
                size_t cap = (size_t)w * h * 2 + 64 * 64;
                uint8_t *msg = malloc(20 + cap), *raw = malloc((size_t)w * h * 2);
                bb9780_rfb_raw(&r, &f, raw);
                int32_t code = 5; // Hextile
                size_t n;
                if (enc == 0) {
                    n = bb9780_rfb_hextile(&r, &f, msg + 16, cap);
                }
                else {
                    static bb9780_pack_work_t work;
                    uint16_t *scratch = malloc((size_t)w * h * 2);
                    n = bb9780_pack_encode(&r, &work, scratch, msg + 20, (size_t)w * h * 2 - 1);
                    free(scratch);
                    code = BB9780_RFB_ENC_PACK;
                    if (n == 0) { // incompressible: Raw, as the server does
                        memcpy(msg + 16, raw, (size_t)w * h * 2);
                        n = (size_t)w * h * 2;
                        code = 0;
                    }
                    else { // pack data is preceded by its length
                        msg[16] = (uint8_t)(n >> 24);
                        msg[17] = (uint8_t)(n >> 16);
                        msg[18] = (uint8_t)(n >> 8);
                        msg[19] = (uint8_t)n;
                        n += 4;
                    }
                }
                uint8_t hdr[16] = {0, 0, 0, 1, 0, 3, 0, 4, (uint8_t)(w >> 8), (uint8_t)w, (uint8_t)(h >> 8),
                                   (uint8_t)h, (uint8_t)(code >> 24), (uint8_t)(code >> 16), (uint8_t)(code >> 8),
                                   (uint8_t)code};
                memcpy(msg, hdr, 16);
                uint8_t head[8] = {(uint8_t)(w >> 8), (uint8_t)w, (uint8_t)(h >> 8), (uint8_t)h};
                uint32_t len = (uint32_t)(16 + n);
                head[4] = (uint8_t)(len >> 24);
                head[5] = (uint8_t)(len >> 16);
                head[6] = (uint8_t)(len >> 8);
                head[7] = (uint8_t)len;
                fwrite(head, 1, 4, fp);
                fwrite(raw, 1, (size_t)w * h * 2, fp);
                fwrite(head + 4, 1, 4, fp);
                fwrite(msg, 1, len, fp);
                count++;
                free(px);
                free(msg);
                free(raw);
            }
        }
    }
    fclose(fp);
    printf("wrote %d update vectors\n", count);
}

int main(int argc, char **argv)
{
    test_des();
    test_hextile();
    test_keysyms();
    if (argc > 1) {
        write_vectors(argv[1]);
    }
    if (failures) {
        printf("%d rfb test failures\n", failures);
        return 1;
    }
    printf("rfb tests passed\n");
    return 0;
}
