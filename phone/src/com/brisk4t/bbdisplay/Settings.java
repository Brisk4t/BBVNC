package com.brisk4t.bbdisplay;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;

import javax.microedition.rms.RecordStore;

/** Connection settings, kept in an RMS record store (unsigned, unlike PersistentStore). */
final class Settings {
    private static final String STORE = "BBDisplay";

    String host = "192.168.4.1";
    int port = 7070;
    int cursorSpeed = Pointer.DEFAULT_SPEED; // Pointer.MIN_SPEED..MAX_SPEED
    boolean showStats;
    boolean keepAwake = true; // Link.KEEP_AWAKE_MS traffic so the phone's Wi-Fi doesn't doze

    static Settings load() {
        Settings s = new Settings();
        RecordStore rs = null;
        try {
            rs = RecordStore.openRecordStore(STORE, true);
            if (rs.getNumRecords() > 0) {
                DataInputStream in = new DataInputStream(new ByteArrayInputStream(rs.getRecord(1)));
                s.host = in.readUTF();
                s.port = in.readInt();
                int oldSpeed = in.readInt(); // 0.4.0 and older: slow, normal, fast
                s.cursorSpeed = oldSpeed == 0 ? 3 : oldSpeed == 2 ? 8 : Pointer.DEFAULT_SPEED;
                s.showStats = in.readBoolean();
                s.keepAwake = in.readBoolean(); // absent in records from 0.3.0 and older: stays true
                int speed = in.readInt();       // absent before 0.5.0
                s.cursorSpeed = Math.max(Pointer.MIN_SPEED, Math.min(Pointer.MAX_SPEED, speed));
            }
        }
        catch (Exception e) {
            // Missing or old-format record: keep the defaults
        }
        finally {
            close(rs);
        }
        return s;
    }

    void save() {
        RecordStore rs = null;
        try {
            ByteArrayOutputStream bytes = new ByteArrayOutputStream();
            DataOutputStream out = new DataOutputStream(bytes);
            out.writeUTF(host);
            out.writeInt(port);
            out.writeInt(1); // the old three-step speed, kept so the record layout stays readable
            out.writeBoolean(showStats);
            out.writeBoolean(keepAwake);
            out.writeInt(cursorSpeed);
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
