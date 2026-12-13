package com.brisk4t.bbvnc;

import net.rim.device.api.system.Characters;
import net.rim.device.api.ui.Field;
import net.rim.device.api.ui.Font;
import net.rim.device.api.ui.Graphics;
import net.rim.device.api.ui.Screen;
import net.rim.device.api.ui.XYEdges;
import net.rim.device.api.ui.component.ActiveRichTextField;
import net.rim.device.api.ui.component.CheckboxField;
import net.rim.device.api.ui.component.EditField;
import net.rim.device.api.ui.component.LabelField;
import net.rim.device.api.ui.component.PasswordEditField;
import net.rim.device.api.ui.component.SeparatorField;
import net.rim.device.api.ui.container.MainScreen;
import net.rim.device.api.ui.decor.BackgroundFactory;
import net.rim.device.api.ui.decor.BorderFactory;

/**
 * The app's dark look: colours, and fields that draw with them. The phone's
 * theme draws light backgrounds and black text, so each field here sets its
 * text colour before the theme paints it; focused fields keep the theme's
 * colours, which suit its blue focus highlight.
 */
final class Theme {
    static final int BG = 0x121212;
    static final int SURFACE = 0x262626; // title bar, buttons, popups
    static final int TEXT = 0xE6E6E6;
    static final int DIM = 0x9A9A9A;     // hints and detail lines
    static final int LINE = 0x3A3A3A;
    static final int ACCENT = 0x2F7BF5;

    private Theme() {
    }

    /** A dark screen with a dark title bar. */
    static void apply(MainScreen s, String title) {
        s.setBackground(BackgroundFactory.createSolidBackground(BG));
        s.getMainManager().setBackground(BackgroundFactory.createSolidBackground(BG));
        LabelField t = label(title, LabelField.NON_FOCUSABLE | Field.USE_ALL_WIDTH);
        t.setFont(t.getFont().derive(Font.BOLD));
        t.setPadding(new XYEdges(6, 8, 6, 8));
        t.setBackground(BackgroundFactory.createSolidBackground(SURFACE));
        s.setTitle(t);
    }

    /** A popup's dark panel. */
    static void popup(Screen s) {
        s.setBackground(BackgroundFactory.createSolidBackground(SURFACE));
        s.setBorder(BorderFactory.createSimpleBorder(new XYEdges(1, 1, 1, 1), new XYEdges(LINE, LINE, LINE, LINE),
                                                     0));
    }

    // Text in `colour` unless focused
    private static void colour(Graphics g, int colour) {
        if (!g.isDrawingStyleSet(Graphics.DRAWSTYLE_FOCUS)) {
            g.setColor(colour);
        }
    }

    static LabelField label(String text, long style) {
        return new LabelField(text, style) {
            protected void paint(Graphics g) {
                colour(g, TEXT);
                super.paint(g);
            }
        };
    }

    /** Smaller grey text under a field. */
    static LabelField hint(String text) {
        LabelField l = new LabelField(text, LabelField.NON_FOCUSABLE) {
            protected void paint(Graphics g) {
                colour(g, DIM);
                super.paint(g);
            }
        };
        l.setFont(l.getFont().derive(Font.PLAIN, l.getFont().getHeight() * 4 / 5));
        return l;
    }

    /** A section heading. */
    static LabelField heading(String text) {
        LabelField l = new LabelField(text, LabelField.NON_FOCUSABLE) {
            protected void paint(Graphics g) {
                g.setColor(ACCENT);
                super.paint(g);
            }
        };
        l.setFont(l.getFont().derive(Font.BOLD));
        l.setPadding(new XYEdges(8, 0, 2, 0));
        return l;
    }

    static SeparatorField separator() {
        return new SeparatorField() {
            protected void paint(Graphics g) {
                g.setColor(LINE);
                g.drawLine(0, getHeight() / 2, getWidth(), getHeight() / 2);
            }
        };
    }

    static EditField edit(String label, String text, int max, long style) {
        return new EditField(label, text, max, style) {
            protected void paint(Graphics g) {
                colour(g, TEXT);
                super.paint(g);
            }
        };
    }

    static PasswordEditField password(String label, String text, int max, long style) {
        return new PasswordEditField(label, text, max, style) {
            protected void paint(Graphics g) {
                colour(g, TEXT);
                super.paint(g);
            }
        };
    }

    static CheckboxField checkbox(String label, boolean checked) {
        return new CheckboxField(label, checked) {
            protected void paint(Graphics g) {
                colour(g, TEXT);
                super.paint(g);
            }
        };
    }

    /** Text whose web links the phone recognises: the menu then offers to open them. */
    static ActiveRichTextField links(String text) {
        return new ActiveRichTextField(text, ActiveRichTextField.READONLY) {
            protected void paint(Graphics g) {
                colour(g, TEXT);
                super.paint(g);
            }
        };
    }

    /** A flat button: dark, blue when focused. Click or Enter notifies its change listener. */
    static final class Button extends Field {
        private static final int PAD_X = 14, PAD_Y = 6, GAP = 3;
        private final String text;

        Button(String text, long style) {
            super(Field.FOCUSABLE | style);
            this.text = text;
        }

        public int getPreferredWidth() {
            return getFont().getAdvance(text) + 2 * PAD_X + 2 * GAP;
        }

        public int getPreferredHeight() {
            return getFont().getHeight() + 2 * PAD_Y + 2 * GAP;
        }

        protected void layout(int width, int height) {
            setExtent(Math.min(width, getPreferredWidth()), Math.min(height, getPreferredHeight()));
        }

        protected void paint(Graphics g) {
            boolean focus = isFocus();
            int w = getWidth() - 2 * GAP, h = getHeight() - 2 * GAP;
            g.setColor(focus ? ACCENT : SURFACE);
            g.fillRoundRect(GAP, GAP, w, h, 8, 8);
            g.setColor(focus ? ACCENT : LINE);
            g.drawRoundRect(GAP, GAP, w, h, 8, 8);
            g.setColor(focus ? 0xFFFFFF : TEXT);
            g.drawText(text, GAP + PAD_X, GAP + PAD_Y);
        }

        // The fill shows focus: no theme highlight on top
        protected void drawFocus(Graphics g, boolean on) {
            paint(g);
        }

        protected void onFocus(int direction) {
            super.onFocus(direction);
            invalidate();
        }

        protected void onUnfocus() {
            super.onUnfocus();
            invalidate();
        }

        protected boolean navigationClick(int status, int time) {
            fieldChangeNotify(0);
            return true;
        }

        protected boolean keyChar(char c, int status, int time) {
            if (c == Characters.ENTER) {
                fieldChangeNotify(0);
                return true;
            }
            return super.keyChar(c, status, time);
        }
    }
}
