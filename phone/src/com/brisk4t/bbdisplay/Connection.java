package com.brisk4t.bbdisplay;

/** One saved VNC server to connect to: an ESP32 display or a computer. */
final class Connection {
    static final int PORT = 5900; // VNC display :0, also the ESP32 driver's default

    String name;
    String host;
    int port;
    String password = ""; // in the app's record store, readable by nothing else but not encrypted

    Connection(String name, String host, int port) {
        this.name = name;
        this.host = host;
        this.port = port;
    }

    /** "192.168.1.20:5900", the second line of its row. */
    String describe() {
        return host + ":" + port;
    }
}
