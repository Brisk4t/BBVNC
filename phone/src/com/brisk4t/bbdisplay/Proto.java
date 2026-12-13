package com.brisk4t.bbdisplay;

/**
 * Wire protocol constants; must match bb9780_protocol.h on the ESP32.
 * Messages: u8 type, u24 big-endian payload length, payload.
 */
final class Proto {
    static final int VERSION = 4;

    // Phone -> ESP32
    static final int HELLO = 0x01;   // u8 version, u16 w, u16 h, u8 flags
    static final int POINTER = 0x02; // u16 x, u16 y, u8 pressed
    static final int KEY = 0x03;     // u32 code, u8 pressed
    static final int PING = 0x04;    // u32 token
    static final int PONG = 0x05;    // u32 token
    static final int NAV = 0x06;     // s16 dx, s16 dy, u8 flags (encoder mode)
    static final int ACK = 0x07;     // u32 seq of the SYNC now on screen
    static final int KEEPALIVE = 0x08; // empty, ignored by the ESP32 (sent by 0.3.0-0.3.3)
    static final int SPEEDTEST = 0x09; // u32 bytes of FILL payload wanted

    // ESP32 -> phone
    static final int WELCOME = 0x81; // u8 version, u16 fb_w, u16 fb_h
    static final int TILE = 0x82;    // u16 x, u16 y, u16 w, u16 h, u8 encoding, pixels
    static final int STATE = 0x83;   // u8 flags
    static final int SYNC = 0x84;    // u32 seq (absent before version 3): repaint now
    static final int VIBRATE = 0x85; // u16 ms
    static final int TONE = 0x86;    // u16 hz, u16 ms, u8 volume
    static final int NAV_MODE = 0x87; // u8 mode
    static final int FILL = 0x88;     // speed test filler, discarded
    static final int MOVE = 0x89;     // u16 sx, sy, w, h, dx, dy: copy pixels already on screen

    static final int HELLO_BIG_ENDIAN = 0x01;
    static final int HELLO_FRAME_ACKS = 0x02;
    static final int HELLO_MOVES = 0x04;
    static final int HELLO_PACK = 0x08;
    static final int STATE_DISPLAY_ON = 0x01;
    static final int NAV_POINTER = 0; // cursor + POINTER
    static final int NAV_ENCODER = 1; // no cursor, NAV: roll = focus next/prev, click = enter
    static final int NAV_PRESSED = 0x01;
    static final int ENC_RAW = 0;
    static final int ENC_RLE = 1;
    static final int ENC_PACK = 2;
    static final int TILE_HEADER = 9;

    // Control key codes (same values as LVGL's LV_KEY_*)
    static final int KEY_UP = 17;
    static final int KEY_DOWN = 18;
    static final int KEY_RIGHT = 19;
    static final int KEY_LEFT = 20;
    static final int KEY_ESC = 27;
    static final int KEY_DEL = 127;
    static final int KEY_BACKSPACE = 8;
    static final int KEY_ENTER = 10;
    static final int KEY_NEXT = 9;
    static final int KEY_PREV = 11;
    static final int KEY_HOME = 2;
    static final int KEY_END = 3;

    private Proto() {
    }
}
