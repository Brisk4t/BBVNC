// A phone-style home screen for the trackpad: a grid of app tiles that the
// trackpad moves through in two dimensions (keys mode), each opening a
// placeholder page; the phone's Back key returns home. One tile switches the
// trackpad between focus navigation and a cursor.
#pragma once

#include <stdbool.h>

#include "esp_lcd_bb9780.h"
#include "lvgl.h"

// Builds the home screen and shows it. The keypad and encoder devices are
// switched to each screen's own group. Call with the LVGL lock held.
void shell_start(esp_lcd_panel_io_handle_t io, lv_indev_t *keypad, lv_indev_t *encoder, bool cursor);
