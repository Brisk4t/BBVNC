package com.brisk4t.bbdisplay;

import java.io.BufferedInputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.net.Socket;
import java.util.Arrays;

/**
 * The phone's VNC protocol code (Rfb, Des) against a real VNC server, on a
 * desktop JVM:
 *   VncTest des                       DES known-answer test (no server)
 *   VncTest inflate                   the zlib decoder against java.util.zip,
 *                                     fed in flushed pieces as VNC sends it
 *   VncTest stream FILE               decodes the ESP32 encoder's recorded
 *                                     updates (test_rfb) and compares pixels
 *   VncTest HOST PORT [PASSWORD]      handshake, then the whole screen twice
 *                                     per encoding (Raw, Hextile, RRE, ZRLE,
 *                                     Tight): all must decode to the same
 *                                     pixels; Tight with JPEG to nearly them
 *   VncTest HOST PORT PASSWORD watch  prints updates for 10 s (CopyRects too)
 */
public final class VncTest {
    public static void main(String[] args) throws Exception {
        if (args.length == 1 && args[0].equals("des")) {
            des();
            return;
        }
        if (args.length == 1 && args[0].equals("inflate")) {
            inflate();
            return;
        }
        if (args.length == 2 && args[0].equals("stream")) {
            stream(args[1]);
            return;
        }
        String host = args[0];
        int port = Integer.parseInt(args[1]);
        String password = args.length > 2 ? args[2] : "";
        if (args.length > 3 && args[3].equals("watch")) {
            watch(host, port, password);
            return;
        }
        byte[] raw = grab(host, port, password, Rfb.ENC_RAW, false);
        byte[] hex = grab(host, port, password, Rfb.ENC_HEXTILE, false);
        byte[] rre = grab(host, port, password, Rfb.ENC_RRE, false);
        byte[] zrle = grab(host, port, password, Rfb.ENC_ZRLE, false);
        byte[] tight = grab(host, port, password, Rfb.ENC_TIGHT, false);
        byte[] jpeg = grab(host, port, password, Rfb.ENC_TIGHT, false, Rfb.ENC_JPEG_QUALITY_0 + 8);
        byte[] rawBe = grab(host, port, password, Rfb.ENC_RAW, true);
        byte[] hexBe = grab(host, port, password, Rfb.ENC_HEXTILE, true);
        byte[] zrleBe = grab(host, port, password, Rfb.ENC_ZRLE, true);
        byte[] tightBe = grab(host, port, password, Rfb.ENC_TIGHT, true);
        check("hextile = raw", Arrays.equals(raw, hex));
        check("rre = raw", Arrays.equals(raw, rre));
        check("zrle = raw", Arrays.equals(raw, zrle));
        check("tight = raw", Arrays.equals(raw, tight));
        check("big-endian zrle = big-endian raw", Arrays.equals(rawBe, zrleBe));
        check("big-endian tight = big-endian raw", Arrays.equals(rawBe, tightBe));
        check("tight with JPEG is close to raw (mean error " + meanError(raw, jpeg) + ")", meanError(raw, jpeg) < 3);
        check("big-endian hextile = big-endian raw", Arrays.equals(rawBe, hexBe));
        check("big-endian = byte-swapped little-endian", Arrays.equals(swap(raw), rawBe));
        int colours = distinct(raw);
        check("screen has content (" + colours + " colours)", colours > 1);
        System.out.println("vnc tests passed");
    }

    // FIPS 46 example and the classic textbook vector
    private static void des() {
        byte[] out = new byte[8];
        Des.encrypt(hex("133457799BBCDFF1"), hex("0123456789ABCDEF"), 0, out, 0);
        check("DES 133457799BBCDFF1", Arrays.equals(out, hex("85E813540F0AB405")));
        Des.encrypt(hex("0E329232EA6D0D73"), hex("8787878787878787"), 0, out, 0);
        check("DES 0E329232EA6D0D73", Arrays.equals(out, hex("0000000000000000")));
        System.out.println("des tests passed");
    }

    // The zlib decoder on java.util.zip output, sent as VNC servers do: one
    // stream, flushed (SYNC_FLUSH) after each piece, pieces decoded one by one
    private static void inflate() throws IOException {
        java.util.Random rnd = new java.util.Random(1);
        int[][] modes = {{0, java.util.zip.Deflater.DEFAULT_STRATEGY}, {1, java.util.zip.Deflater.DEFAULT_STRATEGY},
                         {6, java.util.zip.Deflater.DEFAULT_STRATEGY}, {9, java.util.zip.Deflater.FILTERED},
                         {6, java.util.zip.Deflater.HUFFMAN_ONLY}};
        for (int m = 0; m < modes.length; m++) {
            java.util.zip.Deflater d = new java.util.zip.Deflater(modes[m][0]);
            d.setStrategy(modes[m][1]);
            Inflate z = new Inflate();
            byte[] cbuf = new byte[1 << 20];
            int pieces = 0;
            for (int p = 0; p < 60; p++) {
                // Screen-like data: runs, repeats and some noise, of very different sizes
                int n = p % 7 == 0 ? rnd.nextInt(5) : rnd.nextInt(p % 3 == 0 ? 200000 : 3000);
                byte[] data = new byte[n];
                for (int i = 0; i < n; i++) {
                    int kind = (i / 97) % 4;
                    data[i] = (byte) (kind == 0 ? rnd.nextInt(256) : kind == 1 ? (i & 7) : kind == 2 ? 0 : data[Math.max(0, i - 300)]);
                }
                d.setInput(data);
                int clen = deflateAll(d, cbuf);
                DataInputStream in = new DataInputStream(new java.io.ByteArrayInputStream(cbuf, 0, clen));
                byte[] got = new byte[n];
                z.begin(in, clen);
                // Read in odd-sized pieces, as the decoders do
                for (int off = 0; off < n;) {
                    int k = Math.min(n - off, 1 + rnd.nextInt(5000));
                    z.read(got, off, k);
                    off += k;
                }
                z.end();
                if (!Arrays.equals(data, got)) {
                    throw new AssertionError("FAILED: inflate level " + modes[m][0] + " piece " + p);
                }
                pieces++;
            }
            check("inflate, level " + modes[m][0] + " strategy " + modes[m][1] + ": " + pieces + " pieces", true);
            // A new stream after reset(), as Tight's reset flags ask
            z.reset();
            d = new java.util.zip.Deflater(6);
            byte[] data = "a fresh stream after a reset, a fresh stream after a reset".getBytes();
            d.setInput(data);
            int clen = deflateAll(d, cbuf);
            byte[] got = new byte[data.length];
            z.begin(new DataInputStream(new java.io.ByteArrayInputStream(cbuf, 0, clen)), clen);
            z.read(got, 0, got.length);
            z.end();
            check("inflate after reset", Arrays.equals(data, got));
        }
        System.out.println("inflate tests passed");
    }

    // Compresses all of the Deflater's input with a sync flush. Deflater can
    // return nothing on the first call after a level or strategy change, so
    // it is called until the input is used up and it has nothing more to say.
    private static int deflateAll(java.util.zip.Deflater d, byte[] out) {
        int n = 0, k;
        do {
            k = d.deflate(out, n, out.length - n, java.util.zip.Deflater.SYNC_FLUSH);
            n += k;
        } while (k > 0 || !d.needsInput());
        return n;
    }

    // Each record: u16 w, u16 h, the image (big-endian RGB565), u32 length, one FramebufferUpdate at (3, 4)
    private static void stream(String path) throws IOException {
        DataInputStream f = new DataInputStream(new BufferedInputStream(new java.io.FileInputStream(path)));
        int n = 0;
        while (f.available() > 0) {
            final int w = f.readUnsignedShort(), h = f.readUnsignedShort();
            byte[] want = new byte[w * h * 2];
            f.readFully(want);
            byte[] msg = new byte[f.readInt()];
            f.readFully(msg);
            final byte[] got = new byte[w * h * 2];
            Rfb r = new Rfb(new DataInputStream(new java.io.ByteArrayInputStream(msg)));
            r.readMessage(new Rfb.Sink() {
                public void desktopSize(int nw, int nh) {
                }

                public void pixels(int x, int y, int pw, int ph, byte[] px) {
                    for (int j = 0; j < ph; j++) {
                        System.arraycopy(px, j * pw * 2, got, ((y - 4 + j) * w + x - 3) * 2, pw * 2);
                    }
                }

                public void copy(int sx, int sy, int cw, int ch, int dx, int dy) {
                }

                public void updateDone() {
                }

                public void bell() {
                }

                public void ext(int kind, byte[] payload) {
                }

                public void cutText(String text) {
                }
            });
            check("update " + n + " (" + w + "x" + h + ") decodes to the image", Arrays.equals(want, got));
            n++;
        }
        System.out.println("esp32 update vectors passed (" + n + ")");
    }

    private static byte[] grab(String host, int port, String password, int encoding, boolean bigEndian) throws IOException {
        return grab(host, port, password, encoding, bigEndian, Rfb.ENC_CURSOR);
    }

    /**
     * The whole screen with only `encoding` (and one pseudo-encoding) allowed,
     * as RGB565 in the given byte order. Asked for twice on one connection, so
     * zlib streams carry on across updates; both must match.
     */
    private static byte[] grab(String host, int port, String password, int encoding, boolean bigEndian, int pseudo)
        throws IOException {
        Socket s = new Socket(host, port);
        try {
            DataInputStream in = new DataInputStream(new BufferedInputStream(s.getInputStream()));
            DataOutputStream out = new DataOutputStream(s.getOutputStream());
            Rfb r = Rfb.connect(in, out, password, bigEndian, new int[] {encoding, Rfb.ENC_CURSOR, pseudo});
            r.jpeg = new ImageIoJpeg();
            byte[] first = null;
            long t0 = System.currentTimeMillis();
            for (int pass = 0; pass < 2; pass++) {
                byte[] fb = grabOnce(r, out);
                if (first == null) {
                    first = fb;
                }
                else if (!Arrays.equals(first, fb)) {
                    throw new AssertionError("FAILED: second full update differs, encoding " + encoding);
                }
            }
            System.out.println("  " + r.name + " " + r.width + "x" + r.height + ", encoding " + encoding
                               + (pseudo != Rfb.ENC_CURSOR ? " +" + pseudo : "") + (bigEndian ? " BE" : " LE") + ": "
                               + (System.currentTimeMillis() - t0) + " ms for 2");
            return first;
        }
        finally {
            s.close();
        }
    }

    private static byte[] grabOnce(Rfb r, DataOutputStream out) throws IOException {
        {
            final int w = r.width, h = r.height;
            final byte[] fb = new byte[w * h * 2];
            final boolean[] done = new boolean[1];
            out.write(Rfb.updateRequest(false, 0, 0, w, h));
            out.flush();
            while (!done[0]) {
                r.readMessage(new Rfb.Sink() {
                    public void desktopSize(int nw, int nh) {
                    }

                    public void pixels(int x, int y, int pw, int ph, byte[] px) {
                        for (int j = 0; j < ph; j++) {
                            System.arraycopy(px, j * pw * 2, fb, ((y + j) * w + x) * 2, pw * 2);
                        }
                    }

                    public void copy(int sx, int sy, int cw, int ch, int dx, int dy) {
                        throw new IllegalStateException("CopyRect in a full update");
                    }

                    public void updateDone() {
                        done[0] = true;
                    }

                    public void bell() {
                    }

                    public void ext(int kind, byte[] payload) {
                    }

                    public void cutText(String text) {
                    }
                });
            }
            return fb;
        }
    }

    // JPEG through ImageIO, standing in for the phone's decoder
    private static final class ImageIoJpeg implements Rfb.Jpeg {
        public boolean decode(byte[] data, int len, int w, int h, byte[] out, boolean bigEndian) {
            try {
                java.awt.image.BufferedImage img =
                    javax.imageio.ImageIO.read(new java.io.ByteArrayInputStream(data, 0, len));
                if (img == null || img.getWidth() != w || img.getHeight() != h) {
                    return false;
                }
                for (int j = 0, o = 0; j < h; j++) {
                    for (int i = 0; i < w; i++, o += 2) {
                        int c = img.getRGB(i, j);
                        int v = ((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x001F);
                        out[o] = (byte) (bigEndian ? v >> 8 : v);
                        out[o + 1] = (byte) (bigEndian ? v : v >> 8);
                    }
                }
                return true;
            }
            catch (IOException e) {
                return false;
            }
        }
    }

    // Mean difference per colour component (out of 31 or 63) of two little-endian RGB565 images
    private static int meanError(byte[] a, byte[] b) {
        long sum = 0;
        for (int i = 0; i + 1 < a.length; i += 2) {
            int x = (a[i] & 0xFF) | (a[i + 1] & 0xFF) << 8, y = (b[i] & 0xFF) | (b[i + 1] & 0xFF) << 8;
            sum += Math.abs((x >> 11) - (y >> 11)) + Math.abs(((x >> 5) & 63) - ((y >> 5) & 63)) + Math.abs((x & 31) - (y & 31));
        }
        return (int) (sum / (a.length / 2 * 3));
    }

    // Logs every update for 10 s: scroll a terminal on the server to see CopyRect
    private static void watch(String host, int port, String password) throws IOException {
        Socket s = new Socket(host, port);
        DataInputStream in = new DataInputStream(new BufferedInputStream(s.getInputStream()));
        final DataOutputStream out = new DataOutputStream(s.getOutputStream());
        final Rfb r = Rfb.connect(in, out, password, false,
                                  new int[] {Rfb.ENC_COPYRECT, Rfb.ENC_HEXTILE, Rfb.ENC_RAW, Rfb.ENC_CURSOR,
                                             Rfb.ENC_DESKTOP_SIZE, Rfb.ENC_LAST_RECT});
        out.write(Rfb.updateRequest(false, 0, 0, r.width, r.height));
        out.flush();
        s.setSoTimeout(10000);
        long end = System.currentTimeMillis() + 10000;
        try {
            while (System.currentTimeMillis() < end) {
                r.readMessage(new Rfb.Sink() {
                    public void desktopSize(int w, int h) {
                        System.out.println("  size " + w + "x" + h);
                    }

                    public void pixels(int x, int y, int w, int h, byte[] px) {
                        System.out.println("  pixels " + x + "," + y + " " + w + "x" + h);
                    }

                    public void copy(int sx, int sy, int w, int h, int dx, int dy) {
                        System.out.println("  copy " + sx + "," + sy + " " + w + "x" + h + " -> " + dx + "," + dy);
                    }

                    public void updateDone() {
                        System.out.println("  update done");
                        try {
                            out.write(Rfb.updateRequest(true, 0, 0, r.width, r.height));
                            out.flush();
                        }
                        catch (IOException e) {
                            throw new RuntimeException(e);
                        }
                    }

                    public void bell() {
                        System.out.println("  bell");
                    }

                    public void ext(int kind, byte[] payload) {
                        System.out.println("  BB9780 message " + kind + ", " + payload.length + " bytes");
                    }

                    public void cutText(String text) {
                        System.out.println("  clipboard: " + text.length() + " characters");
                    }
                });
            }
        }
        catch (java.net.SocketTimeoutException e) {
            // quiet screen
        }
        s.close();
    }

    private static byte[] swap(byte[] b) {
        byte[] o = new byte[b.length];
        for (int i = 0; i + 1 < b.length; i += 2) {
            o[i] = b[i + 1];
            o[i + 1] = b[i];
        }
        return o;
    }

    private static int distinct(byte[] b) {
        boolean[] seen = new boolean[65536];
        int n = 0;
        for (int i = 0; i + 1 < b.length; i += 2) {
            int v = (b[i] & 0xFF) | (b[i + 1] & 0xFF) << 8;
            if (!seen[v]) {
                seen[v] = true;
                n++;
            }
        }
        return n;
    }

    private static byte[] hex(String s) {
        byte[] b = new byte[s.length() / 2];
        for (int i = 0; i < b.length; i++) {
            b[i] = (byte) Integer.parseInt(s.substring(2 * i, 2 * i + 2), 16);
        }
        return b;
    }

    private static void check(String what, boolean ok) {
        if (!ok) {
            throw new AssertionError("FAILED: " + what);
        }
        System.out.println("  ok: " + what);
    }
}
