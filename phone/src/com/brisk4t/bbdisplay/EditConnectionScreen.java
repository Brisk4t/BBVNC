package com.brisk4t.bbdisplay;

import net.rim.device.api.ui.Field;
import net.rim.device.api.ui.FieldChangeListener;
import net.rim.device.api.ui.MenuItem;
import net.rim.device.api.ui.component.ButtonField;
import net.rim.device.api.ui.component.Dialog;
import net.rim.device.api.ui.component.EditField;
import net.rim.device.api.ui.component.Menu;
import net.rim.device.api.ui.component.PasswordEditField;
import net.rim.device.api.ui.container.MainScreen;

/** Adds a connection (when given null) or edits one. */
final class EditConnectionScreen extends MainScreen {
    private final Settings settings;
    private final Connection editing; // null when adding
    private final EditField name;
    private final EditField host;
    private final EditField port;
    private final PasswordEditField password;

    EditConnectionScreen(Settings settings, Connection c) {
        this.settings = settings;
        this.editing = c;
        setTitle(c == null ? "Add connection" : "Edit connection");
        name = new EditField("Name: ", c != null ? c.name : "", 40, EditField.NO_NEWLINE);
        host = new EditField("Address: ", c != null ? c.host : "", 64, EditField.NO_NEWLINE);
        port = new EditField("Port: ", String.valueOf(c != null ? c.port : Connection.PORT), 5,
                             EditField.NO_NEWLINE | EditField.FILTER_INTEGER);
        password = new PasswordEditField("Password: ", c != null ? c.password : "", 64, EditField.NO_NEWLINE);
        ButtonField save = new ButtonField("Save", ButtonField.CONSUME_CLICK | Field.FIELD_HCENTER);
        save.setChangeListener(new FieldChangeListener() {
            public void fieldChanged(Field field, int context) {
                if (onSave()) {
                    close();
                }
            }
        });

        add(name);
        add(host);
        add(port);
        add(SettingsScreen.hint("An ESP32 display, or a computer running a VNC server (port 5900 + its display "
                                + "number)."));
        add(password);
        add(SettingsScreen.hint("Only if the server asks for one. Up to 8 characters count."));
        add(save);
        setDirty(false);
        (c == null ? (Field) host : name).setFocus();
    }

    // Checks and stores the fields; false (and a message) if something is missing
    protected boolean onSave() {
        String h = host.getText().trim();
        if (h.length() == 0) {
            Dialog.alert("Enter the address: an IP like 192.168.1.20, or a host name.");
            host.setFocus();
            return false;
        }
        int p;
        try {
            p = Integer.parseInt(port.getText().trim());
        }
        catch (NumberFormatException e) {
            p = 0;
        }
        if (p <= 0 || p > 65535) {
            Dialog.alert("Enter a port between 1 and 65535. VNC servers use 5900 + the display number.");
            port.setFocus();
            return false;
        }
        String n = name.getText().trim();
        Connection c = editing;
        if (c == null) {
            c = new Connection(n, h, p);
            settings.connections.insertElementAt(c, 0);
        }
        c.name = n.length() > 0 ? n : h;
        c.host = h;
        c.port = p;
        c.password = password.getText();
        settings.save();
        setDirty(false);
        return true;
    }

    protected void makeMenu(Menu menu, int instance) {
        menu.add(new MenuItem("Save", 0x10, 0x10) {
            public void run() {
                if (onSave()) {
                    close();
                }
            }
        });
        super.makeMenu(menu, instance);
    }
}
