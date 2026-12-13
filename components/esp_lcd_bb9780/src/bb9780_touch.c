// BB9780 touch driver: the phone's trackpad cursor as a single touch point,
// pressed while the trackpad is clicked.
#include <stdlib.h>
#include <string.h>

#include "esp_check.h"
#include "esp_lcd_touch.h"

#include "bb9780_priv.h"
#include "esp_lcd_bb9780.h"

static const char *TAG = "bb9780_touch";

static esp_err_t touch_read_data(esp_lcd_touch_handle_t tp)
{
    uint16_t x, y;
    bool pressed = bb9780_io_read_pointer(tp->config.driver_data, &x, &y);

    portENTER_CRITICAL(&tp->data.lock);
    tp->data.points = pressed ? 1 : 0;
    tp->data.coords[0].x = x;
    tp->data.coords[0].y = y;
    tp->data.coords[0].strength = pressed ? 1 : 0;
    tp->data.coords[0].track_id = 0;
    portEXIT_CRITICAL(&tp->data.lock);
    return ESP_OK;
}

static bool touch_get_xy(esp_lcd_touch_handle_t tp, uint16_t *x, uint16_t *y, uint16_t *strength, uint8_t *point_num,
                         uint8_t max_point_num)
{
    portENTER_CRITICAL(&tp->data.lock);
    *point_num = (tp->data.points > max_point_num) ? max_point_num : tp->data.points;
    for (int i = 0; i < *point_num; i++) {
        x[i] = tp->data.coords[i].x;
        y[i] = tp->data.coords[i].y;
        if (strength) {
            strength[i] = tp->data.coords[i].strength;
        }
    }
    portEXIT_CRITICAL(&tp->data.lock);
    return *point_num > 0;
}

static esp_err_t touch_del(esp_lcd_touch_handle_t tp)
{
    free(tp);
    return ESP_OK;
}

esp_err_t esp_lcd_touch_new_bb9780(esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *config,
                                   esp_lcd_touch_handle_t *ret_touch)
{
    ESP_RETURN_ON_FALSE(io && config && ret_touch, ESP_ERR_INVALID_ARG, TAG, "invalid argument");
    bb9780_io_t *s = bb9780_io_from_handle(io);
    ESP_RETURN_ON_FALSE(s, ESP_ERR_INVALID_ARG, TAG, "io is not a BB9780 panel IO");

    esp_lcd_touch_handle_t tp = calloc(1, sizeof *tp);
    ESP_RETURN_ON_FALSE(tp, ESP_ERR_NO_MEM, TAG, "no memory");
    tp->io = io;
    tp->config = *config;
    tp->config.driver_data = s;
    tp->data.lock = (portMUX_TYPE)portMUX_INITIALIZER_UNLOCKED;
    // No set_swap_xy/set_mirror_*: esp_lcd_touch applies those flags in software
    tp->read_data = touch_read_data;
    tp->get_xy = touch_get_xy;
    tp->del = touch_del;
    *ret_touch = tp;
    return ESP_OK;
}
