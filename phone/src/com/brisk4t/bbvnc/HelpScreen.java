package com.brisk4t.bbvnc;

import net.rim.device.api.system.ApplicationDescriptor;
import net.rim.device.api.system.Clipboard;
import net.rim.device.api.ui.MenuItem;
import net.rim.device.api.ui.component.Dialog;
import net.rim.device.api.ui.component.LabelField;
import net.rim.device.api.ui.component.Menu;
import net.rim.device.api.ui.container.MainScreen;

/** How to connect, the controls, and where the project lives. */
final class HelpScreen extends MainScreen {
    static final String REPO = "https://github.com/Brisk4t/BBVNC";

    HelpScreen() {
        Theme.apply(this, "Help");

        section("Connecting",
                "Pick a connection on the start screen; its menu adds, edits and deletes them. "
                + "The link reconnects by itself if it drops. To leave, Menu > Disconnect.");

        add(Theme.heading("Trackpad and keys"));
        row("Roll", "move the cursor");
        row("Click", "left click (a touch on an ESP32)");
        row("Alt + click", "right click");
        row("Shift + roll", "scroll wheel");
        row("Alt + roll", "arrow keys");
        row("Typing", "sent as keys; Back is Esc");
        row("Menu", "Right click, Function key (F1-F12), Ctrl + next key, Tab");
        add(Theme.separator());

        section("Computers",
                "Any VNC server that allows a VNC password or none (not TLS or vendor logins). A screen bigger "
                + "than the phone's follows the cursor. The clipboard is shared both ways, as plain text.\n"
                + "For a screen the phone's size, run tools/phone-display.sh from the project on a computer "
                + "with TigerVNC.");

        section("ESP32 displays",
                "Join the ESP32's Wi-Fi, then open ESP32 display (192.168.4.1, port 5900). The ESP32 chooses "
                + "whether the trackpad moves a cursor or moves between items (roll to move, click to select).");

        add(Theme.heading("About"));
        add(Theme.label("BBVNC " + version(), LabelField.FOCUSABLE));
        add(Theme.links(REPO));
        add(Theme.hint("On the link, the menu can open it in the browser; Menu > Copy link copies it."));
    }

    private void section(String heading, String body) {
        add(Theme.heading(heading));
        add(Theme.label(body, LabelField.FOCUSABLE)); // focusable, so the trackpad scrolls through them
        add(Theme.separator());
    }

    // One control: the keys, then what they do
    private void row(String keys, String does) {
        add(Theme.label(keys + ":  " + does, LabelField.FOCUSABLE));
    }

    private static String version() {
        try {
            return ApplicationDescriptor.currentApplicationDescriptor().getVersion();
        }
        catch (Throwable t) {
            return "";
        }
    }

    protected void makeMenu(Menu menu, int instance) {
        menu.add(new MenuItem("Copy link", 0x10, 0x10) {
            public void run() {
                Clipboard.getClipboard().put(REPO);
                Dialog.inform("Copied " + REPO);
            }
        });
        super.makeMenu(menu, instance);
    }

    protected boolean onSavePrompt() {
        return true;
    }
}
