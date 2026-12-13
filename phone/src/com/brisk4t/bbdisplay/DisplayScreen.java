package com.brisk4t.bbdisplay;

import net.rim.device.api.system.Characters;
import net.rim.device.api.system.KeypadListener;
import net.rim.device.api.ui.MenuItem;
import net.rim.device.api.ui.Screen;
import net.rim.device.api.ui.Trackball;
import net.rim.device.api.ui.UiApplication;
import net.rim.device.api.ui.component.Menu;
import net.rim.device.api.ui.container.FullScreen;

/**
 * Full-screen view of the ESP32 display. The ESP32 picks the trackpad mode:
 * pointer (a cursor, click = touch) or encoder (roll = focus next/previous,
 * click = enter). Typed characters are sent as keys; Alt + trackpad sends
 * arrow keys in both modes. Back is sent as Esc, so leave with Menu, Disconnect.
 */
final class DisplayScreen extends FullScreen implements Link.NavListener {
    static final int[] SPEEDS = {2, 3, 5};
    static final String[] SPEED_NAMES = {"slow", "normal", "fast"};
    private static final int MAX_ARROWS_PER_EVENT = 3;

    private final Settings settings;
    private final Frame frame = new Frame();
    private final Link link;
    private boolean pressed;
    private int navMode = Proto.NAV_POINTER; // UI thread only
    private boolean attached;

    DisplayScreen(Settings settings) {
        super(Screen.DEFAULT_MENU);
        this.settings = settings;
        add(frame);
        frame.setShowStats(settings.showStats);
        link = new Link(settings.host, settings.port, frame, this);
        link.keepAwake = settings.keepAwake;
    }

    protected void onUiEngineAttached(boolean attached) {
        super.onUiEngineAttached(attached);
        this.attached = attached;
        if (attached) {
            applyTrackpadFilter();
            link.start();
        }
        else {
            link.stop();
            if (Trackball.isSupported()) {
                Trackball.setFilter(Trackball.getFilterForSystem()); // back to the user's setting
            }
        }
    }

    // ---- trackpad mode (chosen by the ESP32) -------------------------------

    public void navModeChanged(final int mode) {
        UiApplication.getUiApplication().invokeLater(new Runnable() {
            public void run() {
                navMode = mode;
                pressed = false; // the ESP32 releases held buttons on a switch
                frame.setPressed(false);
                frame.setCursorVisible(mode == Proto.NAV_POINTER);
                applyTrackpadFilter();
            }
        });
    }

    // Pointer: unfiltered, every movement at once. Encoder: the system-wide
    // filter, tuned for stepping through lists like the phone's menus. (Not the
    // app's current filter: older versions could leave the pointer one set.)
    private void applyTrackpadFilter() {
        if (attached && Trackball.isSupported()) {
            Trackball.setFilter(navMode == Proto.NAV_POINTER ? Trackball.FILTER_NO_TIME_WINDOW
                                                             : Trackball.getFilterForSystem());
        }
    }

    // ---- trackpad --------------------------------------------------------

    protected boolean navigationMovement(int dx, int dy, int status, int time) {
        if ((status & KeypadListener.STATUS_ALT) != 0) {
            arrows(dx, Proto.KEY_RIGHT, Proto.KEY_LEFT);
            arrows(dy, Proto.KEY_DOWN, Proto.KEY_UP);
        }
        else if (navMode == Proto.NAV_ENCODER) {
            link.sendNav(dx, dy, pressed);
        }
        else if (frame.moveCursor(accelerate(dx), accelerate(dy))) {
            link.sendPointer(frame.cursorX(), frame.cursorY(), pressed);
        }
        return true;
    }

    // Trackpad units are coarse: scale by speed, and more for fast flicks
    private int accelerate(int d) {
        int magnitude = d < 0 ? -d : d;
        return d * SPEEDS[settings.speed] * (2 + magnitude) / 2;
    }

    private void arrows(int d, int positiveKey, int negativeKey) {
        int count = Math.min(d < 0 ? -d : d, MAX_ARROWS_PER_EVENT);
        for (int i = 0; i < count; i++) {
            tapKey(d > 0 ? positiveKey : negativeKey);
        }
    }

    protected boolean navigationClick(int status, int time) {
        setPressed(true);
        return true;
    }

    protected boolean navigationUnclick(int status, int time) {
        setPressed(false);
        return true;
    }

    private void setPressed(boolean p) {
        pressed = p;
        if (navMode == Proto.NAV_ENCODER) {
            link.sendNav(0, 0, p);
            return;
        }
        frame.setPressed(p);
        link.sendPointer(frame.cursorX(), frame.cursorY(), p);
    }

    // ---- keyboard --------------------------------------------------------

    protected boolean keyChar(char c, int status, int time) {
        int code;
        switch (c) {
        case Characters.ESCAPE:
            code = Proto.KEY_ESC;
            break;
        case Characters.ENTER:
            code = Proto.KEY_ENTER;
            break;
        case Characters.BACKSPACE:
            code = Proto.KEY_BACKSPACE;
            break;
        case Characters.DELETE:
            code = Proto.KEY_DEL;
            break;
        default:
            code = c;
            break;
        }
        if (code < 8) {
            return super.keyChar(c, status, time);
        }
        tapKey(code);
        return true;
    }

    private void tapKey(int code) {
        link.sendKey(code, true);
        link.sendKey(code, false);
    }

    // ---- menu ------------------------------------------------------------

    protected void makeMenu(Menu menu, int instance) {
        if (navMode == Proto.NAV_POINTER) {
            menu.add(new MenuItem("Cursor speed: " + SPEED_NAMES[settings.speed], 10, 10) {
                public void run() {
                    settings.speed = (settings.speed + 1) % SPEEDS.length;
                    settings.save();
                }
            });
        }
        menu.add(new MenuItem(settings.showStats ? "Hide statistics" : "Show statistics", 20, 20) {
            public void run() {
                settings.showStats = !settings.showStats;
                frame.setShowStats(settings.showStats);
                settings.save();
            }
        });
        menu.add(new MenuItem(settings.keepAwake ? "Let Wi-Fi doze (saves battery)" : "Keep Wi-Fi awake (faster)", 25, 25) {
            public void run() {
                settings.keepAwake = !settings.keepAwake;
                link.keepAwake = settings.keepAwake;
                settings.save();
            }
        });
        menu.add(new MenuItem("Test link speed", 26, 26) {
            public void run() {
                link.startSpeedTest();
            }
        });
        menu.add(new MenuItem("Test drawing speed", 27, 27) {
            public void run() {
                link.showResult("Testing drawing speed...");
                new Thread() {
                    public void run() {
                        link.showResult(frame.benchmark());
                    }
                }.start();
            }
        });
        menu.add(new MenuItem("Send Tab", 30, 30) {
            public void run() {
                tapKey(Proto.KEY_NEXT);
            }
        });
        menu.add(new MenuItem("Disconnect", 100, 100) {
            public void run() {
                close();
            }
        });
    }
}
