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
 *   VncTest HOST PORT [PASSWORD]      handshake, then the whole screen once
 *                                     per encoding (Raw, Hextile, RRE): all
 *                                     must decode to the same pixels
 *   VncTest HOST PORT PASSWORD watch  prints updates for 10 s (CopyRects too)
 */
public final class VncTest {
    public static void main(String[] args) throws Exception {
        if (args.length == 1 && args[0].equals("des")) {
            des();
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
        byte[] rawBe = grab(host, port, password, Rfb.ENC_RAW, true);
        byte[] hexBe = grab(host, port, password, Rfb.ENC_HEXTILE, true);
        check("hextile = raw", Arrays.equals(raw, hex));
        check("rre = raw", Arrays.equals(raw, rre));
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

    /** The whole screen with only `encoding` allowed, as RGB565 in the given byte order. */
    private static byte[] grab(String host, int port, String password, int encoding, boolean bigEndian) throws IOException {
        Socket s = new Socket(host, port);
        try {
            DataInputStream in = new DataInputStream(new BufferedInputStream(s.getInputStream()));
            DataOutputStream out = new DataOutputStream(s.getOutputStream());
            Rfb r = Rfb.connect(in, out, password, bigEndian, new int[] {encoding, Rfb.ENC_CURSOR});
            final int w = r.width, h = r.height;
            final byte[] fb = new byte[w * h * 2];
            final boolean[] done = new boolean[1];
            out.write(Rfb.updateRequest(false, 0, 0, w, h));
            out.flush();
            long t0 = System.currentTimeMillis();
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
                });
            }
            System.out.println("  " + r.name + " " + w + "x" + h + ", encoding " + encoding + (bigEndian ? " BE" : " LE")
                               + ": " + (System.currentTimeMillis() - t0) + " ms");
            return fb;
        }
        finally {
            s.close();
        }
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
