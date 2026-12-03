<p align="center">
  <img src="docs/assets/lux-logo.svg" alt="lux logo" width="96" height="96" />
</p>

# lux

**Lightweight UI eXchange** — a zero-allocation spatial event router and binary draw-stream protocol inspired by QNX Photon microGUI, layered cleanly on top of [`srr`](https://github.com/octetta/srr).

`lux` decouples application and firmware control logic from display hardware. An engine defines a flat, static table of spatial **Regions** and emits clipped vector/bitmap draw commands only when a region's state changes. Any display sink—an HTML5 `<canvas>` over a WebSocket relay, a native raylib/framebuffer window, or an SPI OLED/TFT panel—renders those draw batches and sends fixed 12-byte input photons back up the bus.

---

## Why `lux`?

Modern embedded and cross-platform UIs typically force a trade-off:
* **Local retained/immediate toolkits (LVGL, Dear ImGui)** couple UI state directly to local framebuffer RAM and require heavy pixel/framebuffer streaming when mirrored remotely.
* **Embedded web UIs** demand an HTTP/JSON stack and browser-side application state, pricing out constrained microcontrollers like the Parallax Propeller P1 or small ESP32 targets.

Modeled on QNX Photon's microkernel event space, `lux` reduces the entire UI boundary to two compact, little-endian binary streams over `srr`:
1. **Inward (`Display Sink -> Engine`, `0x49` `'I'`):** Fixed 12-byte pointer, keyboard, `EXPOSE`, and `ACK` events routed front-to-back through a flat region table.
2. **Outward (`Engine -> Display Sink`, `0x50` `'P'`):** 14-byte clipped region batch headers followed by tightly packed draw opcodes (`0x01`–`0x0B`).

Dragging a slider or toggling a voice parameter updates only the dirty region in ~27 bytes—sustaining 60 FPS interaction over a 115200-baud UART link, UDP socket, or WebSocket bridge.

### When *not* to use `lux`
- You need rich typography, CSS layout, scrolling documents, or general desktop/web app widgets (use HTML/LiveView, Qt, or Dear ImGui instead).
- Your UI already runs on the same CPU/GPU as a local framebuffer with plenty of RAM (use LVGL or immediate-mode rendering directly).
- `lux` is built for **instrument panels, hardware control surfaces, and remote mirrors over constrained links**. See [docs/COMPARISON.md](docs/COMPARISON.md) and [docs/WRITING_A_SINK.md](docs/WRITING_A_SINK.md).

---

## Quick Start (Live Browser + Elixir OTP Relay Demo)

1. **Vendor `srr` into `vendor/srr/`** (optional; `liblux.a` and `sid_console` compile standalone without submodules):
   ```sh
   ./scripts/sync_srr.sh ../srr
   ```
2. **Build `liblux.a`, `sid_console`, and run the C test suite:**
   ```sh
   make test
   ```
3. **Optional local SID audio emulator (`sid-emu`):**
   If you don't have a Parallax Propeller P1 connected, run `make sid-emu` to turn `sid_console`'s `srr_udp` register pulses into real-time 48 kHz audio via the built-in C99 SID DSP and `miniaudio`. See [sid-emu/README.md](sid-emu/README.md).
4. **Launch the single-file Elixir OTP supervisor & WebSocket relay** (requires Elixir >= 1.15):
   ```sh
   make gui          # SID Console -> http://localhost:4000
   make hello-gui    # Minimal 4-slider hello_meter demo -> http://localhost:4000
   ```
   Open `http://localhost:4000` in a browser (press `F1` to toggle the region/photon debug overlay). Elixir spawns and supervises the engine via an Erlang `Port`, serves `sinks/web/index.html`, upgrades `/ws`, and relays binary `LUX_DIR_INPUT` and `LUX_DIR_DRAW` frames over `srr_udp` (`Srr.Wire`). Play notes by clicking the 2-octave keyboard or typing on `Z–M` (lower octave) and `Q–U` (upper octave).

5. **Designing `.lux` layouts (`tools/luxgen.py` + `tools/delux.html`):**
   - Author layouts declaratively (`row`, `col`, `grid`, `stack`, `abs`, `repeat`, `msg:`) in `*.lux` files and compile them to static C headers with `python3 tools/luxgen.py --strict layout.lux -o layout_ui.h` (or `--scale 8x15` to scale `80×24` cell layouts to `640×360` pixels).
   - Or open `tools/delux.html` (**delux**) directly in any browser to visually inspect, drag/reorder, zoom, and export `.lux` layouts.

---

## Repository Layout

```text
lux/
├── .github/workflows/ci.yml        # CI running make test && make test-e2e
├── LICENSE                         # MIT License
├── Makefile                        # Builds liblux.a, test_lux_core, sid_console, sid_emu, and runs demo
├── README.md                       # Project overview and quick start
├── docs/
│   ├── ARCHITECTURE.md             # Spatial event model, wire protocol, and evolution diagrams
│   ├── COMPARISON.md               # Honest comparison vs. LVGL, ImGui, LiveView, Scenic, Tcl/Tk, Win32
│   ├── METRICS.md                  # Measured LOC, API surface, and wire bandwidth (lux v0.2.2 + srr v0.1.2)
│   ├── WRITING_A_SINK.md           # Wire format reference & minimal C/Canvas sink guide
│   └── assets/lux-logo.svg         # Geometric project logo
├── include/lux/
│   ├── lux.h                       # Alignment-safe wire codecs, region table, router, writer, flow state
│   └── lux_srr.h                   # Transport adapter binding lux_bus_t to srr
├── src/
│   ├── lux_core.c                  # C99 implementation of codecs, filter routing, and opcode writer
│   └── lux_srr.c                   # srr transport vtable glue
├── examples/
│   ├── common/
│   │   └── sid_client.h            # Shared SID frequency, diff-pulse, and IDENTIFY helpers
│   ├── hello_meter/
│   │   ├── hello_meter.c           # Minimal non-SID example (4 sliders + average meter)
│   │   └── hello_meter.lux         # Declarative 640x360 layout for hello_meter
│   ├── sid_console/
│   │   ├── sid_console.c           # 3-voice SID + Filter + $D400-$D418 Hex Matrix + Scope + Keyboard (640x360)
│   │   └── sid_console.lux         # Declarative 80-region flow layout for sid_console
│   └── sid_tui/
│       ├── sid_tui.c               # Native 80x24 ANSI/SGR-mouse TUI sharing sid_emu via srr_udp
│       └── sid_tui.lux             # Declarative 80x24 cell layout for sid_tui
├── sid-emu/
│   ├── README.md                   # Local 6-chip SID (srr + miniaudio / P1 UART) guide
│   ├── sid_dsp.c                   # C99 3-voice MOS 6581/8580 SID DSP
│   ├── sid_audio.c                 # miniaudio 48 kHz 6-chip stereo playback backend
│   └── sid_emu.c                   # SRR_SVC_SID (0x0050..0x0055) server + P1 UART bridge
├── sinks/
│   ├── raylib/
│   │   └── lux_raylib.c            # Optional standalone native raylib display sink (make raylib-sink)
│   └── web/
│       ├── index.html              # Stateless 640x360 HTML5 <canvas> sink (all 11 opcodes + ACK + F1 debug)
│       └── lux_relay.exs           # Standalone Mix.install (Bandit + WebSockAdapter) relay & supervisor
├── tools/
│   ├── luxgen.py                   # Zero-dep .lux DSL -> C header / JSON compiler (--strict, --scale)
│   └── delux.html                  # "delux" — standalone browser visual .lux designer (zoom, Out/Into, labels, palette, undo)
├── scripts/
│   └── sync_srr.sh                 # Copies pinned C headers/sources from ../srr without git submodules
├── tests/
│   ├── test_e2e.py                 # Python srr_udp E2E tests (sid_console + hello_meter slow-ACK)
│   ├── test_lux_core.c             # Unit tests for wire codecs, filter routing, flow control, and batches
│   └── test_luxgen.py              # Unit tests for .lux DSL layout, --scale, msg:, and --strict checks
├── vendor/
│   ├── miniaudio/                  # Single-header miniaudio.h playback library
│   └── srr/                        # Pinned srr C99 source drop
```

---

## License

MIT
