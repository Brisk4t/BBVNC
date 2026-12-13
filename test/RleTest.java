package com.brisk4t.bbdisplay;

import java.io.DataInputStream;
import java.io.FileInputStream;
import java.io.EOFException;

/**
 * Decodes the C encoder's test vectors (test_codec writes them) with the
 * phone's Rle and Pack classes and compares every pixel. Desktop JVM only.
 */
public final class RleTest {
    public static void main(String[] args) throws Exception {
        DataInputStream in = new DataInputStream(new FileInputStream(args[0]));
        int cases = 0;
        int failures = 0;
        while (true) {
            int enc;
            try {
                enc = in.readUnsignedByte();
            }
            catch (EOFException e) {
                break;
            }
            int w = in.readUnsignedShort();
            int h = in.readUnsignedShort();
            boolean be = in.readUnsignedByte() != 0;
            int len = in.readInt();
            byte[] data = new byte[len];
            in.readFully(data);
            byte[] dec = new byte[w * h * 2];
            boolean ok = enc == 2 ? Pack.decode(data, 0, len, dec, w, w * h) : Rle.decode(data, 0, len, dec, w * h);
            if (!ok) {
                System.out.println("case " + cases + " (" + w + "x" + h + ", encoding " + enc + "): decode failed");
            }
            // Expected pixels are stored big-endian; the decoder output is in the sent order
            for (int k = 0; k < w * h; k++) {
                int want = in.readUnsignedShort();
                int got = be ? ((dec[2 * k] & 0xFF) << 8 | (dec[2 * k + 1] & 0xFF))
                             : ((dec[2 * k + 1] & 0xFF) << 8 | (dec[2 * k] & 0xFF));
                if (ok && got != want) {
                    System.out.println("case " + cases + " (" + w + "x" + h + "): pixel " + k + " = "
                                       + Integer.toHexString(got) + ", want " + Integer.toHexString(want));
                    ok = false;
                }
            }
            if (!ok) {
                failures++;
            }
            cases++;
        }
        // Malformed input must be rejected, not overrun
        byte[] dst = new byte[4];
        if (Rle.decode(new byte[] {(byte) 200, 1, 2}, 0, 3, dst, 2)) {
            System.out.println("an overlong repeat run was accepted");
            failures++;
        }
        if (Rle.decode(new byte[] {5, 1, 2}, 0, 3, dst, 2)) {
            System.out.println("a truncated literal was accepted");
            failures++;
        }
        if (Pack.decode(new byte[] {0, (byte) 0x80, 1}, 0, 3, dst, 2, 2) || Pack.decode(new byte[] {1, 1, 2, 0, 3}, 0, 5, dst, 2, 1)
            || Pack.decode(new byte[] {0, (byte) 0x40, 1, 2}, 0, 4, dst, 1, 2) || Pack.decode(new byte[] {0, 0, 1}, 0, 3, dst, 2, 1)) {
            System.out.println("malformed pack data was accepted");
            failures++;
        }
        System.out.println(failures == 0 ? "java decoders: " + cases + " vector cases passed" : failures + " FAILURES");
        System.exit(failures == 0 ? 0 : 1);
    }
}
