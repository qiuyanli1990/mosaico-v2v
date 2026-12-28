#include "board_audio.h"

#include <inttypes.h>
#include <limits.h>
#include <stdatomic.h>
#include <string.h>
#include "aec_processor.h"
#include "crash_trace.h"
#include "bsp/esp_mosaico.h"
#include "driver/i2s_std.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_codec_dev_defaults.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "pcm_ring.h"
#include "pcm_timeline.h"

#define DMA_SAMPLES 240                  /* 5 ms playback mixer block */
#define CAPTURE_SAMPLES 4800             /* 100 ms of processed 48 kHz mono */
#define PLAYBACK_SAMPLES 9600            /* 200 ms per mixer input */

static const char *TAG = "BOARD_AUDIO";
static esp_codec_dev_handle_t speaker;
static esp_codec_dev_handle_t microphone;
static i2s_chan_handle_t tx_channel, rx_channel;
static const audio_codec_data_if_t *data_if;
static const audio_codec_ctrl_if_t *control_if;
static const audio_codec_gpio_if_t *gpio_if;
static SemaphoreHandle_t routing_lock;
static atomic_uint requested_volume;
static atomic_uint input_level;
static atomic_bool ready;
static bool output_enabled[BOARD_AUDIO_SOURCES];
static int input_source = -1;
static uint32_t route_generation;
static int64_t last_speech_us;
static bool microphone_open;

/* Processed audio lives in PSRAM; the capture task's stack also uses PSRAM. */
static EXT_RAM_BSS_ATTR int16_t input_storage[BOARD_AUDIO_SOURCES][CAPTURE_SAMPLES];
static EXT_RAM_BSS_ATTR int16_t output_storage[BOARD_AUDIO_SOURCES][PLAYBACK_SAMPLES];
static pcm_ring_t inputs[BOARD_AUDIO_SOURCES];
static pcm_ring_t outputs[BOARD_AUDIO_SOURCES];

static unsigned peak(const int16_t *samples, size_t count)
{
    unsigned result = 0;
    for (size_t i = 0; i < count; ++i) {
        unsigned value = samples[i] < 0 ? -(int32_t)samples[i] : samples[i];
        if (value > result) result = value;
    }
    return result;
}

static esp_codec_dev_handle_t create_codec(esp_codec_dev_type_t type, int16_t pa_pin)
{
    es8311_codec_cfg_t codec_config = {
        .ctrl_if = control_if, .gpio_if = gpio_if,
        .codec_mode = type == ESP_CODEC_DEV_TYPE_OUT ?
                      ESP_CODEC_DEV_WORK_MODE_DAC : ESP_CODEC_DEV_WORK_MODE_ADC,
        .pa_pin = pa_pin, .use_mclk = true, .digital_mic = false,
        .hw_gain = {.pa_voltage = 5.0f, .codec_dac_voltage = 3.3f},
        /* ES8311 returns ADC on the left slot and the DAC reference on the
         * right slot of the same I2S frame; the AEC uses that hardware pair
         * instead of a software playback history. */
        .no_dac_ref = false,
    };
    const audio_codec_if_t *device = es8311_codec_new(&codec_config);
    if (!device) return NULL;
    esp_codec_dev_cfg_t config = {
        .dev_type = type, .codec_if = device, .data_if = data_if,
    };
    return esp_codec_dev_new(&config);
}

static bool open_microphone(void)
{
    if (!microphone) return false;
    esp_codec_dev_sample_info_t format = {
        .sample_rate = BOARD_AUDIO_RATE, .bits_per_sample = 16,
        .channel = AEC_CAPTURE_CHANNELS,
    };
    int result = esp_codec_dev_open(microphone, &format);
    if (result != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "Open microphone failed: %d", result);
        return false;
    }
    int reference_config = 0;
    result = esp_codec_dev_read_reg(microphone, 0x44, &reference_config);
    if (result != ESP_CODEC_DEV_OK || (reference_config & 0x70) != 0x50) {
        ESP_LOGE(TAG, "ES8311 DAC reference is unavailable: REG44=0x%02x, error=%d",
                 reference_config, result);
        esp_codec_dev_close(microphone);
        return false;
    }
    result = esp_codec_dev_set_in_gain(microphone, 30.0f);
    if (result != ESP_CODEC_DEV_OK) {
        ESP_LOGW(TAG, "Set microphone gain failed: %d", result);
    }
    microphone_open = true;
    ESP_LOGI(TAG, "Onboard microphone opened: 48 kHz, 16-bit, "
             "stereo [ADC mic, DAC reference], gain 30 dB");
    return true;
}

/* AEC capture task: the ES8311 stereo read supplies [mic, DAC reference]
 * from the same I2S frame, so the reference needs no delay or timeline. */
static void input_task(void *argument)
{
    (void)argument;
    size_t stereo_samples = AEC_CAPTURE_FRAMES_48K * AEC_CAPTURE_CHANNELS;
    int16_t *capture = heap_caps_aligned_calloc(16, stereo_samples, sizeof(int16_t),
                                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int16_t *clean = heap_caps_aligned_calloc(16, AEC_CAPTURE_FRAMES_48K, sizeof(int16_t),
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!capture || !clean) {
        ESP_LOGE(TAG, "Microphone buffers unavailable");
        heap_caps_free(capture);
        heap_caps_free(clean);
        vTaskDelete(NULL);
        return;
    }
    uint64_t mic_samples = 0, processed = 0, sent[2] = {0};
    unsigned raw_peak = 0, clean_peak = 0, resets = 0, bypass_frames = 0;
    unsigned dsp_frames = 0;
    int64_t next_metrics_us = 0;
    int active_source = -2;
    uint32_t active_generation = 0;
    size_t produced = 0;
    bool capture_started = false;
    for (;;) {
        if (!microphone_open) {
            if (!open_microphone()) {
                vTaskDelay(pdMS_TO_TICKS(100));
                continue;
            }
            produced = 0;
            capture_started = false;
        }
        /* Keep the adaptive filter converged for the whole conversation by
         * resetting its history only when capture (re)starts. */
        xSemaphoreTake(routing_lock, portMAX_DELAY);
        int selected = input_source;
        uint32_t generation = route_generation;
        xSemaphoreGive(routing_lock);
        if (selected < 0) {
            if (capture_started) {
                capture_started = false;
            }
            if (selected != active_source || generation != active_generation) {
                active_source = selected;
                active_generation = generation;
            }
        } else if (!capture_started || selected != active_source || generation != active_generation) {
            active_source = selected;
            active_generation = generation;
            capture_started = true;
            if (aec_processor_reset() != ESP_OK) {
                ESP_LOGE(TAG, "AEC reset failed");
                vTaskDelay(pdMS_TO_TICKS(100));
                continue;
            }
            produced = 0;
            ++resets;
        }
        size_t got = aec_processor_read_microphone_48k(clean + produced,
                                                       AEC_CAPTURE_FRAMES_48K - produced);
        produced += got;
        if (produced >= AEC_CAPTURE_FRAMES_48K) {
            unsigned clean_value = peak(clean, AEC_CAPTURE_FRAMES_48K);
            if (clean_value > clean_peak) clean_peak = clean_value;
            if (selected >= 0) {
                xSemaphoreTake(routing_lock, portMAX_DELAY);
                if (input_source == selected && route_generation == generation) {
                    pcm_ring_write(&inputs[selected], clean, AEC_CAPTURE_FRAMES_48K);
                    sent[selected] += AEC_CAPTURE_FRAMES_48K;
                }
                xSemaphoreGive(routing_lock);
                processed += AEC_CAPTURE_FRAMES_48K;
            }
            produced = 0;
            int64_t now = esp_timer_get_time();
            if (now >= next_metrics_us) {
                xSemaphoreTake(routing_lock, portMAX_DELAY);
                uint64_t dropped = inputs[0].dropped + inputs[1].dropped;
                int route = input_source;
                xSemaphoreGive(routing_lock);
                ESP_LOGI(TAG, "Mic=%" PRIu64 " AEC=%" PRIu64 " routed=%" PRIu64 "/%" PRIu64
                         " raw_peak=%u clean_peak=%u route=%d resets=%u dsp_frames=%u"
                         " bypass_frames=%u input_dropped=%" PRIu64
                         " dma_drops=%u stack_free=%u",
                         mic_samples, processed, sent[0], sent[1], raw_peak, clean_peak,
                         route, resets, dsp_frames, bypass_frames, dropped,
                         (unsigned)0, (unsigned)uxTaskGetStackHighWaterMark(NULL));
                raw_peak = clean_peak = 0;
                next_metrics_us = now + 10000000;
            }
            continue;
        }
        int result = esp_codec_dev_read(microphone, capture,
                                        (int)(stereo_samples * sizeof(int16_t)));
        if (result != ESP_CODEC_DEV_OK) {
            ESP_LOGE(TAG, "Read microphone/DAC reference failed: %d", result);
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        mic_samples += AEC_CAPTURE_FRAMES_48K;
        unsigned mic_value = 0;
        for (size_t i = 0; i < AEC_CAPTURE_FRAMES_48K; ++i) {
            unsigned magnitude = capture[i * AEC_CAPTURE_CHANNELS] < 0 ?
                (unsigned)-(int32_t)capture[i * AEC_CAPTURE_CHANNELS] :
                (unsigned)capture[i * AEC_CAPTURE_CHANNELS];
            if (magnitude > mic_value) mic_value = magnitude;
        }
        if (mic_value > raw_peak) raw_peak = mic_value;
        atomic_store(&input_level, mic_value * 100 / 32768);
        if (aec_processor_feed_capture_48k(capture, AEC_CAPTURE_FRAMES_48K) != ESP_OK) {
            ESP_LOGE(TAG, "AEC capture failed; resetting");
            ++bypass_frames;
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        ++dsp_frames;
    }
}

static void output_task(void *argument)
{
    (void)argument;
    int16_t first[DMA_SAMPLES], second[DMA_SAMPLES], mixed[DMA_SAMPLES];
    unsigned applied_volume = UINT_MAX;
    for (;;) {
        unsigned volume = atomic_load(&requested_volume);
        if (volume != applied_volume && esp_codec_dev_set_out_vol(speaker, volume) == ESP_CODEC_DEV_OK) {
            applied_volume = volume;
        }
        xSemaphoreTake(routing_lock, portMAX_DELAY);
        size_t a = output_enabled[0] ? pcm_ring_read(&outputs[0], first, DMA_SAMPLES) : 0;
        size_t b = output_enabled[1] ? pcm_ring_read(&outputs[1], second, DMA_SAMPLES) : 0;
        xSemaphoreGive(routing_lock);
        memset(first + a, 0, (DMA_SAMPLES - a) * sizeof(*first));
        memset(second + b, 0, (DMA_SAMPLES - b) * sizeof(*second));
        pcm_mix_s16(mixed, first, second, DMA_SAMPLES);
        if (!volume) memset(mixed, 0, sizeof(mixed));
        int result = esp_codec_dev_write(speaker, mixed, sizeof(mixed));
        if (result != ESP_CODEC_DEV_OK) {
            ESP_LOGE(TAG, "DAC write failed: %d", result);
            vTaskDelay(pdMS_TO_TICKS(10));
        } else if (peak(mixed, DMA_SAMPLES)) {
            xSemaphoreTake(routing_lock, portMAX_DELAY);
            last_speech_us = esp_timer_get_time();
            xSemaphoreGive(routing_lock);
        }
    }
}

esp_err_t board_audio_init(unsigned volume)
{
    if (speaker) return ESP_ERR_INVALID_STATE;
    ESP_RETURN_ON_ERROR(aec_processor_init(), TAG, "AEC init failed");
    routing_lock = xSemaphoreCreateMutex();
    if (!routing_lock) return ESP_ERR_NO_MEM;
    for (unsigned i = 0; i < BOARD_AUDIO_SOURCES; ++i) {
        inputs[i] = (pcm_ring_t){.samples = input_storage[i], .capacity = CAPTURE_SAMPLES};
        outputs[i] = (pcm_ring_t){.samples = output_storage[i], .capacity = PLAYBACK_SAMPLES};
    }
    /* One physical ES8311: speaker and microphone are separate codec devices
     * sharing the same I2S data interface so the capture slots stay stereo
     * while playback stays mono. */
    ESP_RETURN_ON_ERROR(bsp_i2c_init(), TAG, "I2C init failed");
    ESP_RETURN_ON_ERROR(bsp_power_set_vcc_3v3(true), TAG, "VCC power failed");
    ESP_RETURN_ON_ERROR(bsp_power_set_codec_3v3(true), TAG, "codec power failed");
    vTaskDelay(pdMS_TO_TICKS(10));
    i2s_chan_config_t channels = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    channels.dma_desc_num = 6;
    channels.dma_frame_num = DMA_SAMPLES;
    channels.auto_clear_after_cb = true;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&channels, &tx_channel, &rx_channel), TAG, "I2S create failed");
    i2s_std_config_t config = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(BOARD_AUDIO_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                        I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {.mclk = BSP_AUDIO_I2S_MCLK, .bclk = BSP_AUDIO_I2S_SCLK,
                     .ws = BSP_AUDIO_I2S_LRCLK, .dout = BSP_AUDIO_I2S_SDOUT, .din = BSP_AUDIO_I2S_DSIN},
    };
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(tx_channel, &config), TAG, "TX init failed");
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(rx_channel, &config), TAG, "RX init failed");
    audio_codec_i2s_cfg_t data_config = {.port = I2S_NUM_0, .rx_handle = rx_channel, .tx_handle = tx_channel};
    data_if = audio_codec_new_i2s_data(&data_config);
    audio_codec_i2c_cfg_t control_config = {.addr = BSP_AUDIO_CODEC_I2C_ADDR,
                                            .bus_handle = bsp_i2c_get_handle()};
    control_if = audio_codec_new_i2c_ctrl(&control_config);
    gpio_if = audio_codec_new_gpio();
    if (!data_if || !control_if || !gpio_if) return ESP_ERR_NO_MEM;
    speaker = create_codec(ESP_CODEC_DEV_TYPE_OUT, BSP_AUDIO_PA_CTRL);
    microphone = create_codec(ESP_CODEC_DEV_TYPE_IN, -1);
    if (!speaker || !microphone) return ESP_ERR_NO_MEM;
    esp_codec_dev_sample_info_t playback = {
        .sample_rate = BOARD_AUDIO_RATE, .bits_per_sample = 16, .channel = 1,
    };
    if (esp_codec_dev_open(speaker, &playback) != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "Open speaker failed");
        return ESP_FAIL;
    }
    if (!open_microphone()) return ESP_FAIL;
    atomic_store(&requested_volume, volume);
    TaskHandle_t input_worker = NULL, output_worker = NULL;
    if (xTaskCreateWithCaps(input_task, "board_mic", 24 * 1024, NULL, 17, &input_worker,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreateWithCaps(output_task, "board_spk", 4096, NULL, 18, &output_worker,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        vTaskDeleteWithCaps(input_worker);
        return ESP_ERR_NO_MEM;
    }
    atomic_store(&ready, true);
    ESP_LOGI(TAG, "ES8311 duplex: 48 kHz/S16, mono playback, stereo capture "
             "[ADC mic, DAC reference], AEC=hardware-ref");
    return ESP_OK;
}

bool board_audio_ready(void)
{
    return atomic_load(&ready);
}

void board_audio_set_volume(unsigned volume)
{
    atomic_store(&requested_volume, volume > 100 ? 100 : volume);
}

void board_audio_set_route(int source)
{
    if (!routing_lock) return;
    xSemaphoreTake(routing_lock, portMAX_DELAY);
    if (input_source != source) {
        input_source = source >= 0 && source < BOARD_AUDIO_SOURCES ? source : -1;
        ++route_generation;
        for (unsigned i = 0; i < BOARD_AUDIO_SOURCES; ++i) pcm_ring_reset(&inputs[i]);
    }
    xSemaphoreGive(routing_lock);
}

void board_audio_set_output_enabled(unsigned source, bool enabled)
{
    if (!routing_lock || source >= BOARD_AUDIO_SOURCES) return;
    xSemaphoreTake(routing_lock, portMAX_DELAY);
    if (output_enabled[source] != enabled) {
        output_enabled[source] = enabled;
        pcm_ring_reset(&outputs[source]);
        pcm_ring_reset(&inputs[source]);
        ++route_generation;
    }
    xSemaphoreGive(routing_lock);
}

bool board_audio_write(unsigned source, const int16_t *samples, size_t count)
{
    if (!routing_lock || source >= BOARD_AUDIO_SOURCES || !samples) return false;
    while (count) {
        xSemaphoreTake(routing_lock, portMAX_DELAY);
        bool enabled = output_enabled[source];
        size_t space = outputs[source].capacity - outputs[source].count;
        size_t copied = space < count ? space : count;
        if (enabled && copied) pcm_ring_write(&outputs[source], samples, copied);
        xSemaphoreGive(routing_lock);
        if (!enabled) return true;
        samples += copied;
        count -= copied;
        if (count) vTaskDelay(1);
    }
    return true;
}

size_t board_audio_read(unsigned source, int16_t *samples, size_t count, uint32_t timeout_ms)
{
    if (!routing_lock || source >= BOARD_AUDIO_SOURCES || !samples) return 0;
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    size_t read = 0;
    xSemaphoreTake(routing_lock, portMAX_DELAY);
    uint32_t generation = route_generation;
    xSemaphoreGive(routing_lock);
    for (;;) {
        xSemaphoreTake(routing_lock, portMAX_DELAY);
        bool selected = input_source == (int)source &&
                        generation == route_generation;
        if (selected) read += pcm_ring_read(&inputs[source], samples + read, count - read);
        xSemaphoreGive(routing_lock);
        if (!selected) return 0;
        if (read == count || esp_timer_get_time() >= deadline) return read;
        vTaskDelay(1);
    }
}

unsigned board_audio_input_level(void)
{
    return atomic_load(&input_level);
}

bool board_audio_is_speaking(void)
{
    if (!routing_lock) return false;
    xSemaphoreTake(routing_lock, portMAX_DELAY);
    int64_t last = last_speech_us;
    xSemaphoreGive(routing_lock);
    return last && esp_timer_get_time() - last < 200000;
}
