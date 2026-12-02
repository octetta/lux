#ifndef LUX_SID_CLIENT_H
#define LUX_SID_CLIENT_H

#include "srr/srr.h"
#include "srr/srr_sid.h"
#include "srr/srr_udp.h"
#if !defined(SRR_VERSION_HEX) || SRR_VERSION_HEX < 0x000102
#error "lux requires srr >= 0.1.2 (for SRR_SID_OP_IDENTIFY)"
#endif
#include <math.h>
#include <stdint.h>
#include <string.h>

/* NTSC C-3 .. B-4 16-bit SID frequency table (24 semitones) */
static const uint16_t SID_NOTES[24] = {
    0x1125, 0x122A, 0x133F, 0x1464, 0x159A, 0x16E3,
    0x183F, 0x19B1, 0x1B38, 0x1CD6, 0x1E8D, 0x205E,
    0x224B, 0x2455, 0x267E, 0x28C8, 0x2B34, 0x2DC6,
    0x307F, 0x3361, 0x366F, 0x39AC, 0x3D1A, 0x40BC
};

/* Compute 16-bit SID frequency with octave, detune, and optional major-triad arpeggio */
static inline uint16_t sid_client_note_freq(int8_t semi, int8_t octave,
                                            int8_t semi_off, int8_t cent_off,
                                            uint8_t arp_enabled, uint8_t arp_step) {
    static const int8_t ARP_OFFSETS[3] = { 0, 4, 7 };
    double f = (double)SID_NOTES[semi];
    if (octave > 0) f *= (double)(1u << octave);
    else if (octave < 0) f /= (double)(1u << (-octave));
    int total_cents = (int)semi_off * 100 + (int)cent_off;
    if (arp_enabled) {
        total_cents += (int)ARP_OFFSETS[arp_step % 3u] * 100;
    }
    if (total_cents != 0) {
        f *= pow(2.0, (double)total_cents / 1200.0);
    }
    if (f < 1.0) f = 1.0;
    if (f > 65535.0) f = 65535.0;
    return (uint16_t)(f + 0.5);
}

/* Diff regs[0..24] against last_pulsed and send minimal WRITE_REG / BATCH / DUMP */
static inline int sid_client_pulse_diff(srr_udp_endpoint_t *ep, uint8_t chip,
                                        const uint8_t regs[SRR_SID_NUM_REGS],
                                        uint8_t last_pulsed[SRR_SID_NUM_REGS]) {
    if (!ep) return 0;
    uint8_t pairs[8];
    size_t diff_count = 0;
    for (uint8_t i = 0; i < SRR_SID_NUM_REGS; i++) {
        if (regs[i] != last_pulsed[i]) {
            if (diff_count < 4) {
                pairs[diff_count * 2 + 0] = i;
                pairs[diff_count * 2 + 1] = regs[i];
            }
            diff_count++;
        }
    }
    if (diff_count == 0) return 0;

    uint16_t svc = SRR_SVC_SID_CHIP(chip);
    if (diff_count == 1) {
        srr_udp_pulse(ep, svc, SRR_SID_OP_WRITE_REG, pairs, 2);
    } else if (diff_count <= 4) {
        srr_udp_pulse(ep, svc, SRR_SID_OP_WRITE_BATCH, pairs, diff_count * 2);
    } else {
        srr_udp_pulse(ep, svc, SRR_SID_OP_WRITE_DUMP, regs, SRR_SID_NUM_REGS);
    }
    memcpy(last_pulsed, regs, SRR_SID_NUM_REGS);
    return 1;
}

/* Query backend capability (IDENTIFY with legacy P1 READ_REGS fallback) */
static inline int sid_client_query_backend(srr_udp_endpoint_t *ep,
                                           uint8_t *backend,
                                           uint8_t *chips,
                                           uint8_t *voices) {
    if (!ep) {
        *backend = 0;
        *chips = 0;
        *voices = 0;
        return -1;
    }
    uint8_t info[8];
    size_t rlen = 0;
    int rc = srr_udp_request(ep, SRR_SVC_SID_CHIP(0), SRR_SID_OP_IDENTIFY,
                             NULL, 0, info, sizeof(info), &rlen, 15);
    if (rc == 0 && rlen >= 4) {
        *backend = (info[0] == 0) ? 3u : info[0]; /* 1=EMU, 2=P1, 3=HEADLESS */
        *chips   = info[1];
        *voices  = info[2];
        return 0;
    }
    if (rc == -3) {
        uint8_t dummy[SRR_SID_NUM_REGS];
        *backend = 2u;
        *voices  = 3u;
        *chips   = (srr_udp_request(ep, SRR_SVC_SID_CHIP(1), SRR_SID_OP_READ_REGS,
                                    NULL, 0, dummy, sizeof(dummy), &rlen, 15) == 0) ? 6u : 1u;
        return 0;
    }
    *backend = 0;
    *chips   = 0;
    *voices  = 0;
    return -1;
}

#endif /* LUX_SID_CLIENT_H */
