package com.brisk4t.bbdisplay;

import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;

/**
 * The client side of the VNC protocol (RFB 3.3, 3.7 and 3.8, RFC 6143):
 * handshake, None or VNC password authentication, decoding of Raw, CopyRect,
 * RRE, Hextile, ZRLE and Tight (JPEG through a Jpeg the caller supplies)
 * updates into RGB565 pixels in the byte order the Frame wants, and the
 * clipboard both ways. Also the private extensions of the ESP32 driver
 * (bb9780_protocol.h): pack tiles and BB9780 messages. Plain java.io only, so
 * it also runs in tests on a desktop JVM.
 */
final class Rfb {
    // Encodings, most preferred first in SetEncodings
    static final int ENC_RAW = 0;
    static final int ENC_COPYRECT = 1;
    static final int ENC_RRE = 2;
    static final int ENC_HEXTILE = 5;
    static final int ENC_TIGHT = 7;
    static final int ENC_ZRLE = 16;
    static final int ENC_JPEG_QUALITY_0 = -32;  // pseudo: Tight may use JPEG, at quality 0-9 (-32 to -23)
    static final int ENC_COMPRESS_LEVEL_0 = -256; // pseudo: zlib effort 0-9 (-256 to -247)
    static final int ENC_CURSOR = -239;       // pseudo: the server stops drawing its cursor; we draw ours
    static final int ENC_DESKTOP_SIZE = -223; // pseudo: the remote screen changed size
    static final int ENC_LAST_RECT = -224;    // pseudo: no more rectangles in this update
    static final int ENC_PACK = 0x42423901;   // private (ESP32): u32 length, then a pack tile
    static final int ENC_BB_EXT = 0x42423900; // private pseudo (ESP32): we understand BB9780 messages

    // BB9780 messages (type 0xBB): u8 kind, u16 length, payload
    static final int MSG_BB = 0xBB;
    static final int EXT_NAV_MODE = 1; // u8 mode
    static final int EXT_VIBRATE = 2;  // u16 ms
    static final int EXT_TONE = 3;     // u16 hz, u16 ms, u8 volume
    static final int EXT_STATE = 4;    // u8 flags: 1 = display on
    static final int EXT_PING = 5;     // u32 token
    static final int EXT_PONG = 6;     // u32 token
    static final int EXT_NAV = 7;      // ours: s16 dx, s16 dy, u8 flags (1 = pressed)
    private static final int MAX_EXT = 4096;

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

        /** A BB9780 message from the ESP32. */
        void ext(int kind, byte[] payload);

        /** The server's clipboard changed. */
        void cutText(String text);
    }

    /** Decodes Tight's JPEG rectangles; the phone's comes from the RIM API, tests use ImageIO. */
    interface Jpeg {
        /** Decodes data[0..len) into w*h RGB565 pixels in out, in the given byte order; false if it can't. */
        boolean decode(byte[] data, int len, int w, int h, byte[] out, boolean bigEndian);
    }

    final DataInputStream in;
    int width;
    int height;
    String name = "";
    boolean bigEndian; // of the pixels we asked for
    Jpeg jpeg;         // set before updates arrive if JPEG was asked for
    private byte[] buf = new byte[0];
    private final byte[] bg = new byte[2];
    private final byte[] fg = new byte[2];

    // Package access for tests that feed recorded updates
    Rfb(DataInputStream in) {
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
        r.bigEndian = bigEndian;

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

    static byte[] ext(int kind, byte[] payload) {
        byte[] m = new byte[4 + payload.length];
        m[0] = (byte) MSG_BB;
        m[1] = (byte) kind;
        m[2] = (byte) (payload.length >> 8);
        m[3] = (byte) payload.length;
        System.arraycopy(payload, 0, m, 4, payload.length);
        return m;
    }

    /** ClientCutText: our clipboard, Latin-1 as RFB has it (other characters become '?'). */
    static byte[] cutText(String text) {
        int n = text.length();
        byte[] m = new byte[8 + n];
        m[0] = 6;
        putInt(m, 4, n);
        for (int i = 0; i < n; i++) {
            char c = text.charAt(i);
            m[8 + i] = (byte) (c < 256 ? c : '?');
        }
        return m;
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
        case 3: { // ServerCutText: the remote clipboard, Latin-1
            skip(3);
            int len = in.readInt();
            if (len < 0 || len > MAX_TEXT) {
                throw new IOException("bad clipboard length");
            }
            byte[] t = new byte[len];
            in.readFully(t);
            char[] c = new char[len];
            for (int i = 0; i < len; i++) {
                c[i] = (char) (t[i] & 0xFF);
            }
            sink.cutText(new String(c));
            break;
        }
        case MSG_BB: {
            int kind = in.readUnsignedByte();
            int len = in.readUnsignedShort();
            if (len > MAX_EXT) {
                throw new IOException("bad BB9780 message length");
            }
            byte[] p = new byte[len];
            in.readFully(p);
            sink.ext(kind, p);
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
            case ENC_PACK:
                readPack(sink, x, y, w, h);
                break;
            case ENC_ZRLE:
                readZrle(sink, x, y, w, h);
                break;
            case ENC_TIGHT:
                readTight(sink, x, y, w, h);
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

    // Pack (ESP32 only): u32 length, then a pack stream for the whole rectangle
    private byte[] packIn = new byte[0];

    private void readPack(Sink sink, int x, int y, int w, int h) throws IOException {
        int len = in.readInt();
        if (len < 0 || len > w * h * 2 + 1024) {
            throw new IOException("bad pack length");
        }
        if (packIn.length < len) {
            packIn = new byte[len];
        }
        in.readFully(packIn, 0, len);
        byte[] b = buffer(w * h * 2);
        if (!Pack.decode(packIn, 0, len, b, w, w * h)) {
            throw new IOException("bad pack tile");
        }
        sink.pixels(x, y, w, h, b);
    }

    // ZRLE: one zlib stream for the connection; each rectangle is a u32
    // length and its piece of the stream, holding 64x64 tiles, each raw,
    // solid, palette-packed or run-length coded. Pixels are 2 bytes (our
    // 16-bit format). Decoded a row of tiles at a time.
    private Inflate zrle;
    private final byte[] palette = new byte[128 * 2];

    private void readZrle(Sink sink, int x, int y, int w, int h) throws IOException {
        int len = in.readInt();
        if (len < 0) {
            throw new IOException("bad ZRLE length");
        }
        if (zrle == null) {
            zrle = new Inflate();
        }
        Inflate z = zrle;
        z.begin(in, len);
        for (int ty = 0; ty < h; ty += 64) {
            int th = Math.min(64, h - ty);
            byte[] b = buffer(w * th * 2);
            for (int tx = 0; tx < w; tx += 64) {
                zrleTile(z, b, w, tx, Math.min(64, w - tx), th);
            }
            sink.pixels(x, y + ty, w, th, b);
        }
        z.end();
    }

    // One ZRLE tile, into b (w pixels wide) at column tx
    private void zrleTile(Inflate z, byte[] b, int w, int tx, int tw, int th) throws IOException {
        int sub = z.read();
        if (sub == 0) { // raw
            for (int j = 0; j < th; j++) {
                z.read(b, (j * w + tx) * 2, tw * 2);
            }
            return;
        }
        if (sub == 1) { // solid
            z.read(palette, 0, 2);
            fillPixel(b, w, tx, 0, tw, th, palette, 0);
            return;
        }
        if (sub >= 2 && sub <= 16) { // packed palette indices, rows padded to a byte
            z.read(palette, 0, sub * 2);
            int bpp = sub == 2 ? 1 : sub <= 4 ? 2 : 4;
            int mask = (1 << bpp) - 1;
            for (int j = 0; j < th; j++) {
                int o = (j * w + tx) * 2, have = 0, byt = 0;
                for (int i = 0; i < tw; i++) {
                    if (have == 0) {
                        byt = z.read();
                        have = 8;
                    }
                    have -= bpp;
                    int p = ((byt >> have) & mask) * 2;
                    if (p >= sub * 2) {
                        throw new IOException("bad ZRLE palette index");
                    }
                    b[o++] = palette[p];
                    b[o++] = palette[p + 1];
                }
            }
            return;
        }
        if (sub != 128 && sub < 130) {
            throw new IOException("bad ZRLE subencoding " + sub);
        }
        // Run-length: plain (a pixel per run) or with a palette (an index per run, top bit = longer run)
        int n = sub - 128;
        if (n > 0) {
            z.read(palette, 0, n * 2);
        }
        int i = 0, total = tw * th;
        byte[] px = palette;
        while (i < total) {
            int p, run = 1;
            if (n == 0) {
                z.read(rlePixel, 0, 2);
                px = rlePixel;
                p = 0;
                run = runLength(z);
            }
            else {
                int idx = z.read();
                if ((idx & 128) != 0) {
                    idx &= 127;
                    run = runLength(z);
                }
                if (idx >= n) {
                    throw new IOException("bad ZRLE palette index");
                }
                p = idx * 2;
            }
            if (run > total - i) {
                throw new IOException("bad ZRLE run");
            }
            byte c0 = px[p], c1 = px[p + 1];
            while (run-- > 0) {
                int o = ((i / tw) * w + tx + i % tw) * 2;
                b[o] = c0;
                b[o + 1] = c1;
                i++;
            }
        }
    }

    private final byte[] rlePixel = new byte[2];

    // A run length: bytes of 255 add up until a smaller one, plus 1
    private static int runLength(Inflate z) throws IOException {
        int run = 1, v;
        do {
            v = z.read();
            run += v;
        } while (v == 255);
        return run;
    }

    // Tight: per rectangle a control byte that can reset any of four zlib
    // streams, then a solid fill, a JPEG, or pixels (raw, palette or
    // gradient-filtered) that are zlib compressed unless under 12 bytes.
    private final Inflate[] tightZ = new Inflate[4];
    private final byte[] tightPalette = new byte[256 * 2];
    private byte[] tightIn = new byte[0];

    private void readTight(Sink sink, int x, int y, int w, int h) throws IOException {
        int ctl = in.readUnsignedByte();
        for (int i = 0; i < 4; i++) {
            if ((ctl & (1 << i)) != 0 && tightZ[i] != null) {
                tightZ[i].reset();
            }
        }
        int type = ctl >> 4;
        if (type == 8) { // fill
            in.readFully(palette, 0, 2);
            for (int j = 0; j < h; j += BAND) {
                int bh = Math.min(BAND, h - j);
                byte[] b = buffer(w * bh * 2);
                fillPixel(b, w, 0, 0, w, bh, palette, 0);
                sink.pixels(x, y + j, w, bh, b);
            }
            return;
        }
        if (type == 9) { // JPEG
            int len = compactLength();
            if (tightIn.length < len) {
                tightIn = new byte[len];
            }
            in.readFully(tightIn, 0, len);
            byte[] b = buffer(w * h * 2);
            if (jpeg == null || !jpeg.decode(tightIn, len, w, h, b, bigEndian)) {
                throw new IOException("can't decode a JPEG rectangle");
            }
            sink.pixels(x, y, w, h, b);
            return;
        }
        if (type > 9) {
            throw new IOException("unsupported Tight compression " + type);
        }
        // Basic: stream (bits 4-5), then an optional filter
        int stream = type & 3;
        int filter = (type & 4) != 0 ? in.readUnsignedByte() : 0;
        int colours = 0;
        if (filter == 1) {
            colours = in.readUnsignedByte() + 1;
            in.readFully(tightPalette, 0, colours * 2);
        }
        else if (filter > 2) {
            throw new IOException("bad Tight filter " + filter);
        }
        int rowBytes = filter == 1 ? (colours == 2 ? (w + 7) / 8 : w) : w * 2;
        Inflate z = null;
        if (rowBytes * h >= 12) {
            if (tightZ[stream] == null) {
                tightZ[stream] = new Inflate();
            }
            z = tightZ[stream];
            z.begin(in, compactLength());
        }
        int[] comp = filter == 2 ? new int[w * 3 * 2] : null; // this and the previous row, per component
        for (int j = 0; j < h; j += BAND) {
            int bh = Math.min(BAND, h - j);
            byte[] b = buffer(w * bh * 2);
            if (filter == 0) {
                readTightData(z, b, 0, w * bh * 2);
            }
            else if (filter == 1) {
                byte[] row = tightRow(rowBytes);
                for (int r = 0; r < bh; r++) {
                    readTightData(z, row, 0, rowBytes);
                    int o = r * w * 2;
                    for (int i = 0; i < w; i++) {
                        int idx = colours == 2 ? (row[i >> 3] >> (7 - (i & 7))) & 1 : row[i] & 0xFF;
                        if (idx >= colours) {
                            throw new IOException("bad Tight palette index");
                        }
                        b[o++] = tightPalette[idx * 2];
                        b[o++] = tightPalette[idx * 2 + 1];
                    }
                }
            }
            else {
                readTightData(z, b, 0, w * bh * 2);
                gradient(b, w, bh, j == 0, comp);
            }
            sink.pixels(x, y + j, w, bh, b);
        }
        if (z != null) {
            z.end();
        }
    }

    private byte[] tightRowBuf = new byte[0];

    private byte[] tightRow(int n) {
        if (tightRowBuf.length < n) {
            tightRowBuf = new byte[n];
        }
        return tightRowBuf;
    }

    // Tight data: compressed, or for under 12 bytes sent as is
    private void readTightData(Inflate z, byte[] b, int off, int n) throws IOException {
        if (z != null) {
            z.read(b, off, n);
        }
        else {
            in.readFully(b, off, n);
        }
    }

    // Undoes Tight's gradient filter in place: each RGB565 component was sent
    // as the difference from left + above - above-left (clamped). comp holds
    // the previous row's components after the current row's.
    private void gradient(byte[] b, int w, int rows, boolean first, int[] comp) {
        final int[] max = {31, 63, 31};
        final int[] shift = {11, 5, 0};
        int cur = 0, prev = w * 3;
        if (first) {
            for (int i = 0; i < w * 3; i++) {
                comp[prev + i] = 0;
            }
        }
        for (int r = 0; r < rows; r++) {
            for (int i = 0; i < w; i++) {
                int o = (r * w + i) * 2;
                int v = bigEndian ? ((b[o] & 0xFF) << 8) | (b[o + 1] & 0xFF) : ((b[o + 1] & 0xFF) << 8) | (b[o] & 0xFF);
                int out = 0;
                for (int c = 0; c < 3; c++) {
                    int up = comp[prev + i * 3 + c];
                    int est = i == 0 ? up : comp[cur + (i - 1) * 3 + c] + up - comp[prev + (i - 1) * 3 + c];
                    est = est < 0 ? 0 : est > max[c] ? max[c] : est;
                    int val = (((v >> shift[c]) & max[c]) + est) & max[c];
                    comp[cur + i * 3 + c] = val;
                    out |= val << shift[c];
                }
                if (bigEndian) {
                    b[o] = (byte) (out >> 8);
                    b[o + 1] = (byte) out;
                }
                else {
                    b[o] = (byte) out;
                    b[o + 1] = (byte) (out >> 8);
                }
            }
            int t = cur;
            cur = prev;
            prev = t;
        }
        // Leave the last row where the next band expects the previous one
        if (cur == w * 3) {
            System.arraycopy(comp, 0, comp, w * 3, w * 3);
        }
    }

    // Tight's compact length: 1 to 3 bytes, 7 bits each, low bits first
    private int compactLength() throws IOException {
        int b = in.readUnsignedByte();
        int len = b & 0x7F;
        if ((b & 0x80) != 0) {
            b = in.readUnsignedByte();
            len |= (b & 0x7F) << 7;
            if ((b & 0x80) != 0) {
                len |= in.readUnsignedByte() << 14;
            }
        }
        return len;
    }

    // Fills a rectangle of a w-pixel-wide RGB565 buffer with the pixel at c[o]
    private static void fillPixel(byte[] b, int stride, int x, int y, int w, int h, byte[] c, int o) {
        byte c0 = c[o], c1 = c[o + 1];
        for (int j = 0; j < h; j++) {
            int k = ((y + j) * stride + x) * 2;
            for (int i = 0; i < w; i++) {
                b[k++] = c0;
                b[k++] = c1;
            }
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
