// VNC (RFB, RFC 6143) helpers for the server: password check, the client's
// pixel format, Raw and Hextile encoders, and X keysyms to key codes. Plain C
// with no ESP-IDF dependencies, so it can be unit-tested on a PC.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bb9780_codec.h"

#ifdef __cplusplus
extern "C" {
#endif

// A true-colour pixel format as in SetPixelFormat / ServerInit
typedef struct {
    uint8_t bpp; // 8, 16 or 32
    bool big_endian;
    bool rgb565; // exactly RGB565 (16 bpp, maxima 31/63/31, shifts 11/5/0): pixels go out unconverted
    uint16_t rmax, gmax, bmax;
    uint8_t rshift, gshift, bshift;
} bb9780_pixfmt_t;

// The 16-byte PIXEL_FORMAT the server announces: little-endian RGB565
extern const uint8_t bb9780_native_pixfmt[16];

// Reads a 16-byte PIXEL_FORMAT. False if unsupported: colour maps, or bpp
// other than 8, 16 or 32.
bool bb9780_pixfmt_parse(const uint8_t in[16], bb9780_pixfmt_t *out);

// The rectangle as w*h pixels in format f (r->big_endian is ignored, f's
// byte order is used). out must hold w*h*bpp/8 bytes. Returns the size.
size_t bb9780_rfb_raw(const bb9780_rect_t *r, const bb9780_pixfmt_t *f, uint8_t *out);

// The rectangle as Hextile data in format f. Returns the size, or 0 if it
// would not fit in `cap` bytes; it never exceeds raw plus one byte per 16x16
// tile.
size_t bb9780_rfb_hextile(const bb9780_rect_t *r, const bb9780_pixfmt_t *f, uint8_t *out, size_t cap);

// The VNC password check: DES of the 16-byte challenge with the password
// (first 8 bytes, zero-padded, each byte's bits reversed) as the key.
void bb9780_vnc_auth_response(const char *password, const uint8_t challenge[16], uint8_t out[16]);

// One DES block encryption (exposed for tests)
void bb9780_des_encrypt(const uint8_t key[8], const uint8_t in[8], uint8_t out[8]);

// An X keysym from a KeyEvent as a key code for the app: a Unicode code
// point, or a BB9780_KEY_* control code. 0 for keys with no meaning here
// (Shift, Ctrl, function keys...).
uint32_t bb9780_keysym_to_key(uint32_t keysym);

#ifdef __cplusplus
}
#endif
