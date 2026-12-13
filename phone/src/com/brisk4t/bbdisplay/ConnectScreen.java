package com.brisk4t.bbdisplay;

import net.rim.device.api.system.WLANInfo;
import net.rim.device.api.ui.Field;
import net.rim.device.api.ui.FieldChangeListener;
import net.rim.device.api.ui.UiApplication;
import net.rim.device.api.ui.component.ButtonField;
import net.rim.device.api.ui.component.EditField;
import net.rim.device.api.ui.component.LabelField;
import net.rim.device.api.ui.component.SeparatorField;
import net.rim.device.api.ui.container.MainScreen;

/** Start screen: the ESP32's address (remembered) and the Wi-Fi state. */
final class ConnectScreen extends MainScreen {
    private final EditField host;
    private final EditField port;
    private final SliderField speed;
    private final LabelField wifi = new LabelField("");

    ConnectScreen() {
        setTitle("BB Display");
        Settings s = Settings.load();
        host = new EditField("ESP32 address: ", s.host, 64, EditField.NO_NEWLINE);
        port = new EditField("Port: ", String.valueOf(s.port), 5, EditField.NO_NEWLINE | EditField.FILTER_INTEGER);
        speed = SpeedPopup.speedSlider(s.cursorSpeed); // roll left or right on it
        ButtonField connect = new ButtonField("Connect", ButtonField.CONSUME_CLICK);
        connect.setChangeListener(new FieldChangeListener() {
            public void fieldChanged(Field field, int context) {
                connect();
            }
        });

        add(wifi);
        add(new SeparatorField());
        add(host);
        add(port);
        add(speed);
        add(connect);
        add(new SeparatorField());
        add(new LabelField("The ESP32 chooses how the trackpad works: a cursor (click = touch) or "
                           + "moving focus (click = select). Alt + trackpad: arrow keys. "
                           + "Back: Esc. Menu > Disconnect to leave.", LabelField.NON_FOCUSABLE));
        updateWifi();
    }

    protected void onExposed() {
        super.onExposed();
        updateWifi();
    }

    private void updateWifi() {
        try {
            if (WLANInfo.getWLANState() == WLANInfo.WLAN_STATE_CONNECTED) {
                WLANInfo.WLANAPInfo ap = WLANInfo.getAPInfo();
                wifi.setText("Wi-Fi: " + (ap != null ? ap.getSSID() : "connected"));
            }
            else {
                wifi.setText("Wi-Fi: not connected. Join the ESP32's network first.");
            }
        }
        catch (Throwable t) {
            wifi.setText("");
        }
    }

    private void connect() {
        Settings s = Settings.load();
        s.host = host.getText().trim();
        try {
            s.port = Integer.parseInt(port.getText().trim());
        }
        catch (NumberFormatException e) {
            s.port = 7070;
        }
        s.cursorSpeed = speed.getValue();
        s.save();
        UiApplication.getUiApplication().pushScreen(new DisplayScreen(s));
    }

    // Don't ask "save changes?" on close: settings are saved on Connect
    protected boolean onSavePrompt() {
        return true;
    }
}
