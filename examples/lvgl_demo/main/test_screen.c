// A small screen that exercises the BB9780 link: typing, trackpad clicks and
// drags, vibrate/tone, and live link statistics.
#include <stdio.h>

#include "esp_lcd_bb9780.h"
#include "lvgl.h"

#include "test_screen.h"

static esp_lcd_panel_io_handle_t s_io;
static lv_obj_t *s_status, *s_log, *s_box;
static lv_anim_t s_anim;

// Refreshes the statistics line twice a second
static void status_timer(lv_timer_t *t)
{
    static uint64_t last_bytes;
    static uint32_t last_syncs;
    esp_lcd_bb9780_stats_t st;
    esp_lcd_bb9780_get_stats(s_io, &st);
    lv_label_set_text_fmt(s_status, "%s  |  rtt %" PRIu32 " ms  |  %" PRIu32 " KiB/s  |  %" PRIu32 " batches/s",
                          st.connected ? "connected" : "no phone", st.rtt_ms,
                          (uint32_t)((st.bytes_sent - last_bytes) * 2 / 1024), (st.syncs_sent - last_syncs) * 2);
    last_bytes = st.bytes_sent;
    last_syncs = st.syncs_sent;
}

// Enter in the text area: move the text to the log
static void text_ready(lv_event_t *e)
{
    lv_obj_t *ta = lv_event_get_target(e);
    lv_label_set_text_fmt(s_log, "You typed: %s", lv_textarea_get_text(ta));
    lv_textarea_set_text(ta, "");
}

static void vibrate_clicked(lv_event_t *e)
{
    esp_lcd_bb9780_vibrate(s_io, 150);
}

static void beep_clicked(lv_event_t *e)
{
    esp_lcd_bb9780_tone(s_io, 880, 120, 60);
}

static void slider_changed(lv_event_t *e)
{
    lv_label_set_text_fmt(s_log, "Slider: %" PRId32, lv_slider_get_value(lv_event_get_target(e)));
}

static void anim_x(void *obj, int32_t v)
{
    lv_obj_set_x(obj, v);
}

// The switch starts or stops a moving box: continuous redraws to measure streaming
static void anim_switched(lv_event_t *e)
{
    if (lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED)) {
        lv_anim_start(&s_anim);
    }
    else {
        lv_anim_delete(s_box, anim_x);
    }
}

static lv_obj_t *add_button(lv_obj_t *parent, const char *text, lv_event_cb_t cb)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);
    lv_label_set_text(lv_label_create(btn), text);
    return btn;
}

void test_screen_create(esp_lcd_panel_io_handle_t io)
{
    s_io = io;
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_flex_flow(scr, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(scr, 8, 0);
    lv_obj_set_style_pad_row(scr, 6, 0);

    lv_obj_t *title = lv_label_create(scr);
    lv_label_set_text(title, "BB9780 test screen");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_20, 0);

    s_status = lv_label_create(scr);
    lv_label_set_text(s_status, "");
    lv_timer_create(status_timer, 500, NULL);

    lv_obj_t *ta = lv_textarea_create(scr);
    lv_textarea_set_one_line(ta, true);
    lv_textarea_set_placeholder_text(ta, "Click here, then type and press Enter");
    lv_obj_set_width(ta, LV_PCT(100));
    lv_obj_add_event_cb(ta, text_ready, LV_EVENT_READY, NULL);

    lv_obj_t *row = lv_obj_create(scr);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 10, 0);
    add_button(row, "Vibrate", vibrate_clicked);
    add_button(row, "Beep", beep_clicked);
    lv_obj_t *sw = lv_switch_create(row);
    lv_obj_add_event_cb(sw, anim_switched, LV_EVENT_VALUE_CHANGED, NULL);
    lv_label_set_text(lv_label_create(row), "Animate");

    lv_obj_t *slider = lv_slider_create(scr);
    lv_obj_set_width(slider, LV_PCT(90));
    lv_obj_add_event_cb(slider, slider_changed, LV_EVENT_VALUE_CHANGED, NULL);

    s_log = lv_label_create(scr);
    lv_label_set_text(s_log, "Trackpad: move the cursor, click to press. Back = Esc.");

    // A track with a box that slides back and forth when animated
    lv_obj_t *track = lv_obj_create(scr);
    lv_obj_set_size(track, LV_PCT(100), 56);
    lv_obj_remove_flag(track, LV_OBJ_FLAG_SCROLLABLE);
    s_box = lv_obj_create(track);
    lv_obj_set_size(s_box, 32, 32);
    lv_obj_set_style_bg_color(s_box, lv_palette_main(LV_PALETTE_RED), 0);
    lv_obj_align(s_box, LV_ALIGN_LEFT_MID, 0, 0);

    lv_anim_init(&s_anim);
    lv_anim_set_var(&s_anim, s_box);
    lv_anim_set_exec_cb(&s_anim, anim_x);
    lv_anim_set_values(&s_anim, 0, 400);
    lv_anim_set_duration(&s_anim, 1500);
    lv_anim_set_playback_duration(&s_anim, 1500);
    lv_anim_set_repeat_count(&s_anim, LV_ANIM_REPEAT_INFINITE);
}
