#ifndef SID_AUDIO_H
#define SID_AUDIO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SID_AUDIO_MAX_CHIPS 6

typedef struct sid_audio sid_audio_t;

sid_audio_t *sid_audio_start(uint32_t sample_rate, double clock_hz);
void         sid_audio_update_chip(sid_audio_t *au, uint8_t chip, const uint8_t regs[25]);
void         sid_audio_update_all(sid_audio_t *au, const uint8_t regs[SID_AUDIO_MAX_CHIPS][25]);
void         sid_audio_get_scope(sid_audio_t *au, int8_t out_16[16]);
void         sid_audio_stop(sid_audio_t *au);

#ifdef __cplusplus
}
#endif

#endif /* SID_AUDIO_H */
