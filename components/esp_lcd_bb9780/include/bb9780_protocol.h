// Wire protocol between the ESP32 (TCP server) and the BBDisplay phone app
// (TCP client). Full description: docs/protocol.md.
//
// Every message is a 4-byte header followed by a payload:
//   u8 type, u24 payload length (big-endian)
// All multi-byte integers are big-endian (Java's DataInputStream order).
#pragma once

#define BB9780_PROTO_VERSION 4
#define BB9780_DEFAULT_PORT 7070
#define BB9780_HEADER_SIZE 4

// Phone -> ESP32
#define BB9780_MSG_HELLO 0x01   // u8 version, u16 screen_w, u16 screen_h, u8 flags (BB9780_HELLO_*)
#define BB9780_MSG_POINTER 0x02 // u16 x, u16 y, u8 pressed (framebuffer coordinates)
#define BB9780_MSG_KEY 0x03     // u32 code, u8 pressed
#define BB9780_MSG_PING 0x04    // u32 token: the other side answers PONG with the same token
#define BB9780_MSG_PONG 0x05    // u32 token
#define BB9780_MSG_NAV 0x06     // s16 dx, s16 dy, u8 flags (BB9780_NAV_*): raw trackpad units, encoder mode only
#define BB9780_MSG_ACK 0x07     // u32 seq: the frame ending in SYNC seq is on screen (HELLO_FRAME_ACKS)
#define BB9780_MSG_KEEPALIVE 0x08 // empty, ignored: frequent uplink traffic keeps the phone's Wi-Fi awake
#define BB9780_MSG_SPEEDTEST 0x09 // u32 bytes: send that many bytes of FILL payload (link speed test)

// ESP32 -> phone (PING/PONG are shared)
#define BB9780_MSG_WELCOME 0x81 // u8 version, u16 fb_w, u16 fb_h
#define BB9780_MSG_TILE 0x82    // u16 x, u16 y, u16 w, u16 h, u8 encoding, pixel data
#define BB9780_MSG_STATE 0x83   // u8 flags (BB9780_STATE_*)
#define BB9780_MSG_SYNC 0x84    // u32 seq: tiles so far form a consistent picture, repaint now
#define BB9780_MSG_VIBRATE 0x85 // u16 ms
#define BB9780_MSG_TONE 0x86    // u16 hz, u16 ms, u8 volume 0-100
#define BB9780_MSG_NAV_MODE 0x87 // u8 mode (BB9780_NAV_MODE_*): how the phone's trackpad navigates
#define BB9780_MSG_FILL 0x88     // filler for SPEEDTEST, discarded
#define BB9780_MSG_MOVE 0x89     // u16 sx, u16 sy, u16 w, u16 h, u16 dx, u16 dy: copy pixels already on the phone (HELLO_MOVES)

#define BB9780_HELLO_BIG_ENDIAN 0x01 // phone wants RGB565 pixels most significant byte first
#define BB9780_HELLO_FRAME_ACKS 0x02 // phone ACKs every SYNC: the ESP32 keeps few frames in flight
#define BB9780_HELLO_MOVES 0x04      // phone handles MOVE (scrolled content is moved, not resent)
#define BB9780_HELLO_PACK 0x08       // phone decodes BB9780_ENC_PACK tiles

#define BB9780_STATE_DISPLAY_ON 0x01

// Trackpad modes, chosen by the ESP32 (NAV_MODE)
#define BB9780_NAV_MODE_POINTER 0 // phone draws a cursor and sends POINTER; click = touch
#define BB9780_NAV_MODE_ENCODER 1 // no cursor; phone sends NAV (roll = focus next/prev, click = enter)

#define BB9780_NAV_PRESSED 0x01 // NAV flags: trackpad held down

#define BB9780_TILE_HEADER_SIZE 9
#define BB9780_ENC_RAW 0 // w*h RGB565 pixels, row by row
#define BB9780_ENC_RLE 1 // PackBits on 16-bit pixels, runs may cross rows:
                         //   c < 128:  c+1 literal pixels follow
                         //   c >= 128: one pixel follows, repeated c-126 times (2..129)
#define BB9780_ENC_PACK 2 // palette, long runs, copies from the row above: see bb9780_codec.c

// Key codes in BB9780_MSG_KEY: Unicode code points, except these control
// keys, which use the same values as LVGL's LV_KEY_*.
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
