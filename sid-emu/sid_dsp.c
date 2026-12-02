#include "sid_dsp.h"
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static const float ENV_ATTACK_SEC[16] = {
    0.004f, 0.008f, 0.016f, 0.024f, 0.038f, 0.056f, 0.068f, 0.080f,
    0.100f, 0.250f, 0.500f, 0.800f, 1.000f, 3.000f, 5.000f, 8.000f
};
static const float ENV_DECAY_SEC[16] = {
    0.008f, 0.024f, 0.048f, 0.072f, 0.114f, 0.168f, 0.204f, 0.240f,
    0.300f, 0.750f, 1.500f, 2.400f, 3.000f, 9.000f, 15.00f, 24.00f
};
static const float ENV_RELEASE_SEC[16] = {
    0.012f, 0.024f, 0.048f, 0.072f, 0.114f, 0.168f, 0.204f, 0.240f,
    0.300f, 0.750f, 1.500f, 2.400f, 3.000f, 9.000f, 15.00f, 24.00f
};

void sid_dsp_init(sid_dsp_t *dsp, uint32_t sample_rate, double clock_hz) {
    memset(dsp, 0, sizeof(*dsp));
    dsp->sample_rate = (sample_rate > 0) ? sample_rate : 48000u;
    dsp->clock_hz = (clock_hz > 0.0) ? clock_hz : 985248.4;
    for (int i = 0; i < 3; i++) {
        dsp->v[i].lfsr = 0x7FFFF8u;
        dsp->v[i].env_state = SID_ENV_IDLE;
    }
}

static float step_env(sid_voice_dsp_t *v, uint8_t gate, uint8_t ad, uint8_t sr, float inv_sr) {
    if (gate && !v->prev_gate) {
        v->env_state = SID_ENV_ATTACK;
    } else if (!gate && v->prev_gate) {
        v->env_state = SID_ENV_RELEASE;
    }
    v->prev_gate = gate;

    float sustain = (float)((sr >> 4) & 0x0F) / 15.0f;

    switch (v->env_state) {
        case SID_ENV_ATTACK: {
            float rate = inv_sr / ENV_ATTACK_SEC[(ad >> 4) & 0x0F];
            v->env_level += rate;
            if (v->env_level >= 1.0f) {
                v->env_level = 1.0f;
                v->env_state = SID_ENV_DECAY;
            }
            break;
        }
        case SID_ENV_DECAY: {
            float rate = inv_sr / ENV_DECAY_SEC[ad & 0x0F];
            v->env_level -= (v->env_level - sustain) * (rate * 3.0f + 1e-6f);
            if (v->env_level <= sustain + 0.0005f) {
                v->env_level = sustain;
                v->env_state = SID_ENV_SUSTAIN;
            }
            break;
        }
        case SID_ENV_SUSTAIN:
            v->env_level = sustain;
            break;
        case SID_ENV_RELEASE: {
            float rate = inv_sr / ENV_RELEASE_SEC[sr & 0x0F];
            v->env_level -= v->env_level * (rate * 3.0f + 1e-6f);
            if (v->env_level <= 0.0005f) {
                v->env_level = 0.0f;
                v->env_state = SID_ENV_IDLE;
            }
            break;
        }
        case SID_ENV_IDLE:
        default:
            v->env_level = 0.0f;
            break;
    }
    return v->env_level;
}

static uint16_t voice_wave_12bit(const sid_voice_dsp_t *v, uint8_t cr, uint16_t pw, uint8_t mod_msb) {
    uint32_t p = v->phase & 0xFFFFFFu;
    uint16_t out = 0xFFFu;
    int any = 0;

    if (cr & 0x10u) { /* Triangle */
        uint32_t tri_phase = p;
        if (cr & 0x04u) { /* Ring mod: XOR MSB with modulator voice MSB */
            if (mod_msb) tri_phase ^= 0x800000u;
        }
        uint16_t tri = (uint16_t)((tri_phase & 0x800000u)
            ? (~(tri_phase >> 11) & 0xFFFu)
            : ((tri_phase >> 11) & 0xFFFu));
        out &= tri;
        any = 1;
    }
    if (cr & 0x20u) { /* Sawtooth */
        uint16_t saw = (uint16_t)((p >> 12) & 0xFFFu);
        out &= saw;
        any = 1;
    }
    if (cr & 0x40u) { /* Pulse */
        uint16_t pul = ((p >> 12) >= pw) ? 0xFFFu : 0x000u;
        out &= pul;
        any = 1;
    }
    if (cr & 0x80u) { /* Noise */
        uint16_t noi = (uint16_t)(((v->lfsr >> 11) & 0xFFFu));
        out &= noi;
        any = 1;
    }

    return any ? out : 0x800u;
}

void sid_dsp_render(sid_dsp_t *dsp, const uint8_t regs[25], float *out_stereo, size_t frames) {
    float inv_sr = 1.0f / (float)dsp->sample_rate;
    double step_scale = dsp->clock_hz / (double)dsp->sample_rate;

    /* Filter parameters */
    int fc_raw = (int)(regs[0x15] & 0x07u) | ((int)regs[0x16] << 3);
    float fc_hz = 30.0f + (float)fc_raw * 5.8f;
    float f_coef = 2.0f * sinf((float)M_PI * fc_hz * inv_sr);
    if (f_coef > 0.85f) f_coef = 0.85f;

    int res_raw = (regs[0x17] >> 4) & 0x0Fu;
    float q_inv = 1.0f / (0.707f + (float)res_raw * 0.42f);

    uint8_t filt_route = regs[0x17] & 0x07u;
    uint8_t filt_mode  = regs[0x18] & 0x70u;
    uint8_t v3_off     = (regs[0x18] & 0x80u) != 0;
    float master_vol   = (float)(regs[0x18] & 0x0Fu) / 15.0f;

    uint32_t phase_inc[3];
    uint16_t pw[3];
    uint8_t  cr[3], ad[3], sr[3];

    for (int i = 0; i < 3; i++) {
        size_t b = (size_t)i * 7u;
        uint16_t freq = (uint16_t)regs[b + 0] | ((uint16_t)regs[b + 1] << 8);
        phase_inc[i] = (uint32_t)((double)freq * step_scale);
        pw[i] = (uint16_t)regs[b + 2] | (((uint16_t)regs[b + 3] & 0x0Fu) << 8);
        cr[i] = regs[b + 4];
        ad[i] = regs[b + 5];
        sr[i] = regs[b + 6];
    }

    for (size_t n = 0; n < frames; n++) {
        uint8_t prev_msb[3];
        uint8_t wrapped_msb[3];

        /* Advance phase accumulators & LFSRs */
        for (int i = 0; i < 3; i++) {
            sid_voice_dsp_t *v = &dsp->v[i];
            prev_msb[i] = (uint8_t)((v->phase >> 23) & 1u);
            uint32_t prev_p = v->phase;

            if (cr[i] & 0x08u) { /* Test bit resets oscillator */
                v->phase = 0;
                wrapped_msb[i] = 0;
            } else {
                v->phase = (v->phase + phase_inc[i]) & 0xFFFFFFu;
                uint8_t cur_msb = (uint8_t)((v->phase >> 23) & 1u);
                wrapped_msb[i] = (prev_msb[i] == 1u && cur_msb == 0u);

                /* Clock 23-bit LFSR when bit 19 rises */
                if (((prev_p ^ v->phase) & (1u << 19)) && (v->phase & (1u << 19))) {
                    uint32_t b22 = (v->lfsr >> 22) & 1u;
                    uint32_t b17 = (v->lfsr >> 17) & 1u;
                    v->lfsr = ((v->lfsr << 1) | (b22 ^ b17)) & 0x7FFFFFu;
                    if (v->lfsr == 0) v->lfsr = 0x7FFFF8u;
                }
            }
        }

        /* Apply Hard Sync (0x02) from modulator voice (i + 2) % 3 */
        for (int i = 0; i < 3; i++) {
            if (cr[i] & 0x02u) {
                int mod = (i + 2) % 3;
                if (wrapped_msb[mod]) {
                    dsp->v[i].phase = 0;
                }
            }
        }

        /* Generate and mix voices */
        float direct_mix = 0.0f;
        float filt_in = 0.0f;

        for (int i = 0; i < 3; i++) {
            float env = step_env(&dsp->v[i], (cr[i] & 0x01u) != 0, ad[i], sr[i], inv_sr);
            if (i == 2 && v3_off && !(filt_route & 0x04u)) {
                continue;
            }
            int mod = (i + 2) % 3;
            uint8_t mod_msb = (uint8_t)((dsp->v[mod].phase >> 23) & 1u);
            uint16_t raw = voice_wave_12bit(&dsp->v[i], cr[i], pw[i], mod_msb);
            float vsample = (((float)raw / 2048.0f) - 1.0f) * env * 0.33f;

            if ((filt_route & (1u << i)) && filt_mode != 0) {
                filt_in += vsample;
            } else {
                direct_mix += vsample;
            }
        }

        /* 2-pole State-Variable Filter */
        float filt_out = 0.0f;
        if (filt_mode != 0) {
            float hp = filt_in - dsp->svf_lp - q_inv * dsp->svf_bp;
            dsp->svf_bp += f_coef * hp;
            dsp->svf_lp += f_coef * dsp->svf_bp;

            if (filt_mode & 0x10u) filt_out += dsp->svf_lp;
            if (filt_mode & 0x20u) filt_out += dsp->svf_bp;
            if (filt_mode & 0x40u) filt_out += hp;
        }

        float mix = (direct_mix + filt_out) * master_vol;
        /* Soft clip */
        if (mix > 1.0f) mix = 1.0f;
        if (mix < -1.0f) mix = -1.0f;

        out_stereo[n * 2 + 0] = mix;
        out_stereo[n * 2 + 1] = mix;
    }
}
