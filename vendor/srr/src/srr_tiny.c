#include "srr_tiny.h"
#include <string.h>

void srr_tiny_init(
    srr_tiny_endpoint_t *ep,
    uint32_t session_id,
    srr_tiny_tx_fn_t tx_fn,
    void *tx_user_data)
{
    if (!ep) return;
    memset(ep, 0, sizeof(srr_tiny_endpoint_t));
    ep->session_id = session_id;
    ep->tx_fn = tx_fn;
    ep->tx_user_data = tx_user_data;
#ifdef SRR_WIRE_COMPACT_ONLY
    ep->tx_profile = SRR_WIRE_PROFILE_COMPACT;
#else
    ep->tx_profile = SRR_WIRE_PROFILE_FULL;
#endif

    srr_wire_parser_init(
        &ep->parser,
        ep->rx_buf, sizeof(ep->rx_buf),
        ep->decode_buf, sizeof(ep->decode_buf)
    );
}

void srr_tiny_set_profile(srr_tiny_endpoint_t *ep, srr_wire_profile_t profile) {
    if (!ep) return;
#ifdef SRR_WIRE_COMPACT_ONLY
    (void)profile;
    ep->tx_profile = SRR_WIRE_PROFILE_COMPACT;
#elif defined(SRR_WIRE_NO_COMPACT)
    (void)profile;
    ep->tx_profile = SRR_WIRE_PROFILE_FULL;
#else
    ep->tx_profile = (uint8_t)profile;
#endif
}

int srr_tiny_register_service(
    srr_tiny_endpoint_t *ep,
    uint16_t service_id,
    srr_tiny_handler_t handler,
    void *user_data)
{
    if (!ep || !handler || ep->service_count >= SRR_TINY_MAX_SERVICES) return -1;

    for (uint8_t i = 0; i < ep->service_count; i++) {
        if (ep->services[i].service_id == service_id) {
            ep->services[i].handler = handler;
            ep->services[i].user_data = user_data;
            return 0;
        }
    }

    ep->services[ep->service_count].service_id = service_id;
    ep->services[ep->service_count].handler = handler;
    ep->services[ep->service_count].user_data = user_data;
    ep->service_count++;
    return 0;
}

static srr_tiny_handler_t tiny_find_handler(const srr_tiny_endpoint_t *ep, uint16_t service_id, void **out_user) {
    for (uint8_t i = 0; i < ep->service_count; i++) {
        if (ep->services[i].service_id == service_id) {
            *out_user = ep->services[i].user_data;
            return ep->services[i].handler;
        }
    }
    return NULL;
}

static int tiny_send_frame(
    srr_tiny_endpoint_t *ep,
    srr_wire_profile_t profile,
    uint8_t msg_type,
    uint8_t flags,
    uint64_t trans_id,
    uint16_t service_id,
    uint16_t operation_id,
    const void *payload,
    uint8_t payload_len)
{
    if (!ep->tx_fn) return -1;
    srr_wire_header_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic = SRR_WIRE_MAGIC;
    hdr.version = SRR_WIRE_VERSION;
    hdr.msg_type = msg_type;
    hdr.flags = flags;
    hdr.session_id = ep->session_id;
    hdr.trans_id = trans_id;
    hdr.service_id = service_id;
    hdr.operation_id = operation_id;
    hdr.payload_len = payload_len;

    size_t enc = srr_wire_encode_frame_profile(&hdr, payload, payload_len, profile, ep->tx_buf, sizeof(ep->tx_buf));
    if (enc == 0) return -1;
    return ep->tx_fn(ep->tx_buf, enc, ep->tx_user_data);
}

srr_parser_status_t srr_tiny_feed_byte(srr_tiny_endpoint_t *ep, uint8_t byte) {
    if (!ep) return SRR_PARSER_ERR_MALFORMED;

    srr_wire_header_t in_hdr;
    const uint8_t *in_payload = NULL;

    srr_parser_status_t st = srr_wire_parser_feed_byte(&ep->parser, byte, &in_hdr, &in_payload);
    if (st != SRR_PARSER_FRAME_READY) {
        return st;
    }

    srr_wire_profile_t req_profile = (srr_wire_profile_t)ep->parser.last_profile;

    if (in_hdr.magic != SRR_WIRE_MAGIC || in_hdr.version != SRR_WIRE_VERSION) {
        return SRR_PARSER_ERR_MALFORMED;
    }

    if (in_hdr.msg_type == SRR_WIRE_REQUEST) {
        void *user_data = NULL;
        srr_tiny_handler_t handler = tiny_find_handler(ep, in_hdr.service_id, &user_data);

        /* Reject oversized requests instead of silently truncating */
        if (in_hdr.payload_len > SRR_TINY_MAX_PAYLOAD) {
            tiny_send_frame(ep, req_profile, SRR_WIRE_ERROR, 7 /* SRR_TOO_LARGE */, in_hdr.trans_id,
                            in_hdr.service_id, in_hdr.operation_id, NULL, 0);
            return SRR_PARSER_FRAME_READY;
        }

        uint8_t rep_len = 0;
        int handler_rc = -1;
        if (handler) {
            handler_rc = handler(
                in_hdr.service_id,
                in_hdr.operation_id,
                in_payload,
                (uint8_t)in_hdr.payload_len,
                ep->server_rep_buf,
                sizeof(ep->server_rep_buf),
                &rep_len,
                user_data
            );
        }

        if (handler && handler_rc == 0) {
            if (rep_len > sizeof(ep->server_rep_buf)) {
                tiny_send_frame(ep, req_profile, SRR_WIRE_ERROR, 7 /* SRR_TOO_LARGE */, in_hdr.trans_id,
                                in_hdr.service_id, in_hdr.operation_id, NULL, 0);
            } else {
                tiny_send_frame(ep, req_profile, SRR_WIRE_REPLY, 0, in_hdr.trans_id,
                                in_hdr.service_id, in_hdr.operation_id, ep->server_rep_buf, rep_len);
            }
        } else {
            tiny_send_frame(ep, req_profile, SRR_WIRE_ERROR, 0, in_hdr.trans_id,
                            in_hdr.service_id, in_hdr.operation_id, NULL, 0);
        }
    } else if (in_hdr.msg_type == SRR_WIRE_PULSE) {
        if (in_hdr.payload_len <= SRR_TINY_MAX_PAYLOAD) {
            void *user_data = NULL;
            srr_tiny_handler_t handler = tiny_find_handler(ep, in_hdr.service_id, &user_data);
            if (handler) {
                uint8_t dummy_len = 0;
                handler(
                    in_hdr.service_id,
                    in_hdr.operation_id,
                    in_payload,
                    (uint8_t)in_hdr.payload_len,
                    NULL,
                    0,
                    &dummy_len,
                    user_data
                );
            }
        }
#ifndef SRR_TINY_SERVER_ONLY
    } else if (in_hdr.msg_type == SRR_WIRE_REPLY || in_hdr.msg_type == SRR_WIRE_ERROR) {
        bool tid_match = (req_profile == SRR_WIRE_PROFILE_COMPACT)
            ? ((ep->client_trans_id & 0xFFULL) == in_hdr.trans_id)
            : (ep->client_trans_id == in_hdr.trans_id);
        if (ep->client_state == SRR_TINY_STATE_PENDING && tid_match) {
            if (in_hdr.msg_type == SRR_WIRE_REPLY) {
                uint8_t cpy = (uint8_t)(in_hdr.payload_len < sizeof(ep->client_reply_buf) ? in_hdr.payload_len : sizeof(ep->client_reply_buf));
                if (in_payload && cpy > 0) {
                    memcpy(ep->client_reply_buf, in_payload, cpy);
                }
                ep->client_reply_len = cpy;
                ep->client_error = 0;
                ep->client_state = SRR_TINY_STATE_REPLIED;
            } else {
                ep->client_error = -1;
                ep->client_state = SRR_TINY_STATE_ERROR;
            }
        }
#endif
    }

    return SRR_PARSER_FRAME_READY;
}

int srr_tiny_send_pulse(
    srr_tiny_endpoint_t *ep,
    uint16_t service_id,
    uint16_t operation_id,
    const void *payload,
    uint8_t payload_len)
{
    if (!ep || payload_len > SRR_TINY_MAX_PAYLOAD) return -1;
    return tiny_send_frame(ep, (srr_wire_profile_t)ep->tx_profile, SRR_WIRE_PULSE, 0, 0, service_id, operation_id, payload, payload_len);
}

#ifndef SRR_TINY_SERVER_ONLY
uint64_t srr_tiny_begin_request(
    srr_tiny_endpoint_t *ep,
    uint16_t service_id,
    uint16_t operation_id,
    const void *req_payload,
    uint8_t req_len)
{
    if (!ep || !ep->tx_fn) return 0;
    if (ep->client_state == SRR_TINY_STATE_PENDING) return 0; /* Busy */
    if (req_len > SRR_TINY_MAX_PAYLOAD) return 0;

    static uint64_t s_next_tid = 1;
    uint64_t tid = s_next_tid++;

    if (tiny_send_frame(ep, (srr_wire_profile_t)ep->tx_profile, SRR_WIRE_REQUEST, 0, tid, service_id, operation_id, req_payload, req_len) != 0) {
        return 0;
    }

    ep->client_trans_id = tid;
    ep->client_state = SRR_TINY_STATE_PENDING;
    ep->client_reply_len = 0;
    ep->client_error = 0;

    return tid;
}

bool srr_tiny_poll_reply(
    srr_tiny_endpoint_t *ep,
    uint64_t trans_id,
    uint8_t *out_reply,
    uint8_t reply_cap,
    uint8_t *out_reply_len,
    int *out_error)
{
    if (!ep || ep->client_trans_id != trans_id) return false;

    if (ep->client_state == SRR_TINY_STATE_REPLIED) {
        uint8_t cpy = ep->client_reply_len < reply_cap ? ep->client_reply_len : reply_cap;
        if (out_reply && cpy > 0) {
            memcpy(out_reply, ep->client_reply_buf, cpy);
        }
        if (out_reply_len) *out_reply_len = ep->client_reply_len;
        if (out_error) *out_error = 0;
        ep->client_state = SRR_TINY_STATE_IDLE;
        return true;
    } else if (ep->client_state == SRR_TINY_STATE_ERROR) {
        if (out_error) *out_error = ep->client_error;
        ep->client_state = SRR_TINY_STATE_IDLE;
        return true;
    }

    return false; /* Still pending */
}
#endif /* !SRR_TINY_SERVER_ONLY */
