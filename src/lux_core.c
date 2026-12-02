#include "lux/lux.h"
#include <string.h>

static uint16_t get_u16_le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static int16_t get_i16_le(const uint8_t *p) {
    return (int16_t)get_u16_le(p);
}

static void write_u16_le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

int lux_read_input(const void *buf, size_t len, lux_input_t *out) {
    const uint8_t *p = (const uint8_t *)buf;
    if (!p || !out || len < LUX_INPUT_WIRE_SIZE) return -1;
    if (p[0] != LUX_DIR_INPUT) return -1;
    out->dir       = p[0];
    out->type      = p[1];
    out->region_id = get_u16_le(p + 2);
    out->x         = get_i16_le(p + 4);
    out->y         = get_i16_le(p + 6);
    out->code      = get_u16_le(p + 8);
    out->modifiers = get_u16_le(p + 10);
    return 0;
}

size_t lux_write_input(void *buf, size_t cap, const lux_input_t *in) {
    uint8_t *p = (uint8_t *)buf;
    if (!p || !in || cap < LUX_INPUT_WIRE_SIZE) return 0;
    p[0] = LUX_DIR_INPUT;
    p[1] = in->type;
    write_u16_le(p + 2, in->region_id);
    write_u16_le(p + 4, (uint16_t)in->x);
    write_u16_le(p + 6, (uint16_t)in->y);
    write_u16_le(p + 8, in->code);
    write_u16_le(p + 10, in->modifiers);
    return LUX_INPUT_WIRE_SIZE;
}

int lux_read_batch_hdr(const void *buf, size_t len, lux_draw_batch_t *out) {
    const uint8_t *p = (const uint8_t *)buf;
    if (!p || !out || len < LUX_BATCH_HDR_SIZE) return -1;
    if (p[0] != LUX_DIR_DRAW) return -1;
    out->dir       = p[0];
    out->flags     = p[1];
    out->region_id = get_u16_le(p + 2);
    out->clip_x    = get_i16_le(p + 4);
    out->clip_y    = get_i16_le(p + 6);
    out->clip_w    = get_i16_le(p + 8);
    out->clip_h    = get_i16_le(p + 10);
    out->byte_len  = get_u16_le(p + 12);
    return 0;
}

static void put_u8(lux_writer_t *w, uint8_t v) {
    if (w->overflow || w->len + 1 > w->cap) {
        w->overflow = 1;
        return;
    }
    w->buf[w->len++] = v;
}

static void put_u16(lux_writer_t *w, uint16_t v) {
    if (w->overflow || w->len + 2 > w->cap) {
        w->overflow = 1;
        return;
    }
    w->buf[w->len++] = (uint8_t)(v & 0xFFu);
    w->buf[w->len++] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put_i16(lux_writer_t *w, int16_t v) {
    put_u16(w, (uint16_t)v);
}

static void put_bytes(lux_writer_t *w, const void *src, size_t n) {
    if (w->overflow || w->len + n > w->cap) {
        w->overflow = 1;
        return;
    }
    if (n > 0) {
        memcpy(w->buf + w->len, src, n);
        w->len += n;
    }
}

void lux_writer_init(lux_writer_t *w, void *buf, size_t cap) {
    w->buf = (uint8_t *)buf;
    w->cap = cap;
    w->len = 0;
    w->batch_offset = 0;
    w->overflow = 0;
}

void lux_begin_batch(lux_writer_t *w, const lux_region_t *r, uint8_t flush) {
    if (w->overflow) {
        return;
    }
    w->batch_offset = w->len;
    if (w->len + LUX_BATCH_HDR_SIZE > w->cap) {
        w->overflow = 1;
        return;
    }
    put_u8(w, LUX_DIR_DRAW);
    put_u8(w, flush);
    put_u16(w, r->id);
    put_i16(w, r->x);
    put_i16(w, r->y);
    put_i16(w, r->w);
    put_i16(w, r->h);
    put_u16(w, 0); /* patched in lux_end_batch */
}

void lux_end_batch(lux_writer_t *w) {
    if (w->overflow) {
        w->len = w->batch_offset;
        return;
    }
    if (w->len < w->batch_offset + LUX_BATCH_HDR_SIZE) {
        return;
    }
    uint16_t payload = (uint16_t)(w->len - w->batch_offset - LUX_BATCH_HDR_SIZE);
    w->buf[w->batch_offset + 12] = (uint8_t)(payload & 0xFFu);
    w->buf[w->batch_offset + 13] = (uint8_t)((payload >> 8) & 0xFFu);
}

void lux_emit_fill_rect(lux_writer_t *w, uint8_t color, int16_t x, int16_t y, int16_t rw, int16_t rh) {
    put_u8(w, LUX_OP_FILL_RECT);
    put_u8(w, color);
    put_i16(w, x);
    put_i16(w, y);
    put_i16(w, rw);
    put_i16(w, rh);
}

void lux_emit_stroke_rect(lux_writer_t *w, uint8_t color, int16_t x, int16_t y, int16_t rw, int16_t rh) {
    put_u8(w, LUX_OP_STROKE_RECT);
    put_u8(w, color);
    put_i16(w, x);
    put_i16(w, y);
    put_i16(w, rw);
    put_i16(w, rh);
}

void lux_emit_line(lux_writer_t *w, uint8_t color, int16_t x0, int16_t y0, int16_t x1, int16_t y1) {
    put_u8(w, LUX_OP_LINE);
    put_u8(w, color);
    put_i16(w, x0);
    put_i16(w, y0);
    put_i16(w, x1);
    put_i16(w, y1);
}

void lux_emit_polyline(lux_writer_t *w, uint8_t color, const int16_t *xy_pairs, uint8_t count) {
    put_u8(w, LUX_OP_POLYLINE);
    put_u8(w, color);
    put_u8(w, count);
    for (uint8_t i = 0; i < count; i++) {
        put_i16(w, xy_pairs[i * 2]);
        put_i16(w, xy_pairs[i * 2 + 1]);
    }
}

void lux_emit_circle(lux_writer_t *w, uint8_t color, uint8_t fill, int16_t cx, int16_t cy, uint16_t r) {
    put_u8(w, LUX_OP_CIRCLE);
    put_u8(w, color);
    put_u8(w, fill);
    put_i16(w, cx);
    put_i16(w, cy);
    put_u16(w, r);
}

void lux_emit_text(lux_writer_t *w, uint8_t fg, uint8_t bg, uint8_t scale,
                   int16_t x, int16_t y, const char *str, uint8_t len) {
    put_u8(w, LUX_OP_TEXT);
    put_u8(w, fg);
    put_u8(w, bg);
    put_u8(w, scale);
    put_i16(w, x);
    put_i16(w, y);
    put_u8(w, len);
    put_bytes(w, str, len);
}

void lux_emit_bitmap_1bpp(lux_writer_t *w, uint8_t fg, uint8_t bg,
                          int16_t x, int16_t y, uint8_t bw, uint8_t bh, const uint8_t *bits) {
    size_t byte_count = ((size_t)bw * (size_t)bh + 7u) / 8u;
    put_u8(w, LUX_OP_BITMAP_1BPP);
    put_u8(w, fg);
    put_u8(w, bg);
    put_i16(w, x);
    put_i16(w, y);
    put_u8(w, bw);
    put_u8(w, bh);
    put_bytes(w, bits, byte_count);
}

void lux_emit_hbar(lux_writer_t *w, uint8_t fg, uint8_t bg,
                   int16_t x, int16_t y, int16_t rw, int16_t rh, uint16_t val_q16) {
    put_u8(w, LUX_OP_HBAR);
    put_u8(w, fg);
    put_u8(w, bg);
    put_i16(w, x);
    put_i16(w, y);
    put_i16(w, rw);
    put_i16(w, rh);
    put_u16(w, val_q16);
}

void lux_emit_vbar(lux_writer_t *w, uint8_t fg, uint8_t bg,
                   int16_t x, int16_t y, int16_t rw, int16_t rh, uint16_t val_q16) {
    put_u8(w, LUX_OP_VBAR);
    put_u8(w, fg);
    put_u8(w, bg);
    put_i16(w, x);
    put_i16(w, y);
    put_i16(w, rw);
    put_i16(w, rh);
    put_u16(w, val_q16);
}

void lux_emit_palette(lux_writer_t *w, uint8_t idx, uint8_t r, uint8_t g, uint8_t b) {
    put_u8(w, LUX_OP_PALETTE);
    put_u8(w, idx);
    put_u8(w, r);
    put_u8(w, g);
    put_u8(w, b);
}

void lux_emit_blit_region(lux_writer_t *w, int16_t src_x, int16_t src_y,
                          int16_t dst_x, int16_t dst_y, int16_t rw, int16_t rh) {
    put_u8(w, LUX_OP_BLIT_REGION);
    put_i16(w, src_x);
    put_i16(w, src_y);
    put_i16(w, dst_x);
    put_i16(w, dst_y);
    put_i16(w, rw);
    put_i16(w, rh);
}

int lux_route_input(lux_region_t *regions, size_t count,
                    const lux_input_t *in, lux_input_cb_t cb, void *user) {
    for (size_t i = count; i > 0; i--) {
        lux_region_t *r = &regions[i - 1];
        if (in->x >= r->x && in->x < r->x + r->w &&
            in->y >= r->y && in->y < r->y + r->h) {
            if (r->flags & LUX_REG_SENSITIVE) {
                if (cb && cb(r, in, user) == LUX_EVT_CONSUMED) {
                    return LUX_EVT_CONSUMED;
                }
            }
            if (r->flags & LUX_REG_OPAQUE) {
                return LUX_EVT_CONSUMED;
            }
        }
    }
    return LUX_EVT_PASS;
}

static int hit_first_cb(lux_region_t *r, const lux_input_t *in, void *user) {
    (void)in;
    *(lux_region_t **)user = r;
    return LUX_EVT_CONSUMED;
}

lux_region_t *lux_hit_test(lux_region_t *regions, size_t count, int16_t x, int16_t y) {
    lux_region_t *found = NULL;
    lux_input_t probe = { LUX_DIR_INPUT, LUX_IN_POINTER_DOWN, 0, x, y, 0, 0 };
    lux_route_input(regions, count, &probe, hit_first_cb, &found);
    return found;
}

void lux_mark_all_dirty(lux_region_t *regions, size_t count) {
    for (size_t i = 0; i < count; i++) {
        regions[i].flags |= LUX_REG_DIRTY;
    }
}

void lux_mark_dirty_upward(lux_region_t *regions, size_t count, uint16_t id) {
    uint16_t cur = id;
    for (size_t depth = 0; depth < count && cur != 0; depth++) {
        uint16_t next = 0;
        int found = 0;
        for (size_t i = 0; i < count; i++) {
            if (regions[i].id == cur) {
                regions[i].flags |= LUX_REG_DIRTY;
                next = regions[i].parent_id;
                found = 1;
                break;
            }
        }
        if (!found) break;
        cur = next;
    }
}

void lux_flow_init(lux_flow_t *f) {
    f->in_flight = 0;
    f->dirty_pending = 0;
}

int lux_flow_can_flush(const lux_flow_t *f) {
    return f->in_flight == 0;
}

void lux_flow_on_flush(lux_flow_t *f) {
    f->in_flight = 1;
    f->dirty_pending = 0;
}

void lux_flow_on_ack(lux_flow_t *f) {
    f->in_flight = 0;
}

void lux_flow_on_expose(lux_flow_t *f) {
    f->in_flight = 0;
    f->dirty_pending = 1;
}
