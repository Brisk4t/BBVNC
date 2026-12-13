package com.brisk4t.bbdisplay;

/** Key codes and trackpad modes shared with the ESP32 (bb9780_protocol.h). */
final class Proto {
    // Trackpad modes the ESP32 chooses
    static final int NAV_POINTER = 0; // cursor and mouse events
    static final int NAV_ENCODER = 1; // no cursor; rolls and clicks go to the ESP32 as encoder input

    // Control key codes (same values as LVGL's LV_KEY_*); other keys are Unicode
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
