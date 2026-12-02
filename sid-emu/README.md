# `sid-emu` — Local 6-Chip Fake SID (`srr` + `miniaudio` / P1 UART)

`sid-emu` emulates Parallax Propeller P1's `SRR_MultiSID_Server` (`0x0050..0x0055`, up to 6 SIDs / 18 voices) locally by listening for `srr` UDP datagrams, maintaining 6× 25-byte MOS 6581/8580 register shadows (`$D400–$D418`), and rendering real-time 48 kHz stereo audio with a zero-allocation C99 SID DSP ([sid_dsp.c](sid_dsp.c)) and [`miniaudio`](../vendor/miniaudio/miniaudio.h)—or live-forwarding to a physical Parallax P1 over `srr_serial` UART (`--uart`).

This lets you run and audition `lux` + `srr` UIs (such as `examples/sid_console`) with real audio output before connecting physical Propeller P1 hardware.

---

## Architecture

```text
┌────────────────────────┐   srr_udp (0x0050)   ┌─────────────────────────────────┐
│  lux sid_console / P1  │ ───────────────────> │            sid_emu              │
│  (25-byte $D400-$D418) │ <─────────────────── │  sid_dsp.c (3v + ADSR + SVF)    │
└────────────────────────┘   READ_REGS / ACK    │  -> sid_audio.c (miniaudio 48k) │
                                                └─────────────────────────────────┘
```

1. **`sid_console`** (or any `srr_sid` client) pulses 25-byte SID register dumps (`SRR_SID_OP_WRITE_DUMP`) or register/note operations over `srr_udp` to port `8888`, and can read back the running state via `SRR_SID_OP_READ_REGS` (`GET REG`).
2. **`sid_emu`** updates its 25-byte `$D400–$D418` register shadow and copies it to the `miniaudio` audio callback.
3. **`sid_dsp.c`** synthesizes 3× 24-bit phase accumulators (Triangle, Sawtooth, 12-bit PWM Pulse, 23-bit LFSR Noise, combined waveforms), Ring Mod, Hard Sync, per-voice ADSR envelopes, and a 2-pole State-Variable Filter (LP/BP/HP).

---

## Quick Start

```sh
# 1. Build lux + sid_console + sid_emu
make

# 2. Terminal 1: Start sid_emu (listens on SRR UDP :8888, 48 kHz NTSC audio)
make sid-emu

# 3. Terminal 2: Start the lux Elixir/WebSocket relay + sid_console
make gui
```

Open `http://localhost:4000` in your browser and play notes with `Z–M` / `Q–U` or click/drag the controls.

To inspect incoming register dumps without opening an audio device:

```sh
./build/sid_emu --stdout
```

---

## CLI Options

| Flag | Default | Description |
| :--- | :--- | :--- |
| `-p <port>` | `8888` | Local `srr_udp` port to bind |
| `--ntsc` | PAL (`985248.4` Hz) | Use NTSC SID clock (`1022727.1` Hz) |
| `--uart <dev>` | off | Forward `0x0050..0x0055` to a Parallax P1 over `srr_serial` UART (auto-falls back to local DSP if unplugged) |
| `--baud <rate>` | `115200` | UART baud rate when `--uart` is active |
| `--load <file>` | off | Load a 150-byte (`6×25`) binary register patch on startup |
| `--save <file>` | off | Save the 150-byte (`6×25`) binary register patch on exit |
| `--no-audio` | off | Run headless without opening a `miniaudio` playback device |
| `--stdout` / `--dry-run` | off | Implies `--no-audio`; print 25-byte hex register dumps to stdout |
| `--check` | — | Run built-in `WRITE_DUMP` / `READ_REGS` / DSP render self-test |

---

## Supported `srr_sid.h` Operations

- `0x0001` `SRR_SID_OP_WRITE_REG` — `[reg, val]`
- `0x0002` `SRR_SID_OP_WRITE_BATCH` — `[{reg, val}, ...]`
- `0x0003` `SRR_SID_OP_WRITE_DUMP` — 25-byte `$D400–$D418` block
- `0x0004` `SRR_SID_OP_RESET` / `0x0012` `SRR_SID_OP_RESET_ALL`
- `0x0005` `SRR_SID_OP_READ_REGS` — returns 25-byte shadow
- `0x0006` `SRR_SID_OP_NOTE_ON` — `[voice, note, wave, ad, sr]`
- `0x0007` `SRR_SID_OP_NOTE_OFF` — `[voice]`
- `0x0010` `SRR_SID_OP_MULTI_WRITE_REG` — `[chip, reg, val]`
- `0x0011` `SRR_SID_OP_MULTI_WRITE_BATCH` — `[{chip, reg, val}, ...]`
- `0x0013` `SRR_SID_OP_STEREO_PAN_NOTE` — `[note, wave, detune]` (SID #0 Left + SID #1 Right)
