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
 * The TCP link to the ESP32: connects (and reconnects), decodes the display
 * stream into the Frame, and sends input. Runs on its own thread; the send
 * methods may be called from any thread.
 */
final class Link implements Runnable, Remote {
    private static final long RX_TIMEOUT_MS = 8000; // the ESP32 pings every 2 s
    private static final int MAX_MESSAGE = 4 * 1024 * 1024;

    private final String host;
    private final int port;
    private final Frame frame;
    private final NavListener navListener;
    private volatile int navMode = Proto.NAV_POINTER;
    private volatile boolean stopped;
    private volatile Pointer pointer; // cursor diagnostics for the statistics line
    private Timer timer;

    private final Object outLock = new Object();
    private SocketConnection conn; // outLock
    private DataInputStream in;    // outLock
    private DataOutputStream out;  // outLock
    private volatile boolean live; // WELCOME received on the current connection

    private byte[] pixels = new byte[0];
    private byte[] encoded = new byte[0];

    // Statistics, reset every second by the timer
    private volatile int bytes;
    private volatile int syncs;
    private volatile int tileMs; // time spent decoding and storing tiles, per stats tick
    private volatile boolean keepAwake;
    private static final int SPEEDTEST_BYTES = 512 * 1024;
    private volatile int fillLeft;   // speed test bytes still expected
    private volatile long fillStart;
    private volatile long resultUntil; // a test result banner is showing until then
    // The phone's Wi-Fi sleeps between beacons (100 ms) when idle, which delays
    // everything sent to it; frequent tiny transmissions keep it awake. Those are
    // pings, one at a time, so they can never pile up in the send buffer.
    private static final int KEEP_AWAKE_MS = 20;
    private static final int PING_EVERY_MS = 2000; // when not keeping awake
    private volatile int rttMs = -1;  // worst round trip in this stats tick
    private volatile long lastRx;
    private volatile boolean pingOut; // a ping is waiting for its PONG
    private volatile long pingSent;
    private volatile long pongAt;

    /** Told (on the link thread) when the ESP32 switches the trackpad mode. */
    interface NavListener {
        void navModeChanged(int mode);
    }

    Link(String host, int port, Frame frame, NavListener navListener) {
        this.host = host;
        this.port = port;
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
                long now = System.currentTimeMillis();
                if (live && !pingOut && now - pongAt >= (keepAwake ? KEEP_AWAKE_MS : PING_EVERY_MS)) {
                    ping(now);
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
            frame.setStatus((first ? "Connecting to " : "Reconnecting to ") + host + ":" + port + "...  [" + frame.modeName + "]");
            String reason;
            try {
                session();
                reason = "closed";
            }
            catch (Exception e) {
                reason = (e.getMessage() != null) ? e.getMessage() : e.toString();
            }
            closeConnection();
            if (stopped) {
                break;
            }
            frame.setStatus("No link (" + reason + "), retrying...");
            first = false;
            try {
                Thread.sleep(2000);
            }
            catch (InterruptedException e) {
                // retry now
            }
        }
    }

    private void session() throws IOException {
        SocketConnection c = (SocketConnection) Connector.open(
            "socket://" + host + ":" + port + ";interface=wifi", Connector.READ_WRITE, true);
        DataInputStream i = c.openDataInputStream();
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
            c.setSocketOption(SocketConnection.DELAY, 0); // no Nagle: input goes out at once
        }
        catch (Exception e) {
            // not fatal
        }
        try {
            c.setSocketOption(SocketConnection.RCVBUF, 65535); // a bigger TCP window, if the phone allows it
        }
        catch (Exception e) {
            // not fatal
        }

        // HELLO: our screen size and the pixel byte order we want
        int w = frame.getWidth() > 0 ? frame.getWidth() : 480;
        int h = frame.getHeight() > 0 ? frame.getHeight() : 360;
        send(Proto.HELLO, new byte[] {(byte) Proto.VERSION, (byte) (w >> 8), (byte) w, (byte) (h >> 8), (byte) h,
                                      (byte) ((frame.bigEndian ? Proto.HELLO_BIG_ENDIAN : 0) | Proto.HELLO_FRAME_ACKS
                                                 | Proto.HELLO_MOVES | Proto.HELLO_PACK)});
        lastRx = System.currentTimeMillis();
        pingOut = false;

        while (!stopped) {
            int type = i.readUnsignedByte();
            int len = (i.readUnsignedByte() << 16) | i.readUnsignedShort();
            if (len > MAX_MESSAGE) {
                throw new IOException("bad message length " + len);
            }
            lastRx = System.currentTimeMillis();
            bytes += 4 + len;
            handle(i, type, len);
        }
    }

    private void handle(DataInputStream i, int type, int len) throws IOException {
        switch (type) {
        case Proto.WELCOME: {
            i.readUnsignedByte(); // ESP32 protocol version
            int w = i.readUnsignedShort();
            int h = i.readUnsignedShort();
            skip(i, len - 5);
            frame.setFbSize(w, h);
            frame.setStatus(null);
            setNavMode(Proto.NAV_POINTER); // firmware without NAV_MODE only knows the pointer
            live = true;
            break;
        }
        case Proto.TILE:
            readTile(i, len);
            break;
        case Proto.SYNC: {
            // Firmware before protocol 3 sends no sequence number and wants no ACK
            boolean ack = len >= 4;
            int seq = ack ? i.readInt() : 0;
            skip(i, len - (ack ? 4 : 0));
            frame.flush();
            syncs++;
            if (ack) {
                sendInt(Proto.ACK, seq); // the ESP32 sends the next frame once it has this
            }
            break;
        }
        case Proto.STATE: {
            int flags = i.readUnsignedByte();
            skip(i, len - 1);
            frame.setDisplayOn((flags & Proto.STATE_DISPLAY_ON) != 0);
            break;
        }
        case Proto.PING: {
            int token = i.readInt();
            skip(i, len - 4);
            sendInt(Proto.PONG, token);
            break;
        }
        case Proto.PONG: {
            // The token is the send time, so every PONG gives a round trip, however late
            int token = i.readInt();
            skip(i, len - 4);
            long now = System.currentTimeMillis();
            int rtt = (int) now - token;
            if (rtt >= 0 && rtt > rttMs) {
                rttMs = rtt;
            }
            pongAt = now;
            pingOut = false;
            break;
        }
        case Proto.MOVE: {
            int sx = i.readUnsignedShort();
            int sy = i.readUnsignedShort();
            int w = i.readUnsignedShort();
            int h = i.readUnsignedShort();
            int dx = i.readUnsignedShort();
            int dy = i.readUnsignedShort();
            skip(i, len - 12);
            long t0 = System.currentTimeMillis();
            frame.move(sx, sy, w, h, dx, dy);
            tileMs += (int) (System.currentTimeMillis() - t0);
            break;
        }
        case Proto.FILL:
            skip(i, len);
            if (fillLeft > 0) {
                fillLeft -= len;
                if (fillLeft <= 0) {
                    long ms = Math.max(1, System.currentTimeMillis() - fillStart);
                    showResult("Link: " + (SPEEDTEST_BYTES * 1000L / 1024 / ms) + " KiB/s");
                }
            }
            break;
        case Proto.NAV_MODE: {
            int mode = i.readUnsignedByte();
            skip(i, len - 1);
            setNavMode(mode == Proto.NAV_ENCODER ? Proto.NAV_ENCODER : Proto.NAV_POINTER);
            break;
        }
        case Proto.VIBRATE: {
            int ms = i.readUnsignedShort();
            skip(i, len - 2);
            Alert.startVibrate(ms);
            break;
        }
        case Proto.TONE: {
            int hz = i.readUnsignedShort();
            int ms = i.readUnsignedShort();
            int volume = i.readUnsignedByte();
            skip(i, len - 5);
            try {
                Alert.startAudio(new short[] {(short) hz, (short) ms}, volume);
            }
            catch (Exception e) {
                // no audio on this device, or it's muted
            }
            break;
        }
        default:
            skip(i, len); // newer ESP32 firmware: ignore what we don't know
            break;
        }
    }

    private void readTile(DataInputStream i, int len) throws IOException {
        if (len < Proto.TILE_HEADER) {
            throw new IOException("short tile");
        }
        int x = i.readUnsignedShort();
        int y = i.readUnsignedShort();
        int w = i.readUnsignedShort();
        int h = i.readUnsignedShort();
        int enc = i.readUnsignedByte();
        int dataLen = len - Proto.TILE_HEADER;
        int need = w * h * 2;
        if (need > pixels.length) {
            pixels = new byte[need];
        }

        if (enc == Proto.ENC_RAW) {
            if (dataLen != need) {
                throw new IOException("raw tile size");
            }
            i.readFully(pixels, 0, need);
        }
        else if (enc == Proto.ENC_RLE || enc == Proto.ENC_PACK) {
            if (dataLen > encoded.length) {
                encoded = new byte[dataLen];
            }
            i.readFully(encoded, 0, dataLen);
        }
        else {
            skip(i, dataLen);
            return;
        }
        long t0 = System.currentTimeMillis();
        if (enc == Proto.ENC_RLE && !Rle.decode(encoded, 0, dataLen, pixels, w * h)) {
            throw new IOException("bad RLE tile");
        }
        if (enc == Proto.ENC_PACK && !Pack.decode(encoded, 0, dataLen, pixels, w, w * h)) {
            throw new IOException("bad packed tile");
        }
        frame.putTile(x, y, w, h, pixels);
        tileMs += (int) (System.currentTimeMillis() - t0);
    }

    private static void skip(DataInputStream i, int n) throws IOException {
        while (n > 0) {
            int k = (int) i.skip(n);
            if (k <= 0) {
                i.readUnsignedByte();
                k = 1;
            }
            n -= k;
        }
    }

    // ---- sending ---------------------------------------------------------

    public void sendPointer(int x, int y, boolean pressed) {
        send(Proto.POINTER, new byte[] {(byte) (x >> 8), (byte) x, (byte) (y >> 8), (byte) y, (byte) (pressed ? 1 : 0)});
    }

    /** Encoder mode: raw trackpad movement and whether it is held down. */
    public void sendNav(int dx, int dy, boolean pressed) {
        dx = Math.max(-32768, Math.min(32767, dx));
        dy = Math.max(-32768, Math.min(32767, dy));
        send(Proto.NAV, new byte[] {(byte) (dx >> 8), (byte) dx, (byte) (dy >> 8), (byte) dy,
                                    (byte) (pressed ? Proto.NAV_PRESSED : 0)});
    }

    /** Asks the ESP32 for SPEEDTEST_BYTES of filler and times their arrival. */
    void startSpeedTest() {
        if (!live) {
            showResult("Not connected");
            return;
        }
        fillLeft = SPEEDTEST_BYTES;
        fillStart = System.currentTimeMillis();
        showResult("Testing link speed...");
        sendInt(Proto.SPEEDTEST, SPEEDTEST_BYTES);
    }

    /** Shows a test result in the banner for a few seconds. */
    public void showResult(String text) {
        resultUntil = System.currentTimeMillis() + 6000;
        frame.setStatus(text);
    }

    private void setNavMode(int mode) {
        if (mode != navMode) {
            navMode = mode;
            navListener.navModeChanged(mode);
        }
    }

    public void sendKey(int code, boolean pressed) {
        send(Proto.KEY, new byte[] {(byte) (code >> 24), (byte) (code >> 16), (byte) (code >> 8), (byte) code,
                                    (byte) (pressed ? 1 : 0)});
    }

    private void ping(long now) {
        pingOut = true;
        pingSent = now;
        sendInt(Proto.PING, (int) now);
    }

    private void sendInt(int type, int v) {
        send(type, new byte[] {(byte) (v >> 24), (byte) (v >> 16), (byte) (v >> 8), (byte) v});
    }

    // One write per message, so each goes out as a single TCP segment
    private void send(int type, byte[] payload) {
        byte[] msg = new byte[4 + payload.length];
        msg[0] = (byte) type;
        msg[1] = (byte) (payload.length >> 16);
        msg[2] = (byte) (payload.length >> 8);
        msg[3] = (byte) payload.length;
        System.arraycopy(payload, 0, msg, 4, payload.length);
        synchronized (outLock) {
            if (out == null) {
                return;
            }
            try {
                out.write(msg);
                out.flush();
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

    // ---- once a second: liveness, statistics ---------------------

    private void tick() {
        long now = System.currentTimeMillis();
        if (resultUntil != 0 && now > resultUntil && live) {
            resultUntil = 0;
            frame.setStatus(null);
        }
        if (live && now - lastRx > RX_TIMEOUT_MS) {
            closeConnection(); // the link thread then reconnects
            return;
        }
        // Per second: tile and paint are milliseconds of phone CPU (near 1000 = the phone is the bottleneck)
        // A ping still out counts too, so a stalled link shows a growing rtt rather than "-"
        int rtt = Math.max(rttMs, pingOut ? (int) (now - pingSent) : -1);
        frame.setStats((bytes / 1024) + "KiB/s " + syncs + "fps rtt" + (rtt < 0 ? "-" : String.valueOf(rtt))
                       + " tile" + tileMs + " paint" + frame.paintMs + " " + (frame.modeName.startsWith("565 ") ? frame.modeName.substring(4) : frame.modeName) + " "
                       + (navMode == Proto.NAV_ENCODER ? "focus" : "cursor") + (keepAwake ? " awake" : "")
                       + (pointer != null && navMode != Proto.NAV_ENCODER ? "\n" + pointer.report() : ""));
        bytes = 0;
        syncs = 0;
        rttMs = -1;
        tileMs = 0;
        frame.paintMs = 0;
    }
}
