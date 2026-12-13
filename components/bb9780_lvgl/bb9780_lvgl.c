// LVGL keypad and encoder input devices reading from the BB9780 panel IO
#include <stdlib.h>

#include "esp_lcd_bb9780.h"

#include "bb9780_lvgl.h"

typedef struct {
    esp_lcd_panel_io_handle_t io;
    uint32_t last_key;
    lv_indev_state_t last_state;
} keypad_ctx_t;

// The default group, created on first use: keys and encoder steps only reach its widgets
static lv_group_t *default_group(void)
{
    lv_group_t *group = lv_group_get_default();
    if (!group) {
        group = lv_group_create();
        lv_group_set_default(group);
    }
    return group;
}

// Creates an input device of `type` reading through `read_cb`, in the default group
static lv_indev_t *add_indev(lv_indev_type_t type, lv_indev_read_cb_t read_cb, void *ctx, lv_display_t *disp)
{
    lv_indev_t *indev = lv_indev_create();
    lv_indev_set_type(indev, type);
    lv_indev_set_read_cb(indev, read_cb);
    lv_indev_set_driver_data(indev, ctx);
    lv_indev_set_display(indev, disp);
    lv_indev_set_group(indev, default_group());
    return indev;
}

// LVGL polls this; each call reports one queued key event, and asks to be
// called again at once while there may be more
static void keypad_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    keypad_ctx_t *ctx = lv_indev_get_driver_data(indev);
    esp_lcd_bb9780_key_t k;
    if (esp_lcd_bb9780_read_key(ctx->io, &k, 0) == ESP_OK) {
        ctx->last_key = k.key;
        ctx->last_state = k.pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
        data->continue_reading = true;
    }
    // With no new event LVGL expects the last key and its state again
    data->key = ctx->last_key;
    data->state = ctx->last_state;
}

lv_indev_t *bb9780_lvgl_add_keypad(esp_lcd_panel_io_handle_t io, lv_display_t *disp)
{
    keypad_ctx_t *ctx = calloc(1, sizeof *ctx);
    if (!ctx) {
        return NULL;
    }
    ctx->io = io;
    ctx->last_state = LV_INDEV_STATE_RELEASED;
    return add_indev(LV_INDEV_TYPE_KEYPAD, keypad_read, ctx, disp);
}

// Trackpad rolls since the last poll and the click, as an encoder
static void encoder_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    int16_t steps = 0;
    bool pressed = false;
    esp_lcd_bb9780_read_encoder(lv_indev_get_driver_data(indev), &steps, &pressed);
    data->enc_diff = steps;
    data->state = pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

lv_indev_t *bb9780_lvgl_add_encoder(esp_lcd_panel_io_handle_t io, lv_display_t *disp)
{
    return add_indev(LV_INDEV_TYPE_ENCODER, encoder_read, io, disp);
}

esp_err_t bb9780_lvgl_set_nav_mode(esp_lcd_panel_io_handle_t io, esp_lcd_bb9780_nav_mode_t mode)
{
    esp_err_t err = esp_lcd_bb9780_set_nav_mode(io, mode);
    lv_group_t *group = lv_group_get_default();
    if (err == ESP_OK && mode == ESP_LCD_BB9780_NAV_ENCODER && group && !lv_group_get_focused(group)) {
        lv_group_focus_next(group);
    }
    return err;
}
