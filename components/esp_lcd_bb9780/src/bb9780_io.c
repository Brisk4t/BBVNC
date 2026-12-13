// BB9780 panel IO: an emulated MIPI-DCS display controller whose framebuffer
// is streamed over TCP to the BBDisplay phone app.
//
// Tasks:
//   server: accepts the phone, reads its input messages, drops dead links
//   sender: encodes changed framebuffer areas and sends them, plus pings
// Locks (always taken in this order): send_lock (socket writes), fb_lock
// (framebuffer, dirty map and controller registers).
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <sys/param.h>

#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io_interface.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

#include "bb9780_codec.h"
#include "bb9780_priv.h"
#include "esp_lcd_bb9780.h"

static const char *TAG = "bb9780";

#define IO_MAGIC 0xBB978001u
#define CELL_W 32 // dirty-tracking cell size; a cell row is one bit per 32 px column
#define CELL_H 24
#define MAX_WIDTH (CELL_W * 32)
#define TX_HEADER (BB9780_HEADER_SIZE + BB9780_TILE_HEADER_SIZE)
#define PING_INTERVAL_US (2 * 1000 * 1000)
#define RX_TIMEOUT_US (8 * 1000 * 1000) // drop a phone that sent nothing for this long
#define COALESCE_MS 4                   // wait after the first change, to batch more of the frame
#define KEY_QUEUE_LEN 32
#define MAX_NAV_KEYS 4 // arrow keys from one trackpad movement in keys mode
#define MAX_FRAMES_IN_FLIGHT 8             // unacknowledged SYNCs before the sender waits (phones that ACK)
#define MAX_BYTES_IN_FLIGHT (32 * 1024)    // ...or unacknowledged frame bytes: ~90 ms at the 9780's ~350 KiB/s
#define ACK_TIMEOUT_US (2 * 1000 * 1000)  // stop waiting for a lost ACK after this
#define BATCH_CAP 8192                    // tiles are gathered into sends of up to this many bytes
#define MOVE_MIN_AREA (64 * 64)           // smaller changed areas aren't searched for scrolled content

struct bb9780_io {
    esp_lcd_panel_io_t base;
    uint32_t magic;
    esp_lcd_panel_io_bb9780_config_t cfg;

    // Framebuffer, dirty map and controller registers (fb_lock)
    SemaphoreHandle_t fb_lock;
    uint16_t *fb;
    uint32_t *dirty; // one word per cell row, one bit per cell
    int cols, rows;
    uint16_t win_x0, win_x1, win_y0, win_y1;
    uint8_t madctl;
    bool data_big_endian;
    bool inverted;
    bool display_on;
    bool state_changed; // display_on changed: sender must send STATE

    esp_lcd_panel_io_color_trans_done_cb_t on_color_trans_done;
    void *cb_ctx;

    // Connection (client_fd and phone_big_endian change under send_lock)
    SemaphoreHandle_t send_lock;
    int client_fd;
    bool phone_big_endian;
    bool phone_moves; // phone handles MOVE
    bool phone_pack;  // phone decodes BB9780_ENC_PACK
    uint8_t *txbuf;
    size_t txcap;
    uint8_t *batch; // messages waiting to go out in one send (sender task)
    size_t batch_len;
    bool frame_acks;      // this phone ACKs SYNCs
    uint32_t frame_seq;   // last SYNC sent
    int frames_in_flight; // SYNCs not yet ACKed (mux)
    uint32_t bytes_in_flight;
    int64_t frame_sent_us[MAX_FRAMES_IN_FLIGHT], last_frame_us;
    uint32_t frame_bytes[MAX_FRAMES_IN_FLIGHT];
    uint16_t *shadow;  // what the phone shows: tiles shrink to the pixels that differ from it
    bool shadow_valid; // false: send dirty areas whole (new phone, inversion change...) (fb_lock)
    bb9780_pack_work_t *pack_work; // encoder scratch (sender task, under fb_lock)
    uint16_t *pack_px;
    void *move_work;
    uint32_t fill_left; // speed test bytes still to send (mux)
    int64_t last_ping_us;
    bool pong_pending; // the phone pinged us: sender replies with pong_token
    uint32_t pong_token;

    // Server task state
    int listen_fd;
    uint8_t rxbuf[64];
    size_t rxlen;
    int64_t last_rx_us;

    // Input (mux)
    portMUX_TYPE mux;
    uint16_t ptr_x, ptr_y;
    bool ptr_pressed, ptr_latched;
    esp_lcd_bb9780_nav_mode_t nav_mode;
    bool nav_mode_changed; // sender must send NAV_MODE
    int32_t enc_units;     // trackpad units not yet turned into encoder steps
    bool enc_pressed, enc_latched;
    int32_t key_units_x, key_units_y; // keys mode: trackpad units not yet turned into arrow keys
    bool key_enter_down;              // keys mode: Enter press queued, release not yet
    QueueHandle_t keys;
    esp_lcd_bb9780_stats_t stats;

    TaskHandle_t server_task, sender_task;
    SemaphoreHandle_t exited;
    volatile bool stop;
};

bb9780_io_t *bb9780_io_from_handle(esp_lcd_panel_io_handle_t io)
{
    bb9780_io_t *s = __containerof(io, bb9780_io_t, base);
    return (io && s->magic == IO_MAGIC) ? s : NULL;
}

bool bb9780_io_read_pointer(bb9780_io_t *s, uint16_t *x, uint16_t *y)
{
    portENTER_CRITICAL(&s->mux);
    bool pressed = s->ptr_pressed || s->ptr_latched;
    s->ptr_latched = false;
    *x = s->ptr_x;
    *y = s->ptr_y;
    portEXIT_CRITICAL(&s->mux);
    return pressed;
}

// ---------------------------------------------------------------------------
// Framebuffer ("controller RAM")

static inline void mark_dirty(bb9780_io_t *s, int x0, int y0, int x1, int y1)
{
    for (int r = y0 / CELL_H; r <= y1 / CELL_H; r++) {
        int c0 = x0 / CELL_W, c1 = x1 / CELL_W;
        uint32_t bits = (c1 - c0 == 31) ? 0xFFFFFFFFu : (((1u << (c1 - c0 + 1)) - 1) << c0);
        s->dirty[r] |= bits;
    }
}

// Marks the whole screen for sending, whole (the phone's copy can't be diffed against)
static void mark_all_dirty(bb9780_io_t *s)
{
    mark_dirty(s, 0, 0, s->cfg.width - 1, s->cfg.height - 1);
    s->shadow_valid = false;
}

// Maps a controller (logical) coordinate to the framebuffer, per MADCTL:
// exchange first, then mirror along the framebuffer's axes
static inline void map_xy(const bb9780_io_t *s, int lx, int ly, int *px, int *py)
{
    int x = lx, y = ly;
    if (s->madctl & BB9780_MADCTL_MV) {
        x = ly;
        y = lx;
    }
    if (s->madctl & BB9780_MADCTL_MX) {
        x = s->cfg.width - 1 - x;
    }
    if (s->madctl & BB9780_MADCTL_MY) {
        y = s->cfg.height - 1 - y;
    }
    *px = x;
    *py = y;
}

static inline uint16_t convert_pixel(const bb9780_io_t *s, uint16_t v)
{
    if (s->data_big_endian) {
        v = (uint16_t)(v << 8 | v >> 8);
    }
    if (s->madctl & BB9780_MADCTL_BGR) {
        v = (uint16_t)((v & 0x07E0) | (v >> 11) | ((v & 0x1F) << 11));
    }
    return v;
}

// RAMWR: writes pixels row by row into the current window
static void write_window(bb9780_io_t *s, const uint16_t *src, size_t n)
{
    const int W = s->cfg.width, H = s->cfg.height;
    const int wx0 = s->win_x0, wy0 = s->win_y0;
    const int ww = s->win_x1 - s->win_x0 + 1, wh = s->win_y1 - s->win_y0 + 1;
    if (ww <= 0 || wh <= 0) {
        return;
    }
    n = MIN(n, (size_t)ww * wh);
    bool plain = !(s->madctl & (BB9780_MADCTL_MV | BB9780_MADCTL_MX | BB9780_MADCTL_MY | BB9780_MADCTL_BGR)) &&
                 !s->data_big_endian;

    // Fast path: no transform, so copy clipped rows straight in
    if (plain) {
        for (size_t k = 0; k < n; k += ww) {
            int y = wy0 + (int)(k / ww);
            int cnt = (int)MIN((size_t)ww, n - k);
            if (y >= H || wx0 >= W) {
                continue;
            }
            cnt = MIN(cnt, W - wx0);
            memcpy(&s->fb[y * W + wx0], src + k, (size_t)cnt * 2);
        }
    }
    else {
        for (size_t k = 0; k < n; k++) {
            int px, py;
            map_xy(s, wx0 + (int)(k % ww), wy0 + (int)(k / ww), &px, &py);
            if (px >= 0 && px < W && py >= 0 && py < H) {
                s->fb[py * W + px] = convert_pixel(s, src[k]);
            }
        }
    }

    // Dirty box: the transformed window corners, clipped to the framebuffer
    int ax, ay, bx, by;
    map_xy(s, wx0, wy0, &ax, &ay);
    map_xy(s, wx0 + ww - 1, wy0 + wh - 1, &bx, &by);
    int x0 = MAX(MIN(ax, bx), 0), x1 = MIN(MAX(ax, bx), W - 1);
    int y0 = MAX(MIN(ay, by), 0), y1 = MIN(MAX(ay, by), H - 1);
    if (x0 <= x1 && y0 <= y1) {
        mark_dirty(s, x0, y0, x1, y1);
    }
}

// ---------------------------------------------------------------------------
// esp_lcd_panel_io_t interface

static esp_err_t io_rx_param(esp_lcd_panel_io_t *io, int cmd, void *param, size_t size)
{
    // RDDID: a fixed ID, so panel code that probes the controller finds one
    if (cmd == BB9780_CMD_RDDID && param) {
        const uint8_t id[3] = {0x97, 0x80, 0x01};
        memcpy(param, id, MIN(size, sizeof id));
        return ESP_OK;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

static esp_err_t io_tx_param(esp_lcd_panel_io_t *io, int cmd, const void *param, size_t size)
{
    bb9780_io_t *s = __containerof(io, bb9780_io_t, base);
    const uint8_t *p = param;
    bool notify = false;

    xSemaphoreTake(s->fb_lock, portMAX_DELAY);
    switch (cmd) {
    case BB9780_CMD_SWRESET:
        s->madctl = 0;
        s->inverted = false;
        s->display_on = true;
        s->state_changed = true;
        s->win_x0 = s->win_y0 = 0;
        s->win_x1 = s->cfg.width - 1;
        s->win_y1 = s->cfg.height - 1;
        mark_all_dirty(s);
        notify = true;
        break;
    case BB9780_CMD_SLPIN:
    case BB9780_CMD_DISPOFF:
    case BB9780_CMD_SLPOUT:
    case BB9780_CMD_DISPON: {
        bool on = (cmd == BB9780_CMD_SLPOUT || cmd == BB9780_CMD_DISPON);
        if (on != s->display_on) {
            s->display_on = on;
            s->state_changed = true;
            notify = true;
        }
        break;
    }
    case BB9780_CMD_INVOFF:
    case BB9780_CMD_INVON:
        if ((cmd == BB9780_CMD_INVON) != s->inverted) {
            s->inverted = (cmd == BB9780_CMD_INVON);
            mark_all_dirty(s); // inversion applies to the whole screen
            notify = true;
        }
        break;
    case BB9780_CMD_CASET:
    case BB9780_CMD_RASET:
        if (size >= 4) {
            uint16_t a = (uint16_t)(p[0] << 8 | p[1]), b = (uint16_t)(p[2] << 8 | p[3]);
            if (cmd == BB9780_CMD_CASET) {
                s->win_x0 = a;
                s->win_x1 = b;
            }
            else {
                s->win_y0 = a;
                s->win_y1 = b;
            }
        }
        break;
    case BB9780_CMD_MADCTL:
        if (size >= 1) {
            s->madctl = p[0];
        }
        break;
    case BB9780_CMD_IFCTL:
        if (size >= 1) {
            s->data_big_endian = p[0] & 1;
        }
        break;
    default:
        break; // like a real controller, ignore what it doesn't implement (COLMOD, vendor init...)
    }
    xSemaphoreGive(s->fb_lock);

    if (notify && s->sender_task) {
        xTaskNotifyGive(s->sender_task);
    }
    return ESP_OK;
}

static esp_err_t io_tx_color(esp_lcd_panel_io_t *io, int cmd, const void *color, size_t size)
{
    bb9780_io_t *s = __containerof(io, bb9780_io_t, base);
    if (cmd >= 0) {
        // Window and command come from io_tx_param; RAMWRC continues where it left off,
        // which LVGL never uses, so treat both as a write starting at the window origin
        xSemaphoreTake(s->fb_lock, portMAX_DELAY);
        write_window(s, color, size / 2);
        xSemaphoreGive(s->fb_lock);
        xTaskNotifyGive(s->sender_task);
    }

    // The data is copied, so the "transfer" is already complete
    if (s->on_color_trans_done) {
        esp_lcd_panel_io_event_data_t edata = {};
        s->on_color_trans_done(io, &edata, s->cb_ctx);
    }
    return ESP_OK;
}

static esp_err_t io_register_event_callbacks(esp_lcd_panel_io_t *io, const esp_lcd_panel_io_callbacks_t *cbs,
                                             void *user_ctx)
{
    bb9780_io_t *s = __containerof(io, bb9780_io_t, base);
    s->on_color_trans_done = cbs->on_color_trans_done;
    s->cb_ctx = user_ctx;
    return ESP_OK;
}

// ---------------------------------------------------------------------------
// Socket helpers

static bool send_all(int fd, const uint8_t *buf, size_t len)
{
    while (len > 0) {
        ssize_t n = send(fd, buf, len, 0);
        if (n <= 0) {
            return false;
        }
        buf += n;
        len -= (size_t)n;
    }
    return true;
}

static bool recv_all(int fd, uint8_t *buf, size_t len)
{
    while (len > 0) {
        ssize_t n = recv(fd, buf, len, 0);
        if (n <= 0) {
            return false;
        }
        buf += n;
        len -= (size_t)n;
    }
    return true;
}

static inline void put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static inline void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static inline uint32_t get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

// Sends what the batch holds; caller holds send_lock
static bool batch_flush(bb9780_io_t *s)
{
    size_t n = s->batch_len;
    s->batch_len = 0;
    return n == 0 || send_all(s->client_fd, s->batch, n);
}

// Adds a message to the batch, sending first if it would overflow
static bool batch_put(bb9780_io_t *s, const uint8_t *msg, size_t len)
{
    if (s->batch_len + len > BATCH_CAP && !batch_flush(s)) {
        return false;
    }
    if (len > BATCH_CAP) {
        return send_all(s->client_fd, msg, len);
    }
    memcpy(s->batch + s->batch_len, msg, len);
    s->batch_len += len;
    return true;
}

// Sends a small message; caller holds send_lock
static bool send_msg(bb9780_io_t *s, uint8_t type, const uint8_t *payload, size_t len)
{
    uint8_t buf[BB9780_HEADER_SIZE + 16];
    bb9780_put_header(buf, type, (uint32_t)len);
    memcpy(buf + BB9780_HEADER_SIZE, payload, len);
    if (!send_all(s->client_fd, buf, BB9780_HEADER_SIZE + len)) {
        return false;
    }
    portENTER_CRITICAL(&s->mux);
    s->stats.bytes_sent += BB9780_HEADER_SIZE + len;
    portEXIT_CRITICAL(&s->mux);
    return true;
}

// ---------------------------------------------------------------------------
// Sender task

// Encodes and sends one framebuffer rectangle as a TILE, and records it as
// the phone's content. Takes fb_lock while encoding; the caller holds send_lock.
static bool send_box(bb9780_io_t *s, int x, int y, int w, int h)
{
    const int W = s->cfg.width;
    uint8_t *data = s->txbuf + TX_HEADER;
    size_t raw = (size_t)w * h * 2;

    xSemaphoreTake(s->fb_lock, portMAX_DELAY);
    bb9780_rect_t rect = {
        .pixels = s->fb + (size_t)y * W + x,
        .stride = W,
        .w = w,
        .h = h,
        .big_endian = s->phone_big_endian,
        .xor_mask = s->inverted ? 0xFFFF : 0,
    };
    uint8_t enc = s->phone_pack ? BB9780_ENC_PACK : BB9780_ENC_RLE;
    size_t len = s->phone_pack ? bb9780_pack_encode(&rect, s->pack_work, s->pack_px, data, raw - 1)
                               : bb9780_rle_encode(&rect, data, raw - 1);
    if (len == 0) {
        enc = BB9780_ENC_RAW;
        len = bb9780_raw_encode(&rect, data);
    }
    for (int j = y; j < y + h; j++) {
        memcpy(s->shadow + (size_t)j * W + x, s->fb + (size_t)j * W + x, (size_t)w * 2);
    }
    xSemaphoreGive(s->fb_lock);

    uint8_t *t = s->txbuf + BB9780_HEADER_SIZE;
    bb9780_put_header(s->txbuf, BB9780_MSG_TILE, (uint32_t)(BB9780_TILE_HEADER_SIZE + len));
    put_u16(t, (uint16_t)x);
    put_u16(t + 2, (uint16_t)y);
    put_u16(t + 4, (uint16_t)w);
    put_u16(t + 6, (uint16_t)h);
    t[8] = enc;
    if (!batch_put(s, s->txbuf, TX_HEADER + len)) {
        return false;
    }
    portENTER_CRITICAL(&s->mux);
    s->stats.bytes_sent += TX_HEADER + len;
    s->stats.tiles_sent++;
    portEXIT_CRITICAL(&s->mux);
    return true;
}

// Sends cells [c0, c1] of cell row r. Whole if `full`; otherwise each group
// of adjacent cells with changes becomes one tile covering just the changed
// pixels. Returns the number of tiles sent, or -1 on a socket error. The
// caller holds send_lock.
static int send_run(bb9780_io_t *s, int r, int c0, int c1, bool full)
{
    const int W = s->cfg.width, H = s->cfg.height;
    const int y0 = r * CELL_H, y1 = MIN(y0 + CELL_H, H) - 1;
    bb9780_box_t boxes[32];
    int n = 0;

    xSemaphoreTake(s->fb_lock, portMAX_DELAY);
    // Clear the cells first: a draw that lands after this point marks them again
    uint32_t bits = (c1 - c0 == 31) ? 0xFFFFFFFFu : (((1u << (c1 - c0 + 1)) - 1) << c0);
    s->dirty[r] &= ~bits;
    if (full) {
        boxes[n++] = (bb9780_box_t){c0 * CELL_W, y0, MIN((c1 + 1) * CELL_W, W) - 1, y1};
    }
    else {
        bool open = false; // the last box can still grow into the next cell
        for (int c = c0; c <= c1; c++) {
            bb9780_box_t b = {c * CELL_W, y0, MIN((c + 1) * CELL_W, W) - 1, y1};
            if (!bb9780_diff_box(s->fb, s->shadow, W, &b)) {
                open = false;
                continue;
            }
            if (open) {
                bb9780_box_t *u = &boxes[n - 1];
                u->x1 = b.x1;
                u->y0 = MIN(u->y0, b.y0);
                u->y1 = MAX(u->y1, b.y1);
            }
            else {
                boxes[n++] = b;
                open = true;
            }
        }
    }
    xSemaphoreGive(s->fb_lock);

    // Encode each box from the framebuffer as it is now: newer pixels are fine
    for (int i = 0; i < n; i++) {
        const bb9780_box_t *b = &boxes[i];
        if (!send_box(s, b->x0, b->y0, b->x1 - b->x0 + 1, b->y1 - b->y0 + 1)) {
            return -1;
        }
    }
    return n;
}

// Looks for scrolled content in the dirty area and, if some moved, tells the
// phone to move the pixels it already has; the tiles that follow then only
// fix what the move didn't. Returns false on a socket error. The caller
// holds send_lock.
static bool send_move(bb9780_io_t *s)
{
    const int W = s->cfg.width, H = s->cfg.height;
    bb9780_move_t m;
    bool found = false;

    xSemaphoreTake(s->fb_lock, portMAX_DELAY);
    // Bounding box of the dirty cells
    int r0 = -1, r1 = -1, c0 = 32, c1 = -1;
    for (int r = 0; r < s->rows; r++) {
        if (s->dirty[r]) {
            r0 = r0 < 0 ? r : r0;
            r1 = r;
            c0 = MIN(c0, __builtin_ctz(s->dirty[r]));
            c1 = MAX(c1, 31 - __builtin_clz(s->dirty[r]));
        }
    }
    bb9780_box_t area = {c0 * CELL_W, r0 * CELL_H, MIN((c1 + 1) * CELL_W, W) - 1, MIN((r1 + 1) * CELL_H, H) - 1};
    if (r0 >= 0 && (area.x1 - area.x0 + 1) * (area.y1 - area.y0 + 1) >= MOVE_MIN_AREA) {
        int64_t t0 = esp_timer_get_time();
        found = bb9780_find_move(s->fb, s->shadow, W, &area, s->move_work, &m);
        if (found) {
            // The phone's copy moves too; its whole destination needs checking for leftovers
            bb9780_apply_move(s->shadow, W, &m);
            mark_dirty(s, m.dx, m.dy, m.dx + m.w - 1, m.dy + m.h - 1);
        }
        ESP_LOGD(TAG, "move search over %dx%d: %s in %d us", area.x1 - area.x0 + 1, area.y1 - area.y0 + 1,
                 found ? "found" : "none", (int)(esp_timer_get_time() - t0));
    }
    xSemaphoreGive(s->fb_lock);
    if (!found) {
        return true;
    }

    uint8_t msg[BB9780_HEADER_SIZE + 12];
    bb9780_put_header(msg, BB9780_MSG_MOVE, 12);
    const int v[6] = {m.sx, m.sy, m.w, m.h, m.dx, m.dy};
    for (int k = 0; k < 6; k++) {
        put_u16(msg + BB9780_HEADER_SIZE + 2 * k, (uint16_t)v[k]);
    }
    if (!batch_put(s, msg, sizeof msg)) {
        return false;
    }
    portENTER_CRITICAL(&s->mux);
    s->stats.bytes_sent += sizeof msg;
    s->stats.moves_sent++;
    portEXIT_CRITICAL(&s->mux);
    return true;
}

// Sends every dirty area once, then SYNC. Returns false on a socket error.
static bool send_dirty(bb9780_io_t *s)
{
    bool any = false;
    xSemaphoreTake(s->fb_lock, portMAX_DELAY);
    bool full = !s->shadow_valid;
    s->shadow_valid = true;
    xSemaphoreGive(s->fb_lock);
    portENTER_CRITICAL(&s->mux);
    uint64_t bytes_before = s->stats.bytes_sent;
    uint32_t moves_before = s->stats.moves_sent;
    portEXIT_CRITICAL(&s->mux);
    if (!full && s->phone_moves && !send_move(s)) {
        return false;
    }
    for (int r = 0; r < s->rows; r++) {
        // Snapshot the row; areas dirtied while sending wait for the next batch
        xSemaphoreTake(s->fb_lock, portMAX_DELAY);
        uint32_t snap = s->dirty[r];
        xSemaphoreGive(s->fb_lock);

        // Each run of adjacent dirty cells becomes one tile
        for (int c = 0; c < s->cols; c++) {
            if (!(snap & (1u << c))) {
                continue;
            }
            int c1 = c;
            while (c1 + 1 < s->cols && (snap & (1u << (c1 + 1)))) {
                c1++;
            }
            int tiles = send_run(s, r, c, c1, full);
            if (tiles < 0) {
                return false;
            }
            any |= tiles > 0; // cells LVGL redrew identically need no frame at all
            c = c1;
        }
    }
    // A move alone (content scrolled exactly) is a frame too
    portENTER_CRITICAL(&s->mux);
    any |= s->stats.moves_sent != moves_before;
    portEXIT_CRITICAL(&s->mux);
    if (any) {
        // SYNC ends the frame; the phone ACKs it with the same sequence number
        uint8_t sync[BB9780_HEADER_SIZE + 4];
        uint32_t seq = ++s->frame_seq;
        bb9780_put_header(sync, BB9780_MSG_SYNC, 4);
        put_u32(sync + BB9780_HEADER_SIZE, seq);
        if (!batch_put(s, sync, sizeof sync)) {
            return false;
        }
        int64_t now = esp_timer_get_time();
        portENTER_CRITICAL(&s->mux);
        s->stats.syncs_sent++;
        s->stats.bytes_sent += sizeof sync;
        uint32_t bytes = (uint32_t)(s->stats.bytes_sent - bytes_before);
        s->frame_sent_us[seq % MAX_FRAMES_IN_FLIGHT] = now;
        s->frame_bytes[seq % MAX_FRAMES_IN_FLIGHT] = bytes;
        s->last_frame_us = now;
        if (s->frame_acks) {
            s->frames_in_flight++;
            s->bytes_in_flight += bytes;
        }
        portEXIT_CRITICAL(&s->mux);
    }
    return batch_flush(s);
}

// Sends up to `n` bytes of speed-test filler as FILL messages (sender task: txbuf is free here)
static bool send_fill(bb9780_io_t *s, uint32_t n)
{
    const size_t piece_max = MIN(s->txcap - BB9780_HEADER_SIZE, (size_t)4096);
    memset(s->txbuf + BB9780_HEADER_SIZE, 0, piece_max);
    while (n > 0) {
        size_t piece = MIN(n, piece_max);
        bb9780_put_header(s->txbuf, BB9780_MSG_FILL, (uint32_t)piece);
        if (!send_all(s->client_fd, s->txbuf, BB9780_HEADER_SIZE + piece)) {
            return false;
        }
        n -= piece;
        portENTER_CRITICAL(&s->mux);
        s->stats.bytes_sent += BB9780_HEADER_SIZE + piece;
        portEXIT_CRITICAL(&s->mux);
    }
    return true;
}

// Whether the phone has room for another frame; gives up on an ACK lost for too long
static bool frame_window_open(bb9780_io_t *s, int64_t now)
{
    portENTER_CRITICAL(&s->mux);
    bool open = s->frames_in_flight == 0 ||
                (s->frames_in_flight < MAX_FRAMES_IN_FLIGHT && s->bytes_in_flight < MAX_BYTES_IN_FLIGHT);
    bool stale = !open && now - s->last_frame_us > ACK_TIMEOUT_US;
    if (stale) {
        s->frames_in_flight = 0;
        s->bytes_in_flight = 0;
        open = true;
    }
    portEXIT_CRITICAL(&s->mux);
    if (stale) {
        ESP_LOGW(TAG, "no frame ACK for %d s, sending anyway", (int)(ACK_TIMEOUT_US / 1000000));
    }
    return open;
}

static void sender_task(void *arg)
{
    bb9780_io_t *s = arg;
    while (!s->stop) {
        // Wake on a change, or every 500 ms for pings
        if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500)) > 0) {
            vTaskDelay(pdMS_TO_TICKS(COALESCE_MS));
            ulTaskNotifyTake(pdTRUE, 0);
        }

        xSemaphoreTake(s->send_lock, portMAX_DELAY);
        if (s->client_fd < 0) {
            xSemaphoreGive(s->send_lock);
            continue;
        }
        bool ok = true;
        int64_t now = esp_timer_get_time();

        // Display on/off state
        xSemaphoreTake(s->fb_lock, portMAX_DELAY);
        bool state_changed = s->state_changed;
        uint8_t state = s->display_on ? BB9780_STATE_DISPLAY_ON : 0;
        s->state_changed = false;
        xSemaphoreGive(s->fb_lock);
        if (state_changed) {
            ok = send_msg(s, BB9780_MSG_STATE, &state, 1);
        }

        // Trackpad mode
        portENTER_CRITICAL(&s->mux);
        bool mode_changed = s->nav_mode_changed;
        // Keys mode is encoder mode on the phone
        uint8_t mode = s->nav_mode == ESP_LCD_BB9780_NAV_POINTER ? BB9780_NAV_MODE_POINTER : BB9780_NAV_MODE_ENCODER;
        s->nav_mode_changed = false;
        portEXIT_CRITICAL(&s->mux);
        if (ok && mode_changed) {
            ok = send_msg(s, BB9780_MSG_NAV_MODE, &mode, 1);
        }

        // Answer the phone's ping, and ping it to measure latency and keep the link alive
        if (ok && s->pong_pending) {
            uint8_t p[4];
            put_u32(p, s->pong_token);
            s->pong_pending = false;
            ok = send_msg(s, BB9780_MSG_PONG, p, 4);
        }
        if (ok && now - s->last_ping_us >= PING_INTERVAL_US) {
            uint8_t p[4];
            s->last_ping_us = now;
            put_u32(p, (uint32_t)(now / 1000)); // token: the send time, for the round trip
            ok = send_msg(s, BB9780_MSG_PING, p, 4);
        }

        // Frames wait while the phone is behind, so changes merge instead of queueing up
        if (ok && frame_window_open(s, now)) {
            ok = send_dirty(s);
        }

        // Speed test: filler in 16 KiB slices, so pings and frames still get through
        portENTER_CRITICAL(&s->mux);
        uint32_t fill = MIN(s->fill_left, 16384u);
        s->fill_left -= fill;
        bool more_fill = s->fill_left > 0;
        portEXIT_CRITICAL(&s->mux);
        if (ok && fill > 0) {
            ok = send_fill(s, fill);
            if (more_fill) {
                xTaskNotifyGive(xTaskGetCurrentTaskHandle());
            }
        }
        if (!ok) {
            // The server task notices the shut-down socket and cleans up
            ESP_LOGW(TAG, "send failed (errno %d), dropping the phone", errno);
            shutdown(s->client_fd, SHUT_RDWR);
        }
        xSemaphoreGive(s->send_lock);
    }
    xSemaphoreGive(s->exited);
    vTaskDelete(NULL);
}

// ---------------------------------------------------------------------------
// Server task

static void set_pointer(bb9780_io_t *s, uint16_t x, uint16_t y, bool pressed)
{
    portENTER_CRITICAL(&s->mux);
    s->ptr_x = MIN(x, s->cfg.width - 1);
    s->ptr_y = MIN(y, s->cfg.height - 1);
    s->ptr_pressed = pressed;
    s->ptr_latched |= pressed;
    portEXIT_CRITICAL(&s->mux);
}

// Releases a held touch or encoder button (call with mux held). Returns
// whether a keys-mode Enter is down: the caller then queues its release.
static bool release_inputs_locked(bb9780_io_t *s)
{
    bool enter_down = s->key_enter_down;
    s->ptr_pressed = s->ptr_latched = false;
    s->enc_pressed = s->enc_latched = false;
    s->enc_units = 0;
    s->key_units_x = s->key_units_y = 0;
    s->key_enter_down = false;
    return enter_down;
}

static void queue_key(bb9780_io_t *s, uint32_t key, bool pressed)
{
    esp_lcd_bb9780_key_t k = {.key = key, .pressed = pressed};
    if (xQueueSend(s->keys, &k, 0) != pdTRUE) {
        ESP_LOGD(TAG, "key queue full, dropped key %" PRIu32, key);
    }
}

// Turns whole steps of *units into up to `room` arrow keys (key_pos for
// positive units); the remainder carries over. Call with mux held.
static int take_arrows(int32_t *units, int step, uint32_t key_pos, uint32_t key_neg, uint32_t *out, int room)
{
    int n = 0;
    while (n < room && abs(*units) >= step) {
        out[n++] = *units > 0 ? key_pos : key_neg;
        *units += *units > 0 ? -step : step;
    }
    if (n == room) {
        *units = 0; // a fast flick: don't let the rest pile up
    }
    return n;
}

// Encoder- or keys-mode trackpad movement and button from a NAV message
static void add_nav(bb9780_io_t *s, int16_t dx, int16_t dy, bool pressed)
{
    uint32_t arrows[MAX_NAV_KEYS];
    int n = 0;
    bool enter_changed = false;
    // Only the main direction counts, so sideways drift doesn't add steps
    bool horizontal = abs(dx) >= abs(dy);
    int d = horizontal ? dx : dy;
    portENTER_CRITICAL(&s->mux);
    if (s->nav_mode == ESP_LCD_BB9780_NAV_ENCODER) { // drop NAV still in flight from before a switch
        s->enc_units += d;
        s->stats.nav_units += (uint32_t)abs(d);
        s->enc_pressed = pressed;
        s->enc_latched |= pressed;
    }
    else if (s->nav_mode == ESP_LCD_BB9780_NAV_KEYS) {
        int step = s->cfg.encoder_step;
        if (d != 0) {
            // A change of direction starts the new axis from zero
            int32_t *units = horizontal ? &s->key_units_x : &s->key_units_y;
            *(horizontal ? &s->key_units_y : &s->key_units_x) = 0;
            *units += d;
            s->stats.nav_units += (uint32_t)abs(d);
            n = horizontal ? take_arrows(units, step, BB9780_KEY_RIGHT, BB9780_KEY_LEFT, arrows, MAX_NAV_KEYS)
                           : take_arrows(units, step, BB9780_KEY_DOWN, BB9780_KEY_UP, arrows, MAX_NAV_KEYS);
        }
        enter_changed = pressed != s->key_enter_down;
        s->key_enter_down = pressed;
    }
    portEXIT_CRITICAL(&s->mux);

    // Each arrow is a press and a release; the click is Enter, held as long as the trackpad
    for (int i = 0; i < n; i++) {
        queue_key(s, arrows[i], true);
        queue_key(s, arrows[i], false);
    }
    if (enter_changed) {
        queue_key(s, BB9780_KEY_ENTER, pressed);
    }
}

static void drop_client(bb9780_io_t *s)
{
    int fd = s->client_fd;
    if (fd < 0) {
        return;
    }
    shutdown(fd, SHUT_RDWR); // makes a send in progress fail fast
    xSemaphoreTake(s->send_lock, portMAX_DELAY);
    close(fd);
    s->client_fd = -1;
    xSemaphoreGive(s->send_lock);

    portENTER_CRITICAL(&s->mux);
    s->stats.connected = false;
    s->stats.rtt_ms = 0;
    bool enter_down = release_inputs_locked(s);
    portEXIT_CRITICAL(&s->mux);
    if (enter_down) {
        queue_key(s, BB9780_KEY_ENTER, false);
    }
    s->rxlen = 0;
    ESP_LOGI(TAG, "phone disconnected");
    if (s->cfg.on_connection) {
        s->cfg.on_connection(&s->base, false, s->cfg.user_ctx);
    }
}

// Reads HELLO from a new connection and makes it the active phone
static void start_session(bb9780_io_t *s, int fd, const char *addr)
{
    uint8_t hdr[BB9780_HEADER_SIZE], hello[6];
    if (!recv_all(fd, hdr, sizeof hdr) || hdr[0] != BB9780_MSG_HELLO ||
        ((uint32_t)hdr[1] << 16 | hdr[2] << 8 | hdr[3]) < sizeof hello || !recv_all(fd, hello, sizeof hello)) {
        ESP_LOGW(TAG, "%s: no valid HELLO, closing", addr);
        close(fd);
        return;
    }
    // Skip any extra HELLO bytes a newer phone app sends
    uint32_t extra = ((uint32_t)hdr[1] << 16 | hdr[2] << 8 | hdr[3]) - sizeof hello;
    uint8_t junk[16];
    while (extra > 0) {
        size_t n = MIN(extra, sizeof junk);
        if (!recv_all(fd, junk, n)) {
            close(fd);
            return;
        }
        extra -= n;
    }
    int screen_w = hello[1] << 8 | hello[2], screen_h = hello[3] << 8 | hello[4];

    // Only one phone at a time: the newest wins (an old link may be half-dead)
    drop_client(s);

    xSemaphoreTake(s->send_lock, portMAX_DELAY);
    s->client_fd = fd;
    s->phone_big_endian = hello[5] & BB9780_HELLO_BIG_ENDIAN;
    s->frame_acks = hello[5] & BB9780_HELLO_FRAME_ACKS;
    s->phone_moves = hello[5] & BB9780_HELLO_MOVES;
    s->phone_pack = hello[5] & BB9780_HELLO_PACK;
    s->batch_len = 0;
    portENTER_CRITICAL(&s->mux);
    s->frames_in_flight = 0;
    s->bytes_in_flight = 0;
    s->fill_left = 0;
    portEXIT_CRITICAL(&s->mux);
    s->pong_pending = false;
    s->last_ping_us = 0;
    uint8_t w[5] = {BB9780_PROTO_VERSION};
    put_u16(w + 1, s->cfg.width);
    put_u16(w + 3, s->cfg.height);
    bool ok = send_msg(s, BB9780_MSG_WELCOME, w, sizeof w);

    // The phone starts blank: send the display state and every pixel
    xSemaphoreTake(s->fb_lock, portMAX_DELAY);
    s->state_changed = true;
    mark_all_dirty(s);
    portENTER_CRITICAL(&s->mux);
    s->nav_mode_changed = true;
    portEXIT_CRITICAL(&s->mux);
    xSemaphoreGive(s->fb_lock);
    xSemaphoreGive(s->send_lock);
    if (!ok) {
        drop_client(s);
        return;
    }

    s->last_rx_us = esp_timer_get_time();
    portENTER_CRITICAL(&s->mux);
    s->stats.connected = true;
    s->stats.connections++;
    portEXIT_CRITICAL(&s->mux);
    ESP_LOGI(TAG, "phone %s connected: screen %dx%d, %s-endian pixels%s%s%s", addr, screen_w, screen_h,
             s->phone_big_endian ? "big" : "little", s->frame_acks ? ", frame ACKs" : "",
             s->phone_moves ? ", moves" : "", s->phone_pack ? ", pack tiles" : "");
    xTaskNotifyGive(s->sender_task);
    if (s->cfg.on_connection) {
        s->cfg.on_connection(&s->base, true, s->cfg.user_ctx);
    }
}

// Handles one complete message from the phone
static void handle_msg(bb9780_io_t *s, uint8_t type, const uint8_t *p, uint32_t len)
{
    switch (type) {
    case BB9780_MSG_POINTER:
        if (len >= 5) {
            set_pointer(s, (uint16_t)(p[0] << 8 | p[1]), (uint16_t)(p[2] << 8 | p[3]), p[4] != 0);
        }
        break;
    case BB9780_MSG_NAV:
        if (len >= 5) {
            add_nav(s, (int16_t)(p[0] << 8 | p[1]), (int16_t)(p[2] << 8 | p[3]), p[4] & BB9780_NAV_PRESSED);
        }
        break;
    case BB9780_MSG_KEY:
        if (len >= 5) {
            queue_key(s, get_u32(p), p[4] != 0);
        }
        break;
    case BB9780_MSG_ACK:
        if (len >= 4) {
            uint32_t seq = get_u32(p);
            int64_t now = esp_timer_get_time();
            portENTER_CRITICAL(&s->mux);
            if (s->frames_in_flight > 0 && s->frame_seq - seq < MAX_FRAMES_IN_FLIGHT) {
                s->frames_in_flight--;
                uint32_t bytes = s->frame_bytes[seq % MAX_FRAMES_IN_FLIGHT];
                s->bytes_in_flight -= MIN(bytes, s->bytes_in_flight);
                s->stats.frame_ms = (uint32_t)((now - s->frame_sent_us[seq % MAX_FRAMES_IN_FLIGHT]) / 1000);
            }
            portEXIT_CRITICAL(&s->mux);
            xTaskNotifyGive(s->sender_task); // room for the next frame
        }
        break;
    case BB9780_MSG_SPEEDTEST:
        if (len >= 4) {
            portENTER_CRITICAL(&s->mux);
            s->fill_left = MIN(get_u32(p), 8u << 20);
            portEXIT_CRITICAL(&s->mux);
            xTaskNotifyGive(s->sender_task);
        }
        break;
    case BB9780_MSG_PING:
        if (len >= 4) {
            s->pong_token = get_u32(p);
            s->pong_pending = true;
            xTaskNotifyGive(s->sender_task);
        }
        break;
    case BB9780_MSG_PONG:
        // The token is the send time in ms, so even a PONG that comes back after the next ping gives a round trip
        if (len >= 4) {
            uint32_t rtt = (uint32_t)(esp_timer_get_time() / 1000) - get_u32(p);
            if (rtt < 60000) {
                portENTER_CRITICAL(&s->mux);
                s->stats.rtt_ms = rtt;
                portEXIT_CRITICAL(&s->mux);
            }
        }
        break;
    default:
        break; // unknown messages are skipped, for newer phone apps
    }
}

// Reads what the phone sent and handles every complete message
static void read_client(bb9780_io_t *s)
{
    ssize_t n = recv(s->client_fd, s->rxbuf + s->rxlen, sizeof s->rxbuf - s->rxlen, 0);
    if (n <= 0) {
        drop_client(s);
        return;
    }
    s->rxlen += (size_t)n;
    s->last_rx_us = esp_timer_get_time();

    size_t off = 0;
    while (s->rxlen - off >= BB9780_HEADER_SIZE) {
        const uint8_t *h = s->rxbuf + off;
        uint32_t len = (uint32_t)h[1] << 16 | h[2] << 8 | h[3];
        if (len > sizeof s->rxbuf - BB9780_HEADER_SIZE) {
            ESP_LOGW(TAG, "oversized message 0x%02x (%" PRIu32 " bytes), dropping the phone", h[0], len);
            drop_client(s);
            return;
        }
        if (s->rxlen - off < BB9780_HEADER_SIZE + len) {
            break;
        }
        handle_msg(s, h[0], h + BB9780_HEADER_SIZE, len);
        off += BB9780_HEADER_SIZE + len;
    }
    memmove(s->rxbuf, s->rxbuf + off, s->rxlen - off);
    s->rxlen -= off;
}

static void configure_client(int fd)
{
    int one = 1;
    struct timeval tv = {.tv_sec = 3};
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv); // a stalled phone fails sends
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv); // bounds the HELLO wait
}

static void server_task(void *arg)
{
    bb9780_io_t *s = arg;
    while (!s->stop) {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(s->listen_fd, &fds);
        int maxfd = s->listen_fd;
        if (s->client_fd >= 0) {
            FD_SET(s->client_fd, &fds);
            maxfd = MAX(maxfd, s->client_fd);
        }
        struct timeval tv = {.tv_sec = 1};
        int ready = select(maxfd + 1, &fds, NULL, NULL, &tv);
        if (s->stop) {
            break;
        }

        if (ready > 0 && s->client_fd >= 0 && FD_ISSET(s->client_fd, &fds)) {
            read_client(s);
        }
        if (ready > 0 && FD_ISSET(s->listen_fd, &fds)) {
            struct sockaddr_in from;
            socklen_t from_len = sizeof from;
            int fd = accept(s->listen_fd, (struct sockaddr *)&from, &from_len);
            if (fd >= 0) {
                char addr[16];
                inet_ntoa_r(from.sin_addr, addr, sizeof addr);
                configure_client(fd);
                start_session(s, fd, addr);
            }
        }
        // A phone that went out of range sends no FIN: time it out (it answers pings every 2 s)
        if (s->client_fd >= 0 && esp_timer_get_time() - s->last_rx_us > RX_TIMEOUT_US) {
            ESP_LOGW(TAG, "phone silent for %d s", RX_TIMEOUT_US / 1000000);
            drop_client(s);
        }
    }
    drop_client(s);
    close(s->listen_fd);
    xSemaphoreGive(s->exited);
    vTaskDelete(NULL);
}

// ---------------------------------------------------------------------------
// Creation, deletion and public helpers

static void free_io(bb9780_io_t *s)
{
    if (s->fb_lock) {
        vSemaphoreDelete(s->fb_lock);
    }
    if (s->send_lock) {
        vSemaphoreDelete(s->send_lock);
    }
    if (s->exited) {
        vSemaphoreDelete(s->exited);
    }
    if (s->keys) {
        vQueueDelete(s->keys);
    }
    heap_caps_free(s->fb);
    heap_caps_free(s->shadow);
    free(s->dirty);
    free(s->txbuf);
    free(s->batch);
    free(s->pack_work);
    free(s->pack_px);
    heap_caps_free(s->move_work);
    free(s);
}

static esp_err_t io_del(esp_lcd_panel_io_t *io)
{
    bb9780_io_t *s = __containerof(io, bb9780_io_t, base);
    s->stop = true;
    xTaskNotifyGive(s->sender_task);
    // Both tasks notice within their 1 s / 0.5 s wait timeouts
    xSemaphoreTake(s->exited, portMAX_DELAY);
    xSemaphoreTake(s->exited, portMAX_DELAY);
    s->magic = 0;
    free_io(s);
    return ESP_OK;
}

static esp_err_t open_listener(bb9780_io_t *s)
{
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ESP_RETURN_ON_FALSE(fd >= 0, ESP_FAIL, TAG, "socket() failed: errno %d", errno);
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(s->cfg.port),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) != 0 || listen(fd, 2) != 0) {
        ESP_LOGE(TAG, "cannot listen on port %u: errno %d", s->cfg.port, errno);
        close(fd);
        return ESP_FAIL;
    }
    s->listen_fd = fd;
    return ESP_OK;
}

esp_err_t esp_lcd_new_panel_io_bb9780(const esp_lcd_panel_io_bb9780_config_t *config, esp_lcd_panel_io_handle_t *ret_io)
{
    ESP_RETURN_ON_FALSE(config && ret_io, ESP_ERR_INVALID_ARG, TAG, "invalid argument");
    ESP_RETURN_ON_FALSE(config->width > 0 && config->width <= MAX_WIDTH && config->height > 0, ESP_ERR_INVALID_ARG,
                        TAG, "framebuffer must be 1-%d pixels wide", MAX_WIDTH);

    bb9780_io_t *s = calloc(1, sizeof *s);
    ESP_RETURN_ON_FALSE(s, ESP_ERR_NO_MEM, TAG, "no memory");
    s->magic = IO_MAGIC;
    s->cfg = *config;
    s->client_fd = -1;
    s->listen_fd = -1;
    s->mux = (portMUX_TYPE)portMUX_INITIALIZER_UNLOCKED;
    s->display_on = true;
    s->nav_mode = ESP_LCD_BB9780_NAV_POINTER;
    if (s->cfg.encoder_step == 0) {
        s->cfg.encoder_step = 1;
    }
    s->win_x1 = config->width - 1;
    s->win_y1 = config->height - 1;
    s->cols = (config->width + CELL_W - 1) / CELL_W;
    s->rows = (config->height + CELL_H - 1) / CELL_H;
    s->txcap = TX_HEADER + (size_t)config->width * CELL_H * 2;

    // The framebuffer goes to PSRAM when there is some
    size_t fb_size = (size_t)config->width * config->height * 2;
    s->fb = heap_caps_calloc(1, fb_size, MALLOC_CAP_SPIRAM);
    if (!s->fb) {
        s->fb = heap_caps_calloc(1, fb_size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    s->shadow = heap_caps_calloc(1, fb_size, MALLOC_CAP_SPIRAM);
    if (!s->shadow) {
        s->shadow = heap_caps_calloc(1, fb_size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    s->dirty = calloc(s->rows, sizeof(uint32_t));
    s->txbuf = heap_caps_malloc(s->txcap, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    s->batch = heap_caps_malloc(BATCH_CAP, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    // Encoder scratch in fast internal RAM; the move search's hash tables are fine in PSRAM
    s->pack_work = heap_caps_malloc(sizeof(bb9780_pack_work_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    s->pack_px = heap_caps_malloc((size_t)config->width * CELL_H * 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t move_size = bb9780_move_work_size(config->width, config->height);
    s->move_work = heap_caps_malloc(move_size, MALLOC_CAP_SPIRAM);
    if (!s->move_work) {
        s->move_work = heap_caps_malloc(move_size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    s->fb_lock = xSemaphoreCreateMutex();
    s->send_lock = xSemaphoreCreateMutex();
    s->exited = xSemaphoreCreateCounting(2, 0);
    s->keys = xQueueCreate(KEY_QUEUE_LEN, sizeof(esp_lcd_bb9780_key_t));
    if (!s->fb || !s->shadow) {
        ESP_LOGE(TAG, "no memory for the 2 x %u KiB framebuffers: enable PSRAM (CONFIG_SPIRAM)",
                 (unsigned)(fb_size / 1024));
        free_io(s);
        return ESP_ERR_NO_MEM;
    }
    if (!s->dirty || !s->txbuf || !s->batch || !s->pack_work || !s->pack_px || !s->move_work || !s->fb_lock || !s->send_lock || !s->exited || !s->keys) {
        free_io(s);
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = open_listener(s);
    if (err != ESP_OK) {
        free_io(s);
        return err;
    }

    s->base.rx_param = io_rx_param;
    s->base.tx_param = io_tx_param;
    s->base.tx_color = io_tx_color;
    s->base.del = io_del;
    s->base.register_event_callbacks = io_register_event_callbacks;

    if (xTaskCreatePinnedToCore(sender_task, "bb9780_tx", config->task_stack, s, config->task_priority,
                                &s->sender_task, config->task_core) != pdPASS) {
        close(s->listen_fd);
        free_io(s);
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreatePinnedToCore(server_task, "bb9780_srv", config->task_stack, s, config->task_priority,
                                &s->server_task, config->task_core) != pdPASS) {
        // The sender is running: stop it the normal way
        s->stop = true;
        xTaskNotifyGive(s->sender_task);
        xSemaphoreTake(s->exited, portMAX_DELAY);
        close(s->listen_fd);
        free_io(s);
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "listening on port %u, framebuffer %ux%u in %s", config->port, config->width, config->height,
             esp_ptr_external_ram(s->fb) ? "PSRAM" : "internal RAM");
    *ret_io = &s->base;
    return ESP_OK;
}

esp_err_t esp_lcd_bb9780_read_key(esp_lcd_panel_io_handle_t io, esp_lcd_bb9780_key_t *key, TickType_t wait)
{
    bb9780_io_t *s = bb9780_io_from_handle(io);
    ESP_RETURN_ON_FALSE(s && key, ESP_ERR_INVALID_ARG, TAG, "invalid argument");
    return xQueueReceive(s->keys, key, wait) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t esp_lcd_bb9780_set_nav_mode(esp_lcd_panel_io_handle_t io, esp_lcd_bb9780_nav_mode_t mode)
{
    bb9780_io_t *s = bb9780_io_from_handle(io);
    ESP_RETURN_ON_FALSE(s && (mode == ESP_LCD_BB9780_NAV_POINTER || mode == ESP_LCD_BB9780_NAV_ENCODER ||
                              mode == ESP_LCD_BB9780_NAV_KEYS),
                        ESP_ERR_INVALID_ARG, TAG, "invalid argument");
    bool enter_down = false;
    portENTER_CRITICAL(&s->mux);
    bool changed = s->nav_mode != mode;
    if (changed) {
        s->nav_mode = mode;
        s->nav_mode_changed = true;
        enter_down = release_inputs_locked(s);
    }
    portEXIT_CRITICAL(&s->mux);
    if (enter_down) {
        queue_key(s, BB9780_KEY_ENTER, false);
    }
    if (changed) {
        xTaskNotifyGive(s->sender_task); // the sender tells the phone
    }
    return ESP_OK;
}

esp_err_t esp_lcd_bb9780_set_encoder_step(esp_lcd_panel_io_handle_t io, uint8_t units)
{
    bb9780_io_t *s = bb9780_io_from_handle(io);
    ESP_RETURN_ON_FALSE(s && units > 0, ESP_ERR_INVALID_ARG, TAG, "invalid argument");
    portENTER_CRITICAL(&s->mux);
    s->cfg.encoder_step = units;
    s->enc_units = 0;
    s->key_units_x = s->key_units_y = 0;
    portEXIT_CRITICAL(&s->mux);
    return ESP_OK;
}

esp_lcd_bb9780_nav_mode_t esp_lcd_bb9780_get_nav_mode(esp_lcd_panel_io_handle_t io)
{
    bb9780_io_t *s = bb9780_io_from_handle(io);
    return s ? s->nav_mode : ESP_LCD_BB9780_NAV_POINTER;
}

esp_err_t esp_lcd_bb9780_read_encoder(esp_lcd_panel_io_handle_t io, int16_t *steps, bool *pressed)
{
    bb9780_io_t *s = bb9780_io_from_handle(io);
    ESP_RETURN_ON_FALSE(s && steps && pressed, ESP_ERR_INVALID_ARG, TAG, "invalid argument");
    portENTER_CRITICAL(&s->mux);
    // Whole steps only; the remainder carries over (C division truncates toward zero)
    int32_t n = s->enc_units / s->cfg.encoder_step;
    n = MAX(INT16_MIN, MIN(INT16_MAX, n));
    s->enc_units -= n * s->cfg.encoder_step;
    *steps = (int16_t)n;
    *pressed = s->enc_pressed || s->enc_latched;
    s->enc_latched = false;
    portEXIT_CRITICAL(&s->mux);
    return ESP_OK;
}

bool esp_lcd_bb9780_is_connected(esp_lcd_panel_io_handle_t io)
{
    bb9780_io_t *s = bb9780_io_from_handle(io);
    return s && s->stats.connected;
}

esp_err_t esp_lcd_bb9780_get_stats(esp_lcd_panel_io_handle_t io, esp_lcd_bb9780_stats_t *stats)
{
    bb9780_io_t *s = bb9780_io_from_handle(io);
    ESP_RETURN_ON_FALSE(s && stats, ESP_ERR_INVALID_ARG, TAG, "invalid argument");
    portENTER_CRITICAL(&s->mux);
    *stats = s->stats;
    portEXIT_CRITICAL(&s->mux);
    return ESP_OK;
}

// Sends a small message from an application task
static esp_err_t send_app_msg(esp_lcd_panel_io_handle_t io, uint8_t type, const uint8_t *p, size_t len)
{
    bb9780_io_t *s = bb9780_io_from_handle(io);
    ESP_RETURN_ON_FALSE(s, ESP_ERR_INVALID_ARG, TAG, "invalid argument");
    if (xSemaphoreTake(s->send_lock, pdMS_TO_TICKS(1000)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (s->client_fd >= 0) {
        err = send_msg(s, type, p, len) ? ESP_OK : ESP_FAIL;
    }
    xSemaphoreGive(s->send_lock);
    return err;
}

esp_err_t esp_lcd_bb9780_vibrate(esp_lcd_panel_io_handle_t io, uint16_t ms)
{
    uint8_t p[2];
    put_u16(p, ms);
    return send_app_msg(io, BB9780_MSG_VIBRATE, p, sizeof p);
}

esp_err_t esp_lcd_bb9780_tone(esp_lcd_panel_io_handle_t io, uint16_t hz, uint16_t ms, uint8_t volume)
{
    uint8_t p[5];
    put_u16(p, hz);
    put_u16(p + 2, ms);
    p[4] = MIN(volume, 100);
    return send_app_msg(io, BB9780_MSG_TONE, p, sizeof p);
}
