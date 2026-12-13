package com.brisk4t.bbdisplay;

import net.rim.device.api.ui.UiApplication;

/** BB Display: the phone as screen, trackpad and keyboard for an ESP32 running LVGL, or a VNC viewer. */
public final class BBDisplayApp extends UiApplication {
    public static void main(String[] args) {
        new BBDisplayApp().enterEventDispatcher();
    }

    private BBDisplayApp() {
        pushScreen(new HomeScreen());
    }
}
