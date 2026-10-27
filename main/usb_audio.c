#include "usb_audio.h"
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "pcm_ring.h"
#include "usb_device_uac.h"

#define INPUT_BUFFER_SAMPLES 4800
#define MIC_OUTPUT_BUFFER_SAMPLES 9600

static portMUX_TYPE input_lock = portMUX_INITIALIZER_UNLOCKED;
static int16_t input_buffer[INPUT_BUFFER_SAMPLES];
static pcm_ring_t input = {.samples = input_buffer, .capacity = INPUT_BUFFER_SAMPLES};
static int16_t microphone_buffer[MIC_OUTPUT_BUFFER_SAMPLES];
static pcm_ring_t microphone_output = {
    .samples = microphone_buffer, .capacity = MIC_OUTPUT_BUFFER_SAMPLES
};
static usb_audio_stats_t state = {.host_volume = 100};
static bool forwarding;
static int64_t last_packet_us;

/* Namespaced by main/CMakeLists.txt; keep the component's own state in sync. */
void uac_device_mount_cb(void);
void uac_device_umount_cb(void);
void uac_device_suspend_cb(bool remote_wakeup_en);
void uac_device_resume_cb(void);

static esp_err_t receive_audio(uint8_t *data, size_t length, void *ctx)
{
    (void)ctx;
    int16_t mono[256];
    unsigned peak = 0;
    size_t frames = length / (2 * sizeof(int16_t));
    for (size_t offset = 0; offset < frames;) {
        size_t count = frames - offset;
        if (count > 256) {
            count = 256;
        }
        for (size_t i = 0; i < count; ++i) {
            size_t at = (offset + i) * 4;
            int16_t left = (int16_t)((uint16_t)data[at] | ((uint16_t)data[at + 1] << 8));
            int16_t right = (int16_t)((uint16_t)data[at + 2] | ((uint16_t)data[at + 3] << 8));
            mono[i] = ((int32_t)left + right) / 2;
            unsigned magnitude = mono[i] < 0 ? -(int32_t)mono[i] : mono[i];
            if (magnitude > peak) {
                peak = magnitude;
            }
        }
        portENTER_CRITICAL(&input_lock);
        if (forwarding && !state.host_muted) {
            pcm_ring_write(&input, mono, count);
        }
        portEXIT_CRITICAL(&input_lock);
        offset += count;
    }
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&input_lock);
    state.bytes_received += length;
    state.level = peak * 100 / 32768;
    last_packet_us = now;
    portEXIT_CRITICAL(&input_lock);
    return ESP_OK;
}

static void host_mute(uint32_t mute, void *ctx)
{
    (void)ctx;
    portENTER_CRITICAL(&input_lock);
    state.host_muted = mute != 0;
    if (mute) {
        pcm_ring_reset(&input);
    }
    portEXIT_CRITICAL(&input_lock);
}

static void host_volume(uint32_t volume, void *ctx)
{
    (void)ctx;
    /* Keep host volume separate from the TTS speaker volume. */
    portENTER_CRITICAL(&input_lock);
    state.host_volume = volume > 100 ? 100 : volume;
    portEXIT_CRITICAL(&input_lock);
}

static esp_err_t provide_microphone(uint8_t *data, size_t length,
                                    size_t *bytes_read, void *ctx)
{
    (void)ctx;
    if (!data || !bytes_read || length % sizeof(int16_t)) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t samples = length / sizeof(int16_t);
    portENTER_CRITICAL(&input_lock);
    size_t read = forwarding ? pcm_ring_read(&microphone_output, (int16_t *)data, samples) : 0;
    portEXIT_CRITICAL(&input_lock);
    if (read < samples) {
        memset(data + read * sizeof(int16_t), 0,
               (samples - read) * sizeof(int16_t));
    }
    *bytes_read = length;
    return ESP_OK;
}

esp_err_t usb_audio_init(void)
{
    _Static_assert(CONFIG_UAC_SAMPLE_RATE == 48000, "USB input must be 48 kHz");
    _Static_assert(CONFIG_UAC_SPEAKER_CHANNEL_NUM == 2, "USB input must be stereo");
    _Static_assert(CONFIG_UAC_MIC_CHANNEL_NUM == 1, "USB microphone must be mono");
    _Static_assert(CONFIG_UAC_BYTES_PER_SAMPLE == 2, "USB input must be 16-bit PCM");
    uac_device_config_t config = {
        .output_cb = receive_audio,
        .input_cb = provide_microphone,
        .set_mute_cb = host_mute,
        .set_volume_cb = host_volume,
    };
    return uac_device_init(&config);
}

bool usb_audio_is_mounted(void)
{
    bool mounted;
    portENTER_CRITICAL(&input_lock);
    mounted = state.mounted;
    portEXIT_CRITICAL(&input_lock);
    return mounted;
}

void usb_audio_enable_forwarding(bool enabled)
{
    portENTER_CRITICAL(&input_lock);
    forwarding = enabled;
    pcm_ring_reset(&input);
    pcm_ring_reset(&microphone_output);
    portEXIT_CRITICAL(&input_lock);
}

void usb_audio_clear(void)
{
    portENTER_CRITICAL(&input_lock);
    pcm_ring_reset(&input);
    pcm_ring_reset(&microphone_output);
    portEXIT_CRITICAL(&input_lock);
}

size_t usb_audio_read(int16_t *samples, size_t count)
{
    portENTER_CRITICAL(&input_lock);
    size_t read = pcm_ring_read(&input, samples, count);
    portEXIT_CRITICAL(&input_lock);
    return read;
}

void usb_audio_write_microphone(const int16_t *samples, size_t count)
{
    if (!samples || !count) {
        return;
    }
    portENTER_CRITICAL(&input_lock);
    if (forwarding) {
        pcm_ring_write(&microphone_output, samples, count);
    }
    portEXIT_CRITICAL(&input_lock);
}

void usb_audio_get_stats(usb_audio_stats_t *stats)
{
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&input_lock);
    *stats = state;
    stats->streaming = state.mounted && last_packet_us && now - last_packet_us < 500000;
    stats->dropped_samples = input.dropped;
    stats->buffered_samples = input.count;
    stats->mic_dropped_samples = microphone_output.dropped;
    if (!stats->streaming || stats->host_muted) {
        stats->level = 0;
    }
    portEXIT_CRITICAL(&input_lock);
}

void tud_mount_cb(void)
{
    uac_device_mount_cb();
    portENTER_CRITICAL(&input_lock);
    state.mounted = true;
    last_packet_us = 0;
    pcm_ring_reset(&input);
    pcm_ring_reset(&microphone_output);
    portEXIT_CRITICAL(&input_lock);
    ESP_LOGI("USB_AUDIO", "Mounted as Mosaico (48 kHz stereo speaker + mono microphone)");
}

void tud_umount_cb(void)
{
    uac_device_umount_cb();
    portENTER_CRITICAL(&input_lock);
    state.mounted = false;
    last_packet_us = 0;
    pcm_ring_reset(&input);
    pcm_ring_reset(&microphone_output);
    portEXIT_CRITICAL(&input_lock);
}

void tud_suspend_cb(bool remote_wakeup_en)
{
    uac_device_suspend_cb(remote_wakeup_en);
    tud_umount_cb();
}

void tud_resume_cb(void)
{
    uac_device_resume_cb();
    portENTER_CRITICAL(&input_lock);
    state.mounted = true;
    last_packet_us = 0;
    pcm_ring_reset(&input);
    pcm_ring_reset(&microphone_output);
    portEXIT_CRITICAL(&input_lock);
}

