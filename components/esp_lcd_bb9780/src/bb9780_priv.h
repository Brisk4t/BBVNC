// Internal interface between the BB9780 panel IO, panel and touch drivers
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_lcd_panel_io.h"

// MIPI DCS commands understood by the emulated controller
#define BB9780_CMD_SWRESET 0x01
#define BB9780_CMD_SLPIN 0x10
#define BB9780_CMD_SLPOUT 0x11
#define BB9780_CMD_INVOFF 0x20
#define BB9780_CMD_INVON 0x21
#define BB9780_CMD_DISPOFF 0x28
#define BB9780_CMD_DISPON 0x29
#define BB9780_CMD_CASET 0x2A
#define BB9780_CMD_RASET 0x2B
#define BB9780_CMD_RAMWR 0x2C
#define BB9780_CMD_MADCTL 0x36
#define BB9780_CMD_COLMOD 0x3A
#define BB9780_CMD_RAMWRC 0x3C
#define BB9780_CMD_RDDID 0x04
// Private: interface control, 1 byte; bit 0 set = colour data is big-endian
#define BB9780_CMD_IFCTL 0xB0

#define BB9780_MADCTL_MY 0x80  // mirror rows
#define BB9780_MADCTL_MX 0x40  // mirror columns
#define BB9780_MADCTL_MV 0x20  // exchange rows and columns
#define BB9780_MADCTL_BGR 0x08 // swap red and blue

typedef struct bb9780_io bb9780_io_t;

// Returns the driver state behind an IO handle, or NULL if it is not a BB9780 IO
bb9780_io_t *bb9780_io_from_handle(esp_lcd_panel_io_handle_t io);

// Current cursor position, and whether it is pressed or was pressed since the
// last call (so a short click between two polls is not lost)
bool bb9780_io_read_pointer(bb9780_io_t *s, uint16_t *x, uint16_t *y);
