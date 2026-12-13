package com.brisk4t.bbdisplay;

import net.rim.device.api.ui.Trackball;

/**
 * Cursor ballistics in the style of a laptop touchpad: the gain rises
 * smoothly with stroke speed up to a cap, so slow strokes are precise and a
 * quick flick still crosses the screen; fractions of a pixel carry over.
 * The 9780's trackpad (unfiltered) reports one unit per event, so stroke
 * speed is the event rate, not the event size. Integer only.
 */
final class Pointer {
    static final int MIN_SPEED = 1;
    static final int MAX_SPEED = 10;
    static final int DEFAULT_SPEED = 5;

    // Pixels per trackpad unit at low speed for each speed setting, x256: 8.5 to 58, x1.24 a step
    private static final int[] BASE = {2176, 2696, 3340, 4138, 5120, 6343, 7859, 9737, 12064, 14947};
    // Stroke speed (units per second) where acceleration starts and where it tops out
    private static final int ACCEL_FROM = 30;
    private static final int ACCEL_TO = 120;
    private static final int MAX_GAIN = 768; // x256: 3x at full speed
    private static final int PAUSE_MS = 150; // a longer gap starts a new stroke

    private int base = BASE[DEFAULT_SPEED - 1];
    private int fx, fy;  // sub-pixel remainders, x256
    private int speed;   // smoothed stroke speed, units per second
    private int lastTime;
    private int events, units, pixels, gaps, gapMs, topSpeed; // for report(), since the last one

    void setSpeed(int s) {
        base = BASE[Math.max(MIN_SPEED, Math.min(MAX_SPEED, s)) - 1];
    }

    void reset() {
        fx = 0;
        fy = 0;
        speed = 0;
    }

    /** Turns a trackpad movement at `time` (ms) into whole pixels in out[0], out[1]. */
    void move(int dx, int dy, int time, int[] out) {
        int dt = time - lastTime;
        lastTime = time;
        int ax = dx < 0 ? -dx : dx;
        int ay = dy < 0 ? -dy : dy;
        if (dt < 0 || dt > PAUSE_MS) {
            reset(); // the first event of a stroke says nothing about its speed
        }
        else {
            // Units per second over this gap (hypot approximated as max + min/2), smoothed over the last few
            int mag = Math.max(ax, ay) + Math.min(ax, ay) / 2;
            int v = mag * 1000 / Math.max(4, dt);
            speed = (speed + v) / 2;
            gaps++;
            gapMs += dt;
            topSpeed = Math.max(topSpeed, speed);
        }

        int step = base * gain(speed) / 256; // pixels per unit, x256
        fx += dx * step;
        fy += dy * step;
        out[0] = fx / 256; // truncates toward zero: the remainder keeps its sign
        out[1] = fy / 256;
        fx -= out[0] * 256;
        fy -= out[1] * 256;

        events++;
        units += ax + ay;
        pixels += (out[0] < 0 ? -out[0] : out[0]) + (out[1] < 0 ? -out[1] : out[1]);
    }

    /**
     * For the statistics line, since the last call: trackpad units and cursor
     * pixels per event, the average gap between events, the top smoothed
     * stroke speed, and the system trackpad sensitivity (x/y).
     */
    String report() {
        String s = "pad " + (events == 0 ? "-" : tenths(units * 10 / events) + "u " + (pixels / events) + "px")
                   + " " + (gaps == 0 ? "-" : String.valueOf(gapMs / gaps)) + "ms top" + topSpeed + "u/s"
                   + " sys" + sensitivity(Trackball.getSensitivityXForSystem()) + "/"
                   + sensitivity(Trackball.getSensitivityYForSystem());
        events = 0;
        units = 0;
        pixels = 0;
        gaps = 0;
        gapMs = 0;
        topSpeed = 0;
        return s;
    }

    private static String sensitivity(int s) {
        return s == Trackball.SENSITIVITY_UNSET ? "-" : String.valueOf(s);
    }

    private static String tenths(int x10) {
        return (x10 / 10) + "." + (x10 % 10);
    }

    // 1x for slow strokes, rising linearly to MAX_GAIN for fast ones (x256)
    private static int gain(int v) {
        if (v <= ACCEL_FROM) {
            return 256;
        }
        if (v >= ACCEL_TO) {
            return MAX_GAIN;
        }
        return 256 + (MAX_GAIN - 256) * (v - ACCEL_FROM) / (ACCEL_TO - ACCEL_FROM);
    }
}
