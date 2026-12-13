// esp_lcd driver that serves an LVGL (or any esp_lcd) display over VNC, made
// for a BlackBerry Bold 9780 as display, trackpad and keyboard over Wi-Fi
// (phone app: BBDisplay). Any VNC viewer can connect too.
//
// It plugs into esp_lcd like any SPI panel:
//   - esp_lcd_new_panel_io_bb9780() is the "bus": a VNC server (RFB 3.3-3.8,
//     optional VNC password). It emulates a MIPI-DCS controller
//     (CASET/RASET/RAMWR, MADCTL, INVON...) with a framebuffer, and sends the
//     changed areas when the viewer asks. The phone app also gets private
//     extensions: compressed tiles, the trackpad modes below, vibrate, tones.
//     Other viewers get Hextile or Raw, and their mouse is the touch.
//   - esp_lcd_new_panel_bb9780() is the panel driver on top of it.
//   - The trackpad works in one of three modes, chosen here
//     (esp_lcd_bb9780_set_nav_mode()):
//       pointer: the phone draws a cursor; esp_lcd_touch_new_bb9780() reports
//                it as a touch point, a trackpad click is a touch.
//       encoder: no cursor; esp_lcd_bb9780_read_encoder() reports trackpad
//                rolls as encoder steps and the click as its button (the
//                bb9780_lvgl component makes it an LVGL encoder).
//       keys:    no cursor; rolls become arrow keys and the click Enter, in
//                esp_lcd_bb9780_read_key(): for grids, where up/down and
//                left/right mean different things. The phone sees encoder
//                mode; only the ESP32 side differs.
//   - esp_lcd_bb9780_read_key() returns keyboard events; the bb9780_lvgl
//     component turns them into an LVGL keypad input device.
//
// Drawing never waits for the network: draw_bitmap copies into the
// framebuffer (PSRAM if present, 480x360x2 = 338 KiB) and completes at once;
// a sender task sends the changed areas, and keeps a copy of what the viewer
// shows (another 338 KiB) to send only real changes. A viewer that connects or
// reconnects is sent the whole framebuffer, so the app never has to redraw.
// One viewer at a time: a new one replaces the old.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_lcd_panel_dev.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_touch.h"
#include "freertos/FreeRTOS.h"

#include "bb9780_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BB9780_WIDTH 480 // the 9780's screen
#define BB9780_HEIGHT 360

typedef void (*esp_lcd_bb9780_connection_cb_t)(esp_lcd_panel_io_handle_t io, bool connected, void *user_ctx);

typedef struct {
    uint16_t port;       // TCP port to listen on (VNC display :N is 5900 + N)
    uint16_t width;      // framebuffer size in pixels (native orientation)
    uint16_t height;
    int task_priority;   // server and sender tasks
    int task_core;       // core to pin both tasks to, or tskNO_AFFINITY
    uint32_t task_stack; // bytes, per task
    uint8_t encoder_step; // trackpad units per encoder step or arrow key; higher = less sensitive
    esp_lcd_bb9780_connection_cb_t on_connection; // optional, runs on the server task
    void *user_ctx;
    const char *password; // VNC password (first 8 characters count), or NULL/"" for none; kept, not copied
    const char *name;     // desktop name viewers show, or NULL for "BB9780 LVGL"; kept, not copied
} esp_lcd_panel_io_bb9780_config_t;

// How the phone's trackpad navigates (see the top of this file)
typedef enum {
    ESP_LCD_BB9780_NAV_POINTER = BB9780_NAV_MODE_POINTER,
    ESP_LCD_BB9780_NAV_ENCODER = BB9780_NAV_MODE_ENCODER,
    ESP_LCD_BB9780_NAV_KEYS = 0x100, // ESP32-side only: the phone is told ENCODER
} esp_lcd_bb9780_nav_mode_t;

#define ESP_LCD_PANEL_IO_BB9780_DEFAULT_CONFIG()                                                                       \
    {                                                                                                                  \
        .port = BB9780_DEFAULT_PORT, .width = BB9780_WIDTH, .height = BB9780_HEIGHT, .task_priority = 5,               \
        .task_core = tskNO_AFFINITY, .task_stack = 4096, .encoder_step = 2,                                            \
    }

// A keyboard event from the phone. key is a Unicode code point or one of the
// BB9780_KEY_* control codes (same values as LVGL's LV_KEY_*).
typedef struct {
    uint32_t key;
    bool pressed;
} esp_lcd_bb9780_key_t;

typedef struct {
    bool connected;
    uint32_t connections; // viewers accepted since start
    uint64_t bytes_sent;  // update and message bytes, all connections
    uint32_t tiles_sent;  // rectangles sent
    uint32_t syncs_sent;  // updates ("frames") sent
    uint32_t rtt_ms;      // last ping round trip (phone app only), 0 if unknown
    uint32_t frame_ms;    // last update: sent until the viewer asked for the next one, 0 if unknown
    uint32_t nav_units;   // trackpad units received in encoder and keys modes, all connections
    uint32_t moves_sent;  // scrolled areas moved on the phone instead of resent
} esp_lcd_bb9780_stats_t;

// Creates the panel IO and starts its VNC server. Call after the network
// interface (Wi-Fi AP or STA) is up.
esp_err_t esp_lcd_new_panel_io_bb9780(const esp_lcd_panel_io_bb9780_config_t *config,
                                      esp_lcd_panel_io_handle_t *ret_io);

// Creates the panel. config->bits_per_pixel must be 16 (RGB565).
// data_endian: LCD_RGB_DATA_ENDIAN_LITTLE matches LVGL's native RGB565, so no
// byte swapping is needed (esp_lvgl_port: flags.swap_bytes = 0). With BIG
// (the zero default, as for SPI panels) set swap_bytes = 1.
// rgb_ele_order BGR swaps red and blue, as on a real panel.
// reset_gpio_num is ignored. vendor_config must be NULL.
esp_err_t esp_lcd_new_panel_bb9780(esp_lcd_panel_io_handle_t io, const esp_lcd_panel_dev_config_t *config,
                                   esp_lcd_panel_handle_t *ret_panel);

// Creates the touch driver. Set config->x_max/y_max to the framebuffer size;
// GPIO fields are ignored. Swap/mirror flags work as for any touch controller.
esp_err_t esp_lcd_touch_new_bb9780(esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *config,
                                   esp_lcd_touch_handle_t *ret_touch);

// Takes the next keyboard event (and in keys mode, trackpad arrows and Enter),
// waiting up to `wait` ticks.
// Returns ESP_ERR_TIMEOUT if there is none.
esp_err_t esp_lcd_bb9780_read_key(esp_lcd_panel_io_handle_t io, esp_lcd_bb9780_key_t *key, TickType_t wait);

// Sets the trackpad mode, now and for every phone that connects later
// (default: pointer). Does not block; the phone switches within ~10 ms.
// Changing it releases any held touch, encoder button or trackpad Enter.
esp_err_t esp_lcd_bb9780_set_nav_mode(esp_lcd_panel_io_handle_t io, esp_lcd_bb9780_nav_mode_t mode);
esp_lcd_bb9780_nav_mode_t esp_lcd_bb9780_get_nav_mode(esp_lcd_panel_io_handle_t io);

// Trackpad units per encoder step or arrow key (initially config->encoder_step); higher = less sensitive
esp_err_t esp_lcd_bb9780_set_encoder_step(esp_lcd_panel_io_handle_t io, uint8_t units);

// Encoder mode: takes the steps rolled since the last call (positive =
// right/down = next; of each trackpad movement only its main direction counts) and whether the trackpad is pressed. A press shorter
// than the polling interval is still reported once.
esp_err_t esp_lcd_bb9780_read_encoder(esp_lcd_panel_io_handle_t io, int16_t *steps, bool *pressed);

bool esp_lcd_bb9780_is_connected(esp_lcd_panel_io_handle_t io);
esp_err_t esp_lcd_bb9780_get_stats(esp_lcd_panel_io_handle_t io, esp_lcd_bb9780_stats_t *stats);

// Phone feedback. ESP_ERR_INVALID_STATE if no viewer is connected,
// ESP_ERR_NOT_SUPPORTED if it isn't the phone app (a plain VNC viewer).
esp_err_t esp_lcd_bb9780_vibrate(esp_lcd_panel_io_handle_t io, uint16_t ms);
esp_err_t esp_lcd_bb9780_tone(esp_lcd_panel_io_handle_t io, uint16_t hz, uint16_t ms, uint8_t volume);

#ifdef __cplusplus
}
#endif
