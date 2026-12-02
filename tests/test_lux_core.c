#include "lux/lux.h"
#include <assert.h>
#include <stdio.h>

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

    printf("test_lux_core passed (wire codec + filter routing + flow control + %zu-byte batch)\n", w.len);
    return 0;
}
