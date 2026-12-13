package com.brisk4t.bbvnc;

import net.rim.device.api.system.Characters;
import net.rim.device.api.ui.Field;
import net.rim.device.api.ui.Font;
import net.rim.device.api.ui.Graphics;

/** A two-line list row: a name and a dimmer detail line. Click or Enter runs its action. */
final class ConnectionRow extends Field {
    private static final int PAD = 6;

    final Connection connection; // null for a row that isn't a connection, like "Add connection"
    private final Runnable action;
    private final String title;
    private final String detail;
    private Font titleFont;
    private Font detailFont;

    ConnectionRow(Connection connection, String title, String detail, Runnable action) {
        super(Field.FOCUSABLE);
        this.connection = connection;
        this.title = title;
        this.detail = detail;
        this.action = action;
    }

    protected void layout(int width, int height) {
        Font f = getFont();
        titleFont = f.derive(Font.BOLD);
        detailFont = f.derive(Font.PLAIN, f.getHeight() * 4 / 5);
        setExtent(width, PAD + titleFont.getHeight() + detailFont.getHeight() + PAD);
    }

    protected void paint(Graphics g) {
        boolean focused = g.isDrawingStyleSet(Graphics.DRAWSTYLE_FOCUS);
        int fg = g.getColor(); // the theme's, which is light on the focus highlight
        g.setFont(titleFont);
        g.setColor(focused ? fg : Theme.TEXT);
        g.drawText(title, PAD, PAD, Graphics.ELLIPSIS, getWidth() - 2 * PAD);
        g.setFont(detailFont);
        g.setColor(focused ? fg : Theme.DIM);
        g.drawText(detail, PAD, PAD + titleFont.getHeight(), Graphics.ELLIPSIS, getWidth() - 2 * PAD);
        g.setColor(fg);
    }

    protected boolean navigationClick(int status, int time) {
        action.run();
        return true;
    }

    protected boolean keyChar(char c, int status, int time) {
        if (c == Characters.ENTER) {
            action.run();
            return true;
        }
        return super.keyChar(c, status, time);
    }
}
