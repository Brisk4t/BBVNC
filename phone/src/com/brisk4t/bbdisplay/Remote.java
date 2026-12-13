package com.brisk4t.bbdisplay;

/**
 * What the display screen drives: the ESP32 link (Link) or a VNC server
 * (VncLink). Send methods may be called from any thread.
 */
interface Remote {
    void start();

    void stop();

    /** The cursor, in remote framebuffer coordinates, and whether the trackpad is held down. */
    void sendPointer(int x, int y, boolean pressed);

    /** A key: a Unicode code point or one of Proto.KEY_*. */
    void sendKey(int code, boolean pressed);

    /** Encoder mode (ESP32 only): raw trackpad movement and whether it is held. */
    void sendNav(int dx, int dy, boolean pressed);

    /** Shows a message in the banner for a few seconds. */
    void showResult(String text);

    void setKeepAwake(boolean on);

    /** Cursor diagnostics for the statistics line. */
    void setPointer(Pointer pointer);
}
