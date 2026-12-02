#define _POSIX_C_SOURCE 200809L
#include "sid_audio.h"
#include "sid_dsp.h"
#include "miniaudio.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

struct sid_audio {
    ma_device       device;
    pthread_mutex_t lock;
    uint8_t         regs[SID_AUDIO_MAX_CHIPS][25];
    sid_dsp_t       dsp[SID_AUDIO_MAX_CHIPS];
    int8_t          scope_snap[16];
};

static int chip_is_active(const sid_dsp_t *dsp, const uint8_t regs[25]) {
    if ((regs[0x18] & 0x0Fu) == 0) return 0;
    for (int v = 0; v < 3; v++) {
        if ((regs[v * 7 + 4] & 0x01u) || dsp->v[v].env_state != SID_ENV_IDLE) {
            return 1;
        }
    }
    return 0;
}

static void audio_data_cb(ma_device *dev, void *output, const void *input, ma_uint32 frame_count) {
    (void)input;
    sid_audio_t *au = (sid_audio_t *)dev->pUserData;
    uint8_t local_regs[SID_AUDIO_MAX_CHIPS][25];
    float *out = (float *)output;
    size_t frames = (size_t)frame_count;

    pthread_mutex_lock(&au->lock);
    memcpy(local_regs, au->regs, sizeof(local_regs));
    pthread_mutex_unlock(&au->lock);

    memset(out, 0, frames * 2 * sizeof(float));

    /* Stereo pan weights across 6 chips (even=left-biased, odd=right-biased) */
    static const float PAN_L[SID_AUDIO_MAX_CHIPS] = { 0.80f, 0.20f, 0.65f, 0.35f, 0.55f, 0.45f };
    static const float PAN_R[SID_AUDIO_MAX_CHIPS] = { 0.20f, 0.80f, 0.35f, 0.65f, 0.45f, 0.55f };

    float tmp[2048];
    size_t offset = 0;
    while (offset < frames) {
        size_t chunk = frames - offset;
        if (chunk > 1024) chunk = 1024;

        for (int c = 0; c < SID_AUDIO_MAX_CHIPS; c++) {
            if (!chip_is_active(&au->dsp[c], local_regs[c])) continue;
            sid_dsp_render(&au->dsp[c], local_regs[c], tmp, chunk);
            float pl = PAN_L[c];
            float pr = PAN_R[c];
            for (size_t i = 0; i < chunk; i++) {
                float mono = tmp[i * 2];
                out[(offset + i) * 2 + 0] += mono * pl;
                out[(offset + i) * 2 + 1] += mono * pr;
            }
        }
        offset += chunk;
    }

    for (size_t i = 0; i < frames * 2; i++) {
        if (out[i] > 1.0f) out[i] = 1.0f;
        else if (out[i] < -1.0f) out[i] = -1.0f;
    }

    if (frames >= 64) {
        int8_t snap[16];
        size_t stride = 4; /* 16 * 4 = 64 samples (~1.33ms @ 48kHz) */
        size_t start = 0;
        size_t limit = frames - 16 * stride;
        float prev_m = 0.5f * (out[0] + out[1]);
        for (size_t s = 1; s < limit; s++) {
            float cur_m = 0.5f * (out[s * 2] + out[s * 2 + 1]);
            if (prev_m <= 0.0f && cur_m > 0.0f) {
                start = s;
                break;
            }
            prev_m = cur_m;
        }
        for (size_t i = 0; i < 16; i++) {
            size_t idx = start + i * stride;
            float m = 0.5f * (out[idx * 2] + out[idx * 2 + 1]);
            int v = (int)(m * 220.0f);
            if (v > 127) v = 127;
            if (v < -127) v = -127;
            snap[i] = (int8_t)v;
        }
        pthread_mutex_lock(&au->lock);
        memcpy(au->scope_snap, snap, 16);
        pthread_mutex_unlock(&au->lock);
    }
}

sid_audio_t *sid_audio_start(uint32_t sample_rate, double clock_hz) {
    sid_audio_t *au = (sid_audio_t *)calloc(1, sizeof(sid_audio_t));
    if (!au) return NULL;

    pthread_mutex_init(&au->lock, NULL);
    for (int c = 0; c < SID_AUDIO_MAX_CHIPS; c++) {
        sid_dsp_init(&au->dsp[c], sample_rate, clock_hz);
    }

    ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
    cfg.playback.format   = ma_format_f32;
    cfg.playback.channels = 2;
    cfg.sampleRate        = sample_rate;
    cfg.dataCallback      = audio_data_cb;
    cfg.pUserData         = au;

    if (ma_device_init(NULL, &cfg, &au->device) != MA_SUCCESS) {
        pthread_mutex_destroy(&au->lock);
        free(au);
        return NULL;
    }
    if (ma_device_start(&au->device) != MA_SUCCESS) {
        ma_device_uninit(&au->device);
        pthread_mutex_destroy(&au->lock);
        free(au);
        return NULL;
    }
    return au;
}

void sid_audio_update_chip(sid_audio_t *au, uint8_t chip, const uint8_t regs[25]) {
    if (!au || chip >= SID_AUDIO_MAX_CHIPS) return;
    pthread_mutex_lock(&au->lock);
    memcpy(au->regs[chip], regs, 25);
    pthread_mutex_unlock(&au->lock);
}

void sid_audio_update_all(sid_audio_t *au, const uint8_t regs[SID_AUDIO_MAX_CHIPS][25]) {
    if (!au) return;
    pthread_mutex_lock(&au->lock);
    memcpy(au->regs, regs, sizeof(au->regs));
    pthread_mutex_unlock(&au->lock);
}

void sid_audio_get_scope(sid_audio_t *au, int8_t out_16[16]) {
    if (!au) {
        memset(out_16, 0, 16);
        return;
    }
    pthread_mutex_lock(&au->lock);
    memcpy(out_16, au->scope_snap, 16);
    pthread_mutex_unlock(&au->lock);
}

void sid_audio_stop(sid_audio_t *au) {
    if (!au) return;
    ma_device_uninit(&au->device);
    pthread_mutex_destroy(&au->lock);
    free(au);
}
