// Tile encoding for the phone link. Plain C with no ESP-IDF dependencies so it
// can be unit-tested on a PC (test/test_codec.c).
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// A rectangle of RGB565 pixels inside a framebuffer
typedef struct {
    const uint16_t *pixels; // first pixel of the rectangle
    size_t stride;          // framebuffer width, in pixels
    int w, h;
    bool big_endian;   // output byte order
    uint16_t xor_mask; // XORed into every pixel (0xFFFF inverts colours)
} bb9780_rect_t;

// RLE-encodes the rectangle (BB9780_ENC_RLE). Returns the encoded size, or 0
// if it needs more than cap bytes; the caller then sends it raw.
size_t bb9780_rle_encode(const bb9780_rect_t *r, uint8_t *out, size_t cap);

// Copies the rectangle as raw pixels (BB9780_ENC_RAW). out must hold w*h*2 bytes.
size_t bb9780_raw_encode(const bb9780_rect_t *r, uint8_t *out);

// Decodes RLE data into exactly n pixels. Returns false on malformed input.
// Used by the tests; the phone has its own decoder.
bool bb9780_rle_decode(const uint8_t *in, size_t len, bool big_endian, uint16_t *out, size_t n);

// A pixel rectangle by inclusive corners
typedef struct {
    int x0, y0, x1, y1;
} bb9780_box_t;

// Shrinks `b` to the smallest box holding every pixel where `now` differs
// from `had` (both framebuffers with the same stride). Returns false, leaving
// `b` alone, if none differ.
bool bb9780_diff_box(const uint16_t *now, const uint16_t *had, int stride, bb9780_box_t *b);

// ---- BB9780_ENC_PACK: palette, long runs and copies from the row above ----

// Work memory for bb9780_pack_encode (the colour lookup table)
typedef struct {
    uint16_t colour[512];
    uint8_t index[512];
    uint8_t used[512];
    uint16_t palette[255];
} bb9780_pack_work_t;

// Encodes the rectangle as BB9780_ENC_PACK. `px` must hold w*h pixels of
// scratch. Returns the encoded size, or 0 if it needs more than cap bytes.
size_t bb9780_pack_encode(const bb9780_rect_t *r, bb9780_pack_work_t *work, uint16_t *px, uint8_t *out, size_t cap);

// Decodes BB9780_ENC_PACK data of a tile w pixels wide into exactly n pixels.
// Returns false on malformed input. Used by the tests.
bool bb9780_pack_decode(const uint8_t *in, size_t len, bool big_endian, int w, uint16_t *out, size_t n);

// ---- Moved content (scrolling) ----

// Copy w x h pixels from (sx, sy) to (dx, dy); source and destination may overlap
typedef struct {
    int sx, sy, dx, dy, w, h;
} bb9780_move_t;

// Bytes of work memory bb9780_find_move needs for areas up to max_w x max_h
size_t bb9780_move_work_size(int max_w, int max_h);

// Looks inside `area` for content of `had` that reappears in `now` shifted
// straight up, down, left or right, as when a list scrolls. Returns true with
// the move that best turns `had` into `now`, if it saves enough pixels.
bool bb9780_find_move(const uint16_t *now, const uint16_t *had, int stride, const bb9780_box_t *area, void *work,
                      bb9780_move_t *m);

// Applies a move to a framebuffer
void bb9780_apply_move(uint16_t *fb, int stride, const bb9780_move_t *m);

// Writes a message header: u8 type, u24 big-endian payload length
void bb9780_put_header(uint8_t *out, uint8_t type, uint32_t len);

#ifdef __cplusplus
}
#endif
