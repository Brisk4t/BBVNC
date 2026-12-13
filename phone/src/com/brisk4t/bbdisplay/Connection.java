package com.brisk4t.bbdisplay;

/** One saved place to connect to: an ESP32 display or a VNC server. */
final class Connection {
    static final int ESP32 = 0;
    static final int VNC = 1;
    static final int ESP32_PORT = 7070;
    static final int VNC_PORT = 5900;

    String name;
    int type;
    String host;
    int port;
    String password = ""; // VNC only; in the app's record store, readable by nothing else but not encrypted

    Connection(String name, int type, String host, int port) {
        this.name = name;
        this.type = type;
        this.host = host;
        this.port = port;
    }

    static int defaultPort(int type) {
        return type == VNC ? VNC_PORT : ESP32_PORT;
    }

    /** "VNC  192.168.1.20:5900", the second line of its row. */
    String describe() {
        return (type == VNC ? "VNC  " : "ESP32  ") + host + ":" + port;
    }
}
