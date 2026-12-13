// LVGL on a BlackBerry Bold 9780 over Wi-Fi.
//
// The display setup is the same as for an SPI panel; only the three
// constructors (panel IO, panel, touch) are BB9780-specific. The trackpad is
// both a touch device (pointer mode) and an LVGL encoder (encoder mode); the
// app picks the mode and the phone follows.
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "nvs_flash.h"

#include "bb9780_lvgl.h"
#include "esp_lcd_bb9780.h"
#include "test_screen.h"
#include "wifi.h"

#if CONFIG_DEMO_UI_WIDGETS
#include "lv_demos.h"
#endif
#if CONFIG_DEMO_LIGHT_UI
#include "lvgl_private.h" // to reach the styles attached to an object
#endif

static const char *TAG = "demo";

static lv_obj_t *nav_label;

// Shows the mode the button switches to
static void update_nav_button(esp_lcd_panel_io_handle_t io)
{
    bool encoder = esp_lcd_bb9780_get_nav_mode(io) == ESP_LCD_BB9780_NAV_ENCODER;
    lv_label_set_text(nav_label, encoder ? LV_SYMBOL_GPS " Cursor" : LV_SYMBOL_LIST " Focus");
}

// The corner button: the app, not the phone, decides how the trackpad navigates
static void nav_button_clicked(lv_event_t *e)
{
    esp_lcd_panel_io_handle_t io = lv_event_get_user_data(e);
    bool encoder = esp_lcd_bb9780_get_nav_mode(io) == ESP_LCD_BB9780_NAV_ENCODER;
    bb9780_lvgl_set_nav_mode(io, encoder ? ESP_LCD_BB9780_NAV_POINTER : ESP_LCD_BB9780_NAV_ENCODER);
    update_nav_button(io);
}

// A small button above the UI (top layer) that switches trackpad modes
static void create_nav_button(esp_lcd_panel_io_handle_t io)
{
    lv_obj_t *btn = lv_button_create(lv_layer_top());
    lv_obj_set_style_bg_opa(btn, LV_OPA_80, 0);
    lv_obj_set_style_pad_hor(btn, 6, 0);
    lv_obj_set_style_pad_ver(btn, 3, 0);
    lv_obj_align(btn, LV_ALIGN_BOTTOM_RIGHT, -4, -4);
    lv_obj_add_event_cb(btn, nav_button_clicked, LV_EVENT_CLICKED, io);
    nav_label = lv_label_create(btn);
    lv_obj_set_style_text_font(nav_label, &lv_font_montserrat_12, 0);
    update_nav_button(io);
}

// Calls fn on obj and every object below it
static void for_each_obj(lv_obj_t *obj, void (*fn)(lv_obj_t *))
{
    fn(obj);
    for (uint32_t i = 0; i < lv_obj_get_child_count(obj); i++) {
        for_each_obj(lv_obj_get_child(obj, i), fn);
    }
}

// The phone has a real keyboard: hide any on-screen keyboard an app shows for
// a text area, and give the screen's tabview back its full height. Runs after
// the app's own FOCUSED handler (handlers run in the order they were added).
static void hide_soft_keyboard(lv_event_t *e)
{
    lv_obj_t *scr = lv_obj_get_screen(lv_event_get_target(e));
    for (uint32_t i = 0; i < lv_obj_get_child_count(scr); i++) {
        lv_obj_t *child = lv_obj_get_child(scr, i);
        if (lv_obj_check_type(child, &lv_keyboard_class)) {
            lv_obj_add_flag(child, LV_OBJ_FLAG_HIDDEN);
        }
        else if (lv_obj_check_type(child, &lv_tabview_class)) {
            lv_obj_set_height(child, LV_VER_RES);
        }
    }
}

static void add_keyboard_hider(lv_obj_t *obj)
{
    if (lv_obj_check_type(obj, &lv_textarea_class)) {
        lv_obj_add_event_cb(obj, hide_soft_keyboard, LV_EVENT_FOCUSED, NULL);
    }
}

#if CONFIG_DEMO_LIGHT_UI
// Shadows are wide soft gradients that compress badly and redraw a large area
// around every widget that changes; transitions take several frames per
// press. Styles are shared (theme styles by every widget of a kind), so
// editing the ones in use covers most widgets created later too.
static void strip_style(lv_style_t *style)
{
    lv_style_value_t v;
    if (lv_style_is_const(style)) {
        return;
    }
    if (lv_style_get_prop(style, LV_STYLE_SHADOW_WIDTH, &v) == LV_STYLE_RES_FOUND ||
        lv_style_get_prop(style, LV_STYLE_SHADOW_OPA, &v) == LV_STYLE_RES_FOUND ||
        lv_style_get_prop(style, LV_STYLE_SHADOW_SPREAD, &v) == LV_STYLE_RES_FOUND) {
        lv_style_set_shadow_opa(style, LV_OPA_TRANSP);
    }
    lv_style_remove_prop(style, LV_STYLE_TRANSITION);
}

// Also stops scrolling from coasting or bouncing: each is many extra frames
static void lighten(lv_obj_t *obj)
{
    for (uint32_t i = 0; i < obj->style_cnt; i++) {
        if (!obj->styles[i].is_trans) {
            strip_style((lv_style_t *)obj->styles[i].style);
        }
    }
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLL_MOMENTUM | LV_OBJ_FLAG_SCROLL_ELASTIC);
}
#endif

static void on_connection(esp_lcd_panel_io_handle_t io, bool connected, void *ctx)
{
    ESP_LOGI(TAG, "phone %s", connected ? "connected" : "gone");
}

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    wifi_start();

    // The "bus": a TCP server the phone connects to
    esp_lcd_panel_io_handle_t io;
    esp_lcd_panel_io_bb9780_config_t io_cfg = ESP_LCD_PANEL_IO_BB9780_DEFAULT_CONFIG();
    io_cfg.on_connection = on_connection;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_bb9780(&io_cfg, &io));

    // The panel: little-endian RGB565 is LVGL's native format, so no byte swap
    esp_lcd_panel_handle_t panel;
    esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = -1,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .data_endian = LCD_RGB_DATA_ENDIAN_LITTLE,
        .bits_per_pixel = 16,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_bb9780(io, &panel_cfg, &panel));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel, true));

    // The trackpad, as a touch controller
    esp_lcd_touch_handle_t touch;
    esp_lcd_touch_config_t touch_cfg = {
        .x_max = BB9780_WIDTH,
        .y_max = BB9780_HEIGHT,
        .rst_gpio_num = -1,
        .int_gpio_num = -1,
    };
    ESP_ERROR_CHECK(esp_lcd_touch_new_bb9780(io, &touch_cfg, &touch));

    // From here on it is standard esp_lvgl_port setup
    const lvgl_port_cfg_t lvgl_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    ESP_ERROR_CHECK(lvgl_port_init(&lvgl_cfg));
    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = io,
        .panel_handle = panel,
        .buffer_size = BB9780_WIDTH * 40,
        .double_buffer = true,
        .hres = BB9780_WIDTH,
        .vres = BB9780_HEIGHT,
        .color_format = LV_COLOR_FORMAT_RGB565,
    };
    lv_display_t *disp = lvgl_port_add_disp(&disp_cfg);
    const lvgl_port_touch_cfg_t touch_port_cfg = {.disp = disp, .handle = touch};
    lvgl_port_add_touch(&touch_port_cfg);

    // Keyboard and the trackpad's encoder mode; both before the UI, so its widgets join their group
    lvgl_port_lock(0);
    bb9780_lvgl_add_keypad(io, disp);
    bb9780_lvgl_add_encoder(io, disp);
#if CONFIG_DEMO_UI_WIDGETS
    lv_demo_widgets();
#else
    test_screen_create(io);
#endif
    for_each_obj(lv_screen_active(), add_keyboard_hider);
    create_nav_button(io);
#if CONFIG_DEMO_LIGHT_UI
    for_each_obj(lv_screen_active(), lighten);
    for_each_obj(lv_layer_top(), lighten);
    lv_obj_report_style_change(NULL); // shared styles changed: refresh every widget
#endif
#if CONFIG_DEMO_NAV_ENCODER
    bb9780_lvgl_set_nav_mode(io, ESP_LCD_BB9780_NAV_ENCODER);
    update_nav_button(io);
#endif
    lvgl_port_unlock();

    // Link statistics every 10 s
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(10000));
        esp_lcd_bb9780_stats_t st;
        esp_lcd_bb9780_get_stats(io, &st);
        ESP_LOGI(TAG, "%s, %" PRIu32 " connections, %" PRIu64 " KiB sent in %" PRIu32 " tiles / %" PRIu32
                      " frames, %" PRIu32 " moves, rtt %" PRIu32 " ms, frame %" PRIu32 " ms, %" PRIu32
                      " trackpad units, free heap %u KiB",
                 st.connected ? "connected" : "waiting for the phone", st.connections, st.bytes_sent / 1024,
                 st.tiles_sent, st.syncs_sent, st.moves_sent, st.rtt_ms, st.frame_ms, st.nav_units,
                 (unsigned)(esp_get_free_heap_size() / 1024));
    }
}
