# LVGL_9780

A BlackBerry Bold 9780 as the display, trackpad and keyboard of an ESP32
running LVGL, over Wi-Fi.

On the ESP32 it is an ordinary `esp_lcd` display plus an `esp_lcd_touch`
controller, so `esp_lvgl_port` and existing LVGL apps run on it unchanged.
Underneath, the driver is a VNC server: the phone's **BB Display** app is a
VNC viewer that shows the screen and sends input back, and any other VNC
viewer can connect too. The phone app asks for a few private extensions
(compressed tiles, trackpad modes, vibrate). Because it is plain VNC, the
same app also turns the phone into a small wireless screen for any computer
(see [VNC](#vnc)).

```
ESP32-S3 (LVGL) ──esp_lcd──▶ esp_lcd_bb9780 ══ Wi-Fi / VNC ══▶ BB Display (9780)
                ◀─touch/keys──  (VNC server)               ◀══ trackpad, keyboard
                                     ║
                                     ╚══════ VNC ═══════▶ any VNC viewer
```

## Layout

| Path | What |
|---|---|
| `components/esp_lcd_bb9780` | Panel IO (VNC server + emulated display controller), panel and touch drivers, key events |
| `components/bb9780_lvgl` | LVGL keypad (keyboard) and encoder (trackpad focus navigation) input devices |
| `examples/lvgl_demo` | ESP32-S3 project: Wi-Fi access point + `esp_lvgl_port` + a dark home screen built for the trackpad |
| `phone` | BB Display, the BlackBerry OS 6 app (Java, unsigned) |
| `test` | Host tests: tile codec and VNC encoders (C), the phone's decoders against them (Java) |
| `tools/phone-display.sh` | Gives a computer a 480x360 VNC screen for the phone |
| `docs/protocol.md` | What the VNC server does, and the phone's extensions |

## Using the driver

The setup is the one for an SPI panel with three different constructors:

```c
esp_lcd_panel_io_handle_t io;
esp_lcd_panel_io_bb9780_config_t io_cfg = ESP_LCD_PANEL_IO_BB9780_DEFAULT_CONFIG(); // port 5900
io_cfg.password = "secret";                         // optional VNC password (8 characters count)
esp_lcd_new_panel_io_bb9780(&io_cfg, &io);          // after Wi-Fi is started

esp_lcd_panel_handle_t panel;
esp_lcd_panel_dev_config_t panel_cfg = {
    .reset_gpio_num = -1,
    .data_endian = LCD_RGB_DATA_ENDIAN_LITTLE,       // LVGL's native RGB565: no swap_bytes needed
    .bits_per_pixel = 16,
};
esp_lcd_new_panel_bb9780(io, &panel_cfg, &panel);
esp_lcd_panel_reset(panel);
esp_lcd_panel_init(panel);
esp_lcd_panel_disp_on_off(panel, true);

esp_lcd_touch_handle_t touch;
esp_lcd_touch_config_t touch_cfg = {.x_max = 480, .y_max = 360, .rst_gpio_num = -1, .int_gpio_num = -1};
esp_lcd_touch_new_bb9780(io, &touch_cfg, &touch);

// ...then lvgl_port_add_disp() / lvgl_port_add_touch() as usual, and optionally
// (with the LVGL lock held, before creating the UI so its widgets join the group):
bb9780_lvgl_add_keypad(io, disp);                    // keyboard
bb9780_lvgl_add_encoder(io, disp);                   // trackpad as an encoder
bb9780_lvgl_set_nav_mode(io, ESP_LCD_BB9780_NAV_ENCODER); // the phone follows; any time, also at run time
```

Add the components to a project's `main/idf_component.yml`:

```yaml
dependencies:
  esp_lcd_bb9780:
    path: <this repo>/components/esp_lcd_bb9780
  bb9780_lvgl:
    path: <this repo>/components/bb9780_lvgl
```

What maps to what:

- **Drawing:** `draw_bitmap` copies into a 480×360 RGB565 framebuffer
  (338 KiB, in PSRAM when there is some) and completes at once. A sender task
  streams the changed areas, compressed (palette, runs and copies from the
  row above), so a slow link drops intermediate frames instead of slowing
  LVGL down. It keeps a second copy of what the phone shows (another 338 KiB)
  and shrinks each tile to the pixels that really changed, since LVGL redraws
  whole widgets for small changes. Scrolled or slid content is detected and
  moved on the phone, so a scroll only sends the uncovered strip. The 9780's
  Wi-Fi tops out around 350 KiB/s, so small changes and scrolls are quick but
  a full-screen redraw of new content takes a few hundred milliseconds. A phone that connects
  late, or reconnects, gets the whole screen; the app never has to redraw.
- **Memory:** two 338 KiB framebuffers in PSRAM (what LVGL drew and what the
  phone shows) plus about 100 KiB for the scroll search; about 50 KiB of
  internal RAM (encoder buffers and the two task stacks).
- **Panel ops:** `mirror`, `swap_xy` (so `esp_lvgl_port` rotation works),
  `invert_color`, `set_gap`, `disp_on_off` and `disp_sleep` behave as on a
  MIPI-DCS panel. `set_brightness` isn't supported: the phone's backlight API
  needs a RIM signature.
- **Trackpad:** three modes, each an LVGL input device; the ESP32 chooses with
  `esp_lcd_bb9780_set_nav_mode()` (or `bb9780_lvgl_set_nav_mode()`, which
  also focuses a first widget) and the phone follows, also at run time.
  - *Pointer* (default): moves a cursor drawn on the phone. A click is a touch
    at the cursor; holding the click while moving drags, which scrolls lists.
    Works with any LVGL UI.
  - *Encoder*: no cursor. Rolling moves focus to the next/previous widget and
    a click presses it; in sliders, rollers etc. click to edit, roll to change,
    click again to finish. It feels like the phone's own menus, but only
    reaches widgets in the default group (created by `bb9780_lvgl_add_*()`).
  - *Keys*: no cursor. Rolling sends arrow keys (up/down and left/right
    separately) and the click is Enter, through the keypad device. For grids:
    `lv_gridnav`, button matrices, keyboards. Only the ESP32 side differs; the
    phone sees encoder mode.

  `encoder_step` in the IO config (or `esp_lcd_bb9780_set_encoder_step()`)
  sets trackpad units per step or arrow key, default 2; higher is less
  sensitive. An app can switch modes per screen.
- **Keyboard:** characters, Enter, Backspace, Del and Back (Esc), plus arrow
  keys with Alt + trackpad. `bb9780_lvgl_add_keypad()` feeds them to LVGL;
  without LVGL, use `esp_lcd_bb9780_read_key()`.
- **Extras:** `esp_lcd_bb9780_vibrate()`, `esp_lcd_bb9780_tone()`,
  `esp_lcd_bb9780_get_stats()` (bytes, tiles, round-trip time) and a
  connect/disconnect callback.

Needs ESP-IDF 6.1 (the only version tested) and Wi-Fi; that means an
ESP32-S3 or another Wi-Fi chip with PSRAM. Bluetooth can't work: the S3 only
has Bluetooth LE and the 9780 only has Classic.

## Example

```bash
. ~/.espressif/tools/activate_idf_v6.1.sh
cd examples/lvgl_demo
idf.py set-target esp32s3 build flash monitor
```

It starts a Wi-Fi access point **BB9780-LVGL** (password `blackberry`), a
VNC server on port 5900 (no VNC password unless set in menuconfig) and
shows a dark home screen: a grid of app tiles that the trackpad moves through
in keys mode, a status bar with the link's round-trip time, and placeholder
app pages (encoder mode) that the Back key leaves. The last tile switches the
trackpad between focus navigation and the cursor. `idf.py menuconfig` →
*BB9780 demo* switches to joining an existing network, changes the network
name and password, sets a VNC password, picks the starting trackpad mode, or swaps in LVGL's
widgets demo (its on-screen keyboard hidden, a corner button to switch
trackpad modes) or a test screen covering typing, vibrate, tone, an animation
and live link statistics.

`sdkconfig.defaults` assumes octal PSRAM (N8R8/N16R8 modules); for quad
PSRAM, set `CONFIG_SPIRAM_MODE_QUAD`.

## Phone app

Install: download `BBDisplay.jad` and `BBDisplay.cod` from the
[latest release](https://github.com/Brisk4t/LVGL_9780/releases/latest)
(prebuilt, unsigned; a fresh build lands in `phone/deliverables/Java/`). Open
the `.jad` from the phone's browser (serve both files over HTTP), or copy both
to the SD card and open the `.jad` from Media → Explore. Close BB Display
completely first, or the phone may need a reboot to finish the update.

1. Join the ESP32's Wi-Fi network on the phone.
2. Open **BB Display**. The start screen lists saved connections, most
   recently used first; click one to connect. A new install has *ESP32
   display* at `192.168.4.1:5900` (access point mode). The menu adds, edits
   and deletes connections, and opens *Settings* (cursor speed, keep Wi-Fi
   awake, statistics) and *Help* (the controls).
3. The screen appears. Menu → *Show statistics* shows KiB/s, frames/s and
   round-trip time, the milliseconds per second the phone spends decoding
   tiles and painting (near 1000 means the phone is the bottleneck), the
   pixel format and the trackpad mode the ESP32 chose (*cursor* or *focus*). Menu → *Disconnect* leaves (Back is sent to the ESP32 as
   Esc).

The cursor behaves like a laptop touchpad: movement keeps fractions of a
pixel, and the speed-based acceleration is smooth and capped. It builds on
the phone's own trackpad sensitivity setting. *Cursor speed* (a slider, in Settings and in
the menu while the cursor is shown) sets the base speed.

The phone reconnects by itself when the ESP32 reboots.

Build (needs RIM's `rapc.jar` and `net_rim_api.jar` from the BlackBerry
JDE 6.0, plus a JDK 6–8):

```bash
JDE_HOME=/path/to/jde JAVA_HOME=/path/to/jdk8 phone/build.sh
```

## VNC

Menu → *Add connection*, then the computer's address, port (5900 + display
number) and, if the server asks for one, its VNC password. The phone speaks
RFB 3.3/3.7/3.8 with security type *None* or *VNC password*, in 16-bit
colour, with the Tight (including JPEG for photo-like areas), ZRLE, Hextile,
RRE, CopyRect and Raw encodings; zlib is decoded by the app's own decoder.
Servers that insist on TLS, VeNCrypt or vendor encryption must be set to
allow one of those two (on a network you trust).

- **Screen size:** a 480x360 remote screen fits exactly. A larger one is
  shown 480x360 at a time and the view follows the cursor; very large
  desktops may not fit in the phone's memory.
- **Clipboard:** text copied on the computer lands in the phone's clipboard;
  text copied on the phone is sent to the computer (Latin-1, as RFB has it).
- **Trackpad:** a mouse, with the touchpad-style cursor. Click = left button,
  Alt + click = right button, Shift + trackpad = scroll wheel, Alt +
  trackpad = arrow keys. Menu → *Right click*, *Ctrl + next key* and
  *Function key...* (F1–F12) cover the missing buttons and keys. Back is Esc.
- **Quick start:** with TigerVNC installed and a password set (`vncpasswd`),
  run `tools/phone-display.sh` on the computer. On an X11 desktop it adds
  a 480x360 monitor beside your screen and shares just that monitor;
  otherwise it starts a separate 480x360 desktop. `--help` lists options.
- **Servers:** a virtual 480x360 screen is the best fit, e.g. TigerVNC
  `Xvnc :1 -geometry 480x360 -SecurityTypes VncAuth -PasswordFile ~/.vnc/passwd`
  (scrolling arrives as CopyRect, which is cheap). `x11vnc` and `wayvnc`
  share an existing desktop.

**Signing:** RIM's signing service is gone, so the app uses only APIs that
need no signature. The build fails if `rapc` reports that a signature is
needed. Among the APIs checked, these need one: `Display.getWidth()`,
`BrowserField`, `Backlight`, `PersistentStore` and `javax.bluetooth`. The
app gets its size from `layout()` and stores settings in RMS instead.

## Tests

```bash
test/run.sh
```

This runs the C tile codec under ASan/UBSan (round trips, run-length
boundaries, overflow guard, compression of flat areas), then decodes the C
encoder's output with the phone's Java decoder. Then the ESP32's VNC helpers:
DES, and Hextile round trips in 8-, 16- and 32-bit pixel formats. Then the
phone's VNC client decodes the ESP32's recorded updates (Hextile and pack)
and checks its own DES and its zlib decoder (against java.util.zip, in
flushed pieces as VNC servers send them). With `VNC_TEST=host:port[:password]`
it also runs the phone's VNC protocol code against that server: the screen
fetched twice per connection with Raw, Hextile, RRE, ZRLE and Tight, in both
byte orders, must decode to the same pixels, and Tight with JPEG to nearly
them.
