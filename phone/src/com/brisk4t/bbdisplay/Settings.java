package com.brisk4t.bbdisplay;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.util.Vector;

import javax.microedition.rms.RecordStore;

/**
 * The saved connections and app settings, kept in an RMS record store
 * (unsigned, unlike PersistentStore). Records from 0.6.x and older, one
 * ESP32 address plus one VNC address, are turned into connections. ESP32s
 * spoke their own protocol on port 7070 before 0.8.0; now VNC on 5900.
 */
final class Settings {
    private static final String STORE = "BBDisplay";
    private static final int MAGIC = 0x42424432; // "BBD2"; the old record started with a short string length
    private static final int OLD_ESP32 = 0;      // connection type before 0.8.0
    private static final int OLD_ESP32_PORT = 7070;

    final Vector connections = new Vector(); // of Connection, most recently used first
    int cursorSpeed = Pointer.DEFAULT_SPEED;  // Pointer.MIN_SPEED..MAX_SPEED
    boolean showStats;
    boolean keepAwake = true; // a little traffic so the phone's Wi-Fi doesn't doze

    Connection connection(int i) {
        return (Connection) connections.elementAt(i);
    }

    /** Puts c first, so the list opens on what was used last. */
    void used(Connection c) {
        connections.removeElement(c);
        connections.insertElementAt(c, 0);
        save();
    }

    static Settings load() {
        Settings s = new Settings();
        boolean fresh = true; // nothing saved yet: start with the ESP32's own network address
        RecordStore rs = null;
        try {
            rs = RecordStore.openRecordStore(STORE, true);
            if (rs.getNumRecords() > 0) {
                fresh = false;
                byte[] data = rs.getRecord(1);
                DataInputStream in = new DataInputStream(new ByteArrayInputStream(data));
                if (in.readInt() == MAGIC) {
                    s.read(in);
                }
                else {
                    s.readOld(new DataInputStream(new ByteArrayInputStream(data)));
                }
            }
        }
        catch (Exception e) {
            // Missing or damaged record: keep what was read
        }
        finally {
            close(rs);
        }
        if (fresh) {
            s.connections.addElement(new Connection("ESP32 display", "192.168.4.1", Connection.PORT));
        }
        return s;
    }

    private void read(DataInputStream in) throws Exception {
        cursorSpeed = Math.max(Pointer.MIN_SPEED, Math.min(Pointer.MAX_SPEED, in.readInt()));
        showStats = in.readBoolean();
        keepAwake = in.readBoolean();
        int n = in.readInt();
        for (int i = 0; i < n; i++) {
            String name = in.readUTF();
            int type = in.readInt(); // 0.7.x: ESP32 or VNC; written as VNC since
            Connection c = new Connection(name, in.readUTF(), in.readInt());
            c.password = in.readUTF();
            if (type == OLD_ESP32 && c.port == OLD_ESP32_PORT) {
                c.port = Connection.PORT;
            }
            connections.addElement(c);
        }
    }

    // 0.6.x and older: one ESP32 and one VNC address; fields were appended over versions
    private void readOld(DataInputStream in) throws Exception {
        Connection esp = new Connection("ESP32 display", in.readUTF(), in.readInt());
        if (esp.port == OLD_ESP32_PORT) {
            esp.port = Connection.PORT;
        }
        connections.addElement(esp);
        in.readInt(); // the old three-step speed
        showStats = in.readBoolean();
        keepAwake = in.readBoolean();
        cursorSpeed = Math.max(Pointer.MIN_SPEED, Math.min(Pointer.MAX_SPEED, in.readInt()));
        int protocol = in.readInt(); // 1 = VNC
        Connection vnc = new Connection("Computer", in.readUTF(), in.readInt());
        vnc.password = in.readUTF();
        if (protocol == 1) {
            connections.insertElementAt(vnc, 0); // used last
        }
        else {
            connections.addElement(vnc);
        }
    }

    void save() {
        RecordStore rs = null;
        try {
            ByteArrayOutputStream bytes = new ByteArrayOutputStream();
            DataOutputStream out = new DataOutputStream(bytes);
            out.writeInt(MAGIC);
            out.writeInt(cursorSpeed);
            out.writeBoolean(showStats);
            out.writeBoolean(keepAwake);
            out.writeInt(connections.size());
            for (int i = 0; i < connections.size(); i++) {
                Connection c = connection(i);
                out.writeUTF(c.name);
                out.writeInt(1); // the type field of 0.7.x: VNC
                out.writeUTF(c.host);
                out.writeInt(c.port);
                out.writeUTF(c.password);
            }
            byte[] data = bytes.toByteArray();
            rs = RecordStore.openRecordStore(STORE, true);
            if (rs.getNumRecords() > 0) {
                rs.setRecord(1, data, 0, data.length);
            }
            else {
                rs.addRecord(data, 0, data.length);
            }
        }
        catch (Exception e) {
            // Not worth bothering the user about
        }
        finally {
            close(rs);
        }
    }

    private static void close(RecordStore rs) {
        if (rs != null) {
            try {
                rs.closeRecordStore();
            }
            catch (Exception e) {
                // ignore
            }
        }
    }
}
