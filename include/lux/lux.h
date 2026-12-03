#ifndef LUX_H
#define LUX_H

#include <stddef.h>
#include <stdint.h>

#define LUX_VERSION "0.2.0"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    LUX_DIR_INPUT = 0x49, /* 'I': Display Sink -> Engine */
    LUX_DIR_DRAW  = 0x50  /* 'P': Engine -> Display Sink */
};

enum {
    LUX_IN_POINTER_DOWN = 1,
    LUX_IN_POINTER_MOVE = 2,
    LUX_IN_POINTER_UP   = 3,
    LUX_IN_KEY_DOWN     = 4,
    LUX_IN_KEY_UP       = 5,
    LUX_IN_EXPOSE       = 6, /* Sink requests full repaint */
    LUX_IN_ACK          = 7  /* Sink acknowledges flushed frame (flow control) */
};

enum {
    LUX_INPUT_WIRE_SIZE = 12,
    LUX_BATCH_HDR_SIZE  = 14
};

enum {
    LUX_DRAW_FLUSH = 1u << 0 /* Bit 0 on batch flags: present & request ACK */
};

enum {
    LUX_EVT_PASS     = 0, /* Allow inward event to continue to regions behind */
    LUX_EVT_CONSUMED = 1  /* Event handled; stop inward routing */
};

enum {
    LUX_OP_FILL_RECT   = 0x01,
    LUX_OP_STROKE_RECT = 0x02,
    LUX_OP_LINE        = 0x03,
    LUX_OP_POLYLINE    = 0x04,
    LUX_OP_CIRCLE      = 0x05,
    LUX_OP_TEXT        = 0x06,
    LUX_OP_BITMAP_1BPP = 0x07,
    LUX_OP_HBAR        = 0x08,
    LUX_OP_VBAR        = 0x09,
    LUX_OP_PALETTE     = 0x0A,
    LUX_OP_BLIT_REGION = 0x0B
};

enum {
    LUX_REG_SENSITIVE = 1u << 0, /* Receives pointer/key photons */
    LUX_REG_OPAQUE    = 1u << 1, /* Stops inward events from passing behind */
    LUX_REG_DIRTY     = 1u << 2  /* Scheduled for draw emission */
};

/* Alignment-safe host representation of a 12-byte inward input photon */
typedef struct {
    uint8_t  dir;       /* LUX_DIR_INPUT (0x49) */
    uint8_t  type;      /* LUX_IN_* */
    uint16_t region_id; /* Optional target hint (0 = hit-test by x,y) */
    int16_t  x;
    int16_t  y;
    uint16_t code;      /* Mouse button mask or ASCII/HID keycode */
    uint16_t modifiers; /* Shift=1, Ctrl=2, Alt=4 */
} lux_input_t;

/* Alignment-safe host representation of a 14-byte outward draw batch header */
typedef struct {
    uint8_t  dir;       /* LUX_DIR_DRAW (0x50) */
    uint8_t  flags;     /* LUX_DRAW_FLUSH (bit 0) */
    uint16_t region_id;
    int16_t  clip_x;
    int16_t  clip_y;
    int16_t  clip_w;
    int16_t  clip_h;
    uint16_t byte_len;  /* Opcode payload byte count following header */
} lux_draw_batch_t;

typedef struct {
    uint16_t id;
    uint16_t parent_id;
    int16_t  x, y, w, h;
    uint8_t  flags;
    uint8_t  kind;      /* Application-defined widget kind */
    uint8_t  tag_a;     /* e.g. SID register offset ($00..$18) */
    uint8_t  tag_b;     /* e.g. SID bitmask or voice index */
    uint16_t value;     /* Current 0..65535 or discrete control state */
} lux_region_t;

/* Decoupled transport interface (implemented by lux_srr.c or memory test harness) */
typedef struct {
    void *ctx;
    int (*send_frame)(void *ctx, const void *buf, size_t len);
    int (*poll_frame)(void *ctx, void *buf, size_t cap, size_t *out_len);
} lux_bus_t;

/*
 * Stack-allocated binary draw stream builder.
 * Contract: every lux_begin_batch() must be paired with lux_end_batch() before
 * sending w->buf or starting another batch. On overflow, lux_end_batch() rolls
 * w->len back to w->batch_offset so previously completed batches remain valid.
 */
typedef struct {
    uint8_t *buf;
    size_t   cap;
    size_t   len;
    size_t   batch_offset;
    int      overflow;
} lux_writer_t;

/*
 * 2-byte link flow-control state to pace frame flushes over UART/UDP:
 *   - On LUX_IN_ACK:    lux_flow_on_ack(&flow)
 *   - On LUX_IN_EXPOSE: lux_flow_on_expose(&flow); lux_mark_all_dirty(...)
 *   - Before flushing:  check lux_flow_can_flush(&flow); set LUX_DRAW_FLUSH on
 *                       the final batch, then call lux_flow_on_flush(&flow).
 */
typedef struct {
    uint8_t in_flight;
    uint8_t dirty_pending;
} lux_flow_t;

typedef int (*lux_input_cb_t)(lux_region_t *region, const lux_input_t *in, void *user);

/* Endian- and alignment-safe wire codec helpers */
int    lux_read_input(const void *buf, size_t len, lux_input_t *out);
size_t lux_write_input(void *buf, size_t cap, const lux_input_t *in);
int    lux_read_batch_hdr(const void *buf, size_t len, lux_draw_batch_t *out);

void lux_writer_init(lux_writer_t *w, void *buf, size_t cap);
void lux_begin_batch(lux_writer_t *w, const lux_region_t *r, uint8_t flush);
void lux_end_batch(lux_writer_t *w);

void lux_emit_fill_rect(lux_writer_t *w, uint8_t color, int16_t x, int16_t y, int16_t rw, int16_t rh);
void lux_emit_stroke_rect(lux_writer_t *w, uint8_t color, int16_t x, int16_t y, int16_t rw, int16_t rh);
void lux_emit_line(lux_writer_t *w, uint8_t color, int16_t x0, int16_t y0, int16_t x1, int16_t y1);
void lux_emit_polyline(lux_writer_t *w, uint8_t color, const int16_t *xy_pairs, uint8_t count);
void lux_emit_circle(lux_writer_t *w, uint8_t color, uint8_t fill, int16_t cx, int16_t cy, uint16_t r);
void lux_emit_text(lux_writer_t *w, uint8_t fg, uint8_t bg, uint8_t scale,
                   int16_t x, int16_t y, const char *str, uint8_t len);
void lux_emit_bitmap_1bpp(lux_writer_t *w, uint8_t fg, uint8_t bg,
                          int16_t x, int16_t y, uint8_t bw, uint8_t bh, const uint8_t *bits);
void lux_emit_hbar(lux_writer_t *w, uint8_t fg, uint8_t bg,
                   int16_t x, int16_t y, int16_t rw, int16_t rh, uint16_t val_q16);
void lux_emit_vbar(lux_writer_t *w, uint8_t fg, uint8_t bg,
                   int16_t x, int16_t y, int16_t rw, int16_t rh, uint16_t val_q16);
void lux_emit_palette(lux_writer_t *w, uint8_t idx, uint8_t r, uint8_t g, uint8_t b);
void lux_emit_blit_region(lux_writer_t *w, int16_t src_x, int16_t src_y,
                          int16_t dst_x, int16_t dst_y, int16_t rw, int16_t rh);

/* Spatial routing: walks regions front-to-back invoking cb on sensitive hits */
int           lux_route_input(lux_region_t *regions, size_t count,
                              const lux_input_t *in, lux_input_cb_t cb, void *user);
lux_region_t *lux_hit_test(lux_region_t *regions, size_t count, int16_t x, int16_t y);
void          lux_mark_all_dirty(lux_region_t *regions, size_t count);
void          lux_mark_dirty_upward(lux_region_t *regions, size_t count, uint16_t id);

/* Flow-control helpers */
void lux_flow_init(lux_flow_t *f);
int  lux_flow_can_flush(const lux_flow_t *f);
void lux_flow_on_flush(lux_flow_t *f);
void lux_flow_on_ack(lux_flow_t *f);
void lux_flow_on_expose(lux_flow_t *f);

#ifdef __cplusplus
}
#endif
#endif /* LUX_H */
