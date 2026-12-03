# Changelog

All notable changes to `lux` are documented in this file.

## [0.2.3] - 2026-12-03

### Added
- **Bitmaps, Separators, Zones & Inline Text (`tools/delux.html`, `tools/luxgen.py`)**: Added `+bitmap` (`bits:` / `REGION_BITS[]`), `+sep` (divider line), `+zone` (dashed transparent hotspot), `circle` preview, inline double-click text editing, and label text display in the tree.

### Fixed
- **`delux` TUI View & Ergonomics (`tools/delux.html`)**: Pinned left tree action buttons above the scrollable list, switched canvas rendering to crisp `1px` screen coordinates with `80×24` cell gridlines and `TK_*` support, and fixed `Math.floor()` cell click hit-testing.

## [0.2.2] - 2026-12-03

### Added
- **Reparenting, Labels & Palette Editor (`tools/delux.html`)**: Added `Out`/`Into` (`Alt+Left`/`Alt+Right`) container reparenting, `+label` button with `text:`/`scale:`/`fg:`/`bg:` inspector fields, and a 16-swatch `PAL[0..15]` color editor with `lux_emit_palette()` preview.
- **Label & Color Metadata (`tools/luxgen.py`, `tests/test_luxgen.py`)**: Added optional `text:`, `fg:`, `bg:`, `scale:` emission (`REGION_TEXTS[]`, `REGION_FG[]`, `REGION_BG[]`) when used, plus `test_labels_and_colors()`.

## [0.2.1] - 2026-12-03

### Added
- **Visual `.lux` Designer (`tools/delux.html`)**: Standalone browser PhAB-lite designer with `.lux` import/export, flow-aware drag/reorder, custom `W×H` canvas sizes, scrollable overscan pasteboard with `[OOB]` highlights, `50%`–`400%` zoom (`Ctrl`/`Cmd+wheel`), and 30-step `Ctrl+Z` undo.
- **Full `.lux` Adoption & Scaling**: Converted `sid_console` (pure `row`/`col` flow, 80 regions) and `sid_tui` (`80×24` cell layout, 68 regions) to `.lux` files, and added `--scale N|XxY` to `tools/luxgen.py` (e.g. `80×24` → `640×360`).
- **DSL Unit Tests (`tests/test_luxgen.py`)**: Added automated tests for `row`/`col`/`flex`/`%`/`grid`/`stack`, `msg:`, `--scale`, `--strict`, and all 3 demo `.lux` files (`make test`).

## [0.2.0] - 2026-12-03

### Added
- **`.lux` Layout DSL & Codegen (`tools/luxgen.py`)**: Zero-dependency Python 3 layout compiler (`row`, `col`, `grid`, `stack`, `abs`, `repeat`, `%`/`flex`, `align`, `msg:` dispatch enums, `--strict` bounds validation) emitting `static lux_region_t[]` headers with zero runtime bloat; converted `examples/hello_meter/hello_meter.lux`.
- **Core Polish (`include/lux/lux.h`, `src/lux_core.c`)**: Iterative, cycle-safe `lux_mark_dirty_upward()` plus documented `lux_writer_t` / `lux_end_batch()` and `lux_flow_t` engine-loop contracts.
- **Expanded E2E Tests (`tests/test_e2e.py`)**: Added `test_hello_meter_and_flow_control()` verifying live `hello_meter` UDP delta (`74 B`) and slow-ACK backpressure.
- **Web Sink Debug Overlay (`sinks/web/index.html`)**: `F1` toggleable `<canvas id="dbg">` overlay showing region bounds, IDs, byte counts, and last photon/batch stats.
- **`make hello-gui` & Standalone Raylib Sink (`sinks/raylib/lux_raylib.c`)**: `LUX_ENGINE` override in `lux_relay.exs` for `hello_meter` browser demo, plus optional `make raylib-sink` native sink.

## [0.1.1] - 2026-12-02

### Added
- **Shared SID Client Helpers (`examples/common/sid_client.h`)**: Shared `SID_NOTES[24]` table, `sid_client_note_freq()`, `sid_client_pulse_diff()`, and `sid_client_query_backend()`.
- **End-to-End Test (`tests/test_e2e.py`, `make test-e2e`)**: Automated `srr_udp` integration test covering `EXPOSE` silence, `Ctrl+Shift+R` reload guard, `Chip 1`/`Chip 2` note routing, and `SRR_SID_OP_IDENTIFY`.
- **Wheel / Touch / Trackpad Support**: SGR mouse-wheel fine-stepping in `sid_tui.c`, accumulated trackpad `wheel` nudging in `sinks/web/index.html` + `sid_console.c`, `touch-action: none`, `pointercancel`, and responsive `<canvas>` sizing.
- **Native Sink Docs (`docs/ARCHITECTURE.md`)**: Added C99 `LUX_DIR_DRAW` decoder snippet for raylib, `/dev/fb0`, and MCU displays; removed empty `sinks/sdl2/lux_sdl2.c` stub.

### Fixed
- **Bidirectional GUI ↔ TUI Sync**: Stopped incoming `LUX_SRR_OP_TELEMETRY` pulses in `sid_console.c` from starving `probe_sid_status()`'s `READ_REGS` sync, and added `remote_active[]` tracking so all-zero chip resets sync cleanly.
- **Dirty-Region & Frame Efficiency**: `sync_regions_from_regs()` in `sid_console.c` now diffs `r->value` instead of marking all 80 regions dirty on passive sync/panic/hexgrid clicks; `sid_tui.c` skips `render_tui_frame()` on idle ticks and highlights changed `$D400-$D418` hex bytes.
- **TUI Escape-Sequence Handling**: `sid_tui.c` now consumes CSI, SS3, and Alt+key sequences instead of exiting on arrow keys.
- **Build & Protocol Hygiene**: Added `-MMD -MP` dependency tracking to `Makefile` and named `SRR_SID_OP_IDENTIFY` (`0x0014U`) in `srr_sid.h`.

## [0.1.0] - 2026-12-02

### Added
- **Core (`lux_core.c`, `lux.h`)**: Zero-allocation spatial region router (`lux_route_input`), alignment-safe little-endian wire codecs (`LUX_DIR_INPUT` 12B, `LUX_DIR_DRAW` 14B + 11 opcodes `0x01`–`0x0B`), overflow-safe batch writer (`lux_writer_t`), and 2-byte ACK flow control (`lux_flow_t`).
- **Transport (`lux_srr.h`, `lux_srr.c`)**: `lux_bus_t` adapter for `srr` (`LUX_SRR_SVC_UI = 0x0060`, `LUX_SRR_OP_INPUT`, `LUX_SRR_OP_DRAW`, `LUX_SRR_OP_TELEMETRY`).
- **Elixir OTP Relay (`sinks/web/lux_relay.exs`)**: `Supervisor` tree managing `Lux.BusBridge` (native `Srr.Wire` binary codec + CRC-16-CCITT), `Bandit` + `WebSockAdapter`, and `Port`-supervised `sid_console` (`--parent-stdin` clean exit).
- **Web Sink (`sinks/web/index.html`)**: Stateless HiDPI (`devicePixelRatio`-scaled) HTML5 `<canvas>` renderer implementing all 11 opcodes + `LUX_IN_ACK`.
- **SID Console (`examples/sid_console/sid_console.c`)**: 80-region 6-chip / 18-voice SID controller with `CHIP 1..6`, `ARP`, `KBD: V1/V2/V3/ALL`, `OCT 1..5`, per-voice `SEMI`/`CENT` detune, `GET REG`, live `ID_SID_STATUS` badge, bitwise-`AND` / telemetry scope, and 2-byte `WRITE_REG` diffing.
- **Local 6-Chip SID Emulator (`sid-emu/`)**: C99 6-chip / 18-voice MOS 6581/8580 DSP + 48 kHz `miniaudio` backend, reverse `0x0060/0x0015` scope/presence pulses, and live `--uart` hot-swap to Parallax P1 `SRR_MultiSID_Server` via `srr_serial`.
- **Docs & Assets**: `README.md`, `docs/ARCHITECTURE.md` (with stage component graphs & sequence diagrams), `sid-emu/README.md`, `LICENSE` (MIT), and `docs/assets/lux-logo.svg`.
