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
 * Full-screen view of the remote display: an ESP32 or a VNC server. The ESP32
 * picks the trackpad mode: pointer (a cursor, click = touch) or encoder
 * (roll = focus next/previous, click = enter); over VNC it is always a mouse.
 * Typed characters are sent as keys; Alt + trackpad sends arrow keys. Over
 * VNC, Shift + trackpad scrolls and Alt + click is a right click. Back is sent
 * as Esc, so leave with Menu, Disconnect.
 */
final class DisplayScreen extends FullScreen implements Link.NavListener {
    private static final int MAX_ARROWS_PER_EVENT = 3;

    private final Settings settings;
    private final Frame frame = new Frame();
    private final Remote link;
    private final VncLink vnc; // the same object as link over VNC, else null
    private final Pointer pointer = new Pointer();
    private final int[] step = new int[2];
    private boolean pressed;
    private int navMode = Proto.NAV_POINTER; // UI thread only
    private boolean attached;
    private boolean inFront; // not covered by a menu or popup: our trackpad settings apply
    private int glideId = -1; // the repeating cursor animation, while attached

    // ~60 times a second: move the drawn cursor toward its target, and tell the ESP32 where it is
    private final Runnable glide = new Runnable() {
        public void run() {
            if (navMode == Proto.NAV_POINTER && frame.glide()) {
                link.sendPointer(frame.cursorX(), frame.cursorY(), pressed);
            }
        }
    };

    DisplayScreen(Settings settings, Connection c) {
        super(Screen.DEFAULT_MENU);
        this.settings = settings;
        add(frame);
        frame.setShowStats(settings.showStats);
        if (c.type == Connection.VNC) {
            vnc = new VncLink(c.host, c.port, c.password, frame);
            link = vnc;
        }
        else {
            vnc = null;
            link = new Link(c.host, c.port, frame, this);
        }
        link.setKeepAwake(settings.keepAwake);
        pointer.setSpeed(settings.cursorSpeed);
        link.setPointer(pointer);
    }

    protected void onUiEngineAttached(boolean attached) {
        super.onUiEngineAttached(attached);
        this.attached = attached;
        inFront = attached;
        applyTrackpadFilter();
        UiApplication app = UiApplication.getUiApplication();
        if (attached) {
            link.start();
            glideId = app.invokeLater(glide, 16, true);
        }
        else {
            link.stop();
            if (glideId != -1) {
                app.cancelInvokeLater(glideId);
                glideId = -1;
            }
        }
    }

    // Menus and popups get the phone's usual trackpad feel
    protected void onObscured() {
        super.onObscured();
        inFront = false;
        applyTrackpadFilter();
    }

    protected void onExposed() {
        super.onExposed();
        inFront = attached;
        applyTrackpadFilter();
    }

    // ---- trackpad mode (chosen by the ESP32) -------------------------------

    public void navModeChanged(final int mode) {
        UiApplication.getUiApplication().invokeLater(new Runnable() {
            public void run() {
                navMode = mode;
                pressed = false; // the ESP32 releases held buttons on a switch
                frame.setPressed(false);
                frame.setCursorVisible(mode == Proto.NAV_POINTER);
                pointer.reset();
                applyTrackpadFilter();
            }
        });
    }

    // Pointer: unfiltered, every movement at once; Pointer does its own
    // acceleration. Encoder, and whenever this screen is not in front: the
    // user's system filter, tuned for stepping through lists. (Not the app's
    // current filter: older versions could leave the pointer one set.)
    // Sensitivity always stays the user's, set explicitly: 0.5.0 raised it
    // for the cursor, which made the 9780's trackpad report less movement,
    // and SENSITIVITY_UNSET may not undo that.
    private void applyTrackpadFilter() {
        if (!Trackball.isSupported()) {
            return;
        }
        Trackball.setFilter(inFront && navMode == Proto.NAV_POINTER ? Trackball.FILTER_NO_TIME_WINDOW
                                                                    : Trackball.getFilterForSystem());
        Trackball.setSensitivityX(Trackball.getSensitivityXForSystem());
        Trackball.setSensitivityY(Trackball.getSensitivityYForSystem());
    }

    // ---- trackpad --------------------------------------------------------

    protected boolean navigationMovement(int dx, int dy, int status, int time) {
        if ((status & KeypadListener.STATUS_ALT) != 0) {
            arrows(dx, Proto.KEY_RIGHT, Proto.KEY_LEFT);
            arrows(dy, Proto.KEY_DOWN, Proto.KEY_UP);
        }
        else if (vnc != null && (status & KeypadListener.STATUS_SHIFT) != 0) {
            vnc.scroll(dx, dy); // like two-finger scrolling on a laptop touchpad
        }
        else if (navMode == Proto.NAV_ENCODER) {
            link.sendNav(dx, dy, pressed);
        }
        else {
            pointer.move(dx, dy, time, step);
            frame.moveCursor(step[0], step[1]); // the glide draws it and tells the ESP32
        }
        return true;
    }

    private void arrows(int d, int positiveKey, int negativeKey) {
        int count = Math.min(d < 0 ? -d : d, MAX_ARROWS_PER_EVENT);
        for (int i = 0; i < count; i++) {
            tapKey(d > 0 ? positiveKey : negativeKey);
        }
    }

    protected boolean navigationClick(int status, int time) {
        if (vnc != null && (status & KeypadListener.STATUS_ALT) != 0) {
            vnc.setClickButton(Rfb.BUTTON_RIGHT);
        }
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
        frame.snap(); // press and release land where the cursor was heading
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

    // Groups 0x10000 apart get a separator: remote input, view, tests, leaving
    protected void makeMenu(Menu menu, int instance) {
        if (vnc != null) {
            // The phone has no second button, F keys or Ctrl
            menu.add(new MenuItem("Right click", 0x10, 0x10) {
                public void run() {
                    vnc.rightClick();
                }
            });
            menu.add(new MenuItem("Function key...", 0x20, 0x20) {
                public void run() {
                    UiApplication.getUiApplication().pushScreen(new FKeyPopup(vnc));
                }
            });
            menu.add(new MenuItem("Ctrl + next key", 0x30, 0x30) {
                public void run() {
                    vnc.ctrlNextKey();
                }
            });
        }
        menu.add(new MenuItem("Send Tab", 0x40, 0x40) {
            public void run() {
                tapKey(Proto.KEY_NEXT);
            }
        });

        if (navMode == Proto.NAV_POINTER) {
            menu.add(new MenuItem("Cursor speed...", 0x10010, 0x10010) {
                public void run() {
                    UiApplication.getUiApplication().pushScreen(new SpeedPopup(settings.cursorSpeed,
                                                                               new SpeedPopup.Listener() {
                        public void speedChanged(int speed) {
                            settings.cursorSpeed = speed;
                            pointer.setSpeed(speed);
                            settings.save();
                        }
                    }));
                }
            });
        }
        menu.add(new MenuItem(settings.showStats ? "Hide statistics" : "Show statistics", 0x10020, 0x10020) {
            public void run() {
                settings.showStats = !settings.showStats;
                frame.setShowStats(settings.showStats);
                settings.save();
            }
        });
        menu.add(new MenuItem(settings.keepAwake ? "Let Wi-Fi doze (saves battery)" : "Keep Wi-Fi awake (faster)",
                              0x10030, 0x10030) {
            public void run() {
                settings.keepAwake = !settings.keepAwake;
                link.setKeepAwake(settings.keepAwake);
                settings.save();
            }
        });

        if (vnc == null) {
            menu.add(new MenuItem("Test link speed", 0x20010, 0x20010) {
                public void run() {
                    ((Link) link).startSpeedTest(); // the ESP32 has a filler message for this; VNC doesn't
                }
            });
        }
        menu.add(new MenuItem("Test drawing speed", 0x20020, 0x20020) {
            public void run() {
                link.showResult("Testing drawing speed...");
                new Thread() {
                    public void run() {
                        link.showResult(frame.benchmark());
                    }
                }.start();
            }
        });

        menu.add(new MenuItem("Help", 0x30010, 0x30010) {
            public void run() {
                UiApplication.getUiApplication().pushScreen(new HelpScreen());
            }
        });
        menu.add(new MenuItem("Disconnect", 0x30020, 0x30020) {
            public void run() {
                close();
            }
        });
    }
}
