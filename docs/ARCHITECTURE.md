# `lux` Architecture Specification

## 1. Design Philosophy

`lux` adapts the core architectural invariants of QNX Photon microGUI to a modern, multi-target C99 and BEAM ecosystem:

1. **Zero Dynamic Allocation:** Every data structure (`lux_region_t`, `lux_writer_t`, `lux_flow_t`) lives in caller-managed static or stack memory. Buffer exhaustion sets an explicit `overflow` flag rather than crashing or fragmenting a heap.
2. **Strict Separation of Transport (`srr`) and UI Routing (`lux`):** `lux` core has zero `#include <srr/...>` dependencies. It communicates over a two-function transport vtable (`lux_bus_t`), allowing identical UI engines to run over `srr_udp`, `srr_serial`, `srr_ipc`, or in-memory test buffers.
3. **Stateless Display Sinks:** Display renderers hold no widget state, layout trees, or application logic. When a new sink connects (e.g., a browser tab opening `index.html`), it sends a 12-byte `LUX_IN_EXPOSE` photon; the engine marks all regions dirty and streams a complete repaint.
4. **Alignment- and Endian-Safe Wire Format:** All multi-byte fields are explicitly serialized and parsed in little-endian byte order (`lux_read_input`, `lux_write_input`, `lux_read_batch_hdr`) without packed-struct pointer casts, avoiding unaligned memory faults on Cortex-M0, RISC-V, and Parallax Propeller P1 targets.

---

## 2. System Topology

```text
┌─────────────────────────────┐         srr bus          ┌──────────────────────────────┐
│   Application / Firmware    │  (Serial, UDP, IPC, BEAM) │      Display & Input Sink    │
│                             │ ────────────────────────> │                              │
│ • Owns lux_region_t[] table │   LUX_DIR_DRAW (0x50)     │ • HTML5 Canvas (index.html)  │
│ • Routes inward photons     │   Clipped draw batches    │ • Native SDL2 / Framebuffer  │
│ • Paces flushes via ACK     │ <──────────────────────── │ • MCU SPI OLED / TFT driver  │
│ • Emits dirty region draws  │   LUX_DIR_INPUT (0x49)    │   (Stateless renderer)       │
└─────────────────────────────┘   12-byte input packets   └──────────────────────────────┘
```

In a BEAM deployment (`sinks/web/lux_relay.exs`), Elixir supervises the native engine (or serial bridge) via an Erlang `Port` and multiplexes binary WebSocket connections (`Bandit` + `WebSockAdapter`) onto the `srr` UDP endpoint. Multiple browser tabs can observe or interact with the same hardware/native engine simultaneously without modifying a line of C code.

---

## 3. Spatial Event Space & Filter Regions

UI controls are declared in a flat array of `lux_region_t` entries ordered back-to-front (root background first, child controls and overlays later):

```c
typedef struct {
    uint16_t id;
    uint16_t parent_id;
    int16_t  x, y, w, h;
    uint8_t  flags;     /* LUX_REG_SENSITIVE | LUX_REG_OPAQUE | LUX_REG_DIRTY */
    uint8_t  kind;      /* Application widget type */
    uint8_t  tag_a;     /* Target register/parameter index */
    uint8_t  tag_b;     /* Bitmask or sub-channel */
    uint16_t value;     /* Current control value */
} lux_region_t;
```

### Front-to-Back Photon Routing (`lux_route_input`)
When an inward pointer event arrives at `(x, y)`, `lux_route_input()` walks `regions[]` from highest index (front) to index `0` (back):
* If `(x, y)` falls inside a region with `LUX_REG_SENSITIVE`, its callback is invoked:
  * Returning `LUX_EVT_CONSUMED` (`1`) halts traversal immediately.
  * Returning `LUX_EVT_PASS` (`0`) lets the photon continue inward to regions behind it.
* If `(x, y)` falls inside a region with `LUX_REG_OPAQUE` (and the event was not passed through a sensitive handler above), traversal stops so clicks cannot leak through solid panels.

This enables **transparent filter regions** (sensitive, non-opaque overlays) for global hotkeys, gesture recognizers, event logging, or virtual keyboards without coupling them to underlying widgets.

```mermaid
flowchart LR
    Sink["Stateless Display Sink (Canvas / SDL2 / OLED)"]

    subgraph Space["Spatial Event & Draw Space (lux_region_t[])"]
        direction TB
        R3["Front: Overlay / Filter (SENSITIVE, PASS)"]
        R2["Mid: Control / Slider (SENSITIVE, CONSUMED)"]
        R1["Back: Panel / Background (OPAQUE)"]
        R3 -->|"PASS (0)"| R2
        R2 -->|"Miss"| R1
    end

    State["Engine State & Dirty Flags"]

    Sink -->|"1. Inward 12B Photon (0x49 'I': Click / Key / Expose / Ack)"| R3
    R2 -->|"2. Hit + CONSUMED (1)"| State
    State -->|"3. Mark LUX_REG_DIRTY"| Space
    Space -->|"4. Outward Clipped Batches (0x50 'P': 14B Hdr + Opcodes + FLUSH)"| Sink
```

---

## 4. Two-Byte Link Flow Control (`lux_flow_t`)

Over bandwidth-constrained links (such as a 115200-baud UART to a Propeller P1), rapid pointer drags can generate input events faster than draw frames drain. `lux_flow_t` prevents queue buildup using two bytes of state (`in_flight` and `dirty_pending`):

1. When `flush_dirty()` emits one or more batches, the final batch sets `LUX_DRAW_FLUSH` (`flags |= 0x01`), and `lux_flow_on_flush()` sets `in_flight = 1`.
2. While `in_flight == 1`, incoming pointer drags still mutate engine state and set `LUX_REG_DIRTY` bits in place—coalescing intermediate slider positions automatically with zero packet buffering.
3. Once the sink finishes painting the `LUX_DRAW_FLUSH` batch, it sends back a 12-byte `LUX_IN_ACK` (`type = 7`). `lux_flow_on_ack()` clears `in_flight = 0`, releasing the next coalesced dirty frame.
4. `LUX_IN_EXPOSE` (`type = 6`) resets `in_flight = 0` so a newly connected or refreshed sink never deadlocks waiting on a prior client's ACK.

---

## 5. Binary Wire Protocol

All multi-byte integers are **little-endian**.

### 5.1 Inward Input Photon (`LUX_DIR_INPUT = 0x49`, 12 bytes)

| Offset | Size | Field | Description |
| :--- | :--- | :--- | :--- |
| `0` | `1` | `dir` | `0x49` (`'I'`) |
| `1` | `1` | `type` | `1`=PointerDown, `2`=PointerMove, `3`=PointerUp, `4`=KeyDown, `5`=KeyUp, `6`=Expose, `7`=Ack |
| `2` | `2` | `region_id` | Optional target region hint (`0` = spatial hit-test) |
| `4` | `2` | `x` | Signed logical X coordinate (`int16_t`) |
| `6` | `2` | `y` | Signed logical Y coordinate (`int16_t`) |
| `8` | `2` | `code` | Pointer button bitmask or keycode (`uint16_t`) |
| `10` | `2` | `modifiers` | `1`=Shift, `2`=Ctrl, `4`=Alt (`uint16_t`) |

### 5.2 Outward Draw Stream (`LUX_DIR_DRAW = 0x50`)

An outward frame contains one or more packed region batches. Each batch begins with a **14-byte header** that establishes the sink's scissor/clip rectangle, followed by `byte_len` bytes of draw opcodes:

| Offset | Size | Field | Description |
| :--- | :--- | :--- | :--- |
| `0` | `1` | `dir` | `0x50` (`'P'`) |
| `1` | `1` | `flags` | Bit `0` (`LUX_DRAW_FLUSH`): present frame and reply with `LUX_IN_ACK` |
| `2` | `2` | `region_id` | Owning `lux_region_t.id` |
| `4` | `2` | `clip_x` | Scissor rectangle X (`int16_t`) |
| `6` | `2` | `clip_y` | Scissor rectangle Y (`int16_t`) |
| `8` | `2` | `clip_w` | Scissor rectangle width (`int16_t`) |
| `10` | `2` | `clip_h` | Scissor rectangle height (`int16_t`) |
| `12` | `2` | `byte_len` | Byte length of opcode stream immediately following header |

### 5.3 Draw Opcodes (`0x01`–`0x0B`)

Colors index a 16-entry palette (`0x00`–`0x0F`, customizable at runtime via `LUX_OP_PALETTE`; `0xFF` denotes transparent background on text and 1-bpp bitmaps):

| Opcode | Name | Arguments (after 1-byte `op`) | Total Bytes |
| :--- | :--- | :--- | :--- |
| `0x01` | `LUX_OP_FILL_RECT` | `u8 color, i16 x, i16 y, i16 w, i16 h` | `10` |
| `0x02` | `LUX_OP_STROKE_RECT` | `u8 color, i16 x, i16 y, i16 w, i16 h` | `10` |
| `0x03` | `LUX_OP_LINE` | `u8 color, i16 x0, i16 y0, i16 x1, i16 y1` | `10` |
| `0x04` | `LUX_OP_POLYLINE` | `u8 color, u8 count, i16[2 * count] xy_pairs` | `3 + 4N` |
| `0x05` | `LUX_OP_CIRCLE` | `u8 color, u8 fill, i16 cx, i16 cy, u16 r` | `9` |
| `0x06` | `LUX_OP_TEXT` | `u8 fg, u8 bg, u8 scale, i16 x, i16 y, u8 len, char[len]` | `9 + N` |
| `0x07` | `LUX_OP_BITMAP_1BPP` | `u8 fg, u8 bg, i16 x, i16 y, u8 bw, u8 bh, u8[ceil(bw*bh/8)] bits` | `9 + ceil(W*H/8)` |
| `0x08` | `LUX_OP_HBAR` | `u8 fg, u8 bg, i16 x, i16 y, i16 w, i16 h, u16 val_q16` | `13` |
| `0x09` | `LUX_OP_VBAR` | `u8 fg, u8 bg, i16 x, i16 y, i16 w, i16 h, u16 val_q16` | `13` |
| `0x0A` | `LUX_OP_PALETTE` | `u8 idx, u8 r, u8 g, u8 b` | `5` |
| `0x0B` | `LUX_OP_BLIT_REGION` | `i16 src_x, i16 src_y, i16 dst_x, i16 dst_y, i16 w, i16 h` | `13` |

---

## 6. System Evolution (Sequence Diagrams)

### Stage 1: Basic `lux` + `srr` + WebUI

A stateless HTML5 `<canvas>` sink connects over a thin WebSocket/UDP bridge to a C99 `lux` engine speaking `srr_udp` (`LUX_SRR_SVC_UI = 0x0060`):

```mermaid
flowchart LR
    Browser["Browser Canvas (Stateless 640x360)"]
    Bridge["WebSocket / UDP Bridge"]
    Engine["C99 lux Engine (srr_udp :9100, svc 0x0060)"]

    Browser <-->|"WS Binary (12B Input / Draw Batches)"| Bridge
    Bridge <-->|"srr_udp (32B Hdr + Payload + CRC16)"| Engine
```

```mermaid
sequenceDiagram
    participant Browser as "Browser Canvas (Stateless)"
    participant Bridge as "WebSocket/UDP Bridge"
    participant Engine as "C99 lux Engine (srr_udp :9100)"

    Browser->>Bridge: "WS Connect + LUX_IN_EXPOSE (12B)"
    Bridge->>Engine: "SRR PULSE 0x0060/0x0001 (12B + CRC16)"
    Engine->>Engine: "lux_mark_all_dirty() (79 regions)"
    Engine-->>Bridge: "SRR REPLY 0x0060/0x0002 (Chunk 1..N <= 1400B)"
    Note over Engine,Bridge: "Final chunk sets LUX_DRAW_FLUSH (0x01)"
    Bridge-->>Browser: "Binary WS Draw Batches"
    Browser->>Browser: "Render opcodes 0x01..0x0B"
    Browser->>Bridge: "LUX_IN_ACK (12B)"
    Bridge->>Engine: "SRR PULSE 0x0060/0x0001 (ACK)"
    Engine->>Engine: "lux_flow_on_ack() (in_flight = 0)"

    Browser->>Bridge: "POINTER_DOWN / DRAG (12B)"
    Bridge->>Engine: "SRR PULSE 0x0060/0x0001"
    Engine->>Engine: "lux_route_input() -> mark 1 region dirty"
    Engine-->>Bridge: "SRR REPLY 0x0060/0x0002 (27B dirty batch + FLUSH)"
    Bridge-->>Browser: "27B Draw Batch"
```

### Stage 2: `lux` + `srr` + BEAM/OTP + WebUI

Elixir/OTP supervises the native C engine via an Erlang `Port`, implements `Srr.Wire` (`<<0x53525231::32-little, ...>>` + CRC-16) in `Lux.BusBridge`, and recovers transparently from native crashes:

```mermaid
flowchart LR
    Browser["Browser Canvas"]
    Bandit["Bandit + WebSockAdapter (:4000)"]
    OTP["OTP Supervisor + Lux.BusBridge (Srr.Wire)"]
    Engine["Port: sid_console (C99, srr_udp :9100)"]

    Browser <-->|"WS /ws"| Bandit
    Bandit <-->|"Elixir Messages"| OTP
    OTP <-->|"srr_udp (0x0060)"| Engine
    OTP -.->|"Erlang Port (--parent-stdin)"| Engine
```

```mermaid
sequenceDiagram
    participant Browser as "Browser Canvas"
    participant WS as "Bandit + WebSock"
    participant OTP as "OTP Supervisor + BusBridge (Srr.Wire)"
    participant C as "Port: sid_console (C99)"

    OTP->>C: "Port.open(sid_console --parent-stdin)"
    Browser->>WS: "WS /ws + LUX_IN_EXPOSE"
    WS->>OTP: "send_to_engine(12B)"
    OTP->>C: "Srr.Wire.encode_pulse(0x0060, 0x0001)"
    C-->>OTP: "Srr.Wire chunks (0x0060, 0x0002)"
    OTP-->>WS: "Unwrapped LUX_DIR_DRAW"
    WS-->>Browser: "Binary WS frame"

    Note over OTP,C: "Fault Injection: sid_console killed"
    C--xOTP: "Port exit_status"
    OTP->>C: "Restart Port (1s) + fresh sid_console"
    Browser->>WS: "Next input or EXPOSE"
    WS->>OTP: "Relayed via Srr.Wire"
    OTP->>C: "Resumes seamlessly"
```

### Stage 3: `lux` + `srr` + BEAM/OTP + Multi-SID (`sid-emu` / Parallax P1 UART)

`sid_console` routes UI over `srr_udp :9100` (`0x0060`) and drives 6-chip / 18-voice SIDs (`0x0050..0x0055`) over `srr_udp :8888`. `sid_emu` renders locally via `miniaudio` or live-swaps to a physical Parallax Propeller P1 (`SRR_MultiSID_Server.spin`) over `srr_serial` COBS UART:

```mermaid
flowchart LR
    Browser["Browser Canvas (:4000)"]
    OTP["Elixir OTP Relay (Srr.Wire)"]
    Console["sid_console (0x0060, 80 regions)"]
    Emu["sid_emu (srr_udp :8888, 0x0050..0x0055)"]
    Audio["miniaudio (48kHz 6-chip DSP)"]
    P1["Parallax P1 (6x SIDcog, UART 115200)"]

    Browser <-->|"WS Binary"| OTP
    OTP <-->|"srr_udp :9100 (0x0060)"| Console
    Console -->|"srr_udp :8888 (WRITE_REG / DUMP / READ_REGS)"| Emu
    Emu -->|"Reverse SRR PULSE (0x0060/0x0015 Scope + Status)"| Console
    Emu -->|"Local DSP"| Audio
    Emu <-->|"srr_serial COBS+CRC16 (--uart)"| P1
```

```mermaid
sequenceDiagram
    participant Browser as "Browser Canvas"
    participant OTP as "Elixir OTP Relay (:4000)"
    participant Console as "sid_console (0x0060)"
    participant Emu as "sid_emu (:8888)"
    participant Audio as "miniaudio (48kHz DSP)"
    participant P1 as "Parallax P1 (UART 115200)"

    Browser->>OTP: "Key Z / Slider / CHIP 1..6"
    OTP->>Console: "SRR 0x0060/0x0001 (12B)"
    Console-->>OTP: "SRR 0x0060/0x0002 (27B dirty UI)"
    Console->>Emu: "SRR PULSE 0x0050..0x0055 (WRITE_REG 2B / DUMP 25B)"

    alt "Local Emulation (No P1)"
        Emu->>Audio: "sid_dsp_render() -> 6x SID stereo"
        Audio-->>Emu: "16-sample scope snapshot"
        Emu->>Console: "SRR PULSE 0x0060/0x0015 (Presence + 16B Scope)"
        Console-->>OTP: "Live Scope + EMU 6x3 badge"
    else "Live Swap to P1 (--uart /dev/ttyUSB0)"
        Emu->>P1: "srr_serial_pulse() COBS + CRC16"
        P1->>P1: "Cogs 2..7: 6x SIDcog PASM"
        Emu->>Console: "SRR PULSE 0x0060/0x0015 (P1 6x3)"
    end

    Browser->>OTP: "Click GET REG"
    OTP->>Console: "SRR PULSE 0x0060/0x0001"
    Console->>Emu: "SRR REQUEST READ_REGS (0x0005)"
    Emu-->>Console: "25B ($D400-$D418) from DSP or P1"
    Console-->>OTP: "Dirty UI repaint"
```

---

## Implementing a Native Framebuffer / Display Sink

Any native window (such as **raylib**), Linux `/dev/fb0`, or MCU SPI display can act as a `lux` sink without SDL or a browser by decoding `lux_draw_batch_t` frames and sending back `LUX_IN_EXPOSE` / `LUX_IN_ACK`:

```c
/* Minimal C99 LUX_DIR_DRAW decoder loop for raylib or a native framebuffer */
void sink_process_frame(const uint8_t *pkt, size_t len, lux_bus_t *bus) {
    size_t off = 0;
    int need_ack = 0;

    while (off + LUX_BATCH_HDR_SIZE <= len) {
        lux_draw_batch_t b;
        if (lux_read_batch_hdr(pkt + off, len - off, &b) != 0) break;
        off += LUX_BATCH_HDR_SIZE;
        if (off + b.byte_len > len) break;

        /* Clip drawing to (b.clip_x, b.clip_y, b.clip_w, b.clip_h):
         * e.g. in raylib: BeginScissorMode(b.clip_x, b.clip_y, b.clip_w, b.clip_h); */
        const uint8_t *ops = pkt + off;
        size_t p = 0;
        while (p < b.byte_len) {
            uint8_t op = ops[p++];
            /* Dispatch LUX_OP_FILL_RECT .. LUX_OP_BLIT_REGION
             * (e.g. raylib DrawRectangle/DrawLine/DrawCircle/DrawText, or RenderTexture) */
            (void)op;
            break;
        }
        /* e.g. in raylib: EndScissorMode(); */
        if (b.flags & LUX_DRAW_FLUSH) need_ack = 1;
        off += b.byte_len;
    }

    if (need_ack) {
        uint8_t ack[LUX_INPUT_WIRE_SIZE];
        lux_input_t in = { LUX_DIR_INPUT, LUX_IN_ACK, 0, 0, 0, 0, 0 };
        lux_write_input(ack, sizeof(ack), &in);
        bus->send_frame(bus->ctx, ack, sizeof(ack));
    }
}
```
