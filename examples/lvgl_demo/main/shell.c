// Home screen, status bar and placeholder app pages
#include <stdio.h>
#include <string.h>

#include "bb9780_lvgl.h"
#include "lighten.h"
#include "shell.h"

#define BAR_H 26
#define TILE 100
#define TILE_GAP 14
#define COLS 4
#define BG 0x0b0f17
#define CARD 0x171d29
#define MUTED 0x8a94a8

typedef struct {
    const char *name;
    const char *symbol; // LV_SYMBOL_*
    const char *about;  // shown under the grid while focused
    uint32_t colour;
} app_t;

// The last tile is not an app: it switches the trackpad mode
static const app_t apps[] = {
    {"Messages", LV_SYMBOL_ENVELOPE, "Conversations", 0x2ecc71},
    {"Phone", LV_SYMBOL_CALL, "Calls and contacts", 0x3b82f6},
    {"Music", LV_SYMBOL_AUDIO, "Songs and playlists", 0xa855f7},
    {"Pictures", LV_SYMBOL_IMAGE, "Photos and screenshots", 0xf59e0b},
    {"Files", LV_SYMBOL_DIRECTORY, "Documents and downloads", 0x14b8a6},
    {"Alarms", LV_SYMBOL_BELL, "Alarms and timers", 0xef4444},
    {"Settings", LV_SYMBOL_SETTINGS, "Options", 0x94a3b8},
    {"Cursor", LV_SYMBOL_GPS, "Use the trackpad as a mouse cursor", 0xe879f9},
};
#define APP_COUNT ((int)(sizeof apps / sizeof apps[0]))
#define TOGGLE_TILE (APP_COUNT - 1)

static esp_lcd_panel_io_handle_t s_io;
static lv_indev_t *s_keypad, *s_encoder;
static bool s_cursor;

static lv_obj_t *s_home, *s_caption, *s_about, *s_toggle;
static lv_group_t *s_home_group;

static const app_t *s_app; // the open page, NULL on the home screen
static lv_obj_t *s_app_scr;
static lv_group_t *s_app_group;
static bool s_switching; // an open or close is queued

static lv_obj_t *s_title, *s_link;

// The trackpad mode for what is on screen: arrows for the grid, focus
// stepping on a page, or the cursor everywhere
static void apply_nav(void)
{
    esp_lcd_bb9780_nav_mode_t mode = ESP_LCD_BB9780_NAV_POINTER;
    if (!s_cursor) {
        mode = s_app ? ESP_LCD_BB9780_NAV_ENCODER : ESP_LCD_BB9780_NAV_KEYS;
    }
    bb9780_lvgl_set_nav_mode(s_io, mode);
}

// Keyboard and trackpad focus go to `group`; widgets created next join it
static void use_group(lv_group_t *group)
{
    lv_group_set_default(group);
    lv_indev_set_group(s_keypad, group);
    lv_indev_set_group(s_encoder, group);
}

// ---- status bar -----------------------------------------------------------

static void set_title(void)
{
    if (s_app) {
        lv_label_set_text_fmt(s_title, LV_SYMBOL_LEFT "  %s", s_app->name);
    }
    else {
        lv_label_set_text(s_title, "BB9780");
    }
}

// Link state on the right of the bar; only redrawn when the text changes
static void link_timer(lv_timer_t *t)
{
    esp_lcd_bb9780_stats_t st;
    char text[32];
    esp_lcd_bb9780_get_stats(s_io, &st);
    if (!st.connected) {
        snprintf(text, sizeof text, "no phone");
    }
    else {
        // Rounded, so the bar isn't redrawn for every few ms of jitter
        unsigned rtt = st.rtt_ms < 20 ? (st.rtt_ms + 2) / 5 * 5 : (st.rtt_ms + 5) / 10 * 10;
        snprintf(text, sizeof text, "%u ms  " LV_SYMBOL_WIFI, rtt);
    }
    if (strcmp(text, lv_label_get_text(s_link)) != 0) {
        lv_label_set_text(s_link, text);
    }
}

static void go_home_async(void *unused);

static void title_clicked(lv_event_t *e)
{
    if (s_app && !s_switching) {
        s_switching = true;
        lv_async_call(go_home_async, NULL);
    }
}

// On the top layer, so it stays put while screens change
static void create_status_bar(void)
{
    lv_obj_t *bar = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, LV_PCT(100), BAR_H);
    lv_obj_set_style_bg_color(bar, lv_color_hex(BG), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(bar, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(bar, 1, 0);
    lv_obj_set_style_border_color(bar, lv_color_hex(0x232b3b), 0);
    lv_obj_set_style_pad_hor(bar, 10, 0);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    // The title doubles as a Home button for the cursor; focus navigation uses Back
    s_title = lv_label_create(bar);
    lv_obj_set_style_text_color(s_title, lv_color_white(), 0);
    lv_obj_align(s_title, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_add_flag(s_title, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(s_title, 8);
    lv_obj_add_event_cb(s_title, title_clicked, LV_EVENT_CLICKED, NULL);

    s_link = lv_label_create(bar);
    lv_obj_set_style_text_color(s_link, lv_color_hex(MUTED), 0);
    lv_obj_align(s_link, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_label_set_text(s_link, "");
    lv_timer_create(link_timer, 1000, NULL);
}

// ---- pages ----------------------------------------------------------------

// Back (Esc) returns home
static void back_key(lv_event_t *e)
{
    if (lv_event_get_key(e) == LV_KEY_ESC && s_app && !s_switching) {
        s_switching = true;
        lv_async_call(go_home_async, NULL); // not now: this event's object is about to be deleted
    }
}

static void go_home_async(void *unused)
{
    s_switching = false;
    if (!s_app) {
        return;
    }
    use_group(s_home_group);
    lv_screen_load(s_home);
    lv_obj_delete(s_app_scr);
    lv_group_delete(s_app_group);
    s_app = NULL;
    s_app_scr = NULL;
    s_app_group = NULL;
    set_title();
    apply_nav();
}

// A placeholder page: the app's icon and name. Its screen is the only group
// member, so it receives Back.
static void open_app_async(void *app_ptr)
{
    const app_t *app = app_ptr;
    s_switching = false;
    if (s_app) {
        return;
    }
    s_app_group = lv_group_create();
    use_group(s_app_group);

    lv_obj_t *scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr, lv_color_hex(BG), 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *icon = lv_label_create(scr);
    lv_label_set_text(icon, app->symbol);
    lv_obj_set_style_text_font(icon, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(icon, lv_color_hex(app->colour), 0);
    lv_obj_align(icon, LV_ALIGN_CENTER, 0, -40);

    lv_obj_t *name = lv_label_create(scr);
    lv_label_set_text(name, app->name);
    lv_obj_set_style_text_font(name, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(name, lv_color_white(), 0);
    lv_obj_align(name, LV_ALIGN_CENTER, 0, 0);

    lv_obj_t *hint = lv_label_create(scr);
    lv_label_set_text(hint, "A placeholder page. Press Back to return home.");
    lv_obj_set_style_text_color(hint, lv_color_hex(MUTED), 0);
    lv_obj_align(hint, LV_ALIGN_CENTER, 0, 34);

    lv_group_add_obj(s_app_group, scr);
    lv_obj_add_event_cb(scr, back_key, LV_EVENT_KEY, NULL);

    s_app = app;
    s_app_scr = scr;
    lv_screen_load(scr);
    set_title();
    apply_nav();
    esp_lcd_bb9780_vibrate(s_io, 25);
}

// ---- home screen ------------------------------------------------------------

static void update_toggle_tile(void)
{
    lv_label_set_text(lv_obj_get_child(s_toggle, 1), s_cursor ? "Focus" : "Cursor");
    lv_label_set_text(lv_obj_get_child(s_toggle, 0), s_cursor ? LV_SYMBOL_LIST : LV_SYMBOL_GPS);
}

static void tile_clicked(lv_event_t *e)
{
    const app_t *app = lv_event_get_user_data(e);
    if (app == &apps[TOGGLE_TILE]) {
        s_cursor = !s_cursor;
        update_toggle_tile();
        lv_label_set_text(s_about, s_cursor ? "Use the trackpad to move focus" : app->about);
        apply_nav();
    }
    else if (!s_switching && !s_app) {
        s_switching = true;
        lv_async_call(open_app_async, (void *)app);
    }
}

// The focused tile lights up in its app's colour and names itself below the grid
static void tile_focus(lv_event_t *e)
{
    lv_obj_t *tile = lv_event_get_target(e);
    const app_t *app = lv_event_get_user_data(e);
    bool focused = lv_event_get_code(e) == LV_EVENT_FOCUSED;
    lv_obj_set_style_text_color(lv_obj_get_child(tile, 0), focused ? lv_color_white() : lv_color_hex(app->colour), 0);
    lv_obj_set_style_text_color(lv_obj_get_child(tile, 1), focused ? lv_color_white() : lv_color_hex(MUTED), 0);
    if (focused) {
        lv_label_set_text(s_caption, lv_label_get_text(lv_obj_get_child(tile, 1)));
        lv_label_set_text(s_about, app == &apps[TOGGLE_TILE] && s_cursor ? "Use the trackpad to move focus" : app->about);
    }
}

static lv_obj_t *create_tile(lv_obj_t *grid, const app_t *app, int i)
{
    lv_obj_t *tile = lv_obj_create(grid);
    lv_obj_remove_style_all(tile);
    lv_obj_set_size(tile, TILE, TILE);
    lv_obj_set_pos(tile, (i % COLS) * (TILE + TILE_GAP), (i / COLS) * (TILE + TILE_GAP));
    lv_obj_set_style_radius(tile, 18, 0);
    lv_obj_set_style_bg_opa(tile, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(tile, lv_color_hex(CARD), 0);
    lv_obj_set_style_bg_color(tile, lv_color_hex(app->colour), LV_STATE_FOCUSED);
    lv_obj_set_style_bg_color(tile, lv_color_hex(app->colour), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(tile, 1, 0);
    lv_obj_set_style_border_color(tile, lv_color_hex(0x262e3e), 0);
    lv_obj_set_style_border_color(tile, lv_color_white(), LV_STATE_FOCUSED);
    lv_obj_remove_flag(tile, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *icon = lv_label_create(tile);
    lv_label_set_text(icon, app->symbol);
    lv_obj_set_style_text_font(icon, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(icon, lv_color_hex(app->colour), 0);
    lv_obj_align(icon, LV_ALIGN_CENTER, 0, -12);

    lv_obj_t *name = lv_label_create(tile);
    lv_label_set_text(name, app->name);
    lv_obj_set_style_text_color(name, lv_color_hex(MUTED), 0);
    lv_obj_align(name, LV_ALIGN_BOTTOM_MID, 0, -10);

    lv_obj_add_event_cb(tile, tile_clicked, LV_EVENT_CLICKED, (void *)app);
    lv_obj_add_event_cb(tile, tile_focus, LV_EVENT_FOCUSED, (void *)app);
    lv_obj_add_event_cb(tile, tile_focus, LV_EVENT_DEFOCUSED, (void *)app);
    return tile;
}

static void create_home(void)
{
    s_home = lv_screen_active();
    // A vertical gradient: every row is one colour, so it costs almost nothing to send
    lv_obj_set_style_bg_color(s_home, lv_color_hex(BG), 0);
    lv_obj_set_style_bg_grad_color(s_home, lv_color_hex(0x1a2236), 0);
    lv_obj_set_style_bg_grad_dir(s_home, LV_GRAD_DIR_VER, 0);
    lv_obj_remove_flag(s_home, LV_OBJ_FLAG_SCROLLABLE);

    // The grid is the group's only member; lv_gridnav moves focus among its
    // tiles with the arrow keys the trackpad sends in keys mode
    int rows = (APP_COUNT + COLS - 1) / COLS;
    lv_obj_t *grid = lv_obj_create(s_home);
    lv_obj_remove_style_all(grid);
    lv_obj_set_size(grid, COLS * TILE + (COLS - 1) * TILE_GAP, rows * TILE + (rows - 1) * TILE_GAP);
    lv_obj_align(grid, LV_ALIGN_TOP_MID, 0, BAR_H + 20);
    lv_obj_remove_flag(grid, LV_OBJ_FLAG_SCROLLABLE);
    lv_gridnav_add(grid, LV_GRIDNAV_CTRL_ROLLOVER);
    lv_group_add_obj(s_home_group, grid);
    for (int i = 0; i < APP_COUNT; i++) {
        lv_obj_t *tile = create_tile(grid, &apps[i], i);
        if (i == TOGGLE_TILE) {
            s_toggle = tile;
        }
    }

    s_caption = lv_label_create(s_home);
    lv_obj_set_style_text_font(s_caption, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(s_caption, lv_color_white(), 0);
    lv_obj_align_to(s_caption, grid, LV_ALIGN_OUT_BOTTOM_LEFT, 4, 18);
    s_about = lv_label_create(s_home);
    lv_obj_set_style_text_color(s_about, lv_color_hex(MUTED), 0);
    lv_obj_align_to(s_about, s_caption, LV_ALIGN_OUT_BOTTOM_LEFT, 0, 4);

    lv_obj_t *hint = lv_label_create(s_home);
    lv_obj_set_style_text_color(hint, lv_color_hex(0x5a6478), 0);
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_12, 0);
    lv_label_set_text(hint, "Trackpad: roll to choose, click to open.  Back key: home.");
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -8);

    update_toggle_tile();
    lv_group_focus_obj(grid);
    lv_obj_send_event(lv_obj_get_child(grid, 0), LV_EVENT_FOCUSED, NULL); // gridnav focused it without an event
}

void shell_start(esp_lcd_panel_io_handle_t io, lv_indev_t *keypad, lv_indev_t *encoder, bool cursor)
{
    s_io = io;
    s_keypad = keypad;
    s_encoder = encoder;
    s_cursor = cursor;

    create_status_bar();
    set_title();
    s_home_group = lv_group_create();
    use_group(s_home_group);
    create_home();
    lighten_tree(s_home);
    apply_nav();
}
