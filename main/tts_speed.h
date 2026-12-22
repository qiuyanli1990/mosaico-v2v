#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_ae_sonic.h"

#define TTS_PLAYBACK_SPEED 1.5f
#define TTS_SPEED_TAIL_WAIT_US 250000
#define TTS_SPEED_HIGH_SAMPLES 4800  /* 100 ms at 48 kHz */
#define TTS_SPEED_LOW_SAMPLES 2400   /* 50 ms, reserve for Sonic lookahead/jitter */

typedef bool (*tts_speed_sink_t)(void *context, const int16_t *samples, size_t count);

/* The owner serializes processing, flushing, and stream lifecycle operations. */
typedef struct {
    esp_ae_sonic_handle_t sonic;
    tts_speed_sink_t sink;
    void *context;
    bool pending;
    bool transformed;
    float rate;
    uint32_t rate_changes;
    uint64_t input_samples;
    uint64_t output_samples;
    int64_t last_input_us;
} tts_speed_t;

bool tts_speed_open(tts_speed_t *speed, tts_speed_sink_t sink, void *context);
bool tts_speed_update_buffer(tts_speed_t *speed, size_t buffered_samples);
bool tts_speed_write(tts_speed_t *speed, const int16_t *samples, size_t count, int64_t now_us);
bool tts_speed_flush(tts_speed_t *speed);
void tts_speed_reset(tts_speed_t *speed);
void tts_speed_close(tts_speed_t *speed);
