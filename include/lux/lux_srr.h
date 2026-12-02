#ifndef LUX_SRR_H
#define LUX_SRR_H

#include "lux/lux.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LUX_SRR_SVC_UI       0x0060U /* SRR Service ID for lux UI draw/input */
#define LUX_SRR_OP_INPUT     0x0001U /* Inward 12-byte LUX_DIR_INPUT frame */
#define LUX_SRR_OP_DRAW      0x0002U /* Outward LUX_DIR_DRAW batch chunk */
#define LUX_SRR_OP_TELEMETRY 0x0015U /* Reverse pulse: [backend, chips, voices, flags, scope[16]] */

typedef struct {
    void    *transport;
    uint16_t service_id;
    int    (*tx_fn)(void *transport, uint16_t service_id, const void *buf, size_t len);
    int    (*rx_fn)(void *transport, uint16_t service_id, void *buf, size_t cap, size_t *out_len);
} lux_srr_ctx_t;

void lux_bus_bind_srr(lux_bus_t *bus, lux_srr_ctx_t *ctx);

#ifdef __cplusplus
}
#endif
#endif /* LUX_SRR_H */
