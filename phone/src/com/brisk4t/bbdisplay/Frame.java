package com.brisk4t.bbdisplay;

import net.rim.device.api.system.Bitmap;
import net.rim.device.api.ui.Field;
import net.rim.device.api.ui.Font;
import net.rim.device.api.ui.Graphics;
import net.rim.device.api.ui.UiApplication;
import net.rim.device.api.ui.XYRect;

/**
 * The ESP32's framebuffer drawn full screen, plus the local trackpad cursor
 * and text overlays. Tiles arrive on the link thread; painting happens on the
 * event thread. Lock order: event lock, then fbLock (the link thread never
 * holds fbLock while taking the event lock).
 */
final class Frame extends Field {
    private static final int CURSOR_W = 13;
    private static final int CURSOR_H = 18;

    // How tiles get into the bitmap. RIM's docs leave setRGB565's byte order and
    // scanLength unit open, so each way is tried at startup on a test tile.
    private static final int MODE_LE_BYTES = 0;  // setRGB565, little-endian, scanLength in bytes
    private static final int MODE_LE_PIXELS = 1; // setRGB565, little-endian, scanLength in pixels
    private static final int MODE_BE_BYTES = 2;
    private static final int MODE_BE_PIXELS = 3;
    private static final int MODE_ARGB = 4;      // convert to ARGB in Java, then setARGB
    private static final String[] MODE_NAMES = {"565 LE/bytes", "565 LE/px", "565 BE/bytes", "565 BE/px", "ARGB"};

    private int[] argb = new int[0]; // MODE_ARGB conversion buffer (declared before calibrate() runs)
    private final int mode = calibrate();
    /** Byte order to ask the ESP32 for. */
    final boolean bigEndian = (mode == MODE_BE_BYTES || mode == MODE_BE_PIXELS);
    final String modeName = MODE_NAMES[mode];

    private final Object fbLock = new Object();
    private Bitmap fb;
    private byte[] shown = new byte[0];   // the same picture as fb, RGB565 as sent: the source for moves
    private byte[] scratch = new byte[0]; // a moved rectangle, packed
    private int fbW;
    private int fbH;
    // Area changed since the last flush, in framebuffer coordinates (fbLock)
    private int dirtyX0 = Integer.MAX_VALUE;
    private int dirtyY0 = Integer.MAX_VALUE;
    private int dirtyX1 = -1;
    private int dirtyY1 = -1;

    private int ox; // framebuffer position on the screen (centred)
    private int oy;
    // The part of a framebuffer larger than the screen that is shown (its top
    // left); it follows the cursor. Screen = (ox + x - vx, oy + y - vy).
    private int vx;
    private int vy;
    private static final int PAN_MARGIN = 24; // the view moves when the cursor gets this close to an edge
    private int cx; // cursor as drawn, framebuffer coordinates
    private int cy;
    private int tx; // where the trackpad has sent it: the drawn cursor glides there
    private int ty;
    private boolean pressed;
    private boolean cursorVisible = true;
    volatile int paintMs; // time spent drawing the framebuffer, reset by the stats tick
    private boolean displayOn = true;
    private String status = "Connecting...";
    private String stats;
    private boolean showStats;

    Frame() {
        super(Field.NON_FOCUSABLE);
    }

    protected void layout(int width, int height) {
        setExtent(width, height);
        centre();
    }

    private void centre() {
        ox = Math.max(0, (getWidth() - fbW) / 2);
        oy = Math.max(0, (getHeight() - fbH) / 2);
        vx = Math.max(0, Math.min(vx, fbW - getWidth()));
        vy = Math.max(0, Math.min(vy, fbH - getHeight()));
    }

    // ---- called from the link thread ------------------------------------

    /** WELCOME: (re)creates the framebuffer bitmap if the size changed. */
    void setFbSize(int w, int h) {
        synchronized (fbLock) {
            if (fb == null || w != fbW || h != fbH) {
                fb = new Bitmap(Bitmap.ROWWISE_16BIT_COLOR, w, h);
                clear(fb, w, h); // new bitmaps hold leftover memory
                shown = new byte[w * h * 2]; // zero: black, like the cleared bitmap
                fbW = w;
                fbH = h;
                cx = w / 2;
                cy = h / 2;
                tx = cx;
                ty = cy;
            }
        }
        synchronized (UiApplication.getEventLock()) {
            centre();
            follow(); // a big remote screen opens with the view around the cursor
            invalidate();
        }
    }

    /** Copies decoded RGB565 pixels into the framebuffer; shown at the next flush(). */
    void putTile(int x, int y, int w, int h, byte[] pixels) {
        synchronized (fbLock) {
            if (fb == null || x + w > fbW || y + h > fbH) {
                return;
            }
            write(fb, mode, pixels, x, y, w, h);
            for (int j = 0; j < h; j++) {
                System.arraycopy(pixels, j * w * 2, shown, ((y + j) * fbW + x) * 2, w * 2);
            }
            markDirty(x, y, w, h);
        }
    }

    /** MOVE: copies w x h pixels already on screen from (sx, sy) to (dx, dy); shown at the next flush(). */
    void move(int sx, int sy, int w, int h, int dx, int dy) {
        synchronized (fbLock) {
            if (fb == null || w <= 0 || h <= 0 || sx + w > fbW || sy + h > fbH || dx + w > fbW || dy + h > fbH) {
                return;
            }
            // Rows in the order that never overwrites a source row before it is read
            int row = fbW * 2;
            for (int k = 0; k < h; k++) {
                int j = (dy <= sy) ? k : h - 1 - k;
                System.arraycopy(shown, (sy + j) * row + sx * 2, shown, (dy + j) * row + dx * 2, w * 2);
            }
            // Into the bitmap, through a packed copy of the destination
            if (scratch.length < w * h * 2) {
                scratch = new byte[w * h * 2];
            }
            for (int j = 0; j < h; j++) {
                System.arraycopy(shown, (dy + j) * row + dx * 2, scratch, j * w * 2, w * 2);
            }
            write(fb, mode, scratch, dx, dy, w, h);
            markDirty(dx, dy, w, h);
        }
    }

    private void markDirty(int x, int y, int w, int h) {
        dirtyX0 = Math.min(dirtyX0, x);
        dirtyY0 = Math.min(dirtyY0, y);
        dirtyX1 = Math.max(dirtyX1, x + w);
        dirtyY1 = Math.max(dirtyY1, y + h);
    }

    /** SYNC: repaints everything changed since the last flush. */
    void flush() {
        int x0, y0, x1, y1;
        synchronized (fbLock) {
            if (dirtyX1 < 0) {
                return;
            }
            x0 = dirtyX0;
            y0 = dirtyY0;
            x1 = dirtyX1;
            y1 = dirtyY1;
            dirtyX0 = dirtyY0 = Integer.MAX_VALUE;
            dirtyX1 = dirtyY1 = -1;
        }
        synchronized (UiApplication.getEventLock()) {
            invalidate(ox + x0 - vx, oy + y0 - vy, x1 - x0, y1 - y0);
        }
    }

    void setDisplayOn(boolean on) {
        synchronized (UiApplication.getEventLock()) {
            displayOn = on;
            invalidate();
        }
    }

    /** A centred message (connecting, lost link...), or null to hide it. */
    void setStatus(String s) {
        synchronized (UiApplication.getEventLock()) {
            status = s;
            invalidate();
        }
    }

    void setStats(String s) {
        synchronized (UiApplication.getEventLock()) {
            stats = s;
            if (showStats) {
                invalidate(0, 0, getWidth(), 2 * getFont().getHeight() + 6);
            }
        }
    }

    // ---- called on the event thread --------------------------------------

    void setShowStats(boolean show) {
        showStats = show;
        invalidate();
    }

    /** Moves where the cursor is heading, within the framebuffer; glide() draws the way there. */
    void moveCursor(int dx, int dy) {
        tx = Math.max(0, Math.min(fbW - 1, tx + dx));
        ty = Math.max(0, Math.min(fbH - 1, ty + dy));
    }

    /**
     * One animation step (~60 per second): the drawn cursor covers part of
     * the way to its target, so the trackpad's coarse steps become a glide.
     * Returns true if it moved.
     */
    boolean glide() {
        int nx = cx + glideStep(tx - cx);
        int ny = cy + glideStep(ty - cy);
        return place(nx, ny);
    }

    /** Puts the drawn cursor at its target at once (a click lands where the cursor was heading). */
    boolean snap() {
        return place(tx, ty);
    }

    // 60% of the remaining distance, at least a pixel
    private static int glideStep(int d) {
        if (d == 0) {
            return 0;
        }
        int step = d * 154 / 256;
        return step != 0 ? step : (d > 0 ? 1 : -1);
    }

    private boolean place(int nx, int ny) {
        if (nx == cx && ny == cy) {
            return false;
        }
        invalidateCursor();
        cx = nx;
        cy = ny;
        if (!follow()) {
            invalidateCursor();
        }
        return true;
    }

    // Moves the view of a framebuffer larger than the screen so the cursor
    // stays PAN_MARGIN from its edges; returns true (and repaints) if it moved
    private boolean follow() {
        int w = getWidth(), h = getHeight();
        int nvx = vx, nvy = vy;
        if (fbW > w) {
            nvx = Math.max(Math.min(nvx, cx - PAN_MARGIN), cx + PAN_MARGIN - w);
            nvx = Math.max(0, Math.min(nvx, fbW - w));
        }
        if (fbH > h) {
            nvy = Math.max(Math.min(nvy, cy - PAN_MARGIN), cy + PAN_MARGIN - h);
            nvy = Math.max(0, Math.min(nvy, fbH - h));
        }
        if (nvx == vx && nvy == vy) {
            return false;
        }
        vx = nvx;
        vy = nvy;
        invalidate();
        return true;
    }

    /** Hidden in encoder mode, where focus highlights show the position. Call on the UI thread. */
    void setCursorVisible(boolean visible) {
        cursorVisible = visible;
        invalidateCursor();
    }

    void setPressed(boolean p) {
        pressed = p;
        invalidateCursor();
    }

    int cursorX() {
        return cx;
    }

    int cursorY() {
        return cy;
    }

    private void invalidateCursor() {
        invalidate(ox + cx - vx - 1, oy + cy - vy - 1, CURSOR_W + 2, CURSOR_H + 2);
    }

    protected void paint(Graphics g) {
        XYRect clip = g.getClippingRect();
        g.setColor(0x000000);
        g.fillRect(clip.x, clip.y, clip.width, clip.height);
        synchronized (fbLock) {
            if (fb != null && displayOn) {
                long t0 = System.currentTimeMillis();
                g.drawBitmap(ox, oy, Math.min(fbW, getWidth()), Math.min(fbH, getHeight()), fb, vx, vy);
                paintMs += (int) (System.currentTimeMillis() - t0);
            }
        }
        if (fb != null && cursorVisible) {
            drawCursor(g, ox + cx - vx, oy + cy - vy);
        }
        if (status != null) {
            drawBanner(g, status);
        }
        if (showStats && stats != null) {
            // One line per '\n'-separated part
            Font f = getFont();
            int y = 0;
            int start = 0;
            while (start <= stats.length()) {
                int end = stats.indexOf('\n', start);
                if (end < 0) {
                    end = stats.length();
                }
                String line = stats.substring(start, end);
                g.setColor(0x000000);
                g.fillRect(0, y, f.getAdvance(line) + 8, f.getHeight() + 2);
                g.setColor(0x00FF00);
                g.drawText(line, 4, y + 1);
                y += f.getHeight() + 2;
                start = end + 1;
            }
        }
    }

    // An arrow: black outline, white (yellow while pressed) inside
    private void drawCursor(Graphics g, int x, int y) {
        for (int i = 0; i < CURSOR_H; i++) {
            int w = (i < 13) ? i * 3 / 4 + 1 : 3;
            int sx = (i < 13) ? x : x + (i - 12);
            g.setColor(0x000000);
            g.fillRect(sx, y + i, w + 2, 1);
            if (i > 0 && i < CURSOR_H - 1 && w > 1) {
                g.setColor(pressed ? 0xFFD700 : 0xFFFFFF);
                g.fillRect(sx + 1, y + i, w, 1);
            }
        }
    }

    private void drawBanner(Graphics g, String text) {
        Font f = getFont();
        int w = Math.min(getWidth() - 20, f.getAdvance(text) + 24);
        int h = f.getHeight() + 16;
        int x = (getWidth() - w) / 2;
        int y = (getHeight() - h) / 2;
        g.setColor(0x303030);
        g.fillRect(x, y, w, h);
        g.setColor(0x808080);
        g.drawRect(x, y, w, h);
        g.setColor(0xFFFFFF);
        g.drawText(text, x + 12, y + 8, Graphics.ELLIPSIS, w - 24);
    }

    // ---- benchmark --------------------------------------------------------

    /**
     * Times decoding and storing a full 480x360 screen, as 15 tiles of 480x24,
     * into a spare bitmap. RLE: half long repeat runs, half literal pixels.
     * Pack: 16 colours, a mix of literals, repeats and copies from above.
     * Runs on the caller's thread; returns a one-line report.
     */
    String benchmark() {
        int w = 480, h = 24, tiles = 15, reps = 4, runPx = 128;
        Bitmap b = new Bitmap(Bitmap.ROWWISE_16BIT_COLOR, w, h);
        byte[] px = new byte[w * h * 2];
        // Encode: alternate a 128-pixel repeat run and a 128-pixel literal run
        int runs = w * h / runPx;
        byte[] enc = new byte[runs / 2 * 3 + (runs - runs / 2) * (1 + runPx * 2)];
        int o = 0;
        for (int r = 0; r < runs; r++) {
            if ((r & 1) == 0) {
                enc[o++] = (byte) (runPx + 126);
                enc[o++] = (byte) 0x1F;
                enc[o++] = (byte) 0xF8;
            }
            else {
                enc[o++] = (byte) (runPx - 1);
                for (int k = 0; k < runPx * 2; k++) {
                    enc[o++] = (byte) (k * 7);
                }
            }
        }
        // Pack: 63-pixel operations, cycling literal / repeat (/ above, after the first row)
        byte[] pk = new byte[1 + 32 + w * h * 2];
        int p = 0;
        pk[p++] = 16;
        for (int k = 0; k < 32; k++) {
            pk[p++] = (byte) (k * 37);
        }
        for (int pos = 0, k = 0; pos < w * h; k++) {
            int n = Math.min(63, w * h - pos);
            int op = (pos < w) ? k % 2 : k % 3;
            pk[p++] = (byte) (op << 6 | (n - 1));
            if (op == 0) {
                for (int j = 0; j < n; j++) {
                    pk[p++] = (byte) ((j * 5) & 15);
                }
            }
            else if (op == 1) {
                pk[p++] = (byte) (k & 15);
            }
            pos += n;
        }
        long rleMs = 0, packMs = 0, storeMs = 0;
        for (int rep = 0; rep < reps; rep++) {
            for (int t = 0; t < tiles; t++) {
                long t0 = System.currentTimeMillis();
                Rle.decode(enc, 0, o, px, w * h);
                long t1 = System.currentTimeMillis();
                Pack.decode(pk, 0, p, px, w, w * h);
                long t2 = System.currentTimeMillis();
                write(b, mode, px, 0, 0, w, h);
                long t3 = System.currentTimeMillis();
                rleMs += t1 - t0;
                packMs += t2 - t1;
                storeMs += t3 - t2;
            }
        }
        return "Screen: rle " + (rleMs / reps) + ", pack " + (packMs / reps) + ", store " + (storeMs / reps) + " ms";
    }

    // ---- writing pixels into the bitmap ---------------------------------

    /** Writes w*h RGB565 pixels (2 bytes each, rows packed) at (x, y). */
    private void write(Bitmap b, int m, byte[] px, int x, int y, int w, int h) {
        if (m == MODE_ARGB) {
            int n = w * h;
            if (argb.length < n) {
                argb = new int[n];
            }
            toArgb(px, argb, n);
            b.setARGB(argb, 0, w, x, y, w, h);
        }
        else {
            int scan = (m == MODE_LE_BYTES || m == MODE_BE_BYTES) ? w * 2 : w;
            b.setRGB565(px, 0, scan, x, y, w, h);
        }
    }

    // Little-endian RGB565 to opaque ARGB, with the top bits replicated
    private static void toArgb(byte[] px, int[] out, int n) {
        for (int i = 0, j = 0; i < n; i++, j += 2) {
            int v = (px[j] & 0xFF) | (px[j + 1] & 0xFF) << 8;
            int r = (v >> 11) & 0x1F;
            int g = (v >> 5) & 0x3F;
            int bl = v & 0x1F;
            out[i] = 0xFF000000 | (r << 19 | (r >> 2) << 16) | (g << 10 | (g >> 4) << 8) | (bl << 3 | bl >> 2);
        }
    }

    private static void clear(Bitmap b, int w, int h) {
        int[] black = new int[w];
        for (int i = 0; i < w; i++) {
            black[i] = 0xFF000000;
        }
        for (int y = 0; y < h; y++) {
            b.setARGB(black, 0, w, 0, y, w, 1);
        }
    }

    // Distinct colours for the test tile; byte-swapped, none matches another
    private static final int[] TEST = {0xF800, 0x07E0, 0x001F, 0xFFE0, 0x07FF, 0xF81F, 0x8410, 0xFC00, 0x041F};

    /**
     * Finds the first mode that puts a 3x3 tile exactly at (2,3) of a black
     * 8x8 bitmap, leaving the rest black. The tile is not at the origin and
     * spans several rows, so a wrong row length or position shows up.
     */
    private int calibrate() {
        for (int m = MODE_LE_BYTES; m < MODE_ARGB; m++) {
            boolean be = (m == MODE_BE_BYTES || m == MODE_BE_PIXELS);
            byte[] d = new byte[18]; // exactly 9 pixels: a too-long row length reads past it
            for (int k = 0; k < 9; k++) {
                int v = TEST[k];
                d[2 * k] = (byte) (be ? v >> 8 : v);
                d[2 * k + 1] = (byte) (be ? v : v >> 8);
            }
            try {
                Bitmap b = new Bitmap(Bitmap.ROWWISE_16BIT_COLOR, 8, 8);
                clear(b, 8, 8);
                write(b, m, d, 2, 3, 3, 3);
                if (matches(b)) {
                    return m;
                }
            }
            catch (Throwable t) {
                // this way of calling setRGB565 is wrong for this OS
            }
        }
        return MODE_ARGB;
    }

    private static boolean matches(Bitmap b) {
        int[] out = new int[64];
        b.getARGB(out, 0, 8, 0, 0, 8, 8);
        for (int y = 0; y < 8; y++) {
            for (int x = 0; x < 8; x++) {
                boolean inTile = x >= 2 && x < 5 && y >= 3 && y < 6;
                int want = inTile ? TEST[(y - 3) * 3 + (x - 2)] : 0;
                if (!close(out[y * 8 + x], want)) {
                    return false;
                }
            }
        }
        return true;
    }

    // Compares an ARGB pixel with an RGB565 value, allowing for rounding
    private static boolean close(int argb, int v) {
        int r = ((v >> 11) & 0x1F) * 255 / 31;
        int g = ((v >> 5) & 0x3F) * 255 / 63;
        int b = (v & 0x1F) * 255 / 31;
        return Math.abs(((argb >> 16) & 0xFF) - r) <= 12 && Math.abs(((argb >> 8) & 0xFF) - g) <= 12
               && Math.abs((argb & 0xFF) - b) <= 12;
    }
}
