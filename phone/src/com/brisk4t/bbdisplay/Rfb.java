package com.brisk4t.bbdisplay;

import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;

/**
 * The client side of the VNC protocol (RFB 3.3, 3.7 and 3.8, RFC 6143):
 * handshake, None or VNC password authentication, and decoding of Raw,
 * CopyRect, RRE and Hextile updates into RGB565 pixels in the byte order the
 * Frame wants. Plain java.io only, so it also runs in tests on a desktop JVM.
 */
final class Rfb {
    // Encodings, most preferred first in SetEncodings
    static final int ENC_RAW = 0;
    static final int ENC_COPYRECT = 1;
    static final int ENC_RRE = 2;
    static final int ENC_HEXTILE = 5;
    static final int ENC_CURSOR = -239;       // pseudo: the server stops drawing its cursor; we draw ours
    static final int ENC_DESKTOP_SIZE = -223; // pseudo: the remote screen changed size
    static final int ENC_LAST_RECT = -224;    // pseudo: no more rectangles in this update

    static final int BUTTON_LEFT = 1;
    static final int BUTTON_MIDDLE = 2;
    static final int BUTTON_RIGHT = 4;
    static final int WHEEL_UP = 8;
    static final int WHEEL_DOWN = 16;
    static final int WHEEL_LEFT = 32;
    static final int WHEEL_RIGHT = 64;

    private static final int BAND = 16; // rows decoded at a time for Raw and Hextile
    private static final int MAX_NAME = 65536;
    private static final int MAX_TEXT = 1 << 20;

    /** Where decoded updates go. Called on the reading thread. */
    interface Sink {
        void desktopSize(int w, int h);

        /** w*h RGB565 pixels, rows packed, in the byte order asked for. */
        void pixels(int x, int y, int w, int h, byte[] px);

        void copy(int sx, int sy, int w, int h, int dx, int dy);

        /** The end of one FramebufferUpdate. */
        void updateDone();

        void bell();
    }

    final DataInputStream in;
    int width;
    int height;
    String name = "";
    private byte[] buf = new byte[0];
    private final byte[] bg = new byte[2];
    private final byte[] fg = new byte[2];

    private Rfb(DataInputStream in) {
        this.in = in;
    }

    /**
     * Runs the handshake up to and including SetPixelFormat and SetEncodings.
     * `password` may be empty if the server needs none. Throws with a
     * message for the user if the server can't be used.
     */
    static Rfb connect(DataInputStream in, DataOutputStream out, String password, boolean bigEndian, int[] encodings)
        throws IOException {
        Rfb r = new Rfb(in);

        // ProtocolVersion: answer with the highest we speak that the server does
        byte[] v = new byte[12];
        in.readFully(v);
        String sv = new String(v); // ASCII
        if (!sv.startsWith("RFB ")) {
            throw new IOException("not a VNC server");
        }
        int major = parse(sv.substring(4, 7));
        int minor = parse(sv.substring(8, 11));
        if (major < 3) {
            throw new IOException("old VNC server (" + sv.trim() + ")");
        }
        int ours = (major > 3 || minor >= 8) ? 8 : (minor == 7 ? 7 : 3);
        out.write(("RFB 003.00" + ours + "\n").getBytes());
        out.flush();

        // Security: None if offered, else the classic VNC password
        int type;
        if (ours == 3) {
            type = in.readInt();
            if (type == 0) {
                throw new IOException("server refused: " + readString(in, MAX_TEXT));
            }
        }
        else {
            int n = in.readUnsignedByte();
            if (n == 0) {
                throw new IOException("server refused: " + readString(in, MAX_TEXT));
            }
            boolean none = false, vnc = false;
            StringBuffer offered = new StringBuffer();
            for (int k = 0; k < n; k++) {
                int t = in.readUnsignedByte();
                none |= t == 1;
                vnc |= t == 2;
                offered.append(k > 0 ? "," : "").append(t);
            }
            if (!none && !vnc) {
                throw new IOException("server wants security type " + offered + "; allow None or VncAuth");
            }
            type = none ? 1 : 2;
            out.write(type);
            out.flush();
        }
        if (type == 2) {
            if (password.length() == 0) {
                throw new IOException("server wants a password");
            }
            byte[] challenge = new byte[16];
            in.readFully(challenge);
            byte[] answer = new byte[16];
            byte[] key = vncKey(password);
            Des.encrypt(key, challenge, 0, answer, 0);
            Des.encrypt(key, challenge, 8, answer, 8);
            out.write(answer);
            out.flush();
        }
        else if (type != 1) {
            throw new IOException("unsupported security type " + type);
        }
        // SecurityResult: always in 3.8, only after a password before that
        if (ours == 8 || type == 2) {
            if (in.readInt() != 0) {
                String why = ours == 8 ? readString(in, MAX_TEXT) : "";
                throw new IOException(type == 2 ? "wrong password" + (why.length() > 0 ? " (" + why + ")" : "")
                                                : "server refused: " + why);
            }
        }

        // ClientInit (share the desktop with other viewers), ServerInit
        out.write(1);
        out.flush();
        r.width = in.readUnsignedShort();
        r.height = in.readUnsignedShort();
        byte[] serverFormat = new byte[16];
        in.readFully(serverFormat);
        r.name = readString(in, MAX_NAME);

        out.write(pixelFormat(bigEndian));
        out.write(setEncodings(encodings));
        out.flush();
        return r;
    }

    // The VNC password key: up to 8 bytes, zero padded, each byte's bits reversed
    private static byte[] vncKey(String password) {
        byte[] key = new byte[8];
        byte[] p = password.getBytes();
        for (int i = 0; i < 8 && i < p.length; i++) {
            int b = p[i] & 0xFF;
            int r = 0;
            for (int bit = 0; bit < 8; bit++) {
                r = (r << 1) | ((b >> bit) & 1);
            }
            key[i] = (byte) r;
        }
        return key;
    }

    // SetPixelFormat: 16-bit true colour RGB565
    private static byte[] pixelFormat(boolean bigEndian) {
        return new byte[] {0, 0, 0, 0, 16, 16, (byte) (bigEndian ? 1 : 0), 1, 0, 31, 0, 63, 0, 31, 11, 5, 0, 0, 0, 0};
    }

    private static byte[] setEncodings(int[] enc) {
        byte[] m = new byte[4 + 4 * enc.length];
        m[0] = 2;
        m[2] = (byte) (enc.length >> 8);
        m[3] = (byte) enc.length;
        for (int i = 0; i < enc.length; i++) {
            putInt(m, 4 + 4 * i, enc[i]);
        }
        return m;
    }

    static byte[] updateRequest(boolean incremental, int x, int y, int w, int h) {
        return new byte[] {3, (byte) (incremental ? 1 : 0), (byte) (x >> 8), (byte) x, (byte) (y >> 8), (byte) y,
                           (byte) (w >> 8), (byte) w, (byte) (h >> 8), (byte) h};
    }

    static byte[] pointerEvent(int buttons, int x, int y) {
        return new byte[] {5, (byte) buttons, (byte) (x >> 8), (byte) x, (byte) (y >> 8), (byte) y};
    }

    static byte[] keyEvent(boolean down, int keysym) {
        byte[] m = new byte[8];
        m[0] = 4;
        m[1] = (byte) (down ? 1 : 0);
        putInt(m, 4, keysym);
        return m;
    }

    // ---- server messages ----------------------------------------------------

    /** Reads and handles one server message. */
    void readMessage(Sink sink) throws IOException {
        int type = in.readUnsignedByte();
        switch (type) {
        case 0:
            readUpdate(sink);
            break;
        case 1: // SetColourMapEntries: not used with true colour
            in.readUnsignedByte();
            in.readUnsignedShort();
            skip(in.readUnsignedShort() * 6);
            break;
        case 2:
            sink.bell();
            break;
        case 3: { // ServerCutText: the remote clipboard, not used
            skip(3);
            int len = in.readInt();
            if (len < 0 || len > MAX_TEXT) {
                throw new IOException("bad clipboard length");
            }
            skip(len);
            break;
        }
        default:
            throw new IOException("unknown VNC message " + type);
        }
    }

    private void readUpdate(Sink sink) throws IOException {
        in.readUnsignedByte();
        int rects = in.readUnsignedShort();
        for (int i = 0; i < rects; i++) {
            int x = in.readUnsignedShort();
            int y = in.readUnsignedShort();
            int w = in.readUnsignedShort();
            int h = in.readUnsignedShort();
            int enc = in.readInt();
            if (enc == ENC_LAST_RECT) {
                break;
            }
            switch (enc) {
            case ENC_RAW:
                readRaw(sink, x, y, w, h);
                break;
            case ENC_COPYRECT: {
                int sx = in.readUnsignedShort();
                int sy = in.readUnsignedShort();
                sink.copy(sx, sy, w, h, x, y);
                break;
            }
            case ENC_RRE:
                readRre(sink, x, y, w, h);
                break;
            case ENC_HEXTILE:
                readHextile(sink, x, y, w, h);
                break;
            case ENC_CURSOR: // shape (2 bytes a pixel) and a 1-bit mask: we draw our own arrow
                skip(w * h * 2 + (w + 7) / 8 * h);
                break;
            case ENC_DESKTOP_SIZE:
                width = w;
                height = h;
                sink.desktopSize(w, h);
                break;
            default:
                throw new IOException("unexpected encoding " + enc);
            }
        }
        sink.updateDone();
    }

    private byte[] buffer(int bytes) {
        if (buf.length < bytes) {
            buf = new byte[bytes];
        }
        return buf;
    }

    // Raw: rows of pixels, passed on a band at a time
    private void readRaw(Sink sink, int x, int y, int w, int h) throws IOException {
        for (int j = 0; j < h; j += BAND) {
            int bh = Math.min(BAND, h - j);
            byte[] b = buffer(w * bh * 2);
            in.readFully(b, 0, w * bh * 2);
            sink.pixels(x, y + j, w, bh, b);
        }
    }

    // RRE: a background colour and solid sub-rectangles
    private void readRre(Sink sink, int x, int y, int w, int h) throws IOException {
        int n = in.readInt();
        byte[] b = buffer(w * h * 2);
        in.readFully(bg);
        fill(b, w, 0, 0, w, h, bg);
        byte[] c = new byte[2];
        for (int k = 0; k < n; k++) {
            in.readFully(c);
            int sx = in.readUnsignedShort();
            int sy = in.readUnsignedShort();
            int sw = in.readUnsignedShort();
            int sh = in.readUnsignedShort();
            if (sx + sw > w || sy + sh > h) {
                throw new IOException("bad RRE subrectangle");
            }
            fill(b, w, sx, sy, sw, sh, c);
        }
        sink.pixels(x, y, w, h, b);
    }

    // Hextile: 16x16 tiles, each raw or a background plus solid sub-rectangles;
    // decoded a row of tiles at a time
    private void readHextile(Sink sink, int x, int y, int w, int h) throws IOException {
        byte[] c = new byte[2];
        for (int ty = 0; ty < h; ty += 16) {
            int th = Math.min(16, h - ty);
            byte[] b = buffer(w * th * 2);
            for (int tx = 0; tx < w; tx += 16) {
                int tw = Math.min(16, w - tx);
                int sub = in.readUnsignedByte();
                if ((sub & 1) != 0) { // raw tile
                    for (int j = 0; j < th; j++) {
                        in.readFully(b, (j * w + tx) * 2, tw * 2);
                    }
                    continue;
                }
                if ((sub & 2) != 0) {
                    in.readFully(bg);
                }
                if ((sub & 4) != 0) {
                    in.readFully(fg);
                }
                fill(b, w, tx, 0, tw, th, bg);
                if ((sub & 8) != 0) {
                    int n = in.readUnsignedByte();
                    boolean coloured = (sub & 16) != 0;
                    for (int k = 0; k < n; k++) {
                        if (coloured) {
                            in.readFully(c);
                        }
                        int xy = in.readUnsignedByte();
                        int wh = in.readUnsignedByte();
                        int sx = xy >> 4, sy = xy & 15;
                        int sw = (wh >> 4) + 1, sh = (wh & 15) + 1;
                        if (sx + sw > tw || sy + sh > th) {
                            throw new IOException("bad Hextile subrectangle");
                        }
                        fill(b, w, tx + sx, sy, sw, sh, coloured ? c : fg);
                    }
                }
            }
            sink.pixels(x, y + ty, w, th, b);
        }
    }

    // Fills a rectangle of a w-pixel-wide RGB565 buffer with one colour
    private static void fill(byte[] b, int stride, int x, int y, int w, int h, byte[] colour) {
        byte c0 = colour[0], c1 = colour[1];
        for (int j = 0; j < h; j++) {
            int o = ((y + j) * stride + x) * 2;
            for (int i = 0; i < w; i++) {
                b[o++] = c0;
                b[o++] = c1;
            }
        }
    }

    private void skip(int n) throws IOException {
        while (n > 0) {
            int k = (int) in.skip(n);
            if (k <= 0) {
                in.readUnsignedByte();
                k = 1;
            }
            n -= k;
        }
    }

    private static String readString(DataInputStream in, int max) throws IOException {
        int len = in.readInt();
        if (len < 0 || len > max) {
            throw new IOException("bad string length");
        }
        byte[] s = new byte[len];
        in.readFully(s);
        try {
            return new String(s, "UTF-8");
        }
        catch (Exception e) {
            return new String(s);
        }
    }

    private static int parse(String digits) {
        try {
            return Integer.parseInt(digits);
        }
        catch (NumberFormatException e) {
            return 0;
        }
    }

    private static void putInt(byte[] m, int o, int v) {
        m[o] = (byte) (v >> 24);
        m[o + 1] = (byte) (v >> 16);
        m[o + 2] = (byte) (v >> 8);
        m[o + 3] = (byte) v;
    }
}
