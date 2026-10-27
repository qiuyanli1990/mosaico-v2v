#include "usb_capture.h"
#include <stdatomic.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_codec_dev.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "usb_audio.h"
#include "aec_processor.h"

static const char *TAG = "USB_CAPTURE";

static atomic_bool started;
static uint64_t samples_read;
static int64_t next_frame_us;
static esp_codec_dev_handle_t microphone;
static bool microphone_open;
static int16_t microphone_frame[4800];

void usb_capture_set_microphone(esp_codec_dev_handle_t handle)
{
    microphone = handle;
}

static bool open_microphone(void)
{
    if (!microphone) {
        return false;
    }
    esp_codec_dev_sample_info_t info = {
        .sample_rate = 48000,
        .bits_per_sample = 16,
        // The ES8311/BSP voice path uses the ADC's single selected slot.
        .channel = 1,
        .channel_mask = 0,
    };
    int result = esp_codec_dev_open(microphone, &info);
    if (result != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "Open onboard microphone failed: %d", result);
        return false;
    }
    result = esp_codec_dev_set_in_gain(microphone, 30.0f);
    if (result != ESP_CODEC_DEV_OK) {
        ESP_LOGW(TAG, "Set onboard microphone gain failed: %d", result);
    }
    microphone_open = true;
    ESP_LOGI(TAG, "Onboard microphone opened: 48 kHz, 16-bit, mono, gain 30 dB");
    return true;
}

static esp_capture_err_t source_open(esp_capture_audio_src_if_t *src)
{
    (void)src;
    return ESP_CAPTURE_ERR_OK;
}

static esp_capture_err_t source_codecs(esp_capture_audio_src_if_t *src,
                                     const esp_capture_format_id_t **codecs, uint8_t *count)
{
    (void)src;
    static const esp_capture_format_id_t pcm = ESP_CAPTURE_FMT_ID_PCM;
    *codecs = &pcm;
    *count = 1;
    return ESP_CAPTURE_ERR_OK;
}

static esp_capture_err_t source_caps(esp_capture_audio_src_if_t *src,
                                   esp_capture_audio_info_t *requested,
                                   esp_capture_audio_info_t *actual)
{
    (void)src;
    if (requested->format_id != ESP_CAPTURE_FMT_ID_PCM) {
        return ESP_CAPTURE_ERR_NOT_SUPPORTED;
    }
    *actual = (esp_capture_audio_info_t) {
        .format_id = ESP_CAPTURE_FMT_ID_PCM,
        .sample_rate = 48000,
        .channel = 1,
        .bits_per_sample = 16,
    };
    return ESP_CAPTURE_ERR_OK;
}

static esp_capture_err_t source_fixed(esp_capture_audio_src_if_t *src,
                                    const esp_capture_audio_info_t *caps)
{
    (void)src;
    return caps->format_id == ESP_CAPTURE_FMT_ID_PCM && caps->sample_rate == 48000 &&
           caps->channel == 1 && caps->bits_per_sample == 16 ?
           ESP_CAPTURE_ERR_OK : ESP_CAPTURE_ERR_NOT_SUPPORTED;
}

static esp_capture_err_t source_start(esp_capture_audio_src_if_t *src)
{
    (void)src;
    usb_audio_clear();
    aec_processor_reset();
    samples_read = 0;
    next_frame_us = esp_timer_get_time();
    atomic_store(&started, true);
    if (!usb_audio_is_mounted()) {
        if (!open_microphone()) {
            atomic_store(&started, false);
            return ESP_CAPTURE_ERR_NOT_SUPPORTED;
        }
        ESP_LOGI(TAG, "Capture source: onboard microphone");
    } else {
        ESP_LOGI(TAG, "Capture source: USB audio");
    }
    return ESP_CAPTURE_ERR_OK;
}

static esp_capture_err_t source_read(esp_capture_audio_src_if_t *src,
                                   esp_capture_stream_frame_t *frame)
{
    (void)src;
    if (!frame || !frame->data || frame->size <= 0 || frame->size % 2) {
        return ESP_CAPTURE_ERR_INVALID_ARG;
    }
    size_t samples = frame->size / sizeof(int16_t);
    if (samples > sizeof(microphone_frame) / sizeof(microphone_frame[0])) {
        return ESP_CAPTURE_ERR_NOT_SUPPORTED;
    }
    int64_t duration_us = samples * 1000000ULL / 48000;
    next_frame_us += duration_us;
    /* Keep the capture pipeline paced and avoid flooding Opus on USB underflow. */
    while (atomic_load(&started)) {
        int64_t remaining = next_frame_us - esp_timer_get_time();
        if (remaining <= 0) {
            break;
        }
        uint32_t wait_ms = remaining / 1000;
        if (wait_ms > 10) {
            wait_ms = 10;
        }
        vTaskDelay(pdMS_TO_TICKS(wait_ms ? wait_ms : 1));
    }
    if (!atomic_load(&started)) {
        return ESP_CAPTURE_ERR_INVALID_STATE;
    }
    bool use_usb = usb_audio_is_mounted();
    if (!use_usb) {
        if (!microphone) {
            return ESP_CAPTURE_ERR_NOT_SUPPORTED;
        }
        if (!microphone_open) {
            if (!open_microphone()) {
                return ESP_CAPTURE_ERR_INTERNAL;
            }
        }
        int result = esp_codec_dev_read(microphone, frame->data,
                                        (int)(samples * sizeof(int16_t)));
        if (result != ESP_CODEC_DEV_OK) {
            ESP_LOGE(TAG, "Read onboard microphone failed: %d", result);
            return ESP_CAPTURE_ERR_INTERNAL;
        }
        aec_processor_feed_microphone_48k((const int16_t *)frame->data, samples);
        aec_processor_read_microphone_48k((int16_t *)frame->data, samples);
        frame->pts = samples_read * 1000 / 48000;
        samples_read += samples;
        return ESP_CAPTURE_ERR_OK;
    }
    if (!microphone_open) {
        open_microphone();
    }
    if (microphone_open) {
        int result = esp_codec_dev_read(microphone, microphone_frame,
                                        (int)(samples * sizeof(int16_t)));
        if (result == ESP_CODEC_DEV_OK) {
            aec_processor_feed_microphone_48k(microphone_frame, samples);
            aec_processor_read_microphone_48k(microphone_frame, samples);
            usb_audio_write_microphone(microphone_frame, samples);
        } else {
            ESP_LOGW(TAG, "Read onboard microphone for USB UAC failed: %d", result);
            memset(microphone_frame, 0, samples * sizeof(int16_t));
        }
    } else {
        memset(microphone_frame, 0, samples * sizeof(int16_t));
    }
    if (esp_timer_get_time() - next_frame_us > duration_us * 2) {
        next_frame_us = esp_timer_get_time();
    }
    size_t read = usb_audio_read((int16_t *)frame->data, samples);
    memset(frame->data + read * sizeof(int16_t), 0, (samples - read) * sizeof(int16_t));
    frame->pts = samples_read * 1000 / 48000;
    samples_read += samples;
    return ESP_CAPTURE_ERR_OK;
}

static esp_capture_err_t source_stop(esp_capture_audio_src_if_t *src)
{
    (void)src;
    atomic_store(&started, false);
    if (microphone_open) {
        esp_codec_dev_close(microphone);
        microphone_open = false;
    }
    usb_audio_clear();
    aec_processor_reset();
    return ESP_CAPTURE_ERR_OK;
}

esp_capture_audio_src_if_t *usb_capture_source(void)
{
    static esp_capture_audio_src_if_t source = {
        .open = source_open, .close = source_stop, .start = source_start, .stop = source_stop,
        .get_support_codecs = source_codecs, .set_fixed_caps = source_fixed,
        .negotiate_caps = source_caps, .read_frame = source_read,
    };
    return &source;
}
