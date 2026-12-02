/*
 * sid-emu — Local 6-Chip MOS 6581/8580 SID Emulator over SRR UDP + miniaudio
 *
 * Mirrors Parallax Propeller P1's SRR_MultiSID_Server (up to 6 SIDs / 18 voices)
 * on SRR service IDs 0x0050..0x0055, rendering 48 kHz stereo audio via sid_dsp.c
 * and miniaudio.
 */

#define _POSIX_C_SOURCE 200809L
#include "sid_audio.h"
#include "sid_dsp.h"
#include "srr/srr_serial.h"
#include "srr/srr_sid.h"
#include "srr/srr_udp.h"
#include "srr/srr_wire.h"

#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Optional capability query & reverse telemetry pulse opcodes */
#define SID_EMU_OP_IDENTIFY  0x0014U
#define LUX_SRR_SVC_UI       0x0060U
#define LUX_SRR_OP_TELEMETRY 0x0015U

enum {
    SID_BACKEND_HEADLESS = 0,
    SID_BACKEND_EMU      = 1,
    SID_BACKEND_P1_UART  = 2
};

typedef struct {
    uint8_t regs[SRR_SID_MAX_CHIPS][SRR_SID_NUM_REGS];
    double  clock_hz; /* PAL: 985248.4, NTSC: 1022727.1 */
} sid_emu_state_t;

static volatile sig_atomic_t g_running = 1;

static void on_sigint(int sig) {
    (void)sig;
    g_running = 0;
}

static void state_init(sid_emu_state_t *st, double clock_hz) {
    memset(st, 0, sizeof(*st));
    st->clock_hz = clock_hz;
}

static int handle_sid_op(
    sid_emu_state_t *st,
    uint8_t chip,
    uint16_t op,
    const uint8_t *payload,
    size_t plen,
    uint8_t *reply_buf,
    size_t *reply_len
) {
    *reply_len = 0;
    if (chip >= SRR_SID_MAX_CHIPS) return -1;

    switch (op) {
        case SRR_SID_OP_WRITE_REG: {
            if (plen < 2) return -1;
            uint8_t reg = payload[0];
            uint8_t val = payload[1];
            if (reg < SRR_SID_NUM_REGS) st->regs[chip][reg] = val;
            reply_buf[0] = 0;
            *reply_len = 1;
            return 0;
        }
        case SRR_SID_OP_WRITE_BATCH: {
            uint8_t count = 0;
            for (size_t i = 0; i + 1 < plen; i += 2) {
                uint8_t reg = payload[i];
                uint8_t val = payload[i + 1];
                if (reg < SRR_SID_NUM_REGS) {
                    st->regs[chip][reg] = val;
                    count++;
                }
            }
            reply_buf[0] = count;
            *reply_len = 1;
            return 0;
        }
        case SRR_SID_OP_WRITE_DUMP: {
            if (plen < SRR_SID_NUM_REGS) return -1;
            memcpy(st->regs[chip], payload, SRR_SID_NUM_REGS);
            reply_buf[0] = 0;
            *reply_len = 1;
            return 0;
        }
        case SRR_SID_OP_RESET: {
            memset(st->regs[chip], 0, SRR_SID_NUM_REGS);
            reply_buf[0] = 0;
            *reply_len = 1;
            return 0;
        }
        case SRR_SID_OP_READ_REGS: {
            memcpy(reply_buf, st->regs[chip], SRR_SID_NUM_REGS);
            *reply_len = SRR_SID_NUM_REGS;
            return 0;
        }
        case SRR_SID_OP_NOTE_ON: {
            if (plen < 5) return -1;
            uint8_t voice = payload[0];
            uint8_t note  = payload[1];
            uint8_t wave  = payload[2];
            uint8_t ad    = payload[3];
            uint8_t sr    = payload[4];
            if (voice >= 3) return -1;
            uint16_t f = srr_sid_freq_midi(note);
            size_t base = (size_t)voice * 7u;
            st->regs[chip][base + 0] = (uint8_t)(f & 0xFFu);
            st->regs[chip][base + 1] = (uint8_t)(f >> 8);
            st->regs[chip][base + 4] = (uint8_t)((wave & 0xF0u) | SRR_SID_CR_GATE);
            st->regs[chip][base + 5] = ad;
            st->regs[chip][base + 6] = sr;
            reply_buf[0] = 0;
            *reply_len = 1;
            return 0;
        }
        case SRR_SID_OP_NOTE_OFF: {
            if (plen < 1) return -1;
            uint8_t voice = payload[0];
            if (voice >= 3) return -1;
            st->regs[chip][(size_t)voice * 7u + 4] &= (uint8_t)~SRR_SID_CR_GATE;
            reply_buf[0] = 0;
            *reply_len = 1;
            return 0;
        }
        case SRR_SID_OP_MULTI_WRITE_REG: {
            if (plen < 3) return -1;
            uint8_t c   = payload[0];
            uint8_t reg = payload[1];
            uint8_t val = payload[2];
            if (c >= SRR_SID_MAX_CHIPS) return -1;
            if (reg < SRR_SID_NUM_REGS) st->regs[c][reg] = val;
            reply_buf[0] = 0;
            *reply_len = 1;
            return 0;
        }
        case SRR_SID_OP_MULTI_WRITE_BATCH: {
            uint8_t count = 0;
            for (size_t i = 0; i + 2 < plen; i += 3) {
                uint8_t c   = payload[i];
                uint8_t reg = payload[i + 1];
                uint8_t val = payload[i + 2];
                if (c < SRR_SID_MAX_CHIPS && reg < SRR_SID_NUM_REGS) {
                    st->regs[c][reg] = val;
                    count++;
                }
            }
            reply_buf[0] = count;
            *reply_len = 1;
            return 0;
        }
        case SRR_SID_OP_RESET_ALL: {
            memset(st->regs, 0, sizeof(st->regs));
            reply_buf[0] = 0;
            *reply_len = 1;
            return 0;
        }
        case SRR_SID_OP_STEREO_PAN_NOTE: {
            if (plen < 3) return -1;
            uint8_t note   = payload[0];
            uint8_t wave   = payload[1];
            uint8_t detune = payload[2];
            uint16_t f_l = srr_sid_freq_midi(note);
            uint16_t f_r = (uint16_t)((uint32_t)f_l + detune);
            st->regs[0][0] = (uint8_t)(f_l & 0xFFu);
            st->regs[0][1] = (uint8_t)(f_l >> 8);
            st->regs[0][4] = (uint8_t)((wave & 0xF0u) | SRR_SID_CR_GATE);
            st->regs[0][5] = 0x19;
            st->regs[0][6] = 0xA6;
            st->regs[0][0x18] = (st->regs[0][0x18] & 0xF0u) | 0x0Fu;

            st->regs[1][0] = (uint8_t)(f_r & 0xFFu);
            st->regs[1][1] = (uint8_t)(f_r >> 8);
            st->regs[1][4] = (uint8_t)((wave & 0xF0u) | SRR_SID_CR_GATE);
            st->regs[1][5] = 0x19;
            st->regs[1][6] = 0xA6;
            st->regs[1][0x18] = (st->regs[1][0x18] & 0xF0u) | 0x0Fu;
            reply_buf[0] = 0;
            *reply_len = 1;
            return 0;
        }
        default:
            return -1;
    }
}

static void print_regs(uint8_t chip, const uint8_t regs[SRR_SID_NUM_REGS]) {
    printf("[chip %u] ", (unsigned)chip);
    for (size_t i = 0; i < SRR_SID_NUM_REGS; i++) {
        printf("%02X%c", regs[i], (i + 1 == SRR_SID_NUM_REGS) ? '\n' : ' ');
    }
    fflush(stdout);
}

static int parent_stdin_closed(void) {
    struct pollfd pfd = { .fd = STDIN_FILENO, .events = POLLIN, .revents = 0 };
    if (poll(&pfd, 1, 0) > 0) {
        if (pfd.revents & (POLLHUP | POLLERR | POLLNVAL)) return 1;
        if (pfd.revents & POLLIN) {
            char b;
            if (read(STDIN_FILENO, &b, 1) <= 0) return 1;
        }
    }
    return 0;
}

static int run_self_check(void) {
    sid_emu_state_t st;
    state_init(&st, 985248.4);

    uint8_t dump[25] = {
        0x2B, 0x11, 0x00, 0x08, 0x41, 0x19, 0xA6,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x88, 0x71, 0x1F
    };
    uint8_t reply[32];
    size_t rlen = 0;
    if (handle_sid_op(&st, 0, SRR_SID_OP_WRITE_DUMP, dump, sizeof(dump), reply, &rlen) != 0) {
        return 1;
    }

    /* Multi-chip write to chip 2 (0x0052) */
    uint8_t mw[3] = { 2, 0x18, 0x0F };
    if (handle_sid_op(&st, 0, SRR_SID_OP_MULTI_WRITE_REG, mw, sizeof(mw), reply, &rlen) != 0) {
        return 1;
    }

    uint8_t readback[32];
    if (handle_sid_op(&st, 2, SRR_SID_OP_READ_REGS, NULL, 0, readback, &rlen) != 0 ||
        rlen != SRR_SID_NUM_REGS || readback[0x18] != 0x0F) {
        fprintf(stderr, "self-check failed: multi-chip READ_REGS mismatch\n");
        return 1;
    }

    sid_dsp_t dsp;
    sid_dsp_init(&dsp, 48000u, 985248.4);
    float stereo[256];
    sid_dsp_render(&dsp, st.regs[0], stereo, 128);
    float peak = 0.0f;
    for (size_t i = 0; i < 256; i++) {
        float a = fabsf(stereo[i]);
        if (a > peak) peak = a;
    }
    if (peak <= 0.001f) {
        fprintf(stderr, "self-check failed: SID DSP rendered silence (peak=%.6f)\n", peak);
        return 1;
    }

    printf("sid_emu self-check OK (6 chips / 18 voices, DSP peak: %.3f)\n", peak);
    return 0;
}

int main(int argc, char **argv) {
    uint16_t srr_port = SRR_UDP_DEFAULT_PORT; /* 8888 */
    uint16_t ui_port  = 9100u;
    const char *uart_dev = NULL;
    const char *load_path = NULL;
    const char *save_path = NULL;
    uint32_t uart_baud = 115200u;
    int use_audio = 1;
    int log_regs = 0;
    int watch_stdin = 0;
    double clock_hz = 985248.4; /* PAL default; --ntsc switches to 1022727.1 */

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--check") == 0) {
            return run_self_check();
        } else if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            srr_port = (uint16_t)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--ui-port") == 0 && i + 1 < argc) {
            ui_port = (uint16_t)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--uart") == 0 && i + 1 < argc) {
            uart_dev = argv[++i];
        } else if (strcmp(argv[i], "--baud") == 0 && i + 1 < argc) {
            uart_baud = (uint32_t)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--load") == 0 && i + 1 < argc) {
            load_path = argv[++i];
        } else if (strcmp(argv[i], "--save") == 0 && i + 1 < argc) {
            save_path = argv[++i];
        } else if (strcmp(argv[i], "--no-audio") == 0) {
            use_audio = 0;
        } else if (strcmp(argv[i], "--stdout") == 0 || strcmp(argv[i], "--dry-run") == 0) {
            use_audio = 0;
            log_regs = 1;
        } else if (strcmp(argv[i], "--ntsc") == 0) {
            clock_hz = 1022727.1;
        } else if (strcmp(argv[i], "--parent-stdin") == 0) {
            watch_stdin = 1;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            printf("Usage: %s [-p srr_udp_port] [--uart /dev/ttyUSB0] [--baud 115200] [--load file] [--save file] [--ntsc] [--no-audio] [--stdout] [--parent-stdin] [--check]\n", argv[0]);
            return 0;
        }
    }

    signal(SIGINT, on_sigint);
    signal(SIGTERM, on_sigint);

    srr_udp_config_t cfg;
    srr_udp_default_config(&cfg);
    cfg.port = srr_port;
    cfg.default_timeout_ms = 50;

    srr_udp_endpoint_t *srv = srr_udp_server_create(srr_port, &cfg);
    if (!srv) {
        fprintf(stderr, "sid_emu: failed to bind SRR UDP port %u\n", (unsigned)srr_port);
        return 1;
    }

    sid_audio_t *audio = NULL;
    if (use_audio) {
        audio = sid_audio_start(48000u, clock_hz);
        if (!audio) {
            fprintf(stderr, "sid_emu: failed to start miniaudio playback device\n");
            srr_udp_close(srv);
            return 1;
        }
        fprintf(stderr, "sid_emu: miniaudio 48kHz 6-chip SID DSP active (18 voices)\n");
    }

    srr_serial_port_t *p1_uart = NULL;
    srr_serial_config_t serial_cfg;
    srr_serial_default_config(&serial_cfg);
    serial_cfg.baud_rate = uart_baud;
    serial_cfg.read_timeout_ms = 100;

    if (uart_dev) {
        p1_uart = srr_serial_open(uart_dev, &serial_cfg);
        if (p1_uart) {
            fprintf(stderr, "sid_emu: connected to Parallax P1 UART at %s (%u baud)\n",
                    uart_dev, (unsigned)uart_baud);
        } else {
            fprintf(stderr, "sid_emu: %s not ready yet; using local audio until P1 connects\n",
                    uart_dev);
        }
    }

    fprintf(stderr, "sid_emu: listening for SRR_SVC_SID 0x%04X..0x%04X on UDP :%u\n",
            SRR_SVC_SID_BASE, SRR_SVC_SID_BASE + SRR_SID_MAX_CHIPS - 1, (unsigned)srr_port);

    srr_udp_config_t ucfg;
    srr_udp_default_config(&ucfg);
    srr_udp_endpoint_t *ui_pulse_ep = srr_udp_client_create("127.0.0.1", ui_port, &ucfg);

    sid_emu_state_t st;
    state_init(&st, clock_hz);

    if (load_path) {
        FILE *fp = fopen(load_path, "rb");
        if (fp) {
            size_t got = fread(st.regs, 1, sizeof(st.regs), fp);
            fclose(fp);
            if (got == sizeof(st.regs)) {
                fprintf(stderr, "sid_emu: loaded %zu-byte 6-chip patch from %s\n", got, load_path);
                if (audio) {
                    for (uint8_t c = 0; c < SRR_SID_MAX_CHIPS; c++) {
                        sid_audio_update_chip(audio, c, st.regs[c]);
                    }
                }
            }
        }
    }

    uint8_t payload[512];
    uint8_t reply[64];
    int uart_probe_ticks = 0;
    int telem_ticks = 0;

    while (g_running) {
        if (watch_stdin && parent_stdin_closed()) {
            break;
        }

        if (uart_dev && !p1_uart && ++uart_probe_ticks >= 20) {
            uart_probe_ticks = 0;
            p1_uart = srr_serial_open(uart_dev, &serial_cfg);
            if (p1_uart) {
                fprintf(stderr, "sid_emu: live-swapped to Parallax P1 UART at %s (%u baud)\n",
                        uart_dev, (unsigned)uart_baud);
                if (audio) {
                    uint8_t zero[SRR_SID_NUM_REGS] = {0};
                    for (uint8_t c = 0; c < SRR_SID_MAX_CHIPS; c++) {
                        sid_audio_update_chip(audio, c, zero);
                    }
                }
            }
        }

        srr_wire_header_t hdr;
        size_t plen = 0;
        srr_udp_peer_t *peer = NULL;

        int rc = srr_udp_server_receive(srv, &hdr, payload, sizeof(payload), &plen, &peer, 50);
        if (rc != 0) {
            if (ui_pulse_ep && (++telem_ticks >= 2 || audio != NULL)) {
                uint8_t telem[20];
                int8_t scope[16];
                sid_audio_get_scope(audio, scope);
                int has_sig = 0;
                for (int i = 0; i < 16; i++) {
                    if (scope[i] != 0) { has_sig = 1; break; }
                }
                if (has_sig || telem_ticks >= 10) {
                    telem_ticks = 0;
                    telem[0] = p1_uart ? SID_BACKEND_P1_UART : (audio ? SID_BACKEND_EMU : SID_BACKEND_HEADLESS);
                    telem[1] = SRR_SID_MAX_CHIPS;
                    telem[2] = 3;
                    telem[3] = (clock_hz > 1000000.0) ? 1u : 0u;
                    memcpy(telem + 4, scope, 16);
                    srr_udp_pulse(ui_pulse_ep, LUX_SRR_SVC_UI, LUX_SRR_OP_TELEMETRY, telem, sizeof(telem));
                }
            }
            continue;
        }

        if (hdr.service_id < SRR_SVC_SID_BASE ||
            hdr.service_id >= SRR_SVC_SID_BASE + SRR_SID_MAX_CHIPS) {
            if (hdr.msg_type == SRR_WIRE_REQUEST && peer) {
                srr_udp_server_reply(srv, peer, hdr.trans_id, hdr.service_id, hdr.operation_id, NULL, 0, true);
            }
            srr_udp_peer_free(peer);
            continue;
        }

        uint8_t chip = (uint8_t)(hdr.service_id - SRR_SVC_SID_BASE);
        size_t rlen = 0;
        int ok = 0;

        if (hdr.operation_id == SID_EMU_OP_IDENTIFY) {
            reply[0] = p1_uart ? SID_BACKEND_P1_UART : (audio ? SID_BACKEND_EMU : SID_BACKEND_HEADLESS);
            reply[1] = SRR_SID_MAX_CHIPS;
            reply[2] = 3;
            reply[3] = (clock_hz > 1000000.0) ? 1u : 0u;
            rlen = 4;
            ok = 1;
            if (hdr.msg_type == SRR_WIRE_REQUEST && peer) {
                srr_udp_server_reply(srv, peer, hdr.trans_id, hdr.service_id, hdr.operation_id,
                                     reply, rlen, false);
            }
            srr_udp_peer_free(peer);
            continue;
        }

        /* Forward to Parallax P1 over UART if connected; otherwise handle locally */
        if (p1_uart) {
            int src_rc;
            if (hdr.msg_type == SRR_WIRE_REQUEST) {
                src_rc = srr_serial_request(p1_uart, hdr.service_id, hdr.operation_id,
                                            payload, plen, reply, sizeof(reply), &rlen, 150);
            } else {
                src_rc = srr_serial_pulse(p1_uart, hdr.service_id, hdr.operation_id,
                                          payload, plen);
            }
            if (src_rc == 0) {
                ok = 1;
                /* Keep local shadow in sync for seamless fallback */
                if (hdr.operation_id != SRR_SID_OP_READ_REGS) {
                    uint8_t tmp[64];
                    size_t tlen = 0;
                    handle_sid_op(&st, chip, hdr.operation_id, payload, plen, tmp, &tlen);
                } else if (rlen >= SRR_SID_NUM_REGS) {
                    memcpy(st.regs[chip], reply, SRR_SID_NUM_REGS);
                }
            } else if (src_rc == -2) {
                fprintf(stderr, "sid_emu: P1 UART disconnected; falling back to local DSP\n");
                srr_serial_close(p1_uart);
                p1_uart = NULL;
            }
        }

        if (!p1_uart) {
            ok = (handle_sid_op(&st, chip, hdr.operation_id, payload, plen, reply, &rlen) == 0);
        }

        if (hdr.msg_type == SRR_WIRE_REQUEST && peer) {
            srr_udp_server_reply(srv, peer, hdr.trans_id, hdr.service_id, hdr.operation_id,
                                 ok ? reply : NULL, ok ? rlen : 0, !ok);
        }
        srr_udp_peer_free(peer);

        if (ok && !p1_uart) {
            if (audio) {
                if (hdr.operation_id == SRR_SID_OP_MULTI_WRITE_REG ||
                    hdr.operation_id == SRR_SID_OP_MULTI_WRITE_BATCH ||
                    hdr.operation_id == SRR_SID_OP_RESET_ALL ||
                    hdr.operation_id == SRR_SID_OP_STEREO_PAN_NOTE) {
                    for (uint8_t c = 0; c < SRR_SID_MAX_CHIPS; c++) {
                        sid_audio_update_chip(audio, c, st.regs[c]);
                    }
                } else {
                    sid_audio_update_chip(audio, chip, st.regs[chip]);
                }
            }
            if (log_regs) {
                print_regs(chip, st.regs[chip]);
            }
        }
    }

    if (save_path) {
        FILE *fp = fopen(save_path, "wb");
        if (fp) {
            fwrite(st.regs, 1, sizeof(st.regs), fp);
            fclose(fp);
            fprintf(stderr, "sid_emu: saved 6-chip patch to %s\n", save_path);
        }
    }

    if (ui_pulse_ep) srr_udp_close(ui_pulse_ep);
    if (p1_uart) srr_serial_close(p1_uart);
    if (audio) sid_audio_stop(audio);
    srr_udp_close(srv);
    return 0;
}
