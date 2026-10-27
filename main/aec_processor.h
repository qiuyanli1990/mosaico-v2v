#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

/*
 * Software-reference AEC for the Mosaico ES8311 path.
 * The codec runs at 48 kHz while ESP-SR AEC runs at 16 kHz.
 */
esp_err_t aec_processor_init(void);
void aec_processor_reset(void);
void aec_processor_feed_microphone_48k(const int16_t *samples, size_t count);
void aec_processor_feed_reference_48k(const int16_t *samples, size_t count);
size_t aec_processor_read_microphone_48k(int16_t *samples, size_t count);

