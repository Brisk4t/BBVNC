package com.brisk4t.bbdisplay;

import java.io.DataInputStream;
import java.io.IOException;

/**
 * A zlib (RFC 1950/1951) decoder for VNC's compressed encodings. ZRLE and
 * Tight keep one zlib stream going for the whole connection and send it in
 * pieces, one per rectangle, each ending with a flush. So the decoder keeps
 * its state (sliding window, current block) between pieces: begin() hands it
 * the next piece, read() takes decompressed bytes from it, end() checks the
 * piece was used up. Input is read from the socket as needed, never past the
 * piece. Plain Java 1.3, so it also runs in tests on a desktop JVM.
 */
final class Inflate {
    private static final int FAST = 9; // Huffman codes up to this long decode in one table lookup
    private static final int WSIZE = 32768;

    private static final short[] LEN_BASE = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59,
                                             67, 83, 99, 115, 131, 163, 195, 227, 258};
    private static final byte[] LEN_EXTRA = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4,
                                             5, 5, 5, 5, 0};
    private static final short[] DIST_BASE = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385,
                                              513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    private static final byte[] DIST_EXTRA = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10,
                                              10, 11, 11, 12, 12, 13, 13};
    private static final byte[] CL_ORDER = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

    /** A canonical Huffman code: counts per length, symbols in code order, and a lookup table for short codes. */
    private static final class Huff {
        final short[] count = new short[16];
        final short[] symbol;
        final int[] fast = new int[1 << FAST]; // (length << 16) | symbol, 0 if the code is longer than FAST

        Huff(int n) {
            symbol = new short[n];
        }

        // Builds the code from n code lengths; false if they are over-subscribed
        boolean build(byte[] len, int off, int n) {
            for (int i = 0; i < 16; i++) {
                count[i] = 0;
            }
            for (int s = 0; s < n; s++) {
                count[len[off + s]]++;
            }
            int left = 1;
            for (int l = 1; l < 16; l++) {
                left = (left << 1) - count[l];
                if (left < 0) {
                    return false;
                }
            }
            short[] offs = new short[16];
            for (int l = 1; l < 15; l++) {
                offs[l + 1] = (short) (offs[l] + count[l]);
            }
            for (int s = 0; s < n; s++) {
                if (len[off + s] != 0) {
                    symbol[offs[len[off + s]]++] = (short) s;
                }
            }
            // Short codes: every table index whose low bits are the (bit-reversed) code
            for (int i = 0; i < fast.length; i++) {
                fast[i] = 0;
            }
            int code = 0, k = 0;
            for (int l = 1; l <= FAST; l++) {
                for (int c = 0; c < count[l]; c++) {
                    int rev = 0;
                    for (int b = 0; b < l; b++) {
                        rev |= ((code >> b) & 1) << (l - 1 - b);
                    }
                    for (int i = rev; i < fast.length; i += 1 << l) {
                        fast[i] = (l << 16) | symbol[k];
                    }
                    code++;
                    k++;
                }
                code <<= 1;
            }
            return true;
        }
    }

    private static final Huff FIXED_LIT = new Huff(288);
    private static final Huff FIXED_DIST = new Huff(30);

    static {
        byte[] l = new byte[288];
        for (int i = 0; i < 288; i++) {
            l[i] = (byte) (i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8);
        }
        FIXED_LIT.build(l, 0, 288);
        byte[] d = new byte[30];
        for (int i = 0; i < 30; i++) {
            d[i] = 5;
        }
        FIXED_DIST.build(d, 0, 30);
    }

    // Input: the current piece, read from the socket as bits are needed
    private DataInputStream src;
    private int left; // bytes of the piece not read yet
    private int bits; // bits read but not used, low bit first
    private int nbits;

    // Output history for back-references
    private final byte[] window = new byte[WSIZE];
    private int wpos;
    private int have; // bytes in the window so far (up to WSIZE)

    // Where in the stream we are
    private static final int BETWEEN = 0; // before a block header (or the zlib header)
    private static final int STORED = 1;
    private static final int CODES = 2;
    private int mode;
    private boolean started;   // the zlib header was read
    private boolean lastBlock; // the current block is the final one
    private int storedLeft;
    private int copyLeft;      // bytes of a back-reference still to copy
    private int copyDist;
    private Huff lit, dist;
    private final Huff dynLit = new Huff(288);
    private final Huff dynDist = new Huff(30);
    private final Huff lenCode = new Huff(19);
    private final byte[] lengths = new byte[288 + 30];

    /** Starts a new stream (Tight's "reset" flags). */
    void reset() {
        bits = nbits = 0;
        wpos = have = 0;
        mode = BETWEEN;
        started = lastBlock = false;
        storedLeft = copyLeft = 0;
    }

    /** The next piece of the stream: len bytes to come from in. */
    void begin(DataInputStream in, int len) {
        src = in;
        left = len;
    }

    /**
     * Finishes the piece: whatever input is left must be the end of the flush
     * (an empty stored block) and produce no output.
     */
    void end() throws IOException {
        while (left > 0) {
            if (copyLeft > 0 || (mode == STORED && storedLeft > 0)) {
                throw new IOException("zlib piece has more data than the rectangle");
            }
            if (mode == STORED) {
                mode = BETWEEN;
            }
            else if (mode == BETWEEN) {
                blockHeader();
            }
            else if (decode(lit) == 256) {
                mode = BETWEEN;
            }
            else {
                throw new IOException("zlib piece has more data than the rectangle");
            }
        }
        src = null;
    }

    /** Decompresses exactly n bytes into b. */
    void read(byte[] b, int off, int n) throws IOException {
        int end = off + n;
        while (off < end) {
            if (copyLeft > 0) {
                // Back-reference: from the window, possibly overlapping what it writes
                int k = Math.min(copyLeft, end - off);
                copyLeft -= k;
                int from = wpos - copyDist;
                while (k-- > 0) {
                    byte v = window[from & (WSIZE - 1)];
                    from++;
                    b[off++] = v;
                    window[wpos] = v;
                    wpos = (wpos + 1) & (WSIZE - 1);
                }
                continue;
            }
            if (mode == CODES) {
                int sym = decode(lit);
                if (sym < 256) {
                    byte v = (byte) sym;
                    b[off++] = v;
                    window[wpos] = v;
                    wpos = (wpos + 1) & (WSIZE - 1);
                    if (have < WSIZE) {
                        have++;
                    }
                }
                else if (sym == 256) {
                    mode = BETWEEN;
                }
                else {
                    sym -= 257;
                    if (sym >= 29) {
                        throw new IOException("bad zlib length code");
                    }
                    int len = LEN_BASE[sym] + getBits(LEN_EXTRA[sym]);
                    int d = decode(dist);
                    if (d >= 30) {
                        throw new IOException("bad zlib distance code");
                    }
                    d = DIST_BASE[d] + getBits(DIST_EXTRA[d]);
                    if (d > have) {
                        throw new IOException("zlib distance too far back");
                    }
                    copyLeft = len;
                    copyDist = d;
                    have = Math.min(WSIZE, have + len);
                }
            }
            else if (mode == STORED) {
                if (storedLeft == 0) {
                    mode = BETWEEN;
                    continue;
                }
                byte v = (byte) getBits(8);
                storedLeft--;
                b[off++] = v;
                window[wpos] = v;
                wpos = (wpos + 1) & (WSIZE - 1);
                if (have < WSIZE) {
                    have++;
                }
            }
            else {
                blockHeader();
            }
        }
    }

    /** One decompressed byte. */
    int read() throws IOException {
        read(one, 0, 1);
        return one[0] & 0xFF;
    }

    private final byte[] one = new byte[1];

    // The zlib header (once), then one block header
    private void blockHeader() throws IOException {
        if (lastBlock) {
            throw new IOException("zlib stream already ended");
        }
        if (!started) {
            int cmf = getBits(8), flg = getBits(8);
            if ((cmf & 15) != 8 || ((cmf << 8) | flg) % 31 != 0 || (flg & 32) != 0) {
                throw new IOException("bad zlib header");
            }
            started = true;
        }
        lastBlock = getBits(1) == 1;
        int type = getBits(2);
        if (type == 0) {
            // Stored: to a byte boundary, then LEN and its complement
            bits >>>= nbits & 7;
            nbits -= nbits & 7;
            int len = getBits(16), nlen = getBits(16);
            if (len != (~nlen & 0xFFFF)) {
                throw new IOException("bad zlib stored block");
            }
            storedLeft = len;
            mode = STORED;
        }
        else if (type == 1) {
            lit = FIXED_LIT;
            dist = FIXED_DIST;
            mode = CODES;
        }
        else if (type == 2) {
            dynamicTables();
            lit = dynLit;
            dist = dynDist;
            mode = CODES;
        }
        else {
            throw new IOException("bad zlib block type");
        }
    }

    // A dynamic block's code tables, themselves Huffman coded
    private void dynamicTables() throws IOException {
        int nlen = getBits(5) + 257, ndist = getBits(5) + 1, ncode = getBits(4) + 4;
        if (nlen > 286 || ndist > 30) {
            throw new IOException("bad zlib table sizes");
        }
        byte[] l = lengths;
        for (int i = 0; i < 19; i++) {
            l[CL_ORDER[i]] = (byte) (i < ncode ? getBits(3) : 0);
        }
        if (!lenCode.build(l, 0, 19)) {
            throw new IOException("bad zlib code lengths");
        }
        int i = 0;
        while (i < nlen + ndist) {
            int sym = decode(lenCode);
            if (sym < 16) {
                l[i++] = (byte) sym;
                continue;
            }
            int rep, v = 0;
            if (sym == 16) {
                if (i == 0) {
                    throw new IOException("bad zlib repeat");
                }
                v = l[i - 1];
                rep = 3 + getBits(2);
            }
            else if (sym == 17) {
                rep = 3 + getBits(3);
            }
            else {
                rep = 11 + getBits(7);
            }
            if (i + rep > nlen + ndist) {
                throw new IOException("bad zlib repeat");
            }
            while (rep-- > 0) {
                l[i++] = (byte) v;
            }
        }
        if (l[256] == 0 || !dynLit.build(l, 0, nlen) || !dynDist.build(l, nlen, ndist)) {
            throw new IOException("bad zlib code lengths");
        }
    }

    // One Huffman-coded symbol: a table lookup for short codes, else bit by bit
    private int decode(Huff h) throws IOException {
        while (nbits < FAST && left > 0) {
            bits |= src.readUnsignedByte() << nbits;
            nbits += 8;
            left--;
        }
        int e = h.fast[bits & ((1 << FAST) - 1)];
        int len = e >>> 16;
        if (e != 0 && len <= nbits) {
            bits >>>= len;
            nbits -= len;
            return e & 0xFFFF;
        }
        int code = 0, first = 0, index = 0;
        for (int l = 1; l < 16; l++) {
            code |= getBits(1);
            int count = h.count[l];
            if (code - count < first) {
                return h.symbol[index + (code - first)];
            }
            index += count;
            first = (first + count) << 1;
            code <<= 1;
        }
        throw new IOException("bad zlib code");
    }

    private int getBits(int n) throws IOException {
        while (nbits < n) {
            if (left <= 0) {
                throw new IOException("zlib piece ended early");
            }
            bits |= src.readUnsignedByte() << nbits;
            nbits += 8;
            left--;
        }
        int v = bits & ((1 << n) - 1);
        bits >>>= n;
        nbits -= n;
        return v;
    }
}
