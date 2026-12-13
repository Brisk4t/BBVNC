package com.brisk4t.bbdisplay;

import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.util.Timer;
import java.util.TimerTask;

import javax.microedition.io.Connector;
import javax.microedition.io.SocketConnection;

import net.rim.device.api.system.Alert;

/**
 * A VNC server as the display: any computer running one (TigerVNC, wayvnc,
 * x11vnc, macOS Screen Sharing, ...). Connects (and reconnects), decodes
 * updates into the Frame and sends the trackpad and keyboard as a mouse and
 * X keysyms. One update request is outstanding at a time, so updates never
 * queue up ahead of what the phone can show.
 */
final class VncLink implements Runnable, Remote, Rfb.Sink {
    private static final int[] ENCODINGS = {
        Rfb.ENC_COPYRECT, Rfb.ENC_HEXTILE, Rfb.ENC_RRE, Rfb.ENC_RAW,
        Rfb.ENC_CURSOR, Rfb.ENC_DESKTOP_SIZE, Rfb.ENC_LAST_RECT};
    private static final int KEEP_AWAKE_MS = 20;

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

    VncLink(String host, int port, String password, Frame frame) {
        this.host = host;
        this.port = port;
        this.password = password;
        this.frame = frame;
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
        // VNC has no ping; a mouse event that changes nothing keeps the phone's Wi-Fi awake
        timer.schedule(new TimerTask() {
            public void run() {
                if (keepAwake && live && System.currentTimeMillis() - lastTx >= KEEP_AWAKE_MS) {
                    send(Rfb.pointerEvent(buttons, mx, my));
                }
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
        rfb = Rfb.connect(i, o, password, frame.bigEndian, ENCODINGS);
        frame.setFbSize(rfb.width, rfb.height);
        mx = frame.cursorX(); // where the phone's cursor is, so keep-awake events don't move it
        my = frame.cursorY();
        frame.setStatus(null);
        showResult(rfb.name + " " + rfb.width + "x" + rfb.height);
        live = true;
        send(Rfb.updateRequest(false, 0, 0, rfb.width, rfb.height));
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

    public void sendNav(int dx, int dy, boolean pressed) {
        // no encoder mode over VNC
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

    // ---- once a second -----------------------------------------------------

    private void tick() {
        long now = System.currentTimeMillis();
        if (resultUntil != 0 && now > resultUntil && live) {
            resultUntil = 0;
            frame.setStatus(null);
        }
        Rfb r = rfb;
        frame.setStats((bytes / 1024) + "KiB/s " + updates + "fps tile" + decodeMs + " paint" + frame.paintMs
                       + " vnc " + (r != null ? r.width + "x" + r.height : "-") + (keepAwake ? " awake" : "")
                       + (pointer != null ? "\n" + pointer.report() : ""));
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
