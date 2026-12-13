package com.brisk4t.bbdisplay;

import net.rim.device.api.ui.Field;
import net.rim.device.api.ui.FieldChangeListener;
import net.rim.device.api.ui.Font;
import net.rim.device.api.ui.component.CheckboxField;
import net.rim.device.api.ui.component.LabelField;
import net.rim.device.api.ui.component.SeparatorField;
import net.rim.device.api.ui.container.MainScreen;

/** App settings; each change is saved as it is made. */
final class SettingsScreen extends MainScreen {
    SettingsScreen(final Settings settings) {
        setTitle("Settings");

        final SliderField speed = SpeedPopup.speedSlider(settings.cursorSpeed);
        speed.setChangeListener(new FieldChangeListener() {
            public void fieldChanged(Field field, int context) {
                settings.cursorSpeed = speed.getValue();
                settings.save();
            }
        });
        add(speed);
        add(hint("Roll left or right to change. Faster finger movements move the cursor further, like a laptop "
                 + "touchpad."));
        add(new SeparatorField());

        final CheckboxField awake = new CheckboxField("Keep Wi-Fi awake", settings.keepAwake);
        awake.setChangeListener(new FieldChangeListener() {
            public void fieldChanged(Field field, int context) {
                settings.keepAwake = awake.getChecked();
                settings.save();
            }
        });
        add(awake);
        add(hint("Sends a little traffic all the time, so the phone's Wi-Fi power saving doesn't add lag. "
                 + "Uses more battery."));
        add(new SeparatorField());

        final CheckboxField stats = new CheckboxField("Show statistics", settings.showStats);
        stats.setChangeListener(new FieldChangeListener() {
            public void fieldChanged(Field field, int context) {
                settings.showStats = stats.getChecked();
                settings.save();
            }
        });
        add(stats);
        add(hint("Data rate, frames per second and timings, over the remote screen."));
        speed.setFocus();
    }

    static LabelField hint(String text) {
        LabelField l = new LabelField(text, LabelField.NON_FOCUSABLE);
        l.setFont(l.getFont().derive(Font.PLAIN, l.getFont().getHeight() * 4 / 5));
        return l;
    }

    protected boolean onSavePrompt() {
        return true;
    }
}
