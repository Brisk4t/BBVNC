package com.brisk4t.bbdisplay;

import net.rim.device.api.ui.Font;
import net.rim.device.api.ui.component.LabelField;
import net.rim.device.api.ui.component.SeparatorField;
import net.rim.device.api.ui.container.MainScreen;

/** How the trackpad and keys work, and how to set up a computer. */
final class HelpScreen extends MainScreen {
    HelpScreen() {
        setTitle("Help");
        section("Trackpad and keys",
                "Roll: move the cursor. Click: click or touch.\n"
                + "Alt + click: right click. Shift + roll: scroll wheel.\n"
                + "Alt + roll: arrow keys.\n"
                + "Typing: sent as keys. Back: Esc.\n"
                + "Menu: Right click, Function key (F1 to F12), Ctrl + next key, Tab.\n"
                + "To leave: Menu > Disconnect.");
        section("ESP32 displays",
                "The ESP32 runs a VNC server (port 5900). It chooses how the trackpad works on each screen: a "
                + "cursor, or moving between items (roll to move, click to select), and can make the phone "
                + "vibrate or beep.");
        section("Computers",
                "Any VNC server works if it allows a plain VNC password or no password; the phone can't do TLS "
                + "or vendor logins. A screen bigger than the phone's scrolls to follow the cursor. The clipboard "
                + "is shared both ways (plain text).\n"
                + "Easiest: install TigerVNC, set a password with vncpasswd, then run tools/phone-display.sh from "
                + "the LVGL_9780 project. It makes a screen the phone's size (480x360): an extra monitor beside "
                + "an X11 desktop, or a desktop of its own. Connect to the computer's address on port 5900.");
    }

    private void section(String heading, String body) {
        LabelField h = new LabelField(heading, LabelField.NON_FOCUSABLE);
        h.setFont(h.getFont().derive(Font.BOLD));
        add(h);
        add(new LabelField(body, LabelField.FOCUSABLE)); // focusable, so the trackpad scrolls through them
        add(new SeparatorField());
    }
}
