// BB9780 panel driver: a MIPI-DCS style driver (like esp_lcd's ST7789) that
// talks to the emulated controller in the BB9780 panel IO.
#include <stdlib.h>

#include "esp_check.h"
#include "esp_lcd_panel_interface.h"
#include "esp_lcd_panel_io.h"

#include "bb9780_priv.h"
#include "esp_lcd_bb9780.h"

static const char *TAG = "bb9780_panel";

typedef struct {
    esp_lcd_panel_t base;
    esp_lcd_panel_io_handle_t io;
    int x_gap, y_gap;
    uint8_t madctl;
    bool big_endian;
} bb9780_panel_t;

static esp_err_t tx_cmd(bb9780_panel_t *p, int cmd, const void *param, size_t size)
{
    return esp_lcd_panel_io_tx_param(p->io, cmd, param, size);
}

static esp_err_t send_madctl(bb9780_panel_t *p)
{
    return tx_cmd(p, BB9780_CMD_MADCTL, &p->madctl, 1);
}

static esp_err_t panel_reset(esp_lcd_panel_t *panel)
{
    bb9780_panel_t *p = __containerof(panel, bb9780_panel_t, base);
    return tx_cmd(p, BB9780_CMD_SWRESET, NULL, 0);
}

static esp_err_t panel_init(esp_lcd_panel_t *panel)
{
    bb9780_panel_t *p = __containerof(panel, bb9780_panel_t, base);
    uint8_t colmod = 0x55; // 16 bits per pixel
    uint8_t ifctl = p->big_endian ? 1 : 0;
    ESP_RETURN_ON_ERROR(tx_cmd(p, BB9780_CMD_SLPOUT, NULL, 0), TAG, "SLPOUT failed");
    ESP_RETURN_ON_ERROR(send_madctl(p), TAG, "MADCTL failed");
    ESP_RETURN_ON_ERROR(tx_cmd(p, BB9780_CMD_COLMOD, &colmod, 1), TAG, "COLMOD failed");
    return tx_cmd(p, BB9780_CMD_IFCTL, &ifctl, 1);
}

// end coordinates are exclusive, as in the esp_lcd API
static esp_err_t panel_draw_bitmap(esp_lcd_panel_t *panel, int x_start, int y_start, int x_end, int y_end,
                                   const void *color_data)
{
    bb9780_panel_t *p = __containerof(panel, bb9780_panel_t, base);
    ESP_RETURN_ON_FALSE(x_start < x_end && y_start < y_end, ESP_ERR_INVALID_ARG, TAG, "empty area");
    x_start += p->x_gap;
    x_end += p->x_gap;
    y_start += p->y_gap;
    y_end += p->y_gap;

    uint8_t caset[4] = {x_start >> 8, x_start & 0xFF, (x_end - 1) >> 8, (x_end - 1) & 0xFF};
    uint8_t raset[4] = {y_start >> 8, y_start & 0xFF, (y_end - 1) >> 8, (y_end - 1) & 0xFF};
    ESP_RETURN_ON_ERROR(tx_cmd(p, BB9780_CMD_CASET, caset, 4), TAG, "CASET failed");
    ESP_RETURN_ON_ERROR(tx_cmd(p, BB9780_CMD_RASET, raset, 4), TAG, "RASET failed");
    size_t len = (size_t)(x_end - x_start) * (y_end - y_start) * 2;
    return esp_lcd_panel_io_tx_color(p->io, BB9780_CMD_RAMWR, color_data, len);
}

static esp_err_t panel_invert_color(esp_lcd_panel_t *panel, bool invert)
{
    bb9780_panel_t *p = __containerof(panel, bb9780_panel_t, base);
    return tx_cmd(p, invert ? BB9780_CMD_INVON : BB9780_CMD_INVOFF, NULL, 0);
}

static esp_err_t panel_mirror(esp_lcd_panel_t *panel, bool mirror_x, bool mirror_y)
{
    bb9780_panel_t *p = __containerof(panel, bb9780_panel_t, base);
    p->madctl &= ~(BB9780_MADCTL_MX | BB9780_MADCTL_MY);
    p->madctl |= (mirror_x ? BB9780_MADCTL_MX : 0) | (mirror_y ? BB9780_MADCTL_MY : 0);
    return send_madctl(p);
}

static esp_err_t panel_swap_xy(esp_lcd_panel_t *panel, bool swap)
{
    bb9780_panel_t *p = __containerof(panel, bb9780_panel_t, base);
    p->madctl = swap ? (p->madctl | BB9780_MADCTL_MV) : (p->madctl & ~BB9780_MADCTL_MV);
    return send_madctl(p);
}

static esp_err_t panel_set_gap(esp_lcd_panel_t *panel, int x_gap, int y_gap)
{
    bb9780_panel_t *p = __containerof(panel, bb9780_panel_t, base);
    p->x_gap = x_gap;
    p->y_gap = y_gap;
    return ESP_OK;
}

static esp_err_t panel_disp_on_off(esp_lcd_panel_t *panel, bool on)
{
    bb9780_panel_t *p = __containerof(panel, bb9780_panel_t, base);
    return tx_cmd(p, on ? BB9780_CMD_DISPON : BB9780_CMD_DISPOFF, NULL, 0);
}

static esp_err_t panel_disp_sleep(esp_lcd_panel_t *panel, bool sleep)
{
    bb9780_panel_t *p = __containerof(panel, bb9780_panel_t, base);
    return tx_cmd(p, sleep ? BB9780_CMD_SLPIN : BB9780_CMD_SLPOUT, NULL, 0);
}

static esp_err_t panel_del(esp_lcd_panel_t *panel)
{
    free(__containerof(panel, bb9780_panel_t, base));
    return ESP_OK;
}

esp_err_t esp_lcd_new_panel_bb9780(esp_lcd_panel_io_handle_t io, const esp_lcd_panel_dev_config_t *config,
                                   esp_lcd_panel_handle_t *ret_panel)
{
    ESP_RETURN_ON_FALSE(io && config && ret_panel, ESP_ERR_INVALID_ARG, TAG, "invalid argument");
    ESP_RETURN_ON_FALSE(bb9780_io_from_handle(io), ESP_ERR_INVALID_ARG, TAG, "io is not a BB9780 panel IO");
    ESP_RETURN_ON_FALSE(config->bits_per_pixel == 16, ESP_ERR_NOT_SUPPORTED, TAG, "only 16 bpp (RGB565) is supported");

    bb9780_panel_t *p = calloc(1, sizeof *p);
    ESP_RETURN_ON_FALSE(p, ESP_ERR_NO_MEM, TAG, "no memory");
    p->io = io;
    p->madctl = (config->rgb_ele_order == LCD_RGB_ELEMENT_ORDER_BGR) ? BB9780_MADCTL_BGR : 0;
    p->big_endian = (config->data_endian == LCD_RGB_DATA_ENDIAN_BIG);

    p->base.reset = panel_reset;
    p->base.init = panel_init;
    p->base.del = panel_del;
    p->base.draw_bitmap = panel_draw_bitmap;
    p->base.invert_color = panel_invert_color;
    p->base.mirror = panel_mirror;
    p->base.swap_xy = panel_swap_xy;
    p->base.set_gap = panel_set_gap;
    p->base.disp_on_off = panel_disp_on_off;
    p->base.disp_sleep = panel_disp_sleep;

    // Byte order matters from the first draw, even if the app skips init()
    uint8_t ifctl = p->big_endian ? 1 : 0;
    esp_err_t err = tx_cmd(p, BB9780_CMD_IFCTL, &ifctl, 1);
    if (err != ESP_OK) {
        free(p);
        return err;
    }
    *ret_panel = &p->base;
    return ESP_OK;
}
