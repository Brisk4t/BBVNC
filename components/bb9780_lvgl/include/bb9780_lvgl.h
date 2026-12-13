// LVGL input devices fed by the BB9780 phone.
//
// The trackpad has three modes, each an LVGL input device; the ESP32 picks
// which one the phone drives (esp_lcd_bb9780_set_nav_mode(), or the
// LVGL-side wrapper below), and can change it per screen:
//   pointer: esp_lcd_touch_new_bb9780() + lvgl_port_add_touch(), a cursor
//   encoder: bb9780_lvgl_add_encoder(): roll to move focus, click to press;
//            in a slider, roller etc. click to edit, roll to change, click
//            again to finish. Only widgets in the default group are
//            reachable, so create it (any bb9780_lvgl_add_*()) before the UI.
//   keys:    through the keypad device: rolls are arrow keys, the click is
//            Enter. For grids: lv_gridnav, button matrices, keyboards.
// The keyboard is a keypad device: characters go to the focused text area,
// Enter, Backspace and Back (LV_KEY_ESC) work as usual, and Alt + trackpad
// sends arrow keys in either mode.
#pragma once

#include "esp_lcd_bb9780.h"
#include "esp_lcd_panel_io.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

// Creates the keypad input device for `disp`. LVGL only delivers keys to
// objects in the keypad's group, so this also creates a default group (if
// there is none) and assigns it: create your UI after calling this, so its
// widgets join the group. Clicking a text area then focuses it for typing.
// Call with the LVGL lock held (lvgl_port_lock()).
lv_indev_t *bb9780_lvgl_add_keypad(esp_lcd_panel_io_handle_t io, lv_display_t *disp);

// Creates the encoder input device for `disp`, in the same default group as
// the keypad. It only receives input while the IO is in encoder mode.
// Call with the LVGL lock held.
lv_indev_t *bb9780_lvgl_add_encoder(esp_lcd_panel_io_handle_t io, lv_display_t *disp);

// Switches the phone's trackpad between the pointer, encoder and keys modes.
// Entering encoder or keys mode focuses the group's first widget if nothing
// is focused, so there is a visible starting point. Call with the LVGL lock held.
esp_err_t bb9780_lvgl_set_nav_mode(esp_lcd_panel_io_handle_t io, esp_lcd_bb9780_nav_mode_t mode);

#ifdef __cplusplus
}
#endif
