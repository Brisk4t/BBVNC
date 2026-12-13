// What the ESP32 speaks: VNC (RFB 3.3, 3.7 and 3.8, RFC 6143), so any VNC
// viewer can connect, plus private extensions the BBDisplay phone app asks
// for. Full description: docs/protocol.md.
//
// Extensions are negotiated the usual RFB way: the client lists a private
// encoding or pseudo-encoding in SetEncodings, and the server uses it only then.
#pragma once

#define BB9780_DEFAULT_PORT 5900 // VNC display :0

// Private encoding: BB9780_ENC_PACK tiles (palette, runs, copies from the row
// above; see bb9780_codec.c), for RGB565 pixel formats only. Rectangle data:
// u32 length, then that many bytes of pack stream.
#define BB9780_RFB_ENC_PACK 0x42423901
// Private pseudo-encoding: the client understands BB9780 messages
#define BB9780_RFB_PSEUDO_EXT 0x42423900

// BB9780 message, both directions once the client listed BB9780_RFB_PSEUDO_EXT:
//   u8 BB9780_RFB_MSG, u8 kind, u16 payload length, payload
// Unknown kinds are skipped.
#define BB9780_RFB_MSG 0xBB
#define BB9780_EXT_NAV_MODE 1 // server: u8 BB9780_NAV_MODE_*, how the phone's trackpad navigates
#define BB9780_EXT_VIBRATE 2  // server: u16 ms
#define BB9780_EXT_TONE 3     // server: u16 hz, u16 ms, u8 volume 0-100
#define BB9780_EXT_STATE 4    // server: u8 flags (BB9780_STATE_*)
#define BB9780_EXT_PING 5     // either: u32 token, answered by PONG with the same token
#define BB9780_EXT_PONG 6     // either: u32 token
#define BB9780_EXT_NAV 7      // client: s16 dx, s16 dy, u8 flags (BB9780_NAV_*): raw trackpad units, encoder mode

#define BB9780_STATE_DISPLAY_ON 0x01

// Trackpad modes, chosen by the ESP32 (EXT_NAV_MODE)
#define BB9780_NAV_MODE_POINTER 0 // phone draws a cursor and sends PointerEvents; click = touch
#define BB9780_NAV_MODE_ENCODER 1 // no cursor; phone sends EXT_NAV (roll = focus next/prev, click = enter)

#define BB9780_NAV_PRESSED 0x01 // EXT_NAV flags: trackpad held down

// Tile encodings of the codec (BB9780_ENC_PACK is the one sent, as BB9780_RFB_ENC_PACK)
#define BB9780_ENC_RAW 0 // w*h RGB565 pixels, row by row
#define BB9780_ENC_RLE 1 // PackBits on 16-bit pixels, runs may cross rows:
                         //   c < 128:  c+1 literal pixels follow
                         //   c >= 128: one pixel follows, repeated c-126 times (2..129)
#define BB9780_ENC_PACK 2 // palette, long runs, copies from the row above: see bb9780_codec.c

// Key codes the app gets (esp_lcd_bb9780_read_key): Unicode code points,
// except these control keys, which use the same values as LVGL's LV_KEY_*.
// KeyEvent keysyms are mapped to them.
#define BB9780_KEY_UP 17
#define BB9780_KEY_DOWN 18
#define BB9780_KEY_RIGHT 19
#define BB9780_KEY_LEFT 20
#define BB9780_KEY_ESC 27 // the phone's Back key
#define BB9780_KEY_DEL 127
#define BB9780_KEY_BACKSPACE 8
#define BB9780_KEY_ENTER 10
#define BB9780_KEY_NEXT 9 // Tab
#define BB9780_KEY_PREV 11
#define BB9780_KEY_HOME 2
#define BB9780_KEY_END 3
