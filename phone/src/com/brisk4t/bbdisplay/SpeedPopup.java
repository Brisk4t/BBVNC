package com.brisk4t.bbdisplay;

import net.rim.device.api.system.Characters;
import net.rim.device.api.ui.Field;
import net.rim.device.api.ui.FieldChangeListener;
import net.rim.device.api.ui.component.ButtonField;
import net.rim.device.api.ui.component.LabelField;
import net.rim.device.api.ui.container.PopupScreen;
import net.rim.device.api.ui.container.VerticalFieldManager;

/** A popup with the cursor speed slider; changes apply as the slider moves. */
final class SpeedPopup extends PopupScreen {
    interface Listener {
        void speedChanged(int speed);
    }

    SpeedPopup(int speed, final Listener listener) {
        super(new VerticalFieldManager());
        add(new LabelField("Roll left or right to change; roll down to Done.", LabelField.NON_FOCUSABLE));
        final SliderField slider = speedSlider(speed);
        slider.setChangeListener(new FieldChangeListener() {
            public void fieldChanged(Field field, int context) {
                listener.speedChanged(slider.getValue());
            }
        });
        add(slider);
        ButtonField done = new ButtonField("Done", ButtonField.CONSUME_CLICK | Field.FIELD_HCENTER);
        done.setChangeListener(new FieldChangeListener() {
            public void fieldChanged(Field field, int context) {
                close();
            }
        });
        add(done);
        slider.setFocus();
    }

    static SliderField speedSlider(int speed) {
        return new SliderField("Cursor speed", Pointer.MIN_SPEED, Pointer.MAX_SPEED, speed);
    }

    // Back closes, like Done
    protected boolean keyChar(char c, int status, int time) {
        if (c == Characters.ESCAPE) {
            close();
            return true;
        }
        return super.keyChar(c, status, time);
    }
}
