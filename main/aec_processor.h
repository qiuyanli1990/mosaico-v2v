#pragma once
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

/*
 * ES8311 capture is interleaved [microphone, DAC reference] at 48 kHz.
 * Both channels share one stereo resampler before ESP-SR AEC runs at 16 kHz;
 * the clean mono signal is converted back to 48 kHz for the capture path.
 */
#define AEC_CAPTURE_FRAMES_48K 480U
#define AEC_CAPTURE_CHANNELS 2U

esp_err_t aec_processor_init(void);
esp_err_t aec_processor_reset(void);
esp_err_t aec_processor_feed_capture_48k(const int16_t *interleaved, size_t frames);
/* Returns available processed 48 kHz mono samples; the caller feeds more I2S
 * data when short. Never inserts silence: the I2S reader supplies real PCM. */
size_t aec_processor_read_microphone_48k(int16_t *samples, size_t count);
