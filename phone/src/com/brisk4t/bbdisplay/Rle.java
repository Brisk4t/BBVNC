package com.brisk4t.bbdisplay;

/**
 * Decoder for BB9780_ENC_RLE tiles: PackBits on 16-bit pixels.
 * Control byte c &lt; 128: c+1 literal pixels follow; c &gt;= 128: one pixel
 * follows, repeated c-126 times. Pixels are copied as sent (2 bytes each), so
 * the output is in whatever byte order the phone asked for in HELLO.
 * Plain Java with no RIM classes, so it is tested on a desktop JVM.
 */
final class Rle {
    private Rle() {
    }

    /** Decodes len bytes at src[off] into exactly pixels*2 bytes of dst. Returns false if malformed. */
    static boolean decode(byte[] src, int off, int len, byte[] dst, int pixels) {
        int i = off;
        int end = off + len;
        int o = 0;
        int outEnd = pixels * 2;
        while (i < end) {
            int c = src[i++] & 0xFF;
            if (c < 128) {
                // Literal run
                int n = (c + 1) * 2;
                if (i + n > end || o + n > outEnd) {
                    return false;
                }
                System.arraycopy(src, i, dst, o, n);
                i += n;
                o += n;
            }
            else {
                // Repeat run: write one pixel, then double the filled span with arraycopy
                int total = (c - 126) * 2;
                if (i + 2 > end || o + total > outEnd) {
                    return false;
                }
                dst[o] = src[i];
                dst[o + 1] = src[i + 1];
                i += 2;
                int filled = 2;
                while (filled < total) {
                    int chunk = Math.min(filled, total - filled);
                    System.arraycopy(dst, o, dst, o + filled, chunk);
                    filled += chunk;
                }
                o += total;
            }
        }
        return o == outEnd;
    }
}
