# Honest Comparison: `srr + lux` vs. Similar UI Architectures

`lux` over `srr` is not a general-purpose desktop or rich-web widget toolkit. It is a **microkernel-style UI boundary** (12-byte inward photons, 14-byte clipped draw batches, zero heap allocation) designed for constrained microcontrollers, hardware consoles, and BEAM-supervised remote UIs.

---

## At-a-Glance Matrix

| System | Where UI State Lives | Wire Payload (Slider Drag) | Heap Alloc in Loop | Host / MCU Footprint | Best Fit |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **`srr + lux`** | Engine (C / MCU) | **~27 bytes** (14B hdr + 13B op) | **Zero** | Tiny (P1 / Cortex-M0 / ESP32) | Remote/mirrored hardware UIs, 115200-baud UART, OTP relays |
| **LVGL** | Local MCU RAM | N/A (local framebuffer) or full/dirty pixel rects | Optional / pool | Medium (tens of KB RAM + framebuffer) | Local SPI/RGB LCDs with rich built-in widgets & animations |
| **Dear ImGui** | Rebuilt every frame (C++) | N/A (GPU vertex buffers) | Dynamic vectors | Desktop / GPU | In-app dev tools, editors, high-FPS local dashboards |
| **Embedded HTTP + JSON + JS** | Split (MCU + Browser SPA) | Hundreds of bytes (JSON + WS/HTTP) | Heavy (TLS/HTTP/JSON) | Wi-Fi MCU (ESP32+) | Rich browser apps where MCU has plenty of RAM & TCP/IP |
| **Phoenix LiveView** | BEAM Server (DOM diff) | Hundreds of bytes (HTML diff) | BEAM processes | Server / Nerves Linux | Full web apps with HTML/CSS, forms, accessibility |
| **Scenic (BEAM)** | Elixir `Scenic.Graph` (OTP) | Graph / script updates to driver | BEAM processes | Nerves / Desktop GPU (GLFW/Skia) | Pure-Elixir 2D kiosks & embedded Linux touchscreens |
| **VNC (RFB) / Pixel Stream** | Remote App Framebuffer | Kilobytes (compressed pixel tiles) | Framebuffer | Linux / Desktop | Mirroring arbitrary existing GUI apps |
| **p5.js / raylib** | Your `setup()`/`draw()` loop | N/A (local 60 FPS canvas/GPU redraw) | Usually (JS / C) | Browser / Desktop GPU | Creative coding, games, audio-visual sketches |
| **Win32 C (`HWND`/`WndProc`)** | OS `HWND` + app structs | N/A (local GDI/Direct2D) | OS-managed | Windows desktop | Native Windows apps with `InvalidateRect` + `WM_PAINT` |
| **Tcl/Tk (`wish` / Canvas)** | Tk widget/canvas tree | Tcl commands (pipe) or in-proc | Tcl/Tk runtime | Desktop OS (X11/Win/macOS) | Rapid tool GUIs, `grid`/`pack` layouts, pipe-driven frontends |
| **QNX Photon microGUI** | Photon Server + Apps | IPC messages (local/Qnet) | Yes (OS processes) | QNX RTOS | Full embedded/industrial OS desktop & windowing |

---

## Detailed Trade-Offs

### 1. `srr + lux` vs. LVGL
- **Where `srr + lux` wins**:
  - LVGL couples widget state to a local framebuffer; mirroring an LVGL screen to a browser or over UART means shipping pixel tiles or running a separate web API.
  - `lux` keeps the display completely stateless: a browser tab connects, sends a 12-byte `LUX_IN_EXPOSE`, and receives ~4.8 KB of vector/text draw commands (for an 80-region synth UI), then ~27 bytes per slider move.
- **Where LVGL wins**:
  - LVGL has dozens of polished widgets out of the box (scrolling lists, charts, keyboards, anti-aliased fonts, themes, touch gestures, animations).
  - `lux` intentionally provides only 11 low-level draw opcodes (`0x01`–`0x0B`) and a flat `lux_region_t[]` table—you build your own controls.

### 2. `srr + lux` vs. Dear ImGui
- **Where `srr + lux` wins**:
  - ImGui is designed to re-evaluate the entire UI every frame (60 Hz) into GPU vertex buffers; it is not built for 115200-baud serial links or 8-bit/32-bit MCUs without a GPU.
  - `lux` is event-driven and dirty-region-based: if nothing changes, zero bytes cross the wire.
- **Where Dear ImGui wins**:
  - Rapidly building complex, dynamic layouts (trees, docking, tables, inspectors) with minimal boilerplate. `lux`'s static `lux_region_t[]` table is best for fixed-layout instrument panels and control surfaces.

### 3. `srr + lux` vs. Embedded Web UI (HTTP + JSON + JS SPA)
- **Where `srr + lux` wins**:
  - An HTTP/JSON/SPA stack requires writing and maintaining UI state in two places (firmware + JavaScript), plus parsing JSON on the MCU.
  - With `srr + lux`, the browser (`sinks/web/index.html`) is ~280 lines of generic `<canvas>` code with **zero application logic**—the exact same sink renders any `lux` app, and an Elixir OTP relay (`lux_relay.exs`) handles HTTP/WebSocket fan-out.
- **Where Embedded Web UI wins**:
  - Standard HTML/CSS layout, responsive mobile design, accessibility (screen readers), and browser devtools. `lux`'s `<canvas>` sink is fixed logical coordinates (e.g. `640×360`) with no DOM accessibility.

### 4. `srr + lux` vs. Phoenix LiveView
- **Where `srr + lux` wins**:
  - LiveView assumes UI state lives in Elixir on a BEAM node; if your real-time state lives in C firmware or a Propeller P1 Cog, `srr + lux` lets the C/MCU code own the UI table directly while Elixir acts purely as an OTP supervisor and binary router (`Srr.Wire`).
- **Where Phoenix LiveView wins**:
  - If your application logic is already in Elixir and you're targeting a web browser, LiveView gives you full HTML/CSS, forms, routing, and accessibility without writing any C UI code.

### 5. `srr + lux` vs. Scenic (BEAM Native 2D UI)
- **What feels familiar**:
  - Like `lux`, Scenic skips HTML/CSS/DOM in favor of 2D vector primitives (`rect`, `line`, `circle`, `text`) sent to decoupled display drivers (`scenic_driver_local`, remote drivers) under an OTP `Supervisor`.
- **Where `srr + lux` differs / wins**:
  - **C/MCU-owned UI state**: Scenic's `Scenic.Graph` and scene `GenServer`s require a BEAM VM; `lux` keeps the region table and state in zero-allocation C99 so it runs directly on bare-metal MCUs (like a Parallax P1 or Cortex-M0), using Elixir purely as the `Srr.Wire` supervisor and WebSocket relay.
  - **Ultra-thin wire & browser sink**: `lux` ships 12B inputs and ~27B dirty batches to any stateless sink (including a ~280-line browser `<canvas>`), without needing a Skia/GLFW driver.
- **Where Scenic wins**:
  - For Nerves/embedded-Linux kiosks where the app is already written in Elixir, Scenic provides a pure-Elixir declarative graph API, built-in components (buttons, sliders, text inputs), font metrics, and animations with zero C code.

### 6. `srr + lux` vs. p5.js / raylib
- **What feels familiar**:
  - `lux`'s 11 draw opcodes (`FILL_RECT`, `STROKE_RECT`, `LINE`, `POLYLINE`, `CIRCLE`, `TEXT`) map almost 1:1 to `p5.js` and `raylib` (`DrawRectangle`, `DrawLine`, `DrawCircle`, `DrawText`)—zero retained scene graph or CSS layout engine.
- **Where `srr + lux` differs / wins**:
  - `p5.js` and `raylib` redraw the entire frame every tick (`draw()` / `BeginDrawing()`) directly to a local GPU/canvas.
  - `lux` separates the **brain** (C/MCU) from the **canvas** (browser/OLED) over `srr`, emitting only clipped dirty regions when state changes (~27 bytes per slider move).
- **Where p5.js / raylib win**:
  - Full 2D/3D shaders, images, audio, and 60 FPS particle/animation loops with zero protocol plumbing.

### 7. `srr + lux` vs. Classic Win32 C GUIs (`HWND` / `WndProc` / GDI)
- **What feels familiar**:
  - If you've written raw C Win32 GUIs, `lux` is the exact same mental model stripped to bare metal:
    - `lux_region_t` $\approx$ a static, zero-alloc `HWND`
    - `on_region_input()` $\approx$ `WndProc` handling `WM_LBUTTONDOWN`, `WM_MOUSEMOVE`, `WM_KEYDOWN`
    - `LUX_REG_DIRTY` $\approx$ `InvalidateRect()`
    - `LUX_IN_EXPOSE` + `lux_begin_batch()` $\approx$ `WM_PAINT` + `BeginPaint()` (`rcPaint` scissor rect)
- **Where `srr + lux` differs / wins**:
  - Win32's `WndProc` and `HDC` GDI calls live in the same Windows process. `lux` puts `srr` between `WndProc` and `BeginPaint()`—so your C `WndProc` can run on a Parallax P1 or Linux daemon while `HDC` renders in any browser over Elixir/WebSockets.
- **Where Win32 wins**:
  - Built-in OS standard controls (`BUTTON`, `EDIT`, `LISTBOX`), menus, clipboard, and native desktop integration.

### 8. `srr + lux` vs. Tcl/Tk (`wish` / Tk Canvas)
- **What feels familiar**:
  - **Tk Canvas & `bindtags`**: `lux_region_t[]` feels a lot like a **Tk Canvas** with tagged items (`create rectangle/line/text`) and event bindings—and returning `LUX_EVT_PASS` vs. `LUX_EVT_CONSUMED` in `lux_route_input()` mirrors Tk's bindtag propagation (`continue` vs. `break`).
  - **Pipe-driven `wish` pattern**: Driving a `wish` GUI from a C program over stdin/stdout Tcl commands is the exact same decoupling philosophy as `sid_console` driving `index.html` over `lux` + `srr`.
- **Where `srr + lux` differs / wins**:
  - Tk's `wish` holds a full Tcl interpreter and retained canvas/widget tree on the display side. `lux` replaces Tcl text commands with a tiny binary protocol (`12B` input / `~27B` draw batch) and a **stateless** sink, so it works over 115200-baud UART or a browser WebSocket without shipping a runtime.
- **Where Tcl/Tk wins**:
  - Unbeatable for quick desktop tools: `pack`/`grid` geometry managers, rich text/tree/dialog widgets, and live REPL UI scripting in a few lines of Tcl.

### 9. `srr + lux` vs. QNX Photon microGUI (Its Ancestor)
- **What `lux` borrows from Photon**:
  - Front-to-back spatial event routing over flat regions, transparent `PASS` filter regions, `OPAQUE` click blocking, `EXPOSE` repaints, and Send/Receive/Reply (`srr`) decoupling between engine and display driver.
- **What `lux` intentionally leaves out**:
  - Photon was a full multi-process windowing system with a font server, window manager, and dynamic region tree. `lux` strips that down to a single static `lux_region_t[]` array and 11 draw opcodes so it fits on bare-metal microcontrollers.

---

## When Should You Choose `srr + lux`?

**Good fit:**
- Instrument panels, synth/DSP consoles, robotics telemetry, and hardware test rigs where **firmware/C owns the state**.
- Bandwidth-constrained links (UART, UDP, BLE/serial) where **27-byte updates** and **2-byte ACK flow control** matter.
- Systems using **Elixir/OTP as the supervision and WebSocket fan-out plane** in front of native C or MCU targets.

**Poor fit:**
- Text-heavy document apps, responsive web pages, or form-driven CRUD apps (use **Phoenix LiveView** or HTML/CSS).
- Rich local touchscreen consumer UIs with scrolling feeds and animations (use **LVGL**).
