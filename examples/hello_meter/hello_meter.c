/*
 * hello_meter — Minimal non-SID lux example (4 sliders + average meter).
 *
 * Demonstrates the core lux engine pattern in ~130 lines:
 *   static lux_region_t[] + lux_route_input() + lux_writer_t + lux_flow_t
 *   over srr_udp (service 0x0060).
 */

#include "lux/lux.h"
#include "lux/lux_srr.h"
#include "srr/srr_udp.h"
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { KIND_PANEL = 0, KIND_SLIDER = 1, KIND_METER = 2 };
enum { ID_BG = 1, ID_S1 = 10, ID_S2 = 11, ID_S3 = 12, ID_S4 = 13, ID_METER = 20 };

static lux_region_t regions[] = {
    { ID_BG,    0,   0,   0, 640, 360, LUX_REG_OPAQUE | LUX_REG_DIRTY,    KIND_PANEL,  0, 0, 0 },
    { ID_S1,    1,  40,  60, 420,  28, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_SLIDER, 0, 0, 16384 },
    { ID_S2,    1,  40, 110, 420,  28, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_SLIDER, 1, 0, 32768 },
    { ID_S3,    1,  40, 160, 420,  28, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_SLIDER, 2, 0, 49152 },
    { ID_S4,    1,  40, 210, 420,  28, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_SLIDER, 3, 0, 24576 },
    { ID_METER, 1, 520,  60,  64, 178, LUX_REG_DIRTY,                     KIND_METER,  0, 0, 30720 }
};

#define REGION_COUNT (sizeof(regions) / sizeof(regions[0]))

static lux_flow_t flow;
static uint16_t grab_id = 0;

static void update_meter(void) {
    uint32_t sum = 0;
    for (size_t i = 1; i <= 4; i++) sum += regions[i].value;
    regions[5].value = (uint16_t)(sum / 4u);
    regions[5].flags |= LUX_REG_DIRTY;
}

static void render_region(lux_writer_t *w, const lux_region_t *r, uint8_t flush) {
    lux_begin_batch(w, r, flush);
    if (r->kind == KIND_PANEL) {
        lux_emit_fill_rect(w, 0, r->x, r->y, r->w, r->h);
        lux_emit_text(w, 10, 0xFF, 2, 40, 20, "LUX HELLO METER", 15);
    } else if (r->kind == KIND_SLIDER) {
        lux_emit_hbar(w, 12, 8, r->x, r->y, r->w, r->h, r->value);
        lux_emit_stroke_rect(w, 5, r->x, r->y, r->w, r->h);
    } else if (r->kind == KIND_METER) {
        lux_emit_vbar(w, 11, 8, r->x, r->y, r->w, r->h, r->value);
        lux_emit_stroke_rect(w, 5, r->x, r->y, r->w, r->h);
    }
    lux_end_batch(w);
}

static int on_input(lux_region_t *hit, const lux_input_t *in, void *user) {
    (void)user;
    if (hit->kind != KIND_SLIDER || hit->w <= 0) return LUX_EVT_PASS;
    int32_t rel = in->x - hit->x;
    if (rel < 0) rel = 0;
    if (rel > hit->w) rel = hit->w;
    hit->value = (uint16_t)((rel * 65535) / hit->w);
    hit->flags |= LUX_REG_DIRTY;
    update_meter();
    return LUX_EVT_CONSUMED;
}

static size_t flush_dirty(uint8_t *out, size_t cap) {
    if (!lux_flow_can_flush(&flow)) { flow.dirty_pending = 1; return 0; }
    size_t dirty = 0;
    for (size_t i = 0; i < REGION_COUNT; i++) if (regions[i].flags & LUX_REG_DIRTY) dirty++;
    if (dirty == 0) return 0;

    lux_writer_t w;
    lux_writer_init(&w, out, cap);
    size_t emitted = 0;
    for (size_t i = 0; i < REGION_COUNT; i++) {
        if (!(regions[i].flags & LUX_REG_DIRTY)) continue;
        render_region(&w, &regions[i], (uint8_t)(++emitted == dirty));
        if (!w.overflow) regions[i].flags &= (uint8_t)~LUX_REG_DIRTY;
    }
    if (w.len > 0) lux_flow_on_flush(&flow);
    return w.len;
}

typedef struct { srr_udp_endpoint_t *srv; srr_udp_peer_t *peer; uint64_t last_tid; } ui_tr_t;

static int ui_send(void *ctx, const void *buf, size_t len) {
    ui_tr_t *t = (ui_tr_t *)ctx;
    return t->peer ? srr_udp_server_reply(t->srv, t->peer, t->last_tid, LUX_SRR_SVC_UI,
                                          LUX_SRR_OP_DRAW, buf, len, false) : -1;
}

int main(int argc, char **argv) {
    lux_flow_init(&flow);
    update_meter();

    if (argc > 1 && argv[1][0] == '-' && argv[1][1] == '-') {
        uint8_t pkt[1400];
        size_t full_bytes = flush_dirty(pkt, sizeof(pkt));
        lux_flow_on_ack(&flow);
        lux_input_t drag = { LUX_DIR_INPUT, LUX_IN_POINTER_DOWN, 0, 250, 74, 1, 0 };
        lux_route_input(regions, REGION_COUNT, &drag, on_input, NULL);
        size_t delta_bytes = flush_dirty(pkt, sizeof(pkt));
        printf("lux hello_meter self-check OK (full=%zu B, delta=%zu B)\n", full_bytes, delta_bytes);
        return (full_bytes > 0 && delta_bytes > 0 && delta_bytes < 100) ? 0 : 1;
    }

    uint16_t port = (argc > 1) ? (uint16_t)atoi(argv[1]) : 9100u;
    int watch_stdin = (argc > 2 && strcmp(argv[2], "--parent-stdin") == 0);
    srr_udp_config_t cfg;
    srr_udp_default_config(&cfg);
    srr_udp_endpoint_t *srv = srr_udp_server_create(port, &cfg);
    if (!srv) return 1;

    ui_tr_t tr = { srv, NULL, 0 };
    uint8_t rx[256], tx[1400];
    srr_wire_header_t hdr;
    size_t rlen = 0;

    printf("hello_meter listening on srr_udp :%u svc=0x%04X\n", port, LUX_SRR_SVC_UI);
    for (;;) {
        if (watch_stdin) {
            struct pollfd pfd = { .fd = STDIN_FILENO, .events = POLLIN, .revents = 0 };
            if (poll(&pfd, 1, 0) > 0 && (pfd.revents & (POLLHUP | POLLERR))) break;
            if (pfd.revents & POLLIN) {
                char tmp[16];
                if (read(STDIN_FILENO, tmp, sizeof(tmp)) <= 0) break;
            }
        }
        srr_udp_peer_t *p = NULL;
        if (srr_udp_server_receive(srv, &hdr, rx, sizeof(rx), &rlen, &p, 33) == 0) {
            if (tr.peer) srr_udp_peer_free(tr.peer);
            tr.peer = p;
            tr.last_tid = hdr.trans_id;
            lux_input_t in;
            if (lux_read_input(rx, rlen, &in) == 0) {
                if (in.type == LUX_IN_ACK) lux_flow_on_ack(&flow);
                else if (in.type == LUX_IN_EXPOSE) { lux_flow_on_expose(&flow); lux_mark_all_dirty(regions, REGION_COUNT); }
                else if (in.type == LUX_IN_POINTER_UP) grab_id = 0;
                else if (in.type == LUX_IN_POINTER_MOVE && grab_id != 0) {
                    for (size_t i = 0; i < REGION_COUNT; i++) if (regions[i].id == grab_id) on_input(&regions[i], &in, NULL);
                } else {
                    lux_region_t *h = lux_hit_test(regions, REGION_COUNT, in.x, in.y);
                    if (in.type == LUX_IN_POINTER_DOWN && h && h->kind == KIND_SLIDER) grab_id = h->id;
                    lux_route_input(regions, REGION_COUNT, &in, on_input, NULL);
                }
            }
        }
        if (tr.peer) {
            size_t n = flush_dirty(tx, sizeof(tx));
            if (n > 0) ui_send(&tr, tx, n);
        }
    }
    srr_udp_close(srv);
    return 0;
}
