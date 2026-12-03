# Implementation & Wire Metrics

Memorialized measurements for **`lux` `v0.2.2`** layered on **`srr` `v0.1.2`** (`github.com/octetta/srr`, recorded in [`vendor/srr/SRR_REV`](../vendor/srr/SRR_REV)).

---

## 1. Lines of Code (`wc -l`)

### `lux` (`v0.2.2`)

| Component | Files | Lines | Notes |
| :--- | :--- | ---: | :--- |
| **`lux` Core Library** | `include/lux/{lux.h,lux_srr.h}`, `src/{lux_core.c,lux_srr.c}` | **542** | Zero-alloc router, codecs, 11 opcodes, flow control, upward dirty |
| **Core, DSL & E2E Tests** | `tests/test_lux_core.c` (163), `test_e2e.py` (173), `test_luxgen.py` (150) | **486** | Wire round-trip, `.lux` DSL, flow state, UDP E2E + slow-ACK |
| **Web Sink + Elixir OTP Relay** | `sinks/web/index.html` (394), `sinks/web/lux_relay.exs` (223) | **617** | HiDPI `<canvas>`, `wheel`/touch, `F1` debug, `Srr.Wire`, `Bandit` |
| **Standalone Raylib Sink** | `sinks/raylib/lux_raylib.c` | **196** | Optional native `RenderTexture2D` sink (`make raylib-sink`) |
| **Build-time `.lux` Tools** | `tools/luxgen.py` (565), `tools/lux_builder.html` (850) | **1,415** | Zero-dep `.lux` → C compiler + standalone browser designer |
| **Minimal Non-SID Example** | `examples/hello_meter/{hello_meter.c,hello_meter.lux}` (147+13) | **160** | 4 sliders + average meter (`full=233B`, `delta=74B`) |
| **Shared SID Client Helpers** | `examples/common/sid_client.h` | **107** | `SID_NOTES[24]`, detune/arp math, diff pulse, `IDENTIFY` |
| **6-Chip SID Console (GUI Engine)** | `examples/sid_console/{sid_console.c,sid_console.lux}` (1,186+101) | **1,287** | 80 regions via `.lux`, value-diff dirtying, 6-chip cache, `srr_udp` |
| **80×24 SID TUI** | `examples/sid_tui/{sid_tui.c,sid_tui.lux}` (788+84) | **872** | 68 regions via `.lux`, 24-bit SGR, Braille scope, SGR mouse/wheel |
| **6-Chip SID Emulator (`sid-emu`)** | `sid-emu/{sid_dsp.*,sid_audio.*,sid_emu.c,miniaudio_impl.c}` | **975** | C99 6-chip/18v DSP, `miniaudio` 48 kHz, P1 UART bridge |
| **Vendored `srr` (Compiled `.c`)** | `vendor/srr/src/{srr_wire.c,srr_udp.c,srr_serial.c}` | **974** | Framing, CRC-16, COBS, UDP & POSIX serial |

### `srr` (`v0.1.2`, `~/book/srr`)

| Scope | Files | Lines | Notes |
| :--- | :--- | ---: | :--- |
| **Full `srr` C99 Library** | `include/srr/*.h` (1,495), `src/*.c` (4,878) | **6,373** | POSIX/IPC, Win32, Tiny/Embedded, ESP32, P1, UDP, Serial, Resolver |
| **Subset Used by `lux` + `sid-emu`** | `srr.h` (291), `srr_sid.h` (162), `srr_wire.*` (443), `srr_udp.*` (465), `srr_serial.*` (438) | **1,799** | **974** `.c` lines + **825** `.h` lines |

---

## 2. Minimal API Surface Needed

### `lux` Core & `srr` Adapter (`include/lux/lux.h`, `lux_srr.h`)
- **Transport binding (1 call)**: `lux_bus_bind_srr(&bus, &ctx)`
- **Input routing (2 calls)**: `lux_read_input()`, `lux_route_input()` (plus optional `lux_hit_test()`, `lux_mark_all_dirty()`)
- **Draw emission (3 lifecycle + 1–11 opcodes)**: `lux_writer_init()`, `lux_begin_batch()`, `lux_emit_*()`, `lux_end_batch()`
- **Flow control (5 calls)**: `lux_flow_init()`, `lux_flow_can_flush()`, `lux_flow_on_flush()`, `lux_flow_on_ack()`, `lux_flow_on_expose()`

### `srr` Transport Calls (`srr_udp.h`, `srr_serial.h`)
- **UDP Server (`sid_console` / `sid_emu`)**: `srr_udp_server_create()`, `srr_udp_server_receive()`, `srr_udp_server_reply()`, `srr_udp_peer_free()`, `srr_udp_close()`
- **UDP Client (`sid_console` / `sid_tui` -> `sid_emu`)**: `srr_udp_client_create()`, `srr_udp_pulse()`, `srr_udp_request()`
- **Serial P1 Bridge (`sid_emu --uart`)**: `srr_serial_open()`, `srr_serial_pulse()`, `srr_serial_request()`, `srr_serial_close()`

---

## 3. Over-the-Wire Bandwidth

`srr` UDP datagrams add **34 bytes** of framing (`32B` little-endian header + `2B` CRC-16-CCITT); serial links add COBS framing (`+1–2B` + `0x00` delimiter).

| Message | Direction | `lux`/SID Payload | Total `srr_udp` Frame | Notes |
| :--- | :--- | ---: | ---: | :--- |
| **Pointer / Key / Wheel / `EXPOSE` / `ACK`** | Sink -> Engine (`0x0060/0x0001`) | 12 B | **46 B** | Fixed-size inward photon |
| **Single Slider Drag (`HBAR`/`VBAR`)** | Engine -> Sink (`0x0060/0x0002`) | 27 B | **61 B** | `14B` batch hdr + `13B` bar op + `FLUSH` |
| **Full 80-Region Repaint (`EXPOSE`)** | Engine -> Sink (`0x0060/0x0002`) | 4,842 B | **4,978 B** | Sent as 4 chunks (`<= 1400B` payload each) |
| **Single SID Register Tweak** | Console/TUI -> SID (`0x005x/0x0001`) | 2 B | **36 B** | `WRITE_REG` (`[reg, val]`) |
| **Multi-Reg Edit (2–4 regs, e.g. Note-On)** | Console/TUI -> SID (`0x005x/0x0002`) | 4–8 B | **38–42 B** | `WRITE_BATCH` |
| **Full 1-Chip SID Dump** | Console/TUI -> SID (`0x005x/0x0003`) | 25 B | **59 B** | `WRITE_DUMP` (`$D400–$D418`) |
| **`IDENTIFY` Capability Reply** | `sid_emu` -> Console/TUI (`0x0050/0x0014`) | 4 B | **38 B** | `[backend, chips, voices, ntsc]` |
| **Reverse Telemetry + Scope Pulse** | `sid_emu` -> Console (`0x0060/0x0015`) | 20 B | **54 B** | `[backend, chips, voices, flags, scope[16]]` |

### Bandwidth Budget Example (60 Hz Interaction)
- **60 FPS slider drag** (`46B` input + `61B` draw + `46B` ACK = `153 B/frame`): **~9.2 KB/s** (`~73.4 kbps`, comfortably within a **115,200-baud** UART link with `lux_flow_t` preventing queue buildup).
- **60 Hz SID note/filter automation** (`36B` `WRITE_REG` or `40B` `WRITE_BATCH`): **~2.2–2.4 KB/s** (`~19 kbps`).
