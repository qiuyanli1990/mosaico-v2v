#include "aec_processor.h"

#include <stdbool.h>
#include <string.h>

#include "esp_aec.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "pcm_ring.h"

#define AEC_SAMPLE_RATE 16000
#define AEC_INPUT_CAPACITY 16000
#define AEC_REFERENCE_CAPACITY 16000
#define AEC_OUTPUT_CAPACITY 16000

static const char *TAG = "AEC";

static aec_handle_t *aec;
static int aec_chunk;
/* CPU-only PCM rings; keep internal RAM available for peripheral DMA. */
static EXT_RAM_BSS_ATTR int16_t microphone_buffer[AEC_INPUT_CAPACITY];
static EXT_RAM_BSS_ATTR int16_t reference_buffer[AEC_REFERENCE_CAPACITY];
static EXT_RAM_BSS_ATTR int16_t output_buffer[AEC_OUTPUT_CAPACITY];
static pcm_ring_t microphone = {
    .samples = microphone_buffer, .capacity = AEC_INPUT_CAPACITY
};
static pcm_ring_t reference = {
    .samples = reference_buffer, .capacity = AEC_REFERENCE_CAPACITY
};
static pcm_ring_t output = {
    .samples = output_buffer, .capacity = AEC_OUTPUT_CAPACITY
};
static int16_t aec_mic_frame[512];
static int16_t aec_reference_frame[512];
static int16_t aec_output_frame[512];
static int mic_phase;
static int reference_phase;
static int16_t last_output_sample;
static unsigned output_repeat;
static bool reference_seen;
static int64_t last_reference_us;
static SemaphoreHandle_t lock;

static void process_locked(void)
{
    if (!aec || aec_chunk <= 0 || aec_chunk > (int)(sizeof(aec_mic_frame) / sizeof(aec_mic_frame[0]))) {
        return;
    }

    while (microphone.count >= (size_t)aec_chunk) {
        bool reference_ready = reference.count >= (size_t)aec_chunk;
        bool reference_recent = reference_seen &&
                                esp_timer_get_time() - last_reference_us < 50000;
        if (!reference_ready && reference_recent) {
            /* Let a render/capture scheduling jitter settle before pairing frames. */
            break;
        }
        size_t mic_read = pcm_ring_read(&microphone, aec_mic_frame, (size_t)aec_chunk);
        if (mic_read != (size_t)aec_chunk) {
            break;
        }
        size_t ref_read = pcm_ring_read(&reference, aec_reference_frame, (size_t)aec_chunk);
        if (ref_read < (size_t)aec_chunk) {
            memset(aec_reference_frame + ref_read, 0,
                   ((size_t)aec_chunk - ref_read) * sizeof(int16_t));
        }
        aec_process(aec, aec_mic_frame, aec_reference_frame, aec_output_frame);
        pcm_ring_write(&output, aec_output_frame, (size_t)aec_chunk);
    }
}

static void feed_48k_locked(pcm_ring_t *destination, int *phase,
                            const int16_t *samples, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        if (*phase == 0) {
            pcm_ring_write(destination, &samples[i], 1);
        }
        *phase = (*phase + 1) % 3;
    }
}

esp_err_t aec_processor_init(void)
{
    if (aec) {
        return ESP_OK;
    }
    aec = aec_create(AEC_SAMPLE_RATE, 4, 1, AEC_MODE_FD_HIGH_PERF);
    if (!aec) {
        ESP_LOGE(TAG, "Create ESP-SR full-duplex AEC failed");
        return ESP_ERR_NO_MEM;
    }
    aec_chunk = aec_get_chunksize(aec);
    if (aec_chunk <= 0 || aec_chunk > (int)(sizeof(aec_mic_frame) / sizeof(aec_mic_frame[0]))) {
        ESP_LOGE(TAG, "Unsupported AEC frame size: %d", aec_chunk);
        aec_destroy(aec);
        aec = NULL;
        return ESP_ERR_NOT_SUPPORTED;
    }
    lock = xSemaphoreCreateMutex();
    if (!lock) {
        aec_destroy(aec);
        aec = NULL;
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "Software AEC enabled: 48 kHz I/O, 16 kHz reference, chunk=%d, mode=%s",
             aec_chunk, aec_get_mode_string(AEC_MODE_FD_HIGH_PERF));
    return ESP_OK;
}

void aec_processor_reset(void)
{
    if (!lock || xSemaphoreTake(lock, portMAX_DELAY) != pdTRUE) {
        return;
    }
    pcm_ring_reset(&microphone);
    pcm_ring_reset(&reference);
    pcm_ring_reset(&output);
    mic_phase = 0;
    reference_phase = 0;
    last_output_sample = 0;
    output_repeat = 0;
    reference_seen = false;
    last_reference_us = 0;
    xSemaphoreGive(lock);
}

void aec_processor_feed_microphone_48k(const int16_t *samples, size_t count)
{
    if (!aec || !samples || !count) {
        return;
    }
    if (!lock || xSemaphoreTake(lock, portMAX_DELAY) != pdTRUE) {
        return;
    }
    feed_48k_locked(&microphone, &mic_phase, samples, count);
    process_locked();
    xSemaphoreGive(lock);
}

void aec_processor_feed_reference_48k(const int16_t *samples, size_t count)
{
    if (!aec || !samples || !count) {
        return;
    }
    if (!lock || xSemaphoreTake(lock, portMAX_DELAY) != pdTRUE) {
        return;
    }
    feed_48k_locked(&reference, &reference_phase, samples, count);
    reference_seen = true;
    last_reference_us = esp_timer_get_time();
    process_locked();
    xSemaphoreGive(lock);
}

size_t aec_processor_read_microphone_48k(int16_t *samples, size_t count)
{
    if (!samples || !count) {
        return 0;
    }
    if (!lock || xSemaphoreTake(lock, portMAX_DELAY) != pdTRUE) {
        return 0;
    }
    size_t produced = 0;
    while (produced < count) {
        if (!output_repeat) {
            if (pcm_ring_read(&output, &last_output_sample, 1) != 1) {
                samples[produced++] = 0;
                continue;
            }
            output_repeat = 3;
        }
        samples[produced++] = last_output_sample;
        --output_repeat;
    }
    xSemaphoreGive(lock);
    return produced;
}

