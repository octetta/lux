#ifndef SID_DSP_H
#define SID_DSP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SID_ENV_IDLE = 0,
    SID_ENV_ATTACK,
    SID_ENV_DECAY,
    SID_ENV_SUSTAIN,
    SID_ENV_RELEASE
} sid_env_state_t;

typedef struct {
    uint32_t        phase;      /* 24-bit phase accumulator */
    uint32_t        lfsr;       /* 23-bit noise shift register */
    sid_env_state_t env_state;
    float           env_level;  /* 0.0 .. 1.0 */
    uint8_t         prev_gate;
} sid_voice_dsp_t;

typedef struct {
    uint32_t        sample_rate;
    double          clock_hz;
    sid_voice_dsp_t v[3];
    float           svf_lp;
    float           svf_bp;
} sid_dsp_t;

void sid_dsp_init(sid_dsp_t *dsp, uint32_t sample_rate, double clock_hz);
void sid_dsp_render(sid_dsp_t *dsp, const uint8_t regs[25], float *out_stereo, size_t frames);

#ifdef __cplusplus
}
#endif

#endif /* SID_DSP_H */
