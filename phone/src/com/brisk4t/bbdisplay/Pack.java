package com.brisk4t.bbdisplay;

/**
 * Decoder for BB9780_ENC_PACK tiles. u8 P, then P palette colours (2 bytes
 * each); P = 0 means pixels are 2 bytes, else 1-byte palette indexes. Then
 * operations: control byte c, op = c >> 6, length n = (c & 63) + 1, or if
 * (c & 63) == 63, n = 64 + the u16 that follows.
 *   op 0: n literal pixels; op 1: one pixel, n times; op 2: n pixels copied from one row up.
 * Pixels are copied as sent, in the byte order the phone asked for in HELLO.
 * Plain Java with no RIM classes, so it is tested on a desktop JVM.
 */
final class Pack {
    private Pack() {
    }

    /** Decodes len bytes at src[off] into exactly pixels*2 bytes of dst, rows w pixels wide. Returns false if malformed. */
    static boolean decode(byte[] src, int off, int len, byte[] dst, int w, int pixels) {
        int end = off + len;
        if (len < 1) {
            return false;
        }
        int colours = src[off] & 0xFF;
        int pal = off + 1; // palette entry k is at src[pal + 2k]
        int i = pal + colours * 2;
        if (i > end) {
            return false;
        }
        int o = 0;
        int outEnd = pixels * 2;
        int row = w * 2;
        while (i < end) {
            int c = src[i++] & 0xFF;
            int n = (c & 63) + 1;
            if ((c & 63) == 63) {
                if (i + 2 > end) {
                    return false;
                }
                n = 64 + ((src[i] & 0xFF) << 8 | (src[i + 1] & 0xFF));
                i += 2;
            }
            int bytes = n * 2;
            if (o + bytes > outEnd) {
                return false;
            }
            int op = c >> 6;
            if (op == 0) {
                // Literal pixels
                if (colours == 0) {
                    if (i + bytes > end) {
                        return false;
                    }
                    System.arraycopy(src, i, dst, o, bytes);
                    i += bytes;
                    o += bytes;
                }
                else {
                    if (i + n > end) {
                        return false;
                    }
                    for (int k = 0; k < n; k++) {
                        int p = src[i++] & 0xFF;
                        if (p >= colours) {
                            return false;
                        }
                        p = pal + p * 2;
                        dst[o++] = src[p];
                        dst[o++] = src[p + 1];
                    }
                }
            }
            else if (op == 1) {
                // Repeat: write one pixel, then double the filled span with arraycopy
                int p;
                if (colours == 0) {
                    if (i + 2 > end) {
                        return false;
                    }
                    p = i;
                    i += 2;
                }
                else {
                    if (i + 1 > end || (src[i] & 0xFF) >= colours) {
                        return false;
                    }
                    p = pal + (src[i++] & 0xFF) * 2;
                }
                dst[o] = src[p];
                dst[o + 1] = src[p + 1];
                int filled = 2;
                while (filled < bytes) {
                    int chunk = Math.min(filled, bytes - filled);
                    System.arraycopy(dst, o, dst, o + filled, chunk);
                    filled += chunk;
                }
                o += bytes;
            }
            else if (op == 2) {
                // From the row above, at most a row at a time so the source is always finished
                if (o < row) {
                    return false;
                }
                while (bytes > 0) {
                    int chunk = Math.min(bytes, row);
                    System.arraycopy(dst, o - row, dst, o, chunk);
                    o += chunk;
                    bytes -= chunk;
                }
            }
            else {
                return false;
            }
        }
        return o == outEnd;
    }
}
