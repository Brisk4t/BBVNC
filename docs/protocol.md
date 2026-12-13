# BB9780 wire protocol (version 4)

One TCP connection. The ESP32 listens (default port 7070), the phone connects.
Constants live in `components/esp_lcd_bb9780/include/bb9780_protocol.h` and
`phone/src/com/brisk4t/bbdisplay/Proto.java`; keep them in step.

## Framing

```
u8  type
u24 payload length, big-endian
... payload
```

All integers are big-endian. Unknown message types are skipped by both sides,
so newer firmware or phone apps can add messages.

## Phone → ESP32

| Type | Name    | Payload                                                       |
|------|---------|---------------------------------------------------------------|
| 0x01 | HELLO   | u8 version, u16 screen_w, u16 screen_h, u8 flags              |
| 0x02 | POINTER | u16 x, u16 y, u8 pressed (framebuffer coordinates)            |
| 0x03 | KEY     | u32 code, u8 pressed                                          |
| 0x04 | PING    | u32 token                                                     |
| 0x05 | PONG    | u32 token (answer to the ESP32's PING)                        |
| 0x06 | NAV     | s16 dx, s16 dy, u8 flags: bit 0 = trackpad pressed            |
| 0x07 | ACK     | u32 seq: the frame ending in that SYNC is on screen           |
| 0x08 | KEEPALIVE | (empty) ignored; sent only by phone app 0.3.0–0.3.3         |
| 0x09 | SPEEDTEST | u32 bytes: link speed test, answered with that much FILL    |

HELLO flag bit 0: the phone wants pixels most-significant byte first. The
phone works out what its `Bitmap.setRGB565` expects at startup, so tiles go
into the bitmap without per-pixel work in Java. Bit 1: the phone ACKs every
SYNC (see *Flow control*). Bit 2: the phone handles MOVE (see *Moves*).
Bit 3: the phone decodes encoding 2 (pack). The ESP32 only uses what the
phone announces, so older phone apps keep working.

KEY codes are Unicode code points, except the control keys, which use LVGL's
`LV_KEY_*` values: UP 17, DOWN 18, RIGHT 19, LEFT 20, ESC 27 (the Back key),
DEL 127, BACKSPACE 8, ENTER 10, NEXT 9 (Tab), PREV 11, HOME 2, END 3. Each
key is sent as a press and then a release.

## ESP32 → phone

| Type | Name    | Payload                                                       |
|------|---------|---------------------------------------------------------------|
| 0x81 | WELCOME | u8 version, u16 fb_w, u16 fb_h                                |
| 0x82 | TILE    | u16 x, u16 y, u16 w, u16 h, u8 encoding, pixel data           |
| 0x83 | STATE   | u8 flags: bit 0 = display on                                  |
| 0x84 | SYNC    | u32 seq: the tiles so far form a consistent picture: repaint  |
| 0x85 | VIBRATE | u16 ms                                                        |
| 0x86 | TONE    | u16 hz, u16 ms, u8 volume 0–100                               |
| 0x87 | NAV_MODE| u8 mode: 0 = pointer, 1 = encoder                             |
| 0x88 | FILL    | filler bytes for SPEEDTEST, discarded                         |
| 0x89 | MOVE    | u16 sx, u16 sy, u16 w, u16 h, u16 dx, u16 dy                  |
| 0x04 | PING    | u32 token                                                     |
| 0x05 | PONG    | u32 token                                                     |

## Trackpad modes

The ESP32 decides how the trackpad navigates and tells the phone with
NAV_MODE (sent after WELCOME and on every change):

- **Pointer (0):** the phone draws a cursor locally, so it moves without a
  network round trip, and sends POINTER with its position and the click state.
- **Encoder (1):** no cursor. The phone uses its own trackpad filter, the one
  its menus use, and sends NAV with the raw movement in trackpad units and the
  click state. The ESP32 turns dx + dy into encoder steps (right/down = next).

Alt + trackpad sends arrow KEYs in both modes. The ESP32 ignores NAV that
arrives in pointer mode, and a switch releases any held touch or button.
Version 1 phone apps ignore NAV_MODE and stay in pointer mode; a phone app
resets to pointer on WELCOME, so version 1 firmware still works with it.

## Flow control

A phone that sets HELLO bit 1 answers every SYNC with an ACK carrying its
sequence number. The ESP32 then keeps at most 32 KiB (and 8 frames)
unacknowledged, about 90 ms at the 9780's ~350 KiB/s: while the phone is
behind, LVGL's changes collect in the dirty map and go out merged as one
frame once an ACK arrives. Without this, a slow phone let up
to a TCP send buffer (64 KiB, about a second on this link) of old frames
queue up ahead of every new one. If no ACK comes for 2 s the ESP32 sends
anyway. Version 1–2 phones read SYNC's payload as padding and never ACK;
version 1–2 firmware sends an empty SYNC, which a version 3 phone doesn't ACK.

## Keep-awake

When idle, the phone's Wi-Fi sleeps between the access point's beacons
(100 ms) and fetches buffered packets when it wakes: idle round trips of
~50 ms, and far worse under load, when the access point's power-save buffer
overflows. Phones stay awake for a while after transmitting, so the phone app
keeps pinging (menu toggle, on by default): it sends the next PING 20 ms after
the previous PONG arrives. With only one ping out at a time, a slow uplink
can't fill the send buffer. Phone apps 0.3.0–0.3.3 sent KEEPALIVE every
20 ms instead. When the phone's uplink fell behind, those piled up and
delayed ACKs and PONGs by tens of seconds.

A PING's token is the sender's clock in milliseconds. The round trip is the
time now minus the PONG's token, so a late PONG still gives a result.

## Session

1. The phone connects and sends HELLO.
2. The ESP32 answers WELCOME, STATE and NAV_MODE, then sends the whole
   framebuffer as TILEs followed by SYNC.
3. From then on the ESP32 sends changed areas as TILEs, then SYNC, whenever
   LVGL draws. The phone sends POINTER or NAV, and KEY, as the user acts.
4. The ESP32 PINGs every 2 s, and the phone at least that often (see
   Keep-awake). The other side answers PONG with the same token. A side
   that hears nothing for 8 s drops the link. The phone then reconnects
   every 2 s.

A new connection replaces the current one (only one phone at a time).

## Tiles

The ESP32 tracks changes in 32×24-pixel cells. Each run of changed cells in a
row of cells becomes one tile, so a tile is at most 480×24 pixels on the
9780. Pixels are RGB565 in the byte order the phone asked for.

Encodings:

- **0, raw:** w×h pixels, row by row.
- **1, RLE:** PackBits on 16-bit pixels, over the pixels in row order (runs
  may cross rows). Control byte `c`:
  - `c < 128`: `c + 1` literal pixels follow;
  - `c >= 128`: one pixel follows, repeated `c - 126` times (2–129).
- **2, pack:** `u8 P`, then `P` palette colours (2 bytes each). With `P = 0`
  pixels are 2 bytes; otherwise each pixel is a 1-byte palette index. Then
  operations over the pixels in row order, each a control byte `c`:
  `op = c >> 6`, length `n = (c & 63) + 1`, or if `c & 63 == 63`,
  `n = 64 +` the u16 that follows.
  - op 0: `n` literal pixels follow;
  - op 1: one pixel follows, repeated `n` times;
  - op 2: `n` pixels copied from one row up (the tile's width back);
  - op 3: reserved.

The ESP32 uses pack if the phone set HELLO bit 3, else RLE, and raw when
the encoding would be larger. A flat 480×24 band (11,520 pixels) is 7 bytes
packed, 270 as RLE, 23,040 raw. Pack is about 1.3–1.9× smaller than RLE on
UI content: antialiased text has few colours, so its literal pixels halve.
The ops are long and each is one `System.arraycopy` on the phone, except
palette literals, which are a short loop per pixel.

## Moves

When a list scrolls or a tabview slides, most of the new picture is already
on the phone, a few pixels away. Before sending a frame's tiles, the ESP32
searches the changed area for content that moved straight up, down, left or
right:

1. Both its copy of the phone's picture and the new one are summarised as
   hashes of 32-pixel pieces of rows (for vertical moves) and of columns
   (for horizontal ones).
2. Each changed piece whose new hash appears exactly once among the old
   pieces of its column (or row) votes for that shift. Flat pieces match
   everywhere and so never vote.
3. The winning shift's region is grown to the exact pixels that match, and
   kept if it fixes at least 256 pixels net, and an eighth of its area.

Then it sends MOVE: copy `w`×`h` pixels from (`sx`, `sy`) to (`dx`, `dy`) on
the phone (source and destination may overlap). It applies the same copy to
its own copy of the phone's picture, so the tiles that follow carry only the
newly uncovered strip and whatever else changed. A scroll by a few pixels
costs a 16-byte MOVE plus a strip of tiles, instead of the whole list.
