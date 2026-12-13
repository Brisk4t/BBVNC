package com.brisk4t.bbvnc;

import net.rim.device.api.ui.Field;
import net.rim.device.api.ui.Graphics;

/**
 * A horizontal slider: roll the trackpad left or right while it is focused.
 * (GaugeField's EDITABLE style doesn't respond to the 9780's trackpad.)
 * Up/down movement is left to the screen, so focus moves on as usual.
 * Notifies its change listener on every change.
 */
final class SliderField extends Field {
    private static final int TRACK_H = 4;
    private static final int KNOB = 14;
    private static final int PAD = 6;

    private final String label;
    private final int min, max;
    private int value;

    SliderField(String label, int min, int max, int value) {
        super(Field.FOCUSABLE);
        this.label = label;
        this.min = min;
        this.max = max;
        this.value = clamp(value);
    }

    int getValue() {
        return value;
    }

    private int clamp(int v) {
        return Math.max(min, Math.min(max, v));
    }

    protected void layout(int width, int height) {
        setExtent(width, Math.min(height, getFont().getHeight() + KNOB + 3 * PAD));
    }

    // Horizontal rolls change the value, one step per trackpad unit
    protected boolean navigationMovement(int dx, int dy, int status, int time) {
        if (dx == 0 || Math.abs(dy) > Math.abs(dx)) {
            return false;
        }
        int v = clamp(value + dx);
        if (v != value) {
            value = v;
            invalidate();
            fieldChangeNotify(0);
        }
        return true;
    }

    protected void onFocus(int direction) {
        super.onFocus(direction);
        invalidate();
    }

    protected void onUnfocus() {
        super.onUnfocus();
        invalidate();
    }

    // The focus look is drawn by paint(): a larger, filled knob
    protected void drawFocus(Graphics g, boolean on) {
        paint(g);
    }

    protected void paint(Graphics g) {
        int w = getWidth();
        int textH = getFont().getHeight();
        int colour = g.getColor();
        g.setColor(Theme.TEXT);
        g.drawText(label + ": " + value, PAD, PAD);

        // Track, filled up to the knob
        int left = PAD + KNOB / 2;
        int right = w - PAD - KNOB / 2;
        int cy = PAD + textH + PAD + KNOB / 2;
        int kx = left + (right - left) * (value - min) / Math.max(1, max - min);
        g.setColor(Theme.LINE);
        g.fillRect(left, cy - TRACK_H / 2, right - left, TRACK_H);
        g.setColor(Theme.ACCENT);
        g.fillRect(left, cy - TRACK_H / 2, kx - left, TRACK_H);

        boolean focus = isFocus();
        int r = focus ? KNOB / 2 : KNOB / 2 - 2;
        g.fillArc(kx - r, cy - r, 2 * r, 2 * r, 0, 360);
        if (!focus) {
            g.setColor(Theme.TEXT);
            g.fillArc(kx - r + 2, cy - r + 2, 2 * r - 4, 2 * r - 4, 0, 360);
        }
        g.setColor(colour);
    }
}
