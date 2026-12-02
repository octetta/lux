# Writing a `lux` Display Sink

A `lux` sink is intentionally stateless: it has no widget tree, no app logic, and no knowledge of the underlying hardware (SID chips, sensors, etc.). Its only job is to:

1. Send `LUX_IN_EXPOSE` (`type = 6`) on connect or resize.
2. Decode `LUX_DIR_DRAW` batches (`14B` header + `byte_len` opcodes) clipped to `(clip_x, clip_y, clip_w, clip_h)`.
3. Send `LUX_IN_ACK` (`type = 7`) once after processing a frame containing `LUX_DRAW_FLUSH` (`flags & 0x01`).
4. Forward pointer/keyboard/wheel events as 12-byte `LUX_DIR_INPUT` photons.

---

## 1. Transport Contract (`srr` Service `0x0060`)

| Direction | Service ID | Operation ID | Payload |
| :--- | :---: | :---: | :--- |
| **Sink -> Engine** | `0x0060` | `0x0001` | 12-byte `LUX_DIR_INPUT` photon |
| **Engine -> Sink** | `0x0060` | `0x0002` | One or more `LUX_DIR_DRAW` batches (`<= 1400B` per UDP datagram) |

---

## 2. Wire Format Reference (Little-Endian)

### Inward Input Photon (`LUX_DIR_INPUT`, 12 bytes)

| Offset | Type | Field | Notes |
| :---: | :--- | :--- | :--- |
| `0` | `u8` | `dir` | `0x49` (`'I'`) |
| `1` | `u8` | `type` | `1`=Down, `2`=Move, `3`=Up, `4`=KeyDown, `5`=KeyUp, `6`=Expose, `7`=Ack |
| `2` | `u16` | `region_id` | Optional target hint (`0` = engine hit-tests `(x, y)`) |
| `4` | `i16` | `x` | Logical X coordinate |
| `6` | `i16` | `y` | Logical Y coordinate |
| `8` | `u16` | `code` | Button mask (`64`/`65` = wheel up/down) or keycode |
| `10` | `u16` | `modifiers` | `Shift=1`, `Ctrl=2`, `Alt=4` |

### Outward Draw Batch Header (`LUX_DIR_DRAW`, 14 bytes)

| Offset | Type | Field | Notes |
| :---: | :--- | :--- | :--- |
| `0` | `u8` | `dir` | `0x50` (`'P'`) |
| `1` | `u8` | `flags` | Bit `0`: `LUX_DRAW_FLUSH` (present & reply with `LUX_IN_ACK`) |
| `2` | `u16` | `region_id` | Region ID |
| `4` | `i16` | `clip_x` | Clip rect X |
| `6` | `i16` | `clip_y` | Clip rect Y |
| `8` | `i16` | `clip_w` | Clip rect width |
| `10` | `i16` | `clip_h` | Clip rect height |
| `12` | `u16` | `byte_len` | Byte length of opcodes immediately following this header |

### Draw Opcodes (`0x01`–`0x0B`)

| Op | Name | Payload Layout (after 1-byte `op`) |
| :---: | :--- | :--- |
| `0x01` | `FILL_RECT` | `color:u8, x:i16, y:i16, w:i16, h:i16` (9B) |
| `0x02` | `STROKE_RECT` | `color:u8, x:i16, y:i16, w:i16, h:i16` (9B) |
| `0x03` | `LINE` | `color:u8, x0:i16, y0:i16, x1:i16, y1:i16` (9B) |
| `0x04` | `POLYLINE` | `color:u8, count:u8, (x:i16, y:i16)[count]` (`2 + 4*count` B) |
| `0x05` | `CIRCLE` | `color:u8, fill:u8, cx:i16, cy:i16, r:u16` (8B) |
| `0x06` | `TEXT` | `fg:u8, bg:u8, scale:u8, x:i16, y:i16, len:u8, bytes[len]` (`8 + len` B; `bg=0xFF` transparent) |
| `0x07` | `BITMAP_1BPP` | `fg:u8, bg:u8, x:i16, y:i16, bw:u8, bh:u8, bits[(bw*bh+7)/8]` |
| `0x08` | `HBAR` | `fg:u8, bg:u8, x:i16, y:i16, w:i16, h:i16, val_q16:u16` (12B) |
| `0x09` | `VBAR` | `fg:u8, bg:u8, x:i16, y:i16, w:i16, h:i16, val_q16:u16` (12B) |
| `0x0A` | `PALETTE` | `idx:u8, r:u8, g:u8, b:u8` (4B) |
| `0x0B` | `BLIT_REGION` | `src_x:i16, src_y:i16, dst_x:i16, dst_y:i16, w:i16, h:i16` (12B) |

---

## 3. Minimal C99 Sink Skeleton (raylib / `/dev/fb0` / MCU)

```c
#include "lux/lux.h"

static void send_photon(lux_bus_t *bus, uint8_t type, int16_t x, int16_t y, uint16_t code) {
    uint8_t pkt[LUX_INPUT_WIRE_SIZE];
    lux_input_t in = { LUX_DIR_INPUT, type, 0, x, y, code, 0 };
    lux_write_input(pkt, sizeof(pkt), &in);
    bus->send_frame(bus->ctx, pkt, sizeof(pkt));
}

void sink_step(lux_bus_t *bus, uint8_t *rx_buf, size_t rx_cap) {
    size_t len = 0;
    if (bus->poll_frame(bus->ctx, rx_buf, rx_cap, &len) <= 0) return;

    size_t off = 0;
    int need_ack = 0;
    while (off + LUX_BATCH_HDR_SIZE <= len) {
        lux_draw_batch_t b;
        if (lux_read_batch_hdr(rx_buf + off, len - off, &b) != 0) break;
        off += LUX_BATCH_HDR_SIZE;
        if (off + b.byte_len > len) break;

        /* Clip to (b.clip_x, b.clip_y, b.clip_w, b.clip_h) and execute rx_buf + off */
        if (b.flags & LUX_DRAW_FLUSH) need_ack = 1;
        off += b.byte_len;
    }

    if (need_ack) {
        send_photon(bus, LUX_IN_ACK, 0, 0, 0);
    }
}
```

For complete working sinks, see:
- [`sinks/web/index.html`](../sinks/web/index.html) (HTML5 `<canvas>` + `F1` debug overlay)
- [`sinks/raylib/lux_raylib.c`](../sinks/raylib/lux_raylib.c) (standalone native `raylib` sink, `make raylib-sink`)
