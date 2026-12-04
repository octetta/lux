#include <string.h>
#ifdef ARDUINO
#include "srr_wire.h"
#else
#include "srr/srr_wire.h"
#endif

/*
 * ============================================================================
 * 1. CRC-16-CCITT (False)
 * ============================================================================
 */
uint16_t srr_crc16(const uint8_t *data, size_t len, uint16_t init_crc) {
    uint16_t crc = init_crc;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)(data[i] << 8);
        for (int j = 0; j < 8; j++) {
            if (crc & 0x8000) {
                crc = (uint16_t)((crc << 1) ^ 0x1021);
            } else {
                crc = (uint16_t)(crc << 1);
            }
        }
    }
    return crc;
}

/*
 * ============================================================================
 * 2. COBS Encode / Decode
 * ============================================================================
 */
size_t srr_cobs_encode(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_cap) {
    if (!src || !dst) return 0;

    size_t read_idx = 0;
    size_t write_idx = 1;
    size_t code_idx = 0;
    uint8_t code = 1;

    while (read_idx < src_len) {
        if (src[read_idx] == 0) {
            if (code_idx >= dst_cap) return 0;
            dst[code_idx] = code;
            code = 1;
            code_idx = write_idx++;
            read_idx++;
        } else {
            if (write_idx >= dst_cap) return 0;
            dst[write_idx++] = src[read_idx++];
            code++;
            if (code == 0xFF) {
                if (code_idx >= dst_cap) return 0;
                dst[code_idx] = code;
                code = 1;
                code_idx = write_idx++;
            }
        }
    }

    if (code_idx >= dst_cap) return 0;
    dst[code_idx] = code;
    return write_idx;
}

size_t srr_cobs_decode(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_cap) {
    if (!src || !dst || src_len == 0) return 0;

    size_t read_idx = 0;
    size_t write_idx = 0;

    while (read_idx < src_len) {
        uint8_t code = src[read_idx++];
        if (code == 0) return 0; /* Zero inside COBS data is invalid */

        for (uint8_t i = 1; i < code; i++) {
            if (read_idx >= src_len || write_idx >= dst_cap) return 0;
            dst[write_idx++] = src[read_idx++];
        }

        if (code < 0xFF && read_idx < src_len) {
            if (write_idx >= dst_cap) return 0;
            dst[write_idx++] = 0;
        }
    }

    return write_idx;
}

/*
 * ============================================================================
 * 3. Header Serialization (Little-Endian)
 * ============================================================================
 */
static inline void put_u16_le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
}

static inline void put_u32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

static inline void put_u64_le(uint8_t *p, uint64_t v) {
    put_u32_le(p, (uint32_t)(v & 0xFFFFFFFFULL));
    put_u32_le(p + 4, (uint32_t)((v >> 32) & 0xFFFFFFFFULL));
}

static inline uint16_t get_u16_le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t get_u32_le(const uint8_t *p) {
    return (uint32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                      ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
}

static inline uint64_t get_u64_le(const uint8_t *p) {
    return (uint64_t)((uint64_t)get_u32_le(p) | ((uint64_t)get_u32_le(p + 4) << 32));
}

#ifndef SRR_WIRE_ENCODE_BUF_SIZE
#if defined(__AVR__) && defined(SRR_WIRE_COMPACT_ONLY)
#define SRR_WIRE_ENCODE_BUF_SIZE 24
#elif defined(__AVR__)
#define SRR_WIRE_ENCODE_BUF_SIZE 72
#else
#define SRR_WIRE_ENCODE_BUF_SIZE 1024
#endif
#endif

static size_t wire_finish_encode(uint8_t *raw_buf, size_t content_len, uint8_t *out_frame, size_t out_cap) {
    uint16_t crc = srr_crc16(raw_buf, content_len, 0xFFFF);
    put_u16_le(raw_buf + content_len, crc);

    size_t cobs_len = srr_cobs_encode(raw_buf, content_len + SRR_CRC_SIZE, out_frame, out_cap > 1 ? out_cap - 1 : 0);
    if (cobs_len == 0 || cobs_len + 1 > out_cap) {
        return 0;
    }

    out_frame[cobs_len] = SRR_WIRE_DELIM;
    return cobs_len + 1;
}

#ifndef SRR_WIRE_COMPACT_ONLY
size_t srr_wire_encode_header(const srr_wire_header_t *hdr, uint8_t *dst, size_t dst_cap) {
    if (!hdr || !dst || dst_cap < SRR_HEADER_SIZE) return 0;

    put_u32_le(dst + 0,  hdr->magic);
    put_u16_le(dst + 4,  hdr->version);
    put_u16_le(dst + 6,  hdr->msg_type);
    put_u16_le(dst + 8,  hdr->flags);
    put_u16_le(dst + 10, hdr->service_id);
    put_u16_le(dst + 12, hdr->operation_id);
    put_u16_le(dst + 14, hdr->reserved);
    put_u32_le(dst + 16, hdr->session_id);
    put_u64_le(dst + 20, hdr->trans_id);
    put_u32_le(dst + 28, hdr->payload_len);

    return SRR_HEADER_SIZE;
}

bool srr_wire_decode_header(const uint8_t *src, size_t src_len, srr_wire_header_t *out_hdr) {
    if (!src || !out_hdr || src_len < SRR_HEADER_SIZE) return false;

    out_hdr->magic        = get_u32_le(src + 0);
    out_hdr->version      = get_u16_le(src + 4);
    out_hdr->msg_type     = get_u16_le(src + 6);
    out_hdr->flags        = get_u16_le(src + 8);
    out_hdr->service_id   = get_u16_le(src + 10);
    out_hdr->operation_id = get_u16_le(src + 12);
    out_hdr->reserved     = get_u16_le(src + 14);
    out_hdr->session_id   = get_u32_le(src + 16);
    out_hdr->trans_id     = get_u64_le(src + 20);
    out_hdr->payload_len  = get_u32_le(src + 28);

    if (out_hdr->magic != SRR_WIRE_MAGIC || out_hdr->version != SRR_WIRE_VERSION) {
        return false;
    }
    return true;
}

static size_t wire_encode_full_frame(
    const srr_wire_header_t *hdr,
    const void *payload,
    size_t payload_len,
    uint8_t *out_frame,
    size_t out_cap)
{
    if (!hdr || !out_frame) return 0;
    if (payload_len > 0 && !payload) return 0;
    if (payload_len > SRR_WIRE_ENCODE_BUF_SIZE - SRR_HEADER_SIZE - SRR_CRC_SIZE) {
        return 0;
    }

    uint8_t raw[SRR_WIRE_ENCODE_BUF_SIZE];
    srr_wire_header_t local_hdr = *hdr;
    local_hdr.magic = SRR_WIRE_MAGIC;
    local_hdr.version = SRR_WIRE_VERSION;
    local_hdr.payload_len = (uint32_t)payload_len;

    srr_wire_encode_header(&local_hdr, raw, sizeof(raw));
    if (payload_len > 0 && payload) {
        memcpy(raw + SRR_HEADER_SIZE, payload, payload_len);
    }

    return wire_finish_encode(raw, SRR_HEADER_SIZE + payload_len, out_frame, out_cap);
}
#endif /* !SRR_WIRE_COMPACT_ONLY */

#ifndef SRR_WIRE_NO_COMPACT
size_t srr_wire_encode_compact_header(const srr_wire_header_t *hdr, uint8_t *dst, size_t dst_cap) {
    if (!hdr || !dst || dst_cap < SRR_COMPACT_HEADER_SIZE) return 0;
    if (hdr->msg_type < SRR_WIRE_HELLO || hdr->msg_type > SRR_WIRE_GOODBYE) return 0;
    if (hdr->service_id > 0xFFU || hdr->operation_id > 0xFFU) return 0;

    dst[0] = (uint8_t)(SRR_COMPACT_TAG_PREFIX | (hdr->msg_type & 0x0FU));
    dst[1] = (uint8_t)(hdr->service_id & 0xFFU);
    dst[2] = (uint8_t)(hdr->operation_id & 0xFFU);
    dst[3] = (uint8_t)(hdr->trans_id & 0xFFU);
    return SRR_COMPACT_HEADER_SIZE;
}

bool srr_wire_decode_compact_header(const uint8_t *src, size_t src_len, srr_wire_header_t *out_hdr) {
    if (!src || !out_hdr || src_len < SRR_COMPACT_HEADER_SIZE) return false;
    if ((src[0] & SRR_COMPACT_TAG_MASK) != SRR_COMPACT_TAG_PREFIX) return false;

    uint16_t msg_type = (uint16_t)(src[0] & 0x0FU);
    if (msg_type < SRR_WIRE_HELLO || msg_type > SRR_WIRE_GOODBYE) return false;

    size_t raw_plen = src_len - SRR_COMPACT_HEADER_SIZE;

    out_hdr->magic        = SRR_WIRE_MAGIC;
    out_hdr->version      = SRR_WIRE_VERSION;
    out_hdr->msg_type     = msg_type;
    out_hdr->service_id   = (uint16_t)src[1];
    out_hdr->operation_id = (uint16_t)src[2];
    out_hdr->reserved     = 0;
    out_hdr->session_id   = 0;
    out_hdr->trans_id     = (uint64_t)src[3];

    if (msg_type == SRR_WIRE_ERROR) {
        out_hdr->flags = (raw_plen >= 1) ? (uint16_t)src[SRR_COMPACT_HEADER_SIZE] : 0U;
        out_hdr->payload_len = 0;
    } else {
        out_hdr->flags = 0;
        out_hdr->payload_len = (uint32_t)raw_plen;
    }

    return true;
}

size_t srr_wire_encode_compact_frame(
    const srr_wire_header_t *hdr,
    const void *payload,
    size_t payload_len,
    uint8_t *out_frame,
    size_t out_cap)
{
    if (!hdr || !out_frame) return 0;
    if (payload_len > 0 && !payload) return 0;

    uint8_t err_byte = 0;
    if (hdr->msg_type == SRR_WIRE_ERROR && payload_len == 0) {
        err_byte = (uint8_t)(hdr->flags & 0xFFU);
        payload = &err_byte;
        payload_len = 1;
    }

    if (payload_len > SRR_WIRE_ENCODE_BUF_SIZE - SRR_COMPACT_HEADER_SIZE - SRR_CRC_SIZE) {
        return 0;
    }

    uint8_t raw[SRR_WIRE_ENCODE_BUF_SIZE];
    if (srr_wire_encode_compact_header(hdr, raw, sizeof(raw)) == 0) {
        return 0;
    }
    if (payload_len > 0 && payload) {
        memcpy(raw + SRR_COMPACT_HEADER_SIZE, payload, payload_len);
    }

    return wire_finish_encode(raw, SRR_COMPACT_HEADER_SIZE + payload_len, out_frame, out_cap);
}
#endif /* !SRR_WIRE_NO_COMPACT */

size_t srr_wire_encode_frame_profile(
    const srr_wire_header_t *hdr,
    const void *payload,
    size_t payload_len,
    srr_wire_profile_t profile,
    uint8_t *out_frame,
    size_t out_cap)
{
    if (profile == SRR_WIRE_PROFILE_COMPACT) {
#ifndef SRR_WIRE_NO_COMPACT
        return srr_wire_encode_compact_frame(hdr, payload, payload_len, out_frame, out_cap);
#else
        (void)hdr; (void)payload; (void)payload_len; (void)out_frame; (void)out_cap;
        return 0;
#endif
    }

#ifndef SRR_WIRE_COMPACT_ONLY
    return wire_encode_full_frame(hdr, payload, payload_len, out_frame, out_cap);
#else
    (void)hdr; (void)payload; (void)payload_len; (void)out_frame; (void)out_cap;
    return 0;
#endif
}

size_t srr_wire_encode_frame(
    const srr_wire_header_t *hdr,
    const void *payload,
    size_t payload_len,
    uint8_t *out_frame,
    size_t out_cap)
{
#ifdef SRR_WIRE_COMPACT_ONLY
    return srr_wire_encode_compact_frame(hdr, payload, payload_len, out_frame, out_cap);
#else
    return wire_encode_full_frame(hdr, payload, payload_len, out_frame, out_cap);
#endif
}

/*
 * ============================================================================
 * 4. Streaming Chunk Parser Implementation
 * ============================================================================
 */
void srr_wire_parser_init(
    srr_wire_parser_t *p,
    uint8_t *rx_buf,
    size_t rx_cap,
    uint8_t *decode_buf,
    size_t decode_cap)
{
    if (!p) return;
    p->rx_buf = rx_buf;
    p->rx_cap = rx_cap;
    p->rx_len = 0;
    p->decode_buf = decode_buf;
    p->decode_cap = decode_cap;
    p->hunting = false;
    p->last_profile = SRR_WIRE_PROFILE_FULL;
}

void srr_wire_parser_reset(srr_wire_parser_t *p) {
    if (!p) return;
    p->rx_len = 0;
    p->hunting = false;
    p->last_profile = SRR_WIRE_PROFILE_FULL;
}

srr_parser_status_t srr_wire_parser_feed_byte(
    srr_wire_parser_t *p,
    uint8_t byte,
    srr_wire_header_t *out_hdr,
    const uint8_t **out_payload)
{
    if (!p) return SRR_PARSER_ERR_MALFORMED;

    if (byte == SRR_WIRE_DELIM) {
        if (p->hunting) {
            p->hunting = false;
            p->rx_len = 0;
            return SRR_PARSER_NEED_MORE;
        }

        if (p->rx_len == 0) {
            /* Repeated delimiters: ignore */
            return SRR_PARSER_NEED_MORE;
        }

        /* End of COBS frame reached -> decode */
        size_t decoded_len = srr_cobs_decode(p->rx_buf, p->rx_len, p->decode_buf, p->decode_cap);
        p->rx_len = 0; /* Ready for next frame */

#ifdef SRR_WIRE_NO_COMPACT
        const size_t min_raw = SRR_MIN_FRAME_RAW;
#else
        const size_t min_raw = SRR_COMPACT_MIN_FRAME_RAW;
#endif
        if (decoded_len < min_raw) {
            return SRR_PARSER_ERR_MALFORMED;
        }

        /* Check CRC-16 */
        size_t content_len = decoded_len - SRR_CRC_SIZE;
        uint16_t expected_crc = get_u16_le(p->decode_buf + content_len);
        uint16_t actual_crc = srr_crc16(p->decode_buf, content_len, 0xFFFF);

        if (expected_crc != actual_crc) {
            return SRR_PARSER_ERR_CRC;
        }

        uint8_t first = p->decode_buf[0];

#ifndef SRR_WIRE_COMPACT_ONLY
        if (first == 0x31U) {
            if (decoded_len < SRR_MIN_FRAME_RAW) {
                return SRR_PARSER_ERR_MALFORMED;
            }
            if (!srr_wire_decode_header(p->decode_buf, content_len, out_hdr)) {
                return SRR_PARSER_ERR_MALFORMED;
            }
            if (out_hdr->payload_len != content_len - SRR_HEADER_SIZE) {
                return SRR_PARSER_ERR_MALFORMED;
            }
            p->last_profile = SRR_WIRE_PROFILE_FULL;
            if (out_payload) {
                *out_payload = (out_hdr->payload_len > 0) ? (p->decode_buf + SRR_HEADER_SIZE) : NULL;
            }
            return SRR_PARSER_FRAME_READY;
        }
#endif

#ifndef SRR_WIRE_NO_COMPACT
        if ((first & SRR_COMPACT_TAG_MASK) == SRR_COMPACT_TAG_PREFIX) {
            if (decoded_len < SRR_COMPACT_MIN_FRAME_RAW) {
                return SRR_PARSER_ERR_MALFORMED;
            }
            if (!srr_wire_decode_compact_header(p->decode_buf, content_len, out_hdr)) {
                return SRR_PARSER_ERR_MALFORMED;
            }
            p->last_profile = SRR_WIRE_PROFILE_COMPACT;
            if (out_payload) {
                *out_payload = (out_hdr->payload_len > 0) ? (p->decode_buf + SRR_COMPACT_HEADER_SIZE) : NULL;
            }
            return SRR_PARSER_FRAME_READY;
        }
#endif

        (void)first;
        return SRR_PARSER_ERR_MALFORMED;
    }

    /* Non-delimiter byte */
    if (p->hunting) {
        return SRR_PARSER_NEED_MORE;
    }

    if (p->rx_len >= p->rx_cap) {
        /* Buffer overflow: start hunting for next delimiter */
        p->hunting = true;
        p->rx_len = 0;
        return SRR_PARSER_ERR_OVERFLOW;
    }

    p->rx_buf[p->rx_len++] = byte;
    return SRR_PARSER_NEED_MORE;
}
