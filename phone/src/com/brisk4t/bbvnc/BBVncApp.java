package com.brisk4t.bbvnc;

import net.rim.device.api.ui.UiApplication;

/** BBVNC: a VNC viewer for the BlackBerry, for computers and ESP32 displays. */
public final class BBVncApp extends UiApplication {
    public static void main(String[] args) {
        new BBVncApp().enterEventDispatcher();
    }

    private BBVncApp() {
        pushScreen(new HomeScreen());
    }
}
