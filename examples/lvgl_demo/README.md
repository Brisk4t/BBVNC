# LVGL demo: the phone as an ESP32's display

An ESP-IDF project for an ESP32-S3 that runs LVGL on the
[`esp_lcd_bb9780`](../../components/esp_lcd_bb9780) driver. The driver is an
ordinary `esp_lcd` panel plus `esp_lcd_touch` controller to LVGL, and a VNC
server underneath, so BBVNC on the phone (or any VNC viewer) is the screen,
trackpad and keyboard.

## Build and run

```bash
. ~/.espressif/tools/activate_idf_v6.1.sh
cd examples/lvgl_demo
idf.py set-target esp32s3 build flash monitor
```

It starts a Wi-Fi access point **BB9780-LVGL** (password `blackberry`) and a
VNC server on port 5900, with no VNC password unless one is set in
menuconfig. On the phone, join that network and open the *ESP32 display*
connection (`192.168.4.1:5900`) that BBVNC starts with.

The default UI is a dark home screen: a grid of app tiles that the trackpad
moves through in keys mode, a status bar with the link's round-trip time,
and placeholder app pages (encoder mode) that the Back key leaves. The last
tile switches the trackpad between focus navigation and the cursor.

`idf.py menuconfig` → *BB9780 demo*:

- **Wi-Fi:** access point or join an existing network; network name,
  password and channel.
- **VNC password:** empty for none.
- **Trackpad mode at start:** encoder (focus navigation) or pointer (cursor).
- **User interface:** the home screen, LVGL's widgets demo (its on-screen
  keyboard hidden, a corner button to switch trackpad modes), or a test
  screen covering typing, vibrate, tone, an animation and live link
  statistics.
- **Lighter styles:** drops shadows, transitions and scroll coasting, which
  otherwise turn one change into many frames over Wi-Fi.

`sdkconfig.defaults` assumes octal PSRAM (N8R8/N16R8 modules); for quad
PSRAM, set `CONFIG_SPIRAM_MODE_QUAD`. The demo logs link statistics every
10 s, including free heap and free internal RAM.

## Drawbacks

This is a display over Wi-Fi, not a panel on a bus, and it shows:

- **Frame rate.** Measured on an ESP32-S3: LVGL takes about 25 ms to render
  a full-screen redraw. Typical UI use ran at 6–8 frames/s, mostly because
  the UI only redraws that often; moving focus quickly across tiles reached
  about 18 frames/s. Animations, shadows and coasting scrolls cost frames
  for little benefit (see *Lighter styles*).
- **Bandwidth.** The 9780's Wi-Fi tops out around 130–350 KiB/s. Small
  changes and scrolls are cheap: only changed pixels are sent, compressed,
  and scrolled content is moved on the phone (CopyRect). A full screen of new
  content takes a few hundred milliseconds. Other VNC viewers get Hextile or
  Raw, which is bigger than the phone's own encoding.
- **Latency.** Round trips are usually 5–30 ms but spike to a second or
  more when either side's Wi-Fi dozes or the air is busy. *Keep Wi-Fi
  awake* on the phone helps at the cost of battery.
- **Memory.** PSRAM is required: two 480x360 framebuffers (338 KiB each,
  what LVGL drew and what the phone shows) plus about 100 KiB for the scroll
  search, and about 50 KiB of internal RAM. LVGL waits briefly while a strip
  of at most 16 KB is encoded.
- **Input.** There is no touchscreen: the trackpad is a cursor (coarse for
  small targets), focus navigation (only widgets in the default group) or
  arrow keys. No multi-touch or gestures. Brightness can't be set (the
  phone's backlight API needs a RIM signature).
- **Sound.** Beeps (frequency, length, volume) and vibration only; no audio
  stream.
- **One viewer at a time.** A new connection replaces the old one.
- **Security.** VNC's password check is weak (DES, 8 characters) and nothing
  is encrypted. Use it on a network you trust, and change the access point
  password from the default.
- **Hardware.** ESP-IDF 6.1 on an ESP32-S3 is the only setup tested. It
  needs Wi-Fi: Bluetooth can't work, since the S3 only has Bluetooth LE and
  the 9780 only Classic. The resolution is fixed at the phone's 480x360.
