#include "lux/lux_srr.h"

static int srr_bus_send(void *ctx, const void *buf, size_t len) {
    lux_srr_ctx_t *sc = (lux_srr_ctx_t *)ctx;
    if (!sc || !sc->tx_fn) return -1;
    return sc->tx_fn(sc->transport, sc->service_id, buf, len);
}

static int srr_bus_poll(void *ctx, void *buf, size_t cap, size_t *out_len) {
    lux_srr_ctx_t *sc = (lux_srr_ctx_t *)ctx;
    if (!sc || !sc->rx_fn) return -1;
    return sc->rx_fn(sc->transport, sc->service_id, buf, cap, out_len);
}

void lux_bus_bind_srr(lux_bus_t *bus, lux_srr_ctx_t *ctx) {
    bus->ctx = ctx;
    bus->send_frame = srr_bus_send;
    bus->poll_frame = srr_bus_poll;
}
