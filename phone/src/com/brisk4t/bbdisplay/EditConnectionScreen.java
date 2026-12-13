package com.brisk4t.bbdisplay;

import net.rim.device.api.ui.Field;
import net.rim.device.api.ui.FieldChangeListener;
import net.rim.device.api.ui.Font;
import net.rim.device.api.ui.MenuItem;
import net.rim.device.api.ui.component.ButtonField;
import net.rim.device.api.ui.component.Dialog;
import net.rim.device.api.ui.component.EditField;
import net.rim.device.api.ui.component.LabelField;
import net.rim.device.api.ui.component.Menu;
import net.rim.device.api.ui.component.ObjectChoiceField;
import net.rim.device.api.ui.component.PasswordEditField;
import net.rim.device.api.ui.container.MainScreen;
import net.rim.device.api.ui.container.VerticalFieldManager;

/** Adds a connection (when given null) or edits one; the password shows for VNC only. */
final class EditConnectionScreen extends MainScreen {
    private static final String[] TYPES = {"ESP32 display", "VNC server"};

    private final Settings settings;
    private final Connection editing; // null when adding
    private final EditField name;
    private final ObjectChoiceField type;
    private final EditField host;
    private final EditField port;
    private final PasswordEditField password;
    private final VerticalFieldManager vncOnly = new VerticalFieldManager();
    private int shownType;

    EditConnectionScreen(Settings settings, Connection c) {
        this.settings = settings;
        this.editing = c;
        setTitle(c == null ? "Add connection" : "Edit connection");
        shownType = c != null ? c.type : Connection.VNC; // new ones are usually computers
        name = new EditField("Name: ", c != null ? c.name : "", 40, EditField.NO_NEWLINE);
        type = new ObjectChoiceField("Type: ", TYPES, shownType);
        host = new EditField("Address: ", c != null ? c.host : "", 64, EditField.NO_NEWLINE);
        port = new EditField("Port: ", String.valueOf(c != null ? c.port : Connection.defaultPort(shownType)), 5,
                             EditField.NO_NEWLINE | EditField.FILTER_INTEGER);
        password = new PasswordEditField("Password: ", c != null ? c.password : "", 64, EditField.NO_NEWLINE);
        LabelField passwordHint = new LabelField("Only if the server asks for one. Up to 8 characters count.",
                                                 LabelField.NON_FOCUSABLE);
        passwordHint.setFont(passwordHint.getFont().derive(Font.PLAIN, passwordHint.getFont().getHeight() * 4 / 5));
        vncOnly.add(password);
        vncOnly.add(passwordHint);

        // A new type brings its usual port, unless one was typed
        type.setChangeListener(new FieldChangeListener() {
            public void fieldChanged(Field field, int context) {
                int t = type.getSelectedIndex();
                if (t == shownType) {
                    return;
                }
                String p = port.getText().trim();
                if (p.length() == 0 || p.equals(String.valueOf(Connection.defaultPort(shownType)))) {
                    port.setText(String.valueOf(Connection.defaultPort(t)));
                }
                shownType = t;
                showVncFields();
            }
        });
        ButtonField save = new ButtonField("Save", ButtonField.CONSUME_CLICK | Field.FIELD_HCENTER);
        save.setChangeListener(new FieldChangeListener() {
            public void fieldChanged(Field field, int context) {
                if (onSave()) {
                    close();
                }
            }
        });

        add(name);
        add(type);
        add(host);
        add(port);
        add(vncOnly);
        add(save);
        showVncFields();
        setDirty(false);
        (c == null ? (Field) type : name).setFocus();
    }

    // The password goes right after the port for VNC, and away for an ESP32
    private void showVncFields() {
        boolean shown = vncOnly.getManager() != null;
        if (shownType == Connection.VNC && !shown) {
            insert(vncOnly, port.getIndex() + 1);
        }
        else if (shownType != Connection.VNC && shown) {
            delete(vncOnly);
        }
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
        if (n.length() == 0) {
            n = shownType == Connection.VNC ? h : "ESP32 display";
        }
        Connection c = editing;
        if (c == null) {
            c = new Connection(n, shownType, h, p);
            settings.connections.insertElementAt(c, 0);
        }
        c.name = n;
        c.type = shownType;
        c.host = h;
        c.port = p;
        c.password = shownType == Connection.VNC ? password.getText() : "";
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
