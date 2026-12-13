# BB9780 protocol: VNC plus extensions

The ESP32 is a VNC server (RFB 3.3, 3.7 and 3.8, [RFC 6143](https://www.rfc-editor.org/rfc/rfc6143)),
port 5900 by default. Any VNC viewer can connect; the BBDisplay phone app is
one. On top of standard VNC, the phone asks for a few private extensions,
negotiated the usual way: the viewer lists a private encoding or
pseudo-encoding in SetEncodings, and the server uses it only then. Plain
viewers never see them.

Constants live in `components/esp_lcd_bb9780/include/bb9780_protocol.h`
and `phone/src/com/brisk4t/bbdisplay/Rfb.java`; keep them in step.

## What the ESP32 does with standard VNC

- **Security:** VNC password (type 2) if `config.password` is set, else None
  (type 1). After a wrong password it waits 1 s before answering.
- **Pixel formats:** any true-colour format of 8, 16 or 32 bits per pixel,
  either byte order. Its own (ServerInit) is little-endian RGB565. Colour
  maps are refused.
- **Encodings:** Raw, Hextile and CopyRect (for scrolled content, see
  Moves). Viewers that list Hextile get it; the phone gets pack instead.
- **Updates:** only in answer to a FramebufferUpdateRequest, and only once
  something changed, so a slow viewer gets fewer, merged updates rather than
  a queue. The ESP32 remembers up to 4 requests; the phone keeps 2
  outstanding, so the next update can start while it draws one. A
  non-incremental request resends everything.
- **Input:** PointerEvent's left button is the touch, at the pointer's
  position. KeyEvent keysyms become the app's key codes (`BB9780_KEY_*`
  for arrows, Enter, Esc, Tab, Backspace, Delete, Home, End; Unicode for
  characters); others, like Shift or F-keys, are dropped. Other buttons and
  the clipboard are ignored.
- **Sessions:** one viewer at a time; a new one replaces the old. The
  ClientInit shared flag is ignored.

## Extensions (the phone app)

### Pack encoding (`0x42423901`)

A rectangle's data: `u32 length`, then a pack stream of that many bytes. The
ESP32 uses it only for viewers that list it and asked for an RGB565 pixel
format (either byte order), and sends Raw when pack wouldn't be smaller.

`u8 P`, then `P` palette colours (2 bytes each). With `P = 0`
  pixels are 2 bytes; otherwise each pixel is a 1-byte palette index. Then
  operations over the pixels in row order, each a control byte `c`:
  `op = c >> 6`, length `n = (c & 63) + 1`, or if `c & 63 == 63`,
  `n = 64 +` the u16 that follows.
  - op 0: `n` literal pixels follow;
  - op 1: one pixel follows, repeated `n` times;
  - op 2: `n` pixels copied from one row up (the rectangle's width back);
  - op 3: reserved.

A flat 480×24 band (11,520 pixels) packs into 7 bytes, against 23,040 raw.
On UI content pack is about 1.3–1.9× smaller than PackBits RLE: antialiased
text has few colours, so its literal pixels halve. The ops are long and each
is one `System.arraycopy` on the phone, except palette literals, which are a
short loop per pixel.

### BB9780 messages (pseudo-encoding `0x42423900`)

Once the viewer lists the pseudo-encoding, both sides may send message type
`0xBB`:

```
u8  0xBB
u8  kind
u16 payload length
... payload
```

Unknown kinds are skipped. Kinds:

| Kind | Direction | Payload |
|---|---|---|
| 1 NAV_MODE | ESP32 → phone | `u8` mode: 0 pointer, 1 encoder |
| 2 VIBRATE | ESP32 → phone | `u16` ms |
| 3 TONE | ESP32 → phone | `u16` Hz, `u16` ms, `u8` volume 0–100 |
| 4 STATE | ESP32 → phone | `u8` flags: bit 0 display on |
| 5 PING | either | `u32` token; answered by PONG with the same token |
| 6 PONG | either | `u32` token |
| 7 NAV | phone → ESP32 | `s16` dx, `s16` dy, `u8` flags (bit 0 pressed): raw trackpad units |

The ESP32 sends STATE and NAV_MODE as soon as it learns the viewer
understands them, and again on every change. It pings every 2 s; a phone
that sends nothing for 8 s is dropped (plain viewers are quiet when idle, so
for them TCP keepalive finds a vanished link instead, in about 16 s). A
PING's token is the sender's clock in milliseconds, so the round trip is the
time now minus the PONG's token, even for a late PONG.

## Trackpad modes

The ESP32 decides how the trackpad navigates and tells the phone with
NAV_MODE:

- **Pointer (0):** the phone draws a cursor locally, so it moves without a
  network round trip, and sends PointerEvents with its position and the
  click as the left button.
- **Encoder (1):** no cursor. The phone uses its own trackpad filter, the one
  its menus use, and sends NAV with the raw movement in trackpad units and the
  click state. The ESP32 turns it into encoder steps (right/down = next), or
  in its keys mode into arrow keys and Enter.

Alt + trackpad sends arrow keys in both modes. The ESP32 ignores NAV that
arrives in pointer mode, and a switch releases any held touch or button.
Against other VNC servers the phone stays in pointer mode.

## Keep-awake

When idle, the phone's Wi-Fi sleeps between the access point's beacons
(100 ms) and fetches buffered packets when it wakes: idle round trips of
~50 ms, and far worse under load. Phones stay awake for a while after
transmitting, so the phone app (menu toggle, on by default) sends a
PointerEvent that changes nothing whenever it has sent nothing for 20 ms.
This works with any VNC server.

## Changed areas

The ESP32 tracks changes in 32×24-pixel cells. Each run of changed cells in a
row of cells becomes one rectangle, shrunk to the pixels that differ from
what the viewer already has, so a rectangle is at most 480×24 pixels on the
9780.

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

Then the update starts with a CopyRect: copy `w`×`h` pixels from (`sx`, `sy`)
to (`dx`, `dy`) on the viewer (source and destination may overlap). It applies the same copy to
its own copy of the phone's picture, so the rectangles that follow carry only the
newly uncovered strip and whatever else changed. A scroll by a few pixels
costs a 16-byte CopyRect plus a strip of rectangles, instead of the whole
list.
