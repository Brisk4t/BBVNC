// BB9780 panel IO: an emulated MIPI-DCS display controller whose framebuffer
// is served over VNC (RFB 3.3/3.7/3.8). Any VNC viewer can connect; the
// BBDisplay phone app also asks for the private extensions in
// bb9780_protocol.h (pack tiles, trackpad modes, vibrate, pings).
//
// Tasks:
//   server: accepts viewers (the newest wins), runs the handshake, reads
//           their input messages, drops dead links
//   sender: when the viewer has asked for an update and something changed,
//           encodes the changed areas and sends them; also extension messages
// Locks (always taken in this order): send_lock (socket writes and what the
// sender encodes for), fb_lock (framebuffer, dirty map and controller registers).
#include <inttypes.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/param.h>

#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io_interface.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

#include "bb9780_codec.h"
#include "bb9780_priv.h"
#include "bb9780_rfb.h"
#include "esp_lcd_bb9780.h"

static const char *TAG = "bb9780";

#define IO_MAGIC 0xBB978001u
#define CELL_W 32 // dirty-tracking cell size; a cell row is one bit per 32 px column
#define CELL_H 24
#define MAX_WIDTH (CELL_W * 32)
#define RECT_HEADER 12 // x, y, w, h, encoding
#define PING_INTERVAL_US (2 * 1000 * 1000)
#define RX_TIMEOUT_US (8 * 1000 * 1000) // drop a phone (extension client) that sent nothing for this long
#define COALESCE_MS 4                   // wait after the first change, to batch more of the frame
#define KEY_QUEUE_LEN 32
#define MAX_NAV_KEYS 4      // arrow keys from one trackpad movement in keys mode
#define MAX_REQUESTS 4      // update requests remembered ahead (the phone keeps two outstanding)
#define BATCH_CAP 8192      // rectangles are gathered into sends of up to this many bytes
#define STRIP_BYTES 16384   // boxes are encoded in strips of at most this much raw pixel data
#define MOVE_MIN_AREA (64 * 64) // smaller changed areas aren't searched for scrolled content
#define RX_BUF 128          // longest message read whole: 36 bytes (an extension message)
#define MAX_EXT_PAYLOAD 32  // longer extension messages are skipped
#define AUTH_FAIL_DELAY_MS 1000 // after a wrong password, to slow down guessing

// RFB message types and encodings (RFC 6143)
#define RFB_SET_PIXEL_FORMAT 0
#define RFB_SET_ENCODINGS 2
#define RFB_UPDATE_REQUEST 3
#define RFB_KEY_EVENT 4
#define RFB_POINTER_EVENT 5
#define RFB_CUT_TEXT 6
#define RFB_FB_UPDATE 0
#define RFB_ENC_RAW 0
#define RFB_ENC_COPYRECT 1
#define RFB_ENC_HEXTILE 5
#define RFB_SEC_NONE 1
#define RFB_SEC_VNC 2

// What a viewer asked for: pixel format and the encodings it decodes
typedef struct {
    bb9780_pixfmt_t pf;
    bool pack;     // BB9780_RFB_ENC_PACK
    bool hextile;
    bool copyrect;
    bool ext;      // BB9780 messages
} client_caps_t;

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

    // Connection (client_fd and caps change under send_lock)
    SemaphoreHandle_t send_lock;
    int client_fd;
    client_caps_t caps;      // what the sender encodes for
    client_caps_t caps_next; // as the viewer last set it (mux)
    bool caps_changed;       // (mux)
    int requests;            // update requests not yet answered (mux)
    bool awaiting_request;   // an update went out: time the next request for frame_ms (mux)
    int64_t update_sent_us;  // (mux)
    uint8_t *txbuf;          // one encoded rectangle (sender task)
    size_t txcap;
    uint8_t *batch; // rectangles waiting to go out in one send (sender task)
    size_t batch_len;
    uint16_t *shadow;  // what the viewer shows: rectangles shrink to the pixels that differ from it
    bool shadow_valid; // false: send dirty areas whole (new viewer, inversion change...) (fb_lock)
    bb9780_box_t *boxes; // the changed areas of one update (sender task)
    int max_boxes;
    uint32_t *upd_dirty;   // the cells taken for this update (sender task)
    bb9780_box_t upd_area; // their bounding box (sender task)
    bool upd_inverted;     // display inversion when they were taken (sender task)
    bb9780_pack_work_t *pack_work; // encoder scratch (sender task)
    uint16_t *pack_px;
    void *move_work;
    int64_t last_ping_us;
    bool pong_pending; // the phone pinged us: sender replies with pong_token
    uint32_t pong_token;

    // Server task state
    int listen_fd;
    uint8_t rxbuf[RX_BUF];
    size_t rxlen;
    uint32_t skip_left;      // bytes of a message being skipped (clipboard, long extension message)
    uint32_t enc_left;       // SetEncodings entries still to read
    client_caps_t enc_build; // the encodings read so far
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

// Marks the cells a pixel rectangle touches in a dirty map
static inline void mark_cells(uint32_t *dirty, int x0, int y0, int x1, int y1)
{
    for (int r = y0 / CELL_H; r <= y1 / CELL_H; r++) {
        int c0 = x0 / CELL_W, c1 = x1 / CELL_W;
        uint32_t bits = (c1 - c0 == 31) ? 0xFFFFFFFFu : (((1u << (c1 - c0 + 1)) - 1) << c0);
        dirty[r] |= bits;
    }
}

static inline void mark_dirty(bb9780_io_t *s, int x0, int y0, int x1, int y1)
{
    mark_cells(s->dirty, x0, y0, x1, y1);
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


static inline void put_rect_header(uint8_t *p, int x, int y, int w, int h, int32_t enc)
{
    put_u16(p, (uint16_t)x);
    put_u16(p + 2, (uint16_t)y);
    put_u16(p + 4, (uint16_t)w);
    put_u16(p + 6, (uint16_t)h);
    put_u32(p + 8, (uint32_t)enc);
}

// Sends a BB9780 extension message; caller holds send_lock, outside an update
static bool send_ext(bb9780_io_t *s, uint8_t kind, const uint8_t *payload, size_t len)
{
    uint8_t buf[4 + 8];
    buf[0] = BB9780_RFB_MSG;
    buf[1] = kind;
    put_u16(buf + 2, (uint16_t)len);
    memcpy(buf + 4, payload, len);
    if (!send_all(s->client_fd, buf, 4 + len)) {
        return false;
    }
    portENTER_CRITICAL(&s->mux);
    s->stats.bytes_sent += 4 + len;
    portEXIT_CRITICAL(&s->mux);
    return true;
}

// ---------------------------------------------------------------------------
// Sender task

// Rows per encoded strip of a box w pixels wide, so that a strip's raw
// pixels fit in STRIP_BYTES: whole Hextile tile rows when possible
static int strip_rows(const bb9780_io_t *s, int w)
{
    int rows = STRIP_BYTES / (w * (s->caps.pf.bpp / 8));
    return rows >= 16 ? (rows & ~15) : MAX(rows, 1);
}

// Encodes one strip of the framebuffer in the viewer's format and best
// encoding, adds it to the batch and records it as the viewer's content.
// Holds fb_lock while encoding, so LVGL's draws wait at most one strip; the
// caller holds send_lock.
static bool send_box(bb9780_io_t *s, int x, int y, int w, int h)
{
    const int W = s->cfg.width;
    const bb9780_pixfmt_t *pf = &s->caps.pf;
    uint8_t *data = s->txbuf + RECT_HEADER;
    int32_t enc = RFB_ENC_RAW;
    size_t len = 0;

    xSemaphoreTake(s->fb_lock, portMAX_DELAY);
    bb9780_rect_t rect = {
        .pixels = s->fb + (size_t)y * W + x,
        .stride = W,
        .w = w,
        .h = h,
        .big_endian = pf->big_endian,
        .xor_mask = s->upd_inverted ? 0xFFFF : 0,
    };
    if (s->caps.pack && pf->rgb565) {
        // The phone: pack tiles, length first; only if smaller than raw
        len = bb9780_pack_encode(&rect, s->pack_work, s->pack_px, data + 4, (size_t)w * h * 2 - 1);
        if (len > 0) {
            put_u32(data, (uint32_t)len);
            len += 4;
            enc = BB9780_RFB_ENC_PACK;
        }
    }
    else if (s->caps.hextile) {
        len = bb9780_rfb_hextile(&rect, pf, data, s->txcap - RECT_HEADER);
        enc = RFB_ENC_HEXTILE;
    }
    if (len == 0) {
        len = pf->rgb565 ? bb9780_raw_encode(&rect, data) : bb9780_rfb_raw(&rect, pf, data);
        enc = RFB_ENC_RAW;
    }
    for (int j = y; j < y + h; j++) {
        memcpy(s->shadow + (size_t)j * W + x, s->fb + (size_t)j * W + x, (size_t)w * 2);
    }
    xSemaphoreGive(s->fb_lock);

    put_rect_header(s->txbuf, x, y, w, h, enc);
    if (!batch_put(s, s->txbuf, RECT_HEADER + len)) {
        return false;
    }
    portENTER_CRITICAL(&s->mux);
    s->stats.bytes_sent += RECT_HEADER + len;
    s->stats.tiles_sent++;
    portEXIT_CRITICAL(&s->mux);
    return true;
}

// Collects the update's changed areas into s->boxes. Whole runs of dirty
// cells if `full`; otherwise each group of adjacent cells with changes becomes
// one box around just the changed pixels. Returns the number of boxes.
static int collect_boxes(bb9780_io_t *s, bool full)
{
    const int W = s->cfg.width, H = s->cfg.height;
    int n = 0;
    for (int r = 0; r < s->rows; r++) {
        const int y0 = r * CELL_H, y1 = MIN(y0 + CELL_H, H) - 1;
        const uint32_t cells = s->upd_dirty[r];
        bool open = false; // the last box can still grow into the next cell
        xSemaphoreTake(s->fb_lock, portMAX_DELAY);
        for (int c = 0; c < s->cols; c++) {
            if (!(cells & (1u << c))) {
                open = false;
                continue;
            }
            bb9780_box_t b = {c * CELL_W, y0, MIN((c + 1) * CELL_W, W) - 1, y1};
            if (!full && !bb9780_diff_box(s->fb, s->shadow, W, &b)) {
                open = false; // redrawn identically: nothing to send
                continue;
            }
            if (open) {
                bb9780_box_t *u = &s->boxes[n - 1];
                u->x1 = b.x1;
                u->y0 = MIN(u->y0, b.y0);
                u->y1 = MAX(u->y1, b.y1);
            }
            else {
                s->boxes[n++] = b;
                open = true;
            }
        }
        xSemaphoreGive(s->fb_lock);
    }
    return n;
}

// Looks for scrolled content in the update's changed area. If some moved, the viewer's
// copy (shadow) is moved too and the destination marked for checking, and
// *m says what to CopyRect. The caller holds send_lock.
static bool find_move(bb9780_io_t *s, bb9780_move_t *m)
{
    const bb9780_box_t *a = &s->upd_area;
    if ((a->x1 - a->x0 + 1) * (a->y1 - a->y0 + 1) < MOVE_MIN_AREA) {
        return false;
    }
    xSemaphoreTake(s->fb_lock, portMAX_DELAY);
    bool found = bb9780_find_move(s->fb, s->shadow, s->cfg.width, a, s->move_work, m);
    xSemaphoreGive(s->fb_lock);
    if (found) {
        bb9780_apply_move(s->shadow, s->cfg.width, m);
        mark_cells(s->upd_dirty, m->dx, m->dy, m->dx + m->w - 1, m->dy + m->h - 1);
    }
    return found;
}

// Takes this update's dirty cells (cleared, so draws after this mark them
// again for the next update) and their bounding box. The move search and the
// encoders then read the framebuffer under fb_lock one step (search, cell
// row, strip) at a time; pixels drawn meanwhile are fine, as their cells are
// marked again. Returns false if nothing changed.
static bool take_changes(bb9780_io_t *s, bool *full)
{
    const int W = s->cfg.width, H = s->cfg.height;
    int r0 = -1, r1 = -1, c0 = 32, c1 = -1;
    xSemaphoreTake(s->fb_lock, portMAX_DELAY);
    *full = !s->shadow_valid;
    s->shadow_valid = true;
    s->upd_inverted = s->inverted;
    for (int r = 0; r < s->rows; r++) {
        const uint32_t d = s->dirty[r];
        s->upd_dirty[r] = d;
        s->dirty[r] = 0;
        if (d) {
            r0 = r0 < 0 ? r : r0;
            r1 = r;
            c0 = MIN(c0, __builtin_ctz(d));
            c1 = MAX(c1, 31 - __builtin_clz(d));
        }
    }
    if (r0 >= 0) {
        bb9780_box_t a = {c0 * CELL_W, r0 * CELL_H, MIN((c1 + 1) * CELL_W, W) - 1, MIN((r1 + 1) * CELL_H, H) - 1};
        s->upd_area = a;
    }
    xSemaphoreGive(s->fb_lock);
    return r0 >= 0;
}

// Sends one FramebufferUpdate with everything that changed: a CopyRect for
// scrolled content first, then the changed areas. *sent is false if nothing
// changed. Returns false on a socket error. The caller holds send_lock.
static bool send_update(bb9780_io_t *s, bool *sent)
{
    *sent = false;
    bool full;
    if (!take_changes(s, &full)) {
        return true;
    }

    bb9780_move_t m;
    bool moved = !full && s->caps.copyrect && find_move(s, &m);
    int n = collect_boxes(s, full);
    if (!moved && n == 0) {
        return true;
    }

    int rects = moved ? 1 : 0;
    for (int i = 0; i < n; i++) {
        const bb9780_box_t *b = &s->boxes[i];
        const int rows = strip_rows(s, b->x1 - b->x0 + 1);
        rects += (b->y1 - b->y0 + rows) / rows;
    }
    uint8_t hdr[4] = {RFB_FB_UPDATE, 0};
    put_u16(hdr + 2, (uint16_t)rects);
    if (!batch_put(s, hdr, sizeof hdr)) {
        return false;
    }
    if (moved) {
        uint8_t r[RECT_HEADER + 4];
        put_rect_header(r, m.dx, m.dy, m.w, m.h, RFB_ENC_COPYRECT);
        put_u16(r + RECT_HEADER, (uint16_t)m.sx);
        put_u16(r + RECT_HEADER + 2, (uint16_t)m.sy);
        if (!batch_put(s, r, sizeof r)) {
            return false;
        }
    }
    // Each box in strips, so encoder buffers stay small
    for (int i = 0; i < n; i++) {
        const bb9780_box_t *b = &s->boxes[i];
        const int w = b->x1 - b->x0 + 1, rows = strip_rows(s, w);
        for (int y = b->y0; y <= b->y1; y += rows) {
            if (!send_box(s, b->x0, y, w, MIN(rows, b->y1 - y + 1))) {
                return false;
            }
        }
    }
    portENTER_CRITICAL(&s->mux);
    s->stats.bytes_sent += sizeof hdr + (moved ? RECT_HEADER + 4 : 0);
    s->stats.syncs_sent++;
    s->stats.moves_sent += moved ? 1 : 0;
    portEXIT_CRITICAL(&s->mux);
    *sent = true;
    return batch_flush(s);
}

static bool same_format(const bb9780_pixfmt_t *a, const bb9780_pixfmt_t *b)
{
    return a->bpp == b->bpp && a->big_endian == b->big_endian && a->rmax == b->rmax && a->gmax == b->gmax &&
           a->bmax == b->bmax && a->rshift == b->rshift && a->gshift == b->gshift && a->bshift == b->bshift;
}

// Takes on the viewer's latest pixel format and encodings (sender task, send_lock held)
static void apply_caps(bb9780_io_t *s)
{
    portENTER_CRITICAL(&s->mux);
    bool changed = s->caps_changed;
    bool new_format = changed && !same_format(&s->caps.pf, &s->caps_next.pf);
    bool ext_now = changed && s->caps_next.ext && !s->caps.ext;
    if (changed) {
        s->caps = s->caps_next;
        s->caps_changed = false;
    }
    if (ext_now) {
        s->nav_mode_changed = true; // the phone learns the mode
    }
    portEXIT_CRITICAL(&s->mux);
    if (new_format || ext_now) {
        xSemaphoreTake(s->fb_lock, portMAX_DELAY);
        if (new_format) {
            mark_all_dirty(s); // the viewer's copy was in the old format
        }
        if (ext_now) {
            s->state_changed = true;
        }
        xSemaphoreGive(s->fb_lock);
    }
    if (changed) {
        ESP_LOGI(TAG, "viewer wants %u bpp%s%s%s%s%s", s->caps.pf.bpp, s->caps.pf.rgb565 ? " RGB565" : "",
                 s->caps.pack ? ", pack" : (s->caps.hextile ? ", hextile" : ", raw"),
                 s->caps.copyrect ? ", copyrect" : "", s->caps.ext ? ", BB9780 extensions" : "",
                 s->caps.pf.big_endian ? ", big-endian" : "");
    }
}

// The phone's extension messages: display state, trackpad mode, pings (send_lock held)
static bool send_ext_state(bb9780_io_t *s, int64_t now)
{
    xSemaphoreTake(s->fb_lock, portMAX_DELAY);
    bool state_changed = s->state_changed;
    uint8_t state = s->display_on ? BB9780_STATE_DISPLAY_ON : 0;
    s->state_changed = false;
    xSemaphoreGive(s->fb_lock);
    if (state_changed && !send_ext(s, BB9780_EXT_STATE, &state, 1)) {
        return false;
    }

    portENTER_CRITICAL(&s->mux);
    bool mode_changed = s->nav_mode_changed;
    // Keys mode is encoder mode on the phone
    uint8_t mode = s->nav_mode == ESP_LCD_BB9780_NAV_POINTER ? BB9780_NAV_MODE_POINTER : BB9780_NAV_MODE_ENCODER;
    s->nav_mode_changed = false;
    portEXIT_CRITICAL(&s->mux);
    if (mode_changed && !send_ext(s, BB9780_EXT_NAV_MODE, &mode, 1)) {
        return false;
    }

    // Answer the phone's ping, and ping it to measure latency and keep the link alive
    uint8_t p[4];
    if (s->pong_pending) {
        put_u32(p, s->pong_token);
        s->pong_pending = false;
        if (!send_ext(s, BB9780_EXT_PONG, p, 4)) {
            return false;
        }
    }
    if (now - s->last_ping_us >= PING_INTERVAL_US) {
        s->last_ping_us = now;
        put_u32(p, (uint32_t)(now / 1000)); // token: the send time, for the round trip
        if (!send_ext(s, BB9780_EXT_PING, p, 4)) {
            return false;
        }
    }
    return true;
}

static void sender_task(void *arg)
{
    bb9780_io_t *s = arg;
    while (!s->stop) {
        // Wake on a change or a request, or every 500 ms for pings
        if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500)) > 0) {
            vTaskDelay(pdMS_TO_TICKS(COALESCE_MS));
            ulTaskNotifyTake(pdTRUE, 0);
        }

        xSemaphoreTake(s->send_lock, portMAX_DELAY);
        if (s->client_fd < 0) {
            xSemaphoreGive(s->send_lock);
            continue;
        }
        int64_t now = esp_timer_get_time();
        apply_caps(s);
        bool ok = !s->caps.ext || send_ext_state(s, now);

        // An update only when the viewer has asked for one: changes made meanwhile merge
        portENTER_CRITICAL(&s->mux);
        bool asked = s->requests > 0;
        portEXIT_CRITICAL(&s->mux);
        if (ok && asked) {
            bool sent;
            ok = send_update(s, &sent);
            if (ok && sent) {
                portENTER_CRITICAL(&s->mux);
                s->requests--;
                s->awaiting_request = true;
                s->update_sent_us = now;
                portEXIT_CRITICAL(&s->mux);
            }
        }
        if (!ok) {
            // The server task notices the shut-down socket and cleans up
            ESP_LOGW(TAG, "send failed (errno %d), dropping the viewer", errno);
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
    s->requests = 0;
    bool enter_down = release_inputs_locked(s);
    portEXIT_CRITICAL(&s->mux);
    if (enter_down) {
        queue_key(s, BB9780_KEY_ENTER, false);
    }
    s->rxlen = 0;
    s->skip_left = 0;
    s->enc_left = 0;
    ESP_LOGI(TAG, "viewer disconnected");
    if (s->cfg.on_connection) {
        s->cfg.on_connection(&s->base, false, s->cfg.user_ctx);
    }
}

// RFB 3.8 failure: u32 1, then the reason
static void send_failure(int fd, const char *reason)
{
    uint8_t b[8];
    size_t n = strlen(reason);
    put_u32(b, 1);
    put_u32(b + 4, (uint32_t)n);
    send_all(fd, b, sizeof b);
    send_all(fd, (const uint8_t *)reason, n);
}

// The VNC handshake up to ServerInit, on the server task (sends and receives
// time out after 3 s). Returns false, with the reason logged, if the viewer
// can't be used.
static bool handshake(bb9780_io_t *s, int fd, const char *addr, int *minor_out)
{
    static const char version[] = "RFB 003.008\n";
    uint8_t v[12];
    if (!send_all(fd, (const uint8_t *)version, 12) || !recv_all(fd, v, sizeof v) ||
        memcmp(v, "RFB ", 4) != 0) {
        ESP_LOGW(TAG, "%s: not a VNC viewer", addr);
        return false;
    }
    int major = (v[4] - '0') * 100 + (v[5] - '0') * 10 + (v[6] - '0');
    int minor = (v[8] - '0') * 100 + (v[9] - '0') * 10 + (v[10] - '0');
    // 3.8 and later speak 3.8; 3.7 is 3.7; anything older is treated as 3.3
    minor = (major > 3 || minor >= 8) ? 8 : (minor == 7 ? 7 : 3);
    *minor_out = minor;

    // Security: a VNC password if one is set, else none
    bool auth = s->cfg.password && s->cfg.password[0];
    uint8_t type = auth ? RFB_SEC_VNC : RFB_SEC_NONE;
    if (minor >= 7) {
        uint8_t offer[2] = {1, type}, chosen;
        if (!send_all(fd, offer, sizeof offer) || !recv_all(fd, &chosen, 1)) {
            return false;
        }
        if (chosen != type) {
            ESP_LOGW(TAG, "%s: asked for security type %u", addr, chosen);
            if (minor == 8) {
                send_failure(fd, "unsupported security type");
            }
            return false;
        }
    }
    else {
        uint8_t t[4];
        put_u32(t, type);
        if (!send_all(fd, t, sizeof t)) {
            return false;
        }
    }
    if (auth) {
        uint8_t challenge[16], answer[16], expected[16];
        esp_fill_random(challenge, sizeof challenge);
        if (!send_all(fd, challenge, sizeof challenge) || !recv_all(fd, answer, sizeof answer)) {
            return false;
        }
        bb9780_vnc_auth_response(s->cfg.password, challenge, expected);
        uint8_t diff = 0;
        for (int i = 0; i < 16; i++) {
            diff |= answer[i] ^ expected[i];
        }
        if (diff) {
            ESP_LOGW(TAG, "%s: wrong VNC password", addr);
            vTaskDelay(pdMS_TO_TICKS(AUTH_FAIL_DELAY_MS));
            if (minor == 8) {
                send_failure(fd, "wrong password");
            }
            else {
                uint8_t fail[4];
                put_u32(fail, 1);
                send_all(fd, fail, sizeof fail);
            }
            return false;
        }
    }
    // SecurityResult: always in 3.8, after a password before that
    if (minor == 8 || auth) {
        uint8_t ok[4] = {0};
        if (!send_all(fd, ok, sizeof ok)) {
            return false;
        }
    }

    // ClientInit (the shared flag doesn't matter: one viewer at a time, the newest wins), ServerInit
    uint8_t shared;
    const char *name = s->cfg.name ? s->cfg.name : "BB9780 LVGL";
    size_t name_len = strlen(name);
    uint8_t init[24];
    put_u16(init, s->cfg.width);
    put_u16(init + 2, s->cfg.height);
    memcpy(init + 4, bb9780_native_pixfmt, 16);
    put_u32(init + 20, (uint32_t)name_len);
    return recv_all(fd, &shared, 1) && send_all(fd, init, sizeof init) &&
           send_all(fd, (const uint8_t *)name, name_len);
}

// Runs the handshake on a new connection and makes it the active viewer
static void start_session(bb9780_io_t *s, int fd, const char *addr)
{
    int minor;
    if (!handshake(s, fd, addr, &minor)) {
        close(fd);
        return;
    }

    // Only one viewer at a time: the newest wins (an old link may be half-dead)
    drop_client(s);

    bb9780_pixfmt_t native;
    bb9780_pixfmt_parse(bb9780_native_pixfmt, &native);
    xSemaphoreTake(s->send_lock, portMAX_DELAY);
    s->client_fd = fd;
    s->batch_len = 0;
    s->caps = (client_caps_t){.pf = native}; // until SetPixelFormat and SetEncodings: raw, native format
    portENTER_CRITICAL(&s->mux);
    s->caps_next = s->caps;
    s->caps_changed = false;
    s->requests = 0;
    s->awaiting_request = false;
    portEXIT_CRITICAL(&s->mux);
    s->pong_pending = false;
    s->last_ping_us = 0;

    // The viewer starts blank: everything goes out with the first update
    xSemaphoreTake(s->fb_lock, portMAX_DELAY);
    s->state_changed = true;
    mark_all_dirty(s);
    xSemaphoreGive(s->fb_lock);
    portENTER_CRITICAL(&s->mux);
    s->nav_mode_changed = true;
    portEXIT_CRITICAL(&s->mux);
    xSemaphoreGive(s->send_lock);

    s->last_rx_us = esp_timer_get_time();
    portENTER_CRITICAL(&s->mux);
    s->stats.connected = true;
    s->stats.connections++;
    portEXIT_CRITICAL(&s->mux);
    ESP_LOGI(TAG, "viewer %s connected (RFB 3.%d%s)", addr, minor,
             s->cfg.password && s->cfg.password[0] ? ", password" : "");
    if (s->cfg.on_connection) {
        s->cfg.on_connection(&s->base, true, s->cfg.user_ctx);
    }
}

// Remembers one SetEncodings entry
static void note_encoding(client_caps_t *c, int32_t enc)
{
    switch (enc) {
    case BB9780_RFB_ENC_PACK:
        c->pack = true;
        break;
    case RFB_ENC_HEXTILE:
        c->hextile = true;
        break;
    case RFB_ENC_COPYRECT:
        c->copyrect = true;
        break;
    case BB9780_RFB_PSEUDO_EXT:
        c->ext = true;
        break;
    default:
        break; // others are ours to ignore
    }
}

// The whole SetEncodings list is in: the sender uses it from its next round
static void encodings_done(bb9780_io_t *s)
{
    portENTER_CRITICAL(&s->mux);
    s->caps_next.pack = s->enc_build.pack;
    s->caps_next.hextile = s->enc_build.hextile;
    s->caps_next.copyrect = s->enc_build.copyrect;
    s->caps_next.ext = s->enc_build.ext;
    s->caps_changed = true;
    portEXIT_CRITICAL(&s->mux);
    xTaskNotifyGive(s->sender_task);
}

// A BB9780 extension message from the phone
static void handle_ext(bb9780_io_t *s, uint8_t kind, const uint8_t *p, size_t len)
{
    switch (kind) {
    case BB9780_EXT_NAV:
        if (len >= 5) {
            add_nav(s, (int16_t)(p[0] << 8 | p[1]), (int16_t)(p[2] << 8 | p[3]), p[4] & BB9780_NAV_PRESSED);
        }
        break;
    case BB9780_EXT_PING:
        if (len >= 4) {
            s->pong_token = get_u32(p);
            s->pong_pending = true;
            xTaskNotifyGive(s->sender_task);
        }
        break;
    case BB9780_EXT_PONG:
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
        break; // unknown kinds are skipped, for newer phone apps
    }
}

// Size of the message starting at p, or 0 if more bytes are needed to know,
// or SIZE_MAX for a message type we don't know (it can't be skipped)
static size_t message_size(const uint8_t *p, size_t avail)
{
    switch (p[0]) {
    case RFB_SET_PIXEL_FORMAT:
        return 20;
    case RFB_SET_ENCODINGS:
        return 4; // the entries follow, read as they come
    case RFB_UPDATE_REQUEST:
        return 10;
    case RFB_KEY_EVENT:
        return 8;
    case RFB_POINTER_EVENT:
        return 6;
    case RFB_CUT_TEXT:
        return 8; // the text follows, skipped
    case BB9780_RFB_MSG: {
        if (avail < 4) {
            return 0;
        }
        size_t len = (size_t)(p[2] << 8 | p[3]);
        return len <= MAX_EXT_PAYLOAD ? 4 + len : 4; // longer ones: the payload is skipped
    }
    default:
        return SIZE_MAX;
    }
}

// Handles one complete message; false if the viewer was dropped
static bool handle_msg(bb9780_io_t *s, const uint8_t *p, size_t len)
{
    switch (p[0]) {
    case RFB_SET_PIXEL_FORMAT: {
        bb9780_pixfmt_t pf;
        if (!bb9780_pixfmt_parse(p + 4, &pf)) {
            ESP_LOGW(TAG, "viewer wants a colour map or %u bpp, which aren't supported", p[4]);
            drop_client(s);
            return false;
        }
        portENTER_CRITICAL(&s->mux);
        s->caps_next.pf = pf;
        s->caps_changed = true;
        portEXIT_CRITICAL(&s->mux);
        xTaskNotifyGive(s->sender_task);
        break;
    }
    case RFB_SET_ENCODINGS:
        s->enc_build = (client_caps_t){0};
        s->enc_left = (uint32_t)(p[2] << 8 | p[3]);
        if (s->enc_left == 0) {
            encodings_done(s);
        }
        break;
    case RFB_UPDATE_REQUEST: {
        // Not incremental: the viewer wants everything, changed or not
        if (!p[1]) {
            xSemaphoreTake(s->fb_lock, portMAX_DELAY);
            mark_all_dirty(s);
            xSemaphoreGive(s->fb_lock);
        }
        int64_t now = esp_timer_get_time();
        portENTER_CRITICAL(&s->mux);
        s->requests = MIN(s->requests + 1, MAX_REQUESTS);
        if (s->awaiting_request) {
            s->awaiting_request = false;
            s->stats.frame_ms = (uint32_t)((now - s->update_sent_us) / 1000);
        }
        portEXIT_CRITICAL(&s->mux);
        xTaskNotifyGive(s->sender_task);
        break;
    }
    case RFB_KEY_EVENT: {
        uint32_t key = bb9780_keysym_to_key(get_u32(p + 4));
        if (key) {
            queue_key(s, key, p[1] != 0);
        }
        break;
    }
    case RFB_POINTER_EVENT:
        set_pointer(s, (uint16_t)(p[2] << 8 | p[3]), (uint16_t)(p[4] << 8 | p[5]), p[1] & 1); // left button = touch
        break;
    case RFB_CUT_TEXT:
        s->skip_left = get_u32(p + 4); // the viewer's clipboard: not used
        break;
    case BB9780_RFB_MSG: {
        size_t n = (size_t)(p[2] << 8 | p[3]);
        if (len == 4 && n > 0) {
            s->skip_left = (uint32_t)n;
        }
        else {
            handle_ext(s, p[1], p + 4, n);
        }
        break;
    }
    default:
        break;
    }
    return true;
}

// Reads what the viewer sent and handles every complete message
static void read_client(bb9780_io_t *s)
{
    ssize_t got = recv(s->client_fd, s->rxbuf + s->rxlen, sizeof s->rxbuf - s->rxlen, 0);
    if (got <= 0) {
        drop_client(s);
        return;
    }
    s->rxlen += (size_t)got;
    s->last_rx_us = esp_timer_get_time();

    size_t off = 0;
    while (off < s->rxlen) {
        const uint8_t *p = s->rxbuf + off;
        size_t avail = s->rxlen - off;
        if (s->skip_left > 0) {
            size_t k = MIN(avail, (size_t)s->skip_left);
            off += k;
            s->skip_left -= (uint32_t)k;
            continue;
        }
        if (s->enc_left > 0) {
            // SetEncodings entries: as many as have arrived
            size_t k = MIN(avail / 4, (size_t)s->enc_left);
            if (k == 0) {
                break;
            }
            for (size_t i = 0; i < k; i++) {
                note_encoding(&s->enc_build, (int32_t)get_u32(p + 4 * i));
            }
            off += 4 * k;
            s->enc_left -= (uint32_t)k;
            if (s->enc_left == 0) {
                encodings_done(s);
            }
            continue;
        }
        size_t need = message_size(p, avail);
        if (need == SIZE_MAX) {
            ESP_LOGW(TAG, "unknown message type %u from the viewer, dropping it", p[0]);
            drop_client(s);
            return;
        }
        if (need == 0 || avail < need) {
            break;
        }
        if (!handle_msg(s, p, need)) {
            return;
        }
        off += need;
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
#ifdef TCP_KEEPIDLE
    // Plain viewers send nothing while idle: TCP keepalive finds one that vanished in ~16 s
    int idle = 10, interval = 2, count = 3;
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof idle);
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &interval, sizeof interval);
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &count, sizeof count);
#endif
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv); // a stalled viewer fails sends
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv); // bounds the handshake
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
        // The phone answers pings every 2 s, so silence means it went out of range (no FIN).
        // Plain viewers are quiet when idle; TCP keepalive covers them.
        portENTER_CRITICAL(&s->mux);
        bool pings = s->caps_next.ext;
        portEXIT_CRITICAL(&s->mux);
        if (s->client_fd >= 0 && pings && esp_timer_get_time() - s->last_rx_us > RX_TIMEOUT_US) {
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
    free(s->upd_dirty);
    free(s->boxes);
    heap_caps_free(s->txbuf);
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


// Internal RAM if there is room, else PSRAM
static void *alloc_fast(size_t size)
{
    void *p = heap_caps_malloc(size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    return p ? p : heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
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
    s->max_boxes = s->cols * s->rows; // at most one per cell
    // One strip: STRIP_BYTES of raw pixels, plus pack's length or one byte per
    // Hextile tile (a strip is at most a cell row, so two tile rows, high)
    s->txcap = RECT_HEADER + 4 + STRIP_BYTES + (size_t)(config->width / 16 + 1) * 2;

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
    s->upd_dirty = calloc(s->rows, sizeof(uint32_t));
    s->boxes = calloc(s->max_boxes, sizeof(bb9780_box_t));
    s->txbuf = alloc_fast(s->txcap);
    s->batch = heap_caps_malloc(BATCH_CAP, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    // Encoder scratch in fast internal RAM; the move search's hash tables are fine in PSRAM
    s->pack_work = heap_caps_malloc(sizeof(bb9780_pack_work_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    s->pack_px = heap_caps_malloc(STRIP_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); // pack is 16-bit only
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
    if (!s->dirty || !s->upd_dirty || !s->boxes || !s->txbuf || !s->batch || !s->pack_work || !s->pack_px || !s->move_work ||
        !s->fb_lock || !s->send_lock || !s->exited || !s->keys) {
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

    ESP_LOGI(TAG, "VNC server on port %u%s, framebuffer %ux%u in %s", config->port,
             config->password && config->password[0] ? " (password)" : " (no password)", config->width,
             config->height, esp_ptr_external_ram(s->fb) ? "PSRAM" : "internal RAM");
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


// Sends an extension message from an application task: only the phone app understands them
static esp_err_t send_app_ext(esp_lcd_panel_io_handle_t io, uint8_t kind, const uint8_t *p, size_t len)
{
    bb9780_io_t *s = bb9780_io_from_handle(io);
    ESP_RETURN_ON_FALSE(s, ESP_ERR_INVALID_ARG, TAG, "invalid argument");
    if (xSemaphoreTake(s->send_lock, pdMS_TO_TICKS(1000)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (s->client_fd >= 0) {
        err = !s->caps.ext ? ESP_ERR_NOT_SUPPORTED : (send_ext(s, kind, p, len) ? ESP_OK : ESP_FAIL);
    }
    xSemaphoreGive(s->send_lock);
    return err;
}

esp_err_t esp_lcd_bb9780_vibrate(esp_lcd_panel_io_handle_t io, uint16_t ms)
{
    uint8_t p[2];
    put_u16(p, ms);
    return send_app_ext(io, BB9780_EXT_VIBRATE, p, sizeof p);
}

esp_err_t esp_lcd_bb9780_tone(esp_lcd_panel_io_handle_t io, uint16_t hz, uint16_t ms, uint8_t volume)
{
    uint8_t p[5];
    put_u16(p, hz);
    put_u16(p + 2, ms);
    p[4] = MIN(volume, 100);
    return send_app_ext(io, BB9780_EXT_TONE, p, sizeof p);
}
