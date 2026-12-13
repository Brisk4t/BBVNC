// Host tests for the tile codec: round trips, edge cases and size bounds.
// Also writes test vectors (raw pixels + RLE stream) for the phone's decoder.
//   cc -I../components/esp_lcd_bb9780/src test_codec.c ../components/esp_lcd_bb9780/src/bb9780_codec.c
#include "bb9780_codec.h"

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

static uint32_t rng = 12345;
static uint32_t rnd(void)
{
    rng = rng * 1103515245u + 12345u;
    return rng >> 8;
}

// Fills a framebuffer with a mix of flat areas, gradients and noise, like a UI
static void fill_ui_like(uint16_t *fb, int w, int h)
{
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint16_t px;
            if (y < h / 4) {
                px = 0x18E3; // flat background
            }
            else if (y < h / 2) {
                px = (uint16_t)((x * 31 / (w ? w : 1)) << 11); // horizontal gradient
            }
            else if (y < 3 * h / 4) {
                px = (x / 8 + y / 8) % 2 ? 0xFFFF : 0x0000; // checkerboard
            }
            else {
                px = (uint16_t)rnd(); // noise (worst case for RLE)
            }
            fb[y * w + x] = px;
        }
    }
}

// Encodes a sub-rectangle both ways and checks the decoded pixels match
static void round_trip(const uint16_t *fb, int fb_w, int x, int y, int w, int h, bool be, uint16_t xor_mask)
{
    bb9780_rect_t r = {.pixels = fb + y * fb_w + x, .stride = fb_w, .w = w, .h = h, .big_endian = be, .xor_mask = xor_mask};
    size_t n = (size_t)w * h;
    size_t worst = n * 2 + (n + 127) / 128;
    uint8_t *enc = malloc(worst + 1);
    uint16_t *dec = malloc(n * 2 + 2);

    size_t len = bb9780_rle_encode(&r, enc, worst);
    CHECK(len > 0, "rle overflowed its worst-case bound (%dx%d)", w, h);
    CHECK(bb9780_rle_decode(enc, len, be, dec, n), "rle decode failed (%dx%d be=%d)", w, h, be);
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            uint16_t want = fb[(y + j) * fb_w + x + i] ^ xor_mask;
            if (dec[j * w + i] != want) {
                CHECK(0, "rle pixel (%d,%d) = %04x, want %04x", i, j, dec[j * w + i], want);
                goto out;
            }
        }
    }

    // Pack
    {
        static bb9780_pack_work_t work;
        uint16_t *scratch = malloc(n * 2);
        size_t pcap = n * 2 + 3 * (n / 65599 + 1) + 600;
        uint8_t *penc = malloc(pcap);
        size_t plen = bb9780_pack_encode(&r, &work, scratch, penc, pcap);
        CHECK(plen > 0, "pack overflowed (%dx%d)", w, h);
        CHECK(bb9780_pack_decode(penc, plen, be, w, dec, n), "pack decode failed (%dx%d be=%d)", w, h, be);
        for (size_t k = 0; plen && k < n; k++) {
            uint16_t want = fb[(y + k / w) * fb_w + x + k % w] ^ xor_mask;
            if (dec[k] != want) {
                CHECK(0, "pack pixel %zu of %dx%d = %04x, want %04x", k, w, h, dec[k], want);
                break;
            }
        }
        free(scratch);
        free(penc);
    }

    // Raw: check byte order directly
    size_t raw_len = bb9780_raw_encode(&r, enc);
    CHECK(raw_len == n * 2, "raw length %zu", raw_len);
    for (size_t k = 0; k < n; k++) {
        uint16_t want = fb[(y + k / w) * fb_w + x + k % w] ^ xor_mask;
        uint16_t got = be ? (uint16_t)(enc[2 * k] << 8 | enc[2 * k + 1]) : (uint16_t)(enc[2 * k + 1] << 8 | enc[2 * k]);
        if (got != want) {
            CHECK(0, "raw pixel %zu = %04x, want %04x", k, got, want);
            break;
        }
    }
out:
    free(enc);
    free(dec);
}

// A too-small output buffer must make the encoder give up, never overrun
static void overflow_guard(void)
{
    uint16_t fb[64];
    for (int i = 0; i < 64; i++) {
        fb[i] = (uint16_t)rnd();
    }
    bb9780_rect_t r = {.pixels = fb, .stride = 64, .w = 64, .h = 1};
    uint8_t buf[200];
    memset(buf, 0xAA, sizeof buf);
    size_t len = bb9780_rle_encode(&r, buf, 100);
    CHECK(len == 0, "noise in a 100-byte cap should overflow, got %zu", len);
    CHECK(buf[100] == 0xAA && buf[199] == 0xAA, "encoder wrote past its cap");
}

// Flat areas must compress to almost nothing: 480x24 of one colour
static void flat_ratio(void)
{
    static uint16_t fb[480 * 24];
    for (int i = 0; i < 480 * 24; i++) {
        fb[i] = 0x1234;
    }
    bb9780_rect_t r = {.pixels = fb, .stride = 480, .w = 480, .h = 24};
    uint8_t out[480 * 24 * 2];
    size_t len = bb9780_rle_encode(&r, out, sizeof out);
    // 11520 pixels / 129 per run = 90 runs of 3 bytes
    CHECK(len == 90 * 3, "flat band encoded to %zu bytes, want 270", len);
}

// Text-like content: a flat background with small antialiased marks in a few shades
static void fill_text_like(uint16_t *fb, int w, int h)
{
    static const uint16_t shades[] = {0xFFFF, 0xDEFB, 0xAD55, 0x7BCF, 0x4A69, 0x2104};
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            int line = y % 20, col = x % 9;
            bool ink = line >= 4 && line < 15 && col < 7 && ((x * 7 + y * 13 + (x / 9) * 5) % 11) < 5;
            fb[y * w + x] = ink ? shades[1 + (x + y) % 5] : shades[0];
        }
    }
}

// Pack must beat RLE clearly on UI-like content and never lose badly
static void pack_ratio(void)
{
    static uint16_t fb[480 * 360], scratch[480 * 24];
    static uint8_t a[480 * 24 * 3], b[480 * 24 * 3];
    static bb9780_pack_work_t work;
    for (int kind = 0; kind < 2; kind++) {
        if (kind == 0) {
            fill_ui_like(fb, 480, 360);
        }
        else {
            fill_text_like(fb, 480, 360);
        }
        size_t rle = 0, pack = 0;
        for (int band = 0; band < 15; band++) {
            bb9780_rect_t r = {.pixels = fb + band * 24 * 480, .stride = 480, .w = 480, .h = 24};
            size_t x = bb9780_rle_encode(&r, a, sizeof a), y = bb9780_pack_encode(&r, &work, scratch, b, sizeof b);
            rle += x;
            pack += y;
        }
        printf("  %s screen: rle %zu bytes, pack %zu bytes (%.2fx)\n", kind ? "text-like" : "mixed", rle, pack,
               (double)rle / (double)pack);
        CHECK(pack < rle, "pack (%zu) not smaller than rle (%zu)", pack, rle);
    }

    // A flat band is a single operation
    for (int i = 0; i < 480 * 24; i++) {
        fb[i] = 0x1234;
    }
    bb9780_rect_t r = {.pixels = fb, .stride = 480, .w = 480, .h = 24};
    size_t len = bb9780_pack_encode(&r, &work, scratch, b, sizeof b);
    CHECK(len == 1 + 2 + 3 + 1, "flat band packed to %zu bytes, want 7", len);
}

// Malformed pack data is rejected, never overrun
static void pack_malformed(void)
{
    uint16_t out[8];
    const uint8_t above_first_row[] = {0, 2 << 6 | 0};
    CHECK(!bb9780_pack_decode(above_first_row, sizeof above_first_row, false, 4, out, 1), "above in row 0 accepted");
    const uint8_t bad_index[] = {1, 0x34, 0x12, 0 << 6 | 0, 5};
    CHECK(!bb9780_pack_decode(bad_index, sizeof bad_index, false, 4, out, 1), "palette index past the end accepted");
    const uint8_t too_long[] = {0, 1 << 6 | 9, 0x34, 0x12};
    CHECK(!bb9780_pack_decode(too_long, sizeof too_long, false, 4, out, 8), "a run past the tile accepted");
    const uint8_t short_palette[] = {3, 0x34, 0x12};
    CHECK(!bb9780_pack_decode(short_palette, sizeof short_palette, false, 4, out, 1), "a cut-off palette accepted");
    uint16_t fb[64];
    for (int i = 0; i < 64; i++) {
        fb[i] = (uint16_t)rnd();
    }
    static bb9780_pack_work_t work;
    uint16_t scratch[64];
    uint8_t buf[200];
    memset(buf, 0xAA, sizeof buf);
    bb9780_rect_t r = {.pixels = fb, .stride = 64, .w = 64, .h = 1};
    CHECK(bb9780_pack_encode(&r, &work, scratch, buf, 100) == 0, "noise in a 100-byte cap should overflow");
    CHECK(buf[100] == 0xAA && buf[199] == 0xAA, "pack encoder wrote past its cap");
}

// Scrolls a region of a text-like screen and checks the move is found and pays off
static void moves(void)
{
    enum { W = 480, H = 360 };
    static uint16_t had[W * H], now[W * H], tmp[W * H];
    void *work = malloc(bb9780_move_work_size(W, H));
    fill_text_like(had, W, H);
    // A distinct frame around the list, and some noise so rows aren't all alike
    for (int i = 0; i < W * H; i++) {
        if (rnd() % 7 == 0) {
            had[i] ^= (uint16_t)(rnd() & 0x0821);
        }
    }
    const int x0 = 40, y0 = 30, x1 = 330, y1 = 329; // the scrolling list
    const int shifts[] = {1, -1, 3, -7, 20, -24, 57, -100};
    for (int axis = 0; axis < 2; axis++) {
        for (size_t t = 0; t < sizeof shifts / sizeof shifts[0]; t++) {
            int d = shifts[t];
            memcpy(now, had, sizeof now);
            // Shift the list's content by d along the axis; uncovered pixels get new content
            for (int y = y0; y <= y1; y++) {
                for (int x = x0; x <= x1; x++) {
                    int sx = axis ? x - d : x, sy = axis ? y : y - d;
                    bool inside = sx >= x0 && sx <= x1 && sy >= y0 && sy <= y1;
                    now[y * W + x] = inside ? had[sy * W + sx] : (uint16_t)rnd();
                }
            }
            bb9780_box_t area = {0, 0, W - 1, H - 1};
            bb9780_move_t m;
            bool found = bb9780_find_move(now, had, W, &area, work, &m);
            CHECK(found, "no move found for %s shift %d", axis ? "horizontal" : "vertical", d);
            if (!found) {
                continue;
            }
            // Applying it must leave only about the uncovered strip different
            memcpy(tmp, had, sizeof tmp);
            bb9780_apply_move(tmp, W, &m);
            long before = 0, after = 0;
            for (int i = 0; i < W * H; i++) {
                before += now[i] != had[i];
                after += now[i] != tmp[i];
            }
            long strip = (long)abs(d) * (axis ? (y1 - y0 + 1) : (x1 - x0 + 1));
            CHECK(after <= strip + strip / 4 + 64, "%s shift %d: %ld px still differ (strip %ld, before %ld), move %d,%d -> %d,%d %dx%d",
                  axis ? "horizontal" : "vertical", d, after, strip, before, m.sx, m.sy, m.dx, m.dy, m.w, m.h);
        }
    }

    // Unrelated changes must not produce a move
    memcpy(now, had, sizeof now);
    for (int i = 0; i < W * H; i += 3) {
        now[i] = (uint16_t)rnd();
    }
    bb9780_box_t area = {0, 0, W - 1, H - 1};
    bb9780_move_t m;
    CHECK(!bb9780_find_move(now, had, W, &area, work, &m), "a move found in noise: %d,%d -> %d,%d %dx%d", m.sx,
          m.sy, m.dx, m.dy, m.w, m.h);

    // apply_move against a pixel-by-pixel reference, overlapping both ways
    for (int k = 0; k < 200; k++) {
        bb9780_move_t mv = {.w = 1 + (int)(rnd() % 100), .h = 1 + (int)(rnd() % 100)};
        mv.sx = (int)(rnd() % (W - mv.w));
        mv.sy = (int)(rnd() % (H - mv.h));
        mv.dx = (int)(rnd() % (W - mv.w));
        mv.dy = (int)(rnd() % (H - mv.h));
        memcpy(tmp, had, sizeof tmp);
        memcpy(now, had, sizeof now);
        bb9780_apply_move(tmp, W, &mv);
        for (int j = 0; j < mv.h; j++) {
            for (int i = 0; i < mv.w; i++) {
                now[(mv.dy + j) * W + mv.dx + i] = had[(mv.sy + j) * W + mv.sx + i];
            }
        }
        CHECK(memcmp(tmp, now, sizeof tmp) == 0, "apply_move wrong for %d,%d -> %d,%d %dx%d", mv.sx, mv.sy, mv.dx,
              mv.dy, mv.w, mv.h);
    }
    free(work);
}

// Writes vectors for the Java decoder: per case
//   u8 encoding, u16 w, u16 h, u8 big_endian, u32 len, encoded bytes, w*h u16 expected pixels (big-endian)
static void write_vectors(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) {
        CHECK(0, "cannot write %s", path);
        return;
    }
    static uint16_t fb[480 * 360];
    fill_ui_like(fb, 480, 360);
    const int cases[][5] = {{0, 0, 480, 24, 0}, {0, 90, 480, 24, 1}, {0, 180, 480, 24, 0}, {0, 300, 480, 24, 1},
                            {7, 33, 1, 1, 0},   {100, 50, 33, 17, 1}, {0, 0, 480, 360, 0}};
    static uint16_t text[480 * 360], scratch[480 * 360];
    static bb9780_pack_work_t work;
    fill_text_like(text, 480, 360);
    for (size_t c = 0; c < 4 * sizeof cases / sizeof cases[0]; c++) {
        // Each case: RLE, then pack, on the mixed screen, then on the text-like one
        const int *k = cases[c % (sizeof cases / sizeof cases[0])];
        int x = k[0], y = k[1], w = k[2], h = k[3];
        bool be = k[4], pack = (c / (sizeof cases / sizeof cases[0])) & 1;
        const uint16_t *src = c >= 2 * sizeof cases / sizeof cases[0] ? text : fb;
        bb9780_rect_t r = {.pixels = src + y * 480 + x, .stride = 480, .w = w, .h = h, .big_endian = be};
        size_t n = (size_t)w * h, cap = n * 2 + n / 64 + 600;
        uint8_t *enc = malloc(cap);
        size_t len = pack ? bb9780_pack_encode(&r, &work, scratch, enc, cap) : bb9780_rle_encode(&r, enc, cap);
        uint8_t hdr[10] = {pack ? 2 : 1, (uint8_t)(w >> 8), (uint8_t)w, (uint8_t)(h >> 8), (uint8_t)h, (uint8_t)be,
                           (uint8_t)(len >> 24), (uint8_t)(len >> 16), (uint8_t)(len >> 8), (uint8_t)len};
        fwrite(hdr, 1, sizeof hdr, f);
        fwrite(enc, 1, len, f);
        for (int j = 0; j < h; j++) {
            for (int i = 0; i < w; i++) {
                uint16_t px = src[(y + j) * 480 + x + i];
                uint8_t b[2] = {(uint8_t)(px >> 8), (uint8_t)px};
                fwrite(b, 1, 2, f);
            }
        }
        free(enc);
    }
    fclose(f);
}

// Changed-pixel boxes against a brute-force reference
static void diff_boxes(void)
{
    static uint16_t had[64 * 48], now[64 * 48];
    for (int t = 0; t < 5000; t++) {
        for (int i = 0; i < 64 * 48; i++) {
            had[i] = now[i] = (uint16_t)rnd();
        }
        // Change 0-3 random pixels
        int changes = (int)(rnd() % 4);
        for (int k = 0; k < changes; k++) {
            now[rnd() % (64 * 48)] ^= (uint16_t)(1 + rnd() % 0xFFFF);
        }
        bb9780_box_t region = {(int)(rnd() % 32), (int)(rnd() % 24), 0, 0};
        region.x1 = region.x0 + (int)(rnd() % (64 - region.x0));
        region.y1 = region.y0 + (int)(rnd() % (48 - region.y0));

        bb9780_box_t want = {999, 999, -1, -1};
        for (int y = region.y0; y <= region.y1; y++) {
            for (int x = region.x0; x <= region.x1; x++) {
                if (now[y * 64 + x] != had[y * 64 + x]) {
                    want.x0 = x < want.x0 ? x : want.x0;
                    want.y0 = y < want.y0 ? y : want.y0;
                    want.x1 = x > want.x1 ? x : want.x1;
                    want.y1 = y > want.y1 ? y : want.y1;
                }
            }
        }
        bb9780_box_t got = region;
        bool any = bb9780_diff_box(now, had, 64, &got);
        CHECK(any == (want.x1 >= 0), "diff_box found=%d, want %d", any, want.x1 >= 0);
        if (any) {
            CHECK(memcmp(&got, &want, sizeof got) == 0, "diff_box (%d,%d)-(%d,%d), want (%d,%d)-(%d,%d)", got.x0,
                  got.y0, got.x1, got.y1, want.x0, want.y0, want.x1, want.y1);
        }
        else {
            CHECK(memcmp(&got, &region, sizeof got) == 0, "diff_box changed the box with no differences");
        }
    }
}

int main(int argc, char **argv)
{
    static uint16_t fb[480 * 360];
    fill_ui_like(fb, 480, 360);

    // Whole bands, odd sizes and single pixels, in both byte orders, with and without inversion
    const int rects[][4] = {{0, 0, 480, 24}, {0, 90, 480, 24}, {0, 180, 480, 24}, {0, 300, 480, 24}, {0, 0, 480, 360},
                            {5, 7, 1, 1},    {3, 3, 129, 1},   {3, 3, 130, 1},    {1, 1, 257, 3},    {470, 350, 10, 10}};
    for (size_t i = 0; i < sizeof rects / sizeof rects[0]; i++) {
        for (int be = 0; be < 2; be++) {
            round_trip(fb, 480, rects[i][0], rects[i][1], rects[i][2], rects[i][3], be, 0);
            round_trip(fb, 480, rects[i][0], rects[i][1], rects[i][2], rects[i][3], be, 0xFFFF);
        }
    }

    // Random rectangles over random content
    for (int t = 0; t < 2000; t++) {
        int w = 1 + rnd() % 480, h = 1 + rnd() % 40;
        int x = rnd() % (480 - w + 1), y = rnd() % (360 - h + 1);
        round_trip(fb, 480, x, y, w, h, rnd() & 1, 0);
    }

    // Exact run-length boundaries: runs of 1..300 identical pixels between distinct ones
    for (int run = 1; run <= 300; run++) {
        static uint16_t line[400];
        for (int i = 0; i < 400; i++) {
            line[i] = (uint16_t)(i < run ? 0x5555 : 0x1000 + i);
        }
        round_trip(line, 400, 0, 0, 400, 1, false, 0);
    }

    // Pack length boundaries: runs and copies around 63/64 and the 2-byte length limit
    {
        static uint16_t big[70000];
        const int lens[] = {62, 63, 64, 65, 127, 128, 65598, 65599, 65600, 69999};
        for (size_t k = 0; k < sizeof lens / sizeof lens[0]; k++) {
            for (int i = 0; i < 70000; i++) {
                big[i] = (uint16_t)(i < lens[k] ? 0x5555 : 0x1000 + (i & 0xFF));
            }
            round_trip(big, 70000, 0, 0, 70000, 1, false, 0);
            round_trip(big, 1000, 0, 0, 1000, 70, true, 0); // the same as 70 rows: copies from above
        }
    }

    overflow_guard();
    flat_ratio();
    diff_boxes();
    pack_ratio();
    pack_malformed();
    moves();

    if (argc > 1) {
        write_vectors(argv[1]);
    }
    printf(failures ? "%d FAILURES\n" : "codec tests passed\n", failures);
    return failures ? 1 : 0;
}
