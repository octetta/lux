# Changelog

All notable changes to `lux` are documented in this file.

## [0.1.0] - 2026-12-02

### Added
- **Core (`lux_core.c`, `lux.h`)**: Zero-allocation spatial region router (`lux_route_input`), alignment-safe little-endian wire codecs (`LUX_DIR_INPUT` 12B, `LUX_DIR_DRAW` 14B + 11 opcodes `0x01`–`0x0B`), overflow-safe batch writer (`lux_writer_t`), and 2-byte ACK flow control (`lux_flow_t`).
- **Transport (`lux_srr.h`, `lux_srr.c`)**: `lux_bus_t` adapter for `srr` (`LUX_SRR_SVC_UI = 0x0060`, `LUX_SRR_OP_INPUT`, `LUX_SRR_OP_DRAW`, `LUX_SRR_OP_TELEMETRY`).
- **Elixir OTP Relay (`sinks/web/lux_relay.exs`)**: `Supervisor` tree managing `Lux.BusBridge` (native `Srr.Wire` binary codec + CRC-16-CCITT), `Bandit` + `WebSockAdapter`, and `Port`-supervised `sid_console` (`--parent-stdin` clean exit).
- **Web Sink (`sinks/web/index.html`)**: Stateless HiDPI (`devicePixelRatio`-scaled) HTML5 `<canvas>` renderer implementing all 11 opcodes + `LUX_IN_ACK`.
- **SID Console (`examples/sid_console/sid_console.c`)**: 80-region 6-chip / 18-voice SID controller with `CHIP 1..6`, `ARP`, `KBD: V1/V2/V3/ALL`, `OCT 1..5`, per-voice `SEMI`/`CENT` detune, `GET REG`, live `ID_SID_STATUS` badge, bitwise-`AND` / telemetry scope, and 2-byte `WRITE_REG` diffing.
- **Local 6-Chip SID Emulator (`sid-emu/`)**: C99 6-chip / 18-voice MOS 6581/8580 DSP + 48 kHz `miniaudio` backend, reverse `0x0060/0x0015` scope/presence pulses, and live `--uart` hot-swap to Parallax P1 `SRR_MultiSID_Server` via `srr_serial`.
- **Docs & Assets**: `README.md`, `docs/ARCHITECTURE.md` (with stage component graphs & sequence diagrams), `sid-emu/README.md`, `LICENSE` (MIT), and `docs/assets/lux-logo.svg`.
