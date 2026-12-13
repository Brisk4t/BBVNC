package com.brisk4t.bbdisplay;

import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.util.Timer;
import java.util.TimerTask;

import javax.microedition.io.Connector;
import javax.microedition.io.SocketConnection;

import net.rim.device.api.system.Alert;
import net.rim.device.api.system.Clipboard;

/**
 * The link to a VNC server: an ESP32 running the esp_lcd_bb9780 driver, or any
 * computer (TigerVNC, wayvnc, x11vnc, macOS Screen Sharing, ...). Connects
 * (and reconnects), decodes updates into the Frame and sends the trackpad and
 * keyboard as a mouse and X keysyms. Two update requests are kept
 * outstanding, so the next update can start while one is being drawn, but
 * updates never queue up further ahead of what the phone can show.
 *
 * The ESP32 also speaks private extensions (bb9780_protocol.h): pack tiles,
 * and messages for the trackpad mode, vibration, tones, pings and encoder
 * rolls. Other servers simply never send them.
 */
final class VncLink implements Runnable, Rfb.Sink {
    /** Told when the ESP32 switches the trackpad between cursor and encoder (Proto.NAV_*). */
    interface NavListener {
        void navModeChanged(int mode);
    }

    // Most compact first: pack (ESP32), Tight (with JPEG for photo-like areas),
    // ZRLE; then the simple ones every server has
    private static final int JPEG_QUALITY = 8;  // 0-9
    private static final int COMPRESS_LEVEL = 6; // 0-9: Wi-Fi is slow, the server's CPU isn't
    private static final int[] ENCODINGS = {
        Rfb.ENC_PACK, Rfb.ENC_TIGHT, Rfb.ENC_ZRLE, Rfb.ENC_COPYRECT, Rfb.ENC_HEXTILE, Rfb.ENC_RRE, Rfb.ENC_RAW,
        Rfb.ENC_CURSOR, Rfb.ENC_DESKTOP_SIZE, Rfb.ENC_LAST_RECT, Rfb.ENC_BB_EXT,
        Rfb.ENC_JPEG_QUALITY_0 + JPEG_QUALITY, Rfb.ENC_COMPRESS_LEVEL_0 + COMPRESS_LEVEL};
    // The phone's Wi-Fi sleeps between beacons (100 ms) when idle, which delays
    // everything sent to it; frequent tiny transmissions keep it awake. To an
    // ESP32 those are pings, one at a time, so they can never pile up in the
    // send buffer ahead of update requests.
    private static final int KEEP_AWAKE_MS = 20;
    private static final int PING_EVERY_MS = 1000; // to an ESP32, when not keeping awake
    private static final int SILENT_MS = 8000;     // no PONG for this long: the link is stuck, reconnect
    private static final int REQUESTS_AHEAD = 2;

    // X keysyms
    private static final int XK_BACKSPACE = 0xff08;
    private static final int XK_TAB = 0xff09;
    private static final int XK_RETURN = 0xff0d;
    private static final int XK_ESCAPE = 0xff1b;
    private static final int XK_DELETE = 0xffff;
    private static final int XK_HOME = 0xff50;
    private static final int XK_LEFT = 0xff51;
    private static final int XK_UP = 0xff52;
    private static final int XK_RIGHT = 0xff53;
    private static final int XK_DOWN = 0xff54;
    private static final int XK_END = 0xff57;
    private static final int XK_LEFT_TAB = 0xfe20;
    private static final int XK_CONTROL_L = 0xffe3;
    static final int XK_F1 = 0xffbe; // F2 to F12 follow

    private final String host;
    private final int port;
    private final String password;
    private final Frame frame;
    private final NavListener navListener;
    private volatile boolean stopped;
    private volatile boolean keepAwake;
    private volatile Pointer pointer;
    private Timer timer;

    private final Object outLock = new Object();
    private SocketConnection conn; // outLock
    private DataInputStream in;    // outLock
    private DataOutputStream out;  // outLock
    private volatile boolean live;
    private volatile long lastTx;

    private Rfb rfb;
    private boolean fullNext; // ask for the whole screen next (after a resize)
    private volatile boolean extServer; // the server sent a BB9780 message: it's an ESP32
    private int navMode = Proto.NAV_POINTER;
    private volatile int rttMs;
    private final RimJpeg jpeg = new RimJpeg();
    private volatile String lastClip; // the clipboard as last sent or received
    private volatile boolean pingOut; // a ping is waiting for its PONG
    private volatile long pingSent;
    private volatile long pongAt;

    // The mouse as last sent
    private volatile int mx, my, buttons;
    private volatile int clickButton = Rfb.BUTTON_LEFT; // what a trackpad click presses
    private volatile boolean ctrlNext;  // the next key is sent with Ctrl
    private boolean ctrlDown;           // Ctrl is held for the key that is down

    // Statistics, reset every second
    private volatile int bytes;
    private volatile int updates;
    private volatile int decodeMs;
    private volatile long resultUntil;

    VncLink(String host, int port, String password, Frame frame, NavListener navListener) {
        this.host = host;
        this.port = port;
        this.password = password;
        this.frame = frame;
        this.navListener = navListener;
    }

    public void setKeepAwake(boolean on) {
        keepAwake = on;
    }

    public void setPointer(Pointer p) {
        pointer = p;
    }

    public void start() {
        new Thread(this).start();
        timer = new Timer();
        timer.schedule(new TimerTask() {
            public void run() {
                tick();
            }
        }, 1000, 1000);
        timer.schedule(new TimerTask() {
            public void run() {
                pingOrKeepAwake();
            }
        }, KEEP_AWAKE_MS, KEEP_AWAKE_MS);
    }

    public void stop() {
        stopped = true;
        if (timer != null) {
            timer.cancel();
        }
        closeConnection();
    }

    // ---- connection loop -------------------------------------------------

    public void run() {
        boolean first = true;
        while (!stopped) {
            frame.setStatus((first ? "Connecting to VNC " : "Reconnecting to VNC ") + host + ":" + port + "...");
            String reason;
            try {
                session();
                reason = "closed";
            }
            catch (OutOfMemoryError e) {
                reason = "the remote screen is too big for the phone; make it smaller (e.g. 480x360)";
            }
            catch (Exception e) {
                reason = (e.getMessage() != null) ? e.getMessage() : e.toString();
            }
            closeConnection();
            if (stopped) {
                break;
            }
            frame.setStatus("No VNC link (" + reason + "), retrying...");
            first = false;
            try {
                Thread.sleep(3000);
            }
            catch (InterruptedException e) {
                // retry now
            }
        }
    }

    private void session() throws IOException {
        SocketConnection c = (SocketConnection) Connector.open(
            "socket://" + host + ":" + port + ";interface=wifi", Connector.READ_WRITE, true);
        DataInputStream i = new DataInputStream(new CountingInput(c.openInputStream()));
        DataOutputStream o = c.openDataOutputStream();
        synchronized (outLock) {
            conn = c;
            in = i;
            out = o;
        }
        if (stopped) {
            return;
        }
        try {
            c.setSocketOption(SocketConnection.DELAY, 0);
            c.setSocketOption(SocketConnection.RCVBUF, 65535);
        }
        catch (Exception e) {
            // not fatal
        }

        // The handshake writes directly: nothing else sends until live
        extServer = false;
        pingOut = false;
        pongAt = 0;
        setNavMode(Proto.NAV_POINTER); // until an ESP32 says otherwise
        rfb = Rfb.connect(i, o, password, frame.bigEndian, ENCODINGS);
        rfb.jpeg = jpeg;
        lastClip = clipboardText(); // only changes made from now on are sent
        frame.setFbSize(rfb.width, rfb.height);
        mx = frame.cursorX(); // where the phone's cursor is, so keep-awake events don't move it
        my = frame.cursorY();
        frame.setStatus(null);
        showResult(rfb.name + " " + rfb.width + "x" + rfb.height);
        live = true;
        send(Rfb.updateRequest(false, 0, 0, rfb.width, rfb.height));
        for (int k = 1; k < REQUESTS_AHEAD; k++) {
            send(Rfb.updateRequest(true, 0, 0, rfb.width, rfb.height));
        }
        while (!stopped) {
            rfb.readMessage(this);
        }
    }

    // ---- Rfb.Sink: on the link thread ------------------------------------

    public void desktopSize(int w, int h) {
        frame.setFbSize(w, h);
        fullNext = true;
    }

    public void pixels(int x, int y, int w, int h, byte[] px) {
        long t0 = System.currentTimeMillis();
        frame.putTile(x, y, w, h, px);
        decodeMs += (int) (System.currentTimeMillis() - t0);
    }

    public void copy(int sx, int sy, int w, int h, int dx, int dy) {
        frame.move(sx, sy, w, h, dx, dy);
    }

    // Show it, then ask for the next: the server sends it once something changes
    public void updateDone() {
        frame.flush();
        updates++;
        boolean full = fullNext;
        fullNext = false;
        send(Rfb.updateRequest(!full, 0, 0, rfb.width, rfb.height));
    }

    public void bell() {
        Alert.startVibrate(100);
    }

    // The computer's clipboard becomes the phone's
    public void cutText(String text) {
        lastClip = text;
        try {
            Clipboard.getClipboard().put(text);
        }
        catch (Exception e) {
            // the clipboard refused it: not worth dropping the link
        }
    }

    private static String clipboardText() {
        try {
            Object o = Clipboard.getClipboard().get();
            return o != null ? o.toString() : null;
        }
        catch (Exception e) {
            return null;
        }
    }

    // Sends the phone's clipboard when it has changed (computers only: the ESP32 has none)
    private void syncClipboard() {
        if (!live || extServer) {
            return;
        }
        String c = clipboardText();
        if (c != null && !c.equals(lastClip)) {
            lastClip = c;
            send(Rfb.cutText(c));
        }
    }

    // The ESP32's extension messages
    public void ext(int kind, byte[] p) {
        extServer = true;
        switch (kind) {
        case Rfb.EXT_NAV_MODE:
            if (p.length >= 1) {
                setNavMode(p[0] == Proto.NAV_ENCODER ? Proto.NAV_ENCODER : Proto.NAV_POINTER);
            }
            break;
        case Rfb.EXT_VIBRATE:
            if (p.length >= 2) {
                Alert.startVibrate(u16(p, 0));
            }
            break;
        case Rfb.EXT_TONE:
            if (p.length >= 5) {
                try {
                    Alert.startAudio(new short[] {(short) u16(p, 0), (short) u16(p, 2)}, p[4] & 0xFF);
                }
                catch (Exception e) {
                    // no audio on this device, or it's muted
                }
            }
            break;
        case Rfb.EXT_STATE:
            if (p.length >= 1) {
                frame.setDisplayOn((p[0] & 1) != 0);
            }
            break;
        case Rfb.EXT_PING:
            send(Rfb.ext(Rfb.EXT_PONG, p)); // same token back
            break;
        case Rfb.EXT_PONG:
            // The token is our send time, so every PONG gives a round trip
            if (p.length >= 4) {
                long now = System.currentTimeMillis();
                int rtt = (int) now - s32(p, 0);
                if (rtt >= 0 && rtt > rttMs) {
                    rttMs = rtt; // the worst in this second
                }
                pongAt = now;
                pingOut = false;
            }
            break;
        default:
            break; // newer ESP32 firmware: ignore what we don't know
        }
    }

    private void setNavMode(int mode) {
        if (mode != navMode) {
            navMode = mode;
            navListener.navModeChanged(mode);
        }
    }

    private static int u16(byte[] p, int o) {
        return (p[o] & 0xFF) << 8 | (p[o + 1] & 0xFF);
    }

    private static int s32(byte[] p, int o) {
        return (p[o] & 0xFF) << 24 | (p[o + 1] & 0xFF) << 16 | (p[o + 2] & 0xFF) << 8 | (p[o + 3] & 0xFF);
    }

    // ---- input -----------------------------------------------------------

    public void sendPointer(int x, int y, boolean pressed) {
        mx = x;
        my = y;
        buttons = pressed ? clickButton : 0;
        send(Rfb.pointerEvent(buttons, x, y));
        if (!pressed) {
            clickButton = Rfb.BUTTON_LEFT; // a right click lasts one click
        }
    }

    /** Makes the next trackpad click a right (or other) button click. */
    void setClickButton(int button) {
        clickButton = button;
    }

    /** A right click at the cursor, now. */
    void rightClick() {
        send(Rfb.pointerEvent(Rfb.BUTTON_RIGHT, mx, my));
        send(Rfb.pointerEvent(0, mx, my));
    }

    /** Wheel clicks: positive dy scrolls down, positive dx right. */
    void scroll(int dx, int dy) {
        wheel(dy, Rfb.WHEEL_DOWN, Rfb.WHEEL_UP);
        wheel(dx, Rfb.WHEEL_RIGHT, Rfb.WHEEL_LEFT);
    }

    private void wheel(int d, int positive, int negative) {
        int n = Math.min(Math.abs(d), 5);
        int b = d > 0 ? positive : negative;
        for (int k = 0; k < n; k++) {
            send(Rfb.pointerEvent(buttons | b, mx, my));
            send(Rfb.pointerEvent(buttons, mx, my));
        }
    }

    /** The next key goes with Ctrl held (the phone has no Ctrl key). */
    void ctrlNextKey() {
        ctrlNext = true;
        showResult("Ctrl + next key");
    }

    /** Presses and releases an X keysym the phone has no key for, with Ctrl if it was asked for. */
    void tapKeysym(int sym) {
        boolean ctrl = ctrlNext;
        ctrlNext = false;
        if (ctrl) {
            send(Rfb.keyEvent(true, XK_CONTROL_L));
        }
        send(Rfb.keyEvent(true, sym));
        send(Rfb.keyEvent(false, sym));
        if (ctrl) {
            send(Rfb.keyEvent(false, XK_CONTROL_L));
        }
    }

    public void sendKey(int code, boolean pressed) {
        int sym = keysym(code);
        if (sym < 0) {
            return;
        }
        if (pressed && ctrlNext) {
            ctrlNext = false;
            ctrlDown = true;
            if (sym >= 'A' && sym <= 'Z') {
                sym += 'a' - 'A'; // Ctrl+C, not Ctrl+Shift+C
            }
            send(Rfb.keyEvent(true, XK_CONTROL_L));
        }
        else if (!pressed && ctrlDown && sym >= 'A' && sym <= 'Z') {
            sym += 'a' - 'A';
        }
        send(Rfb.keyEvent(pressed, sym));
        if (!pressed && ctrlDown) {
            ctrlDown = false;
            send(Rfb.keyEvent(false, XK_CONTROL_L));
        }
    }

    // Phone key codes (Unicode, or Proto.KEY_*) to X keysyms; -1 for none
    private static int keysym(int code) {
        switch (code) {
        case Proto.KEY_BACKSPACE:
            return XK_BACKSPACE;
        case Proto.KEY_NEXT:
            return XK_TAB;
        case Proto.KEY_ENTER:
        case '\r':
            return XK_RETURN;
        case Proto.KEY_ESC:
            return XK_ESCAPE;
        case Proto.KEY_DEL:
            return XK_DELETE;
        case Proto.KEY_UP:
            return XK_UP;
        case Proto.KEY_DOWN:
            return XK_DOWN;
        case Proto.KEY_LEFT:
            return XK_LEFT;
        case Proto.KEY_RIGHT:
            return XK_RIGHT;
        case Proto.KEY_PREV:
            return XK_LEFT_TAB;
        case Proto.KEY_HOME:
            return XK_HOME;
        case Proto.KEY_END:
            return XK_END;
        default:
            break;
        }
        if ((code >= 0x20 && code <= 0x7e) || (code >= 0xa0 && code <= 0xff)) {
            return code; // Latin-1 keysyms are the characters themselves
        }
        return code > 0xff ? 0x01000000 | code : -1; // other Unicode
    }

    /** Encoder mode (ESP32 only): raw trackpad units and the button. */
    public void sendNav(int dx, int dy, boolean pressed) {
        if (extServer) {
            send(Rfb.ext(Rfb.EXT_NAV, new byte[] {(byte) (dx >> 8), (byte) dx, (byte) (dy >> 8), (byte) dy,
                                                  (byte) (pressed ? 1 : 0)}));
        }
    }

    public void showResult(String text) {
        resultUntil = System.currentTimeMillis() + 4000;
        frame.setStatus(text);
    }

    // One write per message
    private void send(byte[] msg) {
        synchronized (outLock) {
            if (out == null || !live) {
                return;
            }
            try {
                out.write(msg);
                out.flush();
                lastTx = System.currentTimeMillis();
            }
            catch (IOException e) {
                closeLocked();
            }
        }
    }

    private void closeConnection() {
        synchronized (outLock) {
            closeLocked();
        }
    }

    // Closing the streams makes the link thread's blocked read throw
    private void closeLocked() {
        live = false;
        try {
            if (out != null) {
                out.close();
            }
        }
        catch (IOException e) {
            // ignore
        }
        try {
            if (in != null) {
                in.close();
            }
        }
        catch (IOException e) {
            // ignore
        }
        try {
            if (conn != null) {
                conn.close();
            }
        }
        catch (IOException e) {
            // ignore
        }
        out = null;
        in = null;
        conn = null;
    }

    // ---- every KEEP_AWAKE_MS ---------------------------------------------

    // An ESP32 is pinged, one ping at a time: every KEEP_AWAKE_MS to keep the
    // Wi-Fi awake, else every second for the round trip. A ping unanswered for
    // SILENT_MS means the link is stuck: reconnect. Other servers have no ping,
    // so a mouse event that changes nothing keeps the Wi-Fi awake.
    private void pingOrKeepAwake() {
        if (!live) {
            return;
        }
        long now = System.currentTimeMillis();
        if (extServer) {
            if (pingOut) {
                if (now - pingSent > SILENT_MS) {
                    frame.setStatus("No answer from " + host + ", reconnecting...");
                    closeConnection();
                }
            }
            else if (now - pongAt >= (keepAwake ? KEEP_AWAKE_MS : PING_EVERY_MS)) {
                int t = (int) now;
                pingOut = true;
                pingSent = now;
                send(Rfb.ext(Rfb.EXT_PING, new byte[] {(byte) (t >> 24), (byte) (t >> 16), (byte) (t >> 8), (byte) t}));
            }
        }
        else if (keepAwake && now - lastTx >= KEEP_AWAKE_MS) {
            send(Rfb.pointerEvent(buttons, mx, my));
        }
    }

    // ---- once a second -----------------------------------------------------

    private void tick() {
        long now = System.currentTimeMillis();
        syncClipboard();
        if (resultUntil != 0 && now > resultUntil && live) {
            resultUntil = 0;
            frame.setStatus(null);
        }
        Rfb r = rfb;
        frame.setStats((bytes / 1024) + "KiB/s " + updates + "fps " + (extServer ? "rtt" + rttMs + " " : "") + "tile"
                       + decodeMs + " paint" + frame.paintMs + " " + (r != null ? r.width + "x" + r.height : "-")
                       + (extServer ? (navMode == Proto.NAV_POINTER ? " cursor" : " focus") : "")
                       + (keepAwake ? " awake" : "") + (pointer != null ? "\n" + pointer.report() : ""));
        rttMs = 0;
        bytes = 0;
        updates = 0;
        decodeMs = 0;
        frame.paintMs = 0;
    }

    // Counts received bytes for the statistics
    private final class CountingInput extends java.io.InputStream {
        private final java.io.InputStream src;

        CountingInput(java.io.InputStream src) {
            this.src = src;
        }

        public int read() throws IOException {
            int b = src.read();
            if (b >= 0) {
                bytes++;
            }
            return b;
        }

        public int read(byte[] b, int off, int len) throws IOException {
            int n = src.read(b, off, len);
            if (n > 0) {
                bytes += n;
            }
            return n;
        }

        public long skip(long n) throws IOException {
            long k = src.skip(n);
            if (k > 0) {
                bytes += (int) k;
            }
            return k;
        }

        public int available() throws IOException {
            return src.available();
        }

        public void close() throws IOException {
            src.close();
        }
    }
}
