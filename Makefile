CC        ?= cc
CFLAGS    ?= -std=c99 -O2 -Wall -Wextra -Wpedantic
DEPFLAGS   = -MMD -MP
INC        = -Iinclude -Ivendor/srr/include -Ivendor/srr/include/srr -Ivendor/miniaudio
BUILD      = build
VERSION   := $(shell cat VERSION)
SRR_DIR   ?= ../srr
SID_CLOCK ?= --ntsc
UART      ?= /dev/ttyUSB0
BAUD      ?= 115200

LIB_OBJS     = $(BUILD)/lux_core.o $(BUILD)/lux_srr.o
SRR_NET_SRCS = vendor/srr/src/srr_udp.c vendor/srr/src/srr_wire.c
SRR_EMU_SRCS = $(SRR_NET_SRCS) vendor/srr/src/srr_serial.c
EMU_OBJS     = $(BUILD)/sid_dsp.o $(BUILD)/sid_audio.o $(BUILD)/miniaudio.o

.DEFAULT_GOAL := help
.PHONY: help all version test test-e2e test-elixir gui hello-gui raylib-sink demo tui console sid-emu sid-emu-pal sid-emu-stdout sid-p1 sync-srr clean-stale clean

help:
	@echo "lux v$(VERSION) targets:"
	@echo "  make all             Build liblux.a, sid_console, sid_tui, and sid_emu"
	@echo "  make test            Run unit tests and --check self-tests"
	@echo "  make test-e2e        Run Python srr_udp end-to-end test (sid_console <-> sid_emu)"
	@echo "  make test-elixir     Run Elixir Srr.Wire binary codec self-check"
	@echo "  make sid-emu         Start 6-chip miniaudio SID emulator (NTSC, UDP :8888)"
	@echo "  make sid-emu-pal     Start 6-chip miniaudio SID emulator (PAL, UDP :8888)"
	@echo "  make sid-emu-stdout  Run sid_emu headless and print register dumps"
	@echo "  make sid-p1          Bridge UDP :8888 to Parallax P1 UART (UART=$(UART), BAUD=$(BAUD))"
	@echo "  make gui             Start Elixir OTP relay + Web GUI (http://localhost:4000)"
	@echo "  make hello-gui       Start Elixir OTP relay + minimal hello_meter demo (:4000)"
	@echo "  make raylib-sink     Build optional native raylib sink (requires libraylib)"
	@echo "  make tui             Run 80x24 ANSI TUI (simultaneously with Web GUI)"
	@echo "  make console         Run sid_console standalone on srr_udp :9100"
	@echo "  make version         Print version"
	@echo "  make sync-srr        Copy srr C sources from SRR_DIR=$(SRR_DIR) into vendor/srr"
	@echo "  make clean-stale     Kill any leftover sid_console / sid_emu / lux_relay processes"
	@echo "  make clean           Remove build artifacts"
	@echo ""
	@echo "Demo quickstart (3 terminals):"
	@echo "  1. make sid-emu      # 6-chip SID server on srr_udp :8888 (or make sid-p1)"
	@echo "  2. make gui          # Elixir OTP relay + Web GUI -> http://localhost:4000"
	@echo "  3. make tui          # Simultaneous 80x24 ANSI TUI (optional)"

all: $(BUILD)/liblux.a $(BUILD)/hello_meter $(BUILD)/sid_console $(BUILD)/sid_tui $(BUILD)/sid_emu

version:
	@echo "lux v$(VERSION)"

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/lux_core.o: src/lux_core.c | $(BUILD)
	$(CC) $(CFLAGS) $(DEPFLAGS) $(INC) -c $< -o $@

$(BUILD)/lux_srr.o: src/lux_srr.c | $(BUILD)
	$(CC) $(CFLAGS) $(DEPFLAGS) $(INC) -c $< -o $@

$(BUILD)/liblux.a: $(LIB_OBJS)
	$(AR) rcs $@ $^

$(BUILD)/hello_meter_ui.h: examples/hello_meter/hello_meter.lux tools/luxgen.py | $(BUILD)
	python3 tools/luxgen.py --strict $< -o $@

$(BUILD)/hello_meter: examples/hello_meter/hello_meter.c $(BUILD)/hello_meter_ui.h $(BUILD)/liblux.a $(SRR_NET_SRCS) | $(BUILD)
	$(CC) $(CFLAGS) $(DEPFLAGS) $(INC) -I$(BUILD) $< $(BUILD)/liblux.a $(SRR_NET_SRCS) -o $@

$(BUILD)/sid_console_ui.h: examples/sid_console/sid_console.lux tools/luxgen.py | $(BUILD)
	python3 tools/luxgen.py --strict $< -o $@

$(BUILD)/sid_console: examples/sid_console/sid_console.c $(BUILD)/sid_console_ui.h $(BUILD)/liblux.a $(SRR_NET_SRCS) | $(BUILD)
	$(CC) $(CFLAGS) $(DEPFLAGS) $(INC) -I$(BUILD) $< $(BUILD)/liblux.a $(SRR_NET_SRCS) -lm -o $@

$(BUILD)/sid_tui_ui.h: examples/sid_tui/sid_tui.lux tools/luxgen.py | $(BUILD)
	python3 tools/luxgen.py --strict $< -o $@

$(BUILD)/sid_tui: examples/sid_tui/sid_tui.c $(BUILD)/sid_tui_ui.h $(BUILD)/liblux.a $(SRR_NET_SRCS) | $(BUILD)
	$(CC) $(CFLAGS) $(DEPFLAGS) $(INC) -I$(BUILD) $< $(BUILD)/liblux.a $(SRR_NET_SRCS) -lm -o $@

$(BUILD)/sid_dsp.o: sid-emu/sid_dsp.c | $(BUILD)
	$(CC) $(CFLAGS) $(DEPFLAGS) -Isid-emu -c $< -o $@

$(BUILD)/sid_audio.o: sid-emu/sid_audio.c | $(BUILD)
	$(CC) $(CFLAGS) $(DEPFLAGS) -Isid-emu -Ivendor/miniaudio -c $< -o $@

$(BUILD)/miniaudio.o: sid-emu/miniaudio_impl.c | $(BUILD)
	$(CC) -std=c99 -O2 $(DEPFLAGS) -Ivendor/miniaudio -c $< -o $@

$(BUILD)/sid_emu: sid-emu/sid_emu.c $(EMU_OBJS) $(SRR_EMU_SRCS) | $(BUILD)
	$(CC) $(CFLAGS) $(DEPFLAGS) $(INC) -Isid-emu $< $(EMU_OBJS) $(SRR_EMU_SRCS) -lpthread -lm -ldl -o $@

$(BUILD)/test_lux_core: tests/test_lux_core.c $(BUILD)/lux_core.o $(BUILD)/lux_srr.o | $(BUILD)
	$(CC) $(CFLAGS) $(DEPFLAGS) $(INC) $< $(BUILD)/lux_core.o $(BUILD)/lux_srr.o -o $@

test: $(BUILD)/test_lux_core $(BUILD)/hello_meter $(BUILD)/sid_console $(BUILD)/sid_tui $(BUILD)/sid_emu
	python3 tests/test_luxgen.py
	./build/test_lux_core
	./$(BUILD)/hello_meter --check
	./$(BUILD)/sid_console --check
	./$(BUILD)/sid_tui --check
	./$(BUILD)/sid_emu --check

test-e2e: $(BUILD)/hello_meter $(BUILD)/sid_console $(BUILD)/sid_emu
	python3 tests/test_e2e.py

test-elixir:
	elixir sinks/web/lux_relay.exs --check

sid-emu: $(BUILD)/sid_emu
	./$(BUILD)/sid_emu $(SID_CLOCK)

sid-emu-pal: $(BUILD)/sid_emu
	./$(BUILD)/sid_emu

sid-emu-stdout: $(BUILD)/sid_emu
	./$(BUILD)/sid_emu --stdout

sid-p1: $(BUILD)/sid_emu
	./$(BUILD)/sid_emu $(SID_CLOCK) --uart $(UART) --baud $(BAUD)

console: $(BUILD)/sid_console
	./$(BUILD)/sid_console

gui: $(BUILD)/sid_console
	elixir sinks/web/lux_relay.exs

hello-gui: $(BUILD)/hello_meter
	LUX_ENGINE=$(CURDIR)/$(BUILD)/hello_meter elixir sinks/web/lux_relay.exs

raylib-sink: $(SRR_NET_SRCS) | $(BUILD)
	$(CC) $(CFLAGS) $(DEPFLAGS) $(INC) sinks/raylib/lux_raylib.c $(SRR_NET_SRCS) $(shell pkg-config --cflags --libs raylib 2>/dev/null || echo "-lraylib") -lm -o $(BUILD)/lux_raylib

demo: gui

tui: $(BUILD)/sid_tui
	./$(BUILD)/sid_tui

sync-srr:
	./scripts/sync_srr.sh $(SRR_DIR)

clean-stale:
	-pkill -f "build/sid_console" 2>/dev/null || true
	-pkill -f "build/sid_emu" 2>/dev/null || true
	-pkill -f "sinks/web/lux_relay.exs" 2>/dev/null || true

clean:
	rm -rf $(BUILD)

-include $(wildcard $(BUILD)/*.d)
