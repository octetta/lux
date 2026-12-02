#include "lux/lux.h"
#include "lux/lux_srr.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static int spy_count = 0;

static int spy_filter_cb(lux_region_t *r, const lux_input_t *in, void *user) {
    (void)r;
    (void)in;
    (void)user;
    spy_count++;
    return LUX_EVT_PASS;
}

static int target_cb(lux_region_t *r, const lux_input_t *in, void *user) {
    (void)in;
    *(uint16_t *)user = r->id;
    return LUX_EVT_CONSUMED;
}

static int route_dispatch(lux_region_t *r, const lux_input_t *in, void *user) {
    if (r->id == 3) return spy_filter_cb(r, in, user);
    return target_cb(r, in, user);
}

typedef struct {
    uint8_t  last_buf[64];
    size_t   last_len;
    uint16_t last_svc;
} mock_srr_t;

static int mock_srr_tx(void *transport, uint16_t service_id, const void *buf, size_t len) {
    mock_srr_t *m = (mock_srr_t *)transport;
    if (len > sizeof(m->last_buf)) return -1;
    memcpy(m->last_buf, buf, len);
    m->last_len = len;
    m->last_svc = service_id;
    return 0;
}

static int mock_srr_rx(void *transport, uint16_t service_id, void *buf, size_t cap, size_t *out_len) {
    mock_srr_t *m = (mock_srr_t *)transport;
    if (service_id != m->last_svc || m->last_len > cap) return -1;
    memcpy(buf, m->last_buf, m->last_len);
    *out_len = m->last_len;
    return 0;
}

int main(void) {
    /* Alignment-safe input wire round-trip */
    uint8_t wire_in[LUX_INPUT_WIRE_SIZE];
    lux_input_t orig = { LUX_DIR_INPUT, LUX_IN_POINTER_DOWN, 0x0011, 320, 180, 1, 2 };
    assert(lux_write_input(wire_in, sizeof(wire_in), &orig) == LUX_INPUT_WIRE_SIZE);

    lux_input_t parsed;
    assert(lux_read_input(wire_in, sizeof(wire_in), &parsed) == 0);
    assert(parsed.type == LUX_IN_POINTER_DOWN);
    assert(parsed.region_id == 0x0011);
    assert(parsed.x == 320 && parsed.y == 180);
    assert(parsed.code == 1 && parsed.modifiers == 2);

    /* Filter-region pass-through routing */
    lux_region_t regs[3] = {
        { 1, 0,  0,  0, 100, 100, LUX_REG_SENSITIVE, 0, 0, 0, 0 },
        { 2, 1, 20, 20,  40,  40, LUX_REG_SENSITIVE, 0, 0, 0, 0 },
        { 3, 1,  0,  0, 100, 100, LUX_REG_SENSITIVE, 0, 0, 0, 0 }
    };

    uint16_t handled_by = 0;
    lux_input_t click = { LUX_DIR_INPUT, LUX_IN_POINTER_DOWN, 0, 30, 30, 1, 0 };
    int status = lux_route_input(regs, 3, &click, route_dispatch, &handled_by);
    assert(status == LUX_EVT_CONSUMED);
    assert(spy_count == 1);
    assert(handled_by == 2);

    /* Flow-control state machine */
    lux_flow_t flow;
    lux_flow_init(&flow);
    assert(lux_flow_can_flush(&flow));
    lux_flow_on_flush(&flow);
    assert(!lux_flow_can_flush(&flow));
    lux_flow_on_ack(&flow);
    assert(lux_flow_can_flush(&flow));

    /* Draw batch encoding & header decoding */
    uint8_t buf[256];
    lux_writer_t w;
    lux_writer_init(&w, buf, sizeof(buf));
    lux_begin_batch(&w, &regs[1], LUX_DRAW_FLUSH);
    lux_emit_hbar(&w, 12, 5, 20, 20, 40, 10, 32768);
    lux_end_batch(&w);

    assert(!w.overflow);
    assert(w.len == LUX_BATCH_HDR_SIZE + 13);

    lux_draw_batch_t bh;
    assert(lux_read_batch_hdr(buf, w.len, &bh) == 0);
    assert(bh.flags == LUX_DRAW_FLUSH);
    assert(bh.region_id == 2);
    assert(bh.byte_len == 13);

    /* Writer overflow rollback preserves prior complete batch */
    uint8_t small[40];
    lux_writer_t sw;
    lux_writer_init(&sw, small, sizeof(small));
    lux_begin_batch(&sw, &regs[1], 0);
    lux_emit_hbar(&sw, 12, 5, 20, 20, 40, 10, 32768);
    lux_end_batch(&sw);
    assert(!sw.overflow);
    assert(sw.len == 27);

    lux_begin_batch(&sw, &regs[0], LUX_DRAW_FLUSH);
    lux_emit_fill_rect(&sw, 1, 0, 0, 10, 10); /* 14 + 10 = 24 bytes > 13 remaining */
    lux_end_batch(&sw);
    assert(sw.overflow);
    assert(sw.len == 27);

    /* LUX_REG_OPAQUE blocks clicks from leaking to sensitive regions behind */
    lux_region_t opq_regs[2] = {
        { 10, 0, 0, 0, 50, 50, LUX_REG_SENSITIVE, 0, 0, 0, 0 },
        { 11, 0, 0, 0, 50, 50, LUX_REG_OPAQUE,    0, 0, 0, 0 }
    };
    handled_by = 0;
    assert(lux_route_input(opq_regs, 2, &click, target_cb, &handled_by) == LUX_EVT_CONSUMED);
    assert(handled_by == 0);

    /* Malformed/truncated wire header rejection */
    uint8_t bad_in[LUX_INPUT_WIRE_SIZE] = { 0x99, 1, 0 };
    assert(lux_read_input(bad_in, sizeof(bad_in), &parsed) == -1);
    assert(lux_read_input(wire_in, LUX_INPUT_WIRE_SIZE - 1, &parsed) == -1);
    assert(lux_read_batch_hdr(bad_in, sizeof(bad_in), &bh) == -1);
    assert(lux_read_batch_hdr(buf, LUX_BATCH_HDR_SIZE - 1, &bh) == -1);

    /* lux_srr transport vtable round-trip */
    mock_srr_t mock;
    memset(&mock, 0, sizeof(mock));
    lux_srr_ctx_t sctx = { &mock, LUX_SRR_SVC_UI, mock_srr_tx, mock_srr_rx };
    lux_bus_t bus;
    lux_bus_bind_srr(&bus, &sctx);
    assert(bus.send_frame(bus.ctx, wire_in, sizeof(wire_in)) == 0);
    uint8_t rx_wire[LUX_INPUT_WIRE_SIZE];
    size_t rx_len = 0;
    assert(bus.poll_frame(bus.ctx, rx_wire, sizeof(rx_wire), &rx_len) == 0);
    assert(rx_len == LUX_INPUT_WIRE_SIZE && memcmp(rx_wire, wire_in, LUX_INPUT_WIRE_SIZE) == 0);

    /* lux_mark_dirty_upward propagates to ancestors and is safe on parent cycles */
    lux_region_t tree[4] = {
        { 1, 0, 0, 0, 10, 10, 0, 0, 0, 0, 0 },
        { 2, 1, 0, 0, 10, 10, 0, 0, 0, 0, 0 },
        { 3, 2, 0, 0, 10, 10, 0, 0, 0, 0, 0 },
        { 4, 4, 0, 0, 10, 10, 0, 0, 0, 0, 0 } /* self-cycle */
    };
    lux_mark_dirty_upward(tree, 4, 3);
    assert((tree[0].flags & LUX_REG_DIRTY) && (tree[1].flags & LUX_REG_DIRTY) &&
           (tree[2].flags & LUX_REG_DIRTY) && !(tree[3].flags & LUX_REG_DIRTY));
    lux_mark_dirty_upward(tree, 4, 4);
    assert(tree[3].flags & LUX_REG_DIRTY);

    printf("test_lux_core passed (wire codec + filter/opaque routing + flow control + lux_srr + %zu-byte batch)\n", w.len);
    return 0;
}
