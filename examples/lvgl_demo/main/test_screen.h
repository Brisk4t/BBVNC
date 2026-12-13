#pragma once

#include "esp_lcd_panel_io.h"

// Builds the BB9780 test screen on the active display. Call with the LVGL lock held.
void test_screen_create(esp_lcd_panel_io_handle_t io);
