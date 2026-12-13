package com.brisk4t.bbdisplay;

import net.rim.device.api.system.Characters;
import net.rim.device.api.ui.Field;
import net.rim.device.api.ui.FieldChangeListener;
import net.rim.device.api.ui.component.ButtonField;
import net.rim.device.api.ui.component.LabelField;
import net.rim.device.api.ui.container.HorizontalFieldManager;
import net.rim.device.api.ui.container.PopupScreen;
import net.rim.device.api.ui.container.VerticalFieldManager;

/** F1 to F12, four to a row: click one to send it, Back to cancel. */
final class FKeyPopup extends PopupScreen {
    private static int last = 11; // the key focused when the popup opens: F11 at first

    FKeyPopup(final VncLink vnc) {
        super(new VerticalFieldManager());
        add(new LabelField("Send a function key", LabelField.NON_FOCUSABLE | Field.FIELD_HCENTER));
        ButtonField focus = null;
        HorizontalFieldManager row = null;
        // One button per key; each row holds four
        for (int k = 1; k <= 12; k++) {
            if ((k - 1) % 4 == 0) {
                row = new HorizontalFieldManager(Field.FIELD_HCENTER);
                add(row);
            }
            final int key = k;
            ButtonField b = new ButtonField("F" + k, ButtonField.CONSUME_CLICK);
            b.setChangeListener(new FieldChangeListener() {
                public void fieldChanged(Field field, int context) {
                    last = key;
                    close();
                    vnc.tapKeysym(VncLink.XK_F1 + key - 1);
                }
            });
            row.add(b);
            if (k == last) {
                focus = b;
            }
        }
        focus.setFocus();
    }

    protected boolean keyChar(char c, int status, int time) {
        if (c == Characters.ESCAPE) {
            close();
            return true;
        }
        return super.keyChar(c, status, time);
    }
}
