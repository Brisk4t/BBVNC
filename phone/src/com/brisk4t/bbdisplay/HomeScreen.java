package com.brisk4t.bbdisplay;

import net.rim.device.api.system.WLANInfo;
import net.rim.device.api.ui.Field;
import net.rim.device.api.ui.Font;
import net.rim.device.api.ui.MenuItem;
import net.rim.device.api.ui.UiApplication;
import net.rim.device.api.ui.component.Dialog;
import net.rim.device.api.ui.component.LabelField;
import net.rim.device.api.ui.component.Menu;
import net.rim.device.api.ui.component.SeparatorField;
import net.rim.device.api.ui.container.MainScreen;
import net.rim.device.api.ui.container.VerticalFieldManager;

/**
 * Start screen: the saved connections, most recently used first. Click one to
 * connect; the menu adds, edits and deletes them and opens Settings and Help.
 */
final class HomeScreen extends MainScreen {
    private final Settings settings = Settings.load();
    private final LabelField wifi = new LabelField("", LabelField.NON_FOCUSABLE);
    private final VerticalFieldManager list = new VerticalFieldManager();

    HomeScreen() {
        setTitle("BB Display");
        wifi.setFont(wifi.getFont().derive(Font.PLAIN, wifi.getFont().getHeight() * 4 / 5));
        add(wifi);
        add(new SeparatorField());
        add(list);
        refresh();
    }

    // Back from editing, settings or a session: show what changed
    protected void onExposed() {
        super.onExposed();
        refresh();
    }

    private void refresh() {
        updateWifi();
        list.deleteAll();
        for (int i = 0; i < settings.connections.size(); i++) {
            final Connection c = settings.connection(i);
            list.add(new ConnectionRow(c, c.name, c.describe(), new Runnable() {
                public void run() {
                    connect(c);
                }
            }));
            list.add(new SeparatorField());
        }
        list.add(new ConnectionRow(null, "Add connection",
                                   "An ESP32 display, or any computer running a VNC server", new Runnable() {
            public void run() {
                edit(null);
            }
        }));
        list.getField(0).setFocus(); // the one used last
    }

    private void updateWifi() {
        try {
            if (WLANInfo.getWLANState() == WLANInfo.WLAN_STATE_CONNECTED) {
                WLANInfo.WLANAPInfo ap = WLANInfo.getAPInfo();
                wifi.setText("Wi-Fi: " + (ap != null ? ap.getSSID() : "connected"));
            }
            else {
                wifi.setText("Wi-Fi is off or not connected: join the ESP32's network or the computer's first.");
            }
        }
        catch (Throwable t) {
            wifi.setText("");
        }
    }

    private void connect(Connection c) {
        settings.used(c);
        UiApplication.getUiApplication().pushScreen(new DisplayScreen(settings, c));
    }

    private void edit(Connection c) {
        UiApplication.getUiApplication().pushScreen(new EditConnectionScreen(settings, c));
    }

    // The connection whose row has the focus, or null
    private Connection focused() {
        Field f = getLeafFieldWithFocus();
        return (f instanceof ConnectionRow) ? ((ConnectionRow) f).connection : null;
    }

    protected void makeMenu(Menu menu, int instance) {
        final Connection c = focused();
        if (c != null) {
            MenuItem connect = new MenuItem("Connect", 0x10, 0x10) {
                public void run() {
                    connect(c);
                }
            };
            menu.add(connect);
            menu.setDefault(connect);
            menu.add(new MenuItem("Edit", 0x20, 0x20) {
                public void run() {
                    edit(c);
                }
            });
            menu.add(new MenuItem("Delete", 0x30, 0x30) {
                public void run() {
                    if (Dialog.ask(Dialog.D_DELETE, "Delete " + c.name + "?") == Dialog.DELETE) {
                        settings.connections.removeElement(c);
                        settings.save();
                        refresh();
                    }
                }
            });
        }
        // Ordinals 0x10000 apart get a separator between them
        menu.add(new MenuItem("Add connection", 0x10010, 0x10010) {
            public void run() {
                edit(null);
            }
        });
        menu.add(new MenuItem("Settings", 0x20010, 0x20010) {
            public void run() {
                UiApplication.getUiApplication().pushScreen(new SettingsScreen(settings));
            }
        });
        menu.add(new MenuItem("Help", 0x20020, 0x20020) {
            public void run() {
                UiApplication.getUiApplication().pushScreen(new HelpScreen());
            }
        });
        super.makeMenu(menu, instance); // Close
    }

    // Nothing to save here: every change is saved when made
    protected boolean onSavePrompt() {
        return true;
    }
}
