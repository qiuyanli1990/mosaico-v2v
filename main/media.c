#include "media.h"
#include <inttypes.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "av_render.h"
#include "board_audio.h"
#include "audio_render.h"
#include "esp_audio_dec_default.h"
#include "esp_audio_enc_default.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "session.h"
#include "network.h"
#include "media_lib_adapter.h"
#include "media_lib_os.h"
#include "usb_audio.h"
#include "usb_capture.h"
#include "tts_speed.h"

static esp_capture_handle_t captures[MEDIA_SOURCE_COUNT];
static av_render_handle_t players[MEDIA_SOURCE_COUNT];
static audio_render_handle_t gated_renderers[MEDIA_SOURCE_COUNT];
static atomic_bool enabled[MEDIA_SOURCE_COUNT];
static atomic_uint volume = MEDIA_DEFAULT_SPEAKER_VOLUME;
static atomic_uint rendered_frames[MEDIA_SOURCE_COUNT];
static atomic_bool portable_mode;
static atomic_bool playback_ready;
/* Room for 500 Opus packets (10 s at 20 ms) plus queue metadata per direction.
 * Buffer compressed data before decoding so a burst does not block the RTC task. */
#define TTS_OPUS_FIFO_BYTES (768 * 1024)
#define TTS_STARTUP_BUFFER_SAMPLES 4800 /* 100 ms at 48 kHz, absorb first-packet jitter */

static atomic_uint render_generation[MEDIA_SOURCE_COUNT];
static SemaphoreHandle_t render_locks[MEDIA_SOURCE_COUNT];
typedef struct {
    media_source_t source;
    av_render_audio_frame_info_t info;
    bool opened;
    unsigned generation;
    tts_speed_t speed;
    int64_t next_metrics_us;
} gated_render_t;
static gated_render_t *gates[MEDIA_SOURCE_COUNT];

static bool gate_allowed(gated_render_t *gate)
{
    return atomic_load(&enabled[gate->source]) && session_playback_allowed() && network_is_connected();
}

static bool gate_sink(void *context, const int16_t *samples, size_t count)
{
    gated_render_t *gate = context;
    if (!gate_allowed(gate) || gate->generation != atomic_load(&render_generation[gate->source]))
        return false;
    if (gate->source == MEDIA_SOURCE_ONBOARD_MIC && !atomic_load(&portable_mode)) {
        usb_audio_write_microphone(samples, count);
        return true;
    }
    return board_audio_write(gate->source, samples, count);
}

static void gate_sync_generation(gated_render_t *gate)
{
    unsigned generation = atomic_load(&render_generation[gate->source]);
    if (gate->generation != generation || !gate_allowed(gate)) {
        tts_speed_reset(&gate->speed);
        gate->generation = generation;
    }
}

static void playback_tail_task(void *context)
{
    (void)context;
    for (;;) {
        for (unsigned i = 0; i < MEDIA_SOURCE_COUNT; ++i) {
            if (xSemaphoreTake(render_locks[i], 0) != pdTRUE) continue;
            gated_render_t *gate = gates[i];
            if (gate && gate->opened) {
                gate_sync_generation(gate);
                if (gate->speed.pending &&
                    esp_timer_get_time() - gate->speed.last_input_us >= TTS_SPEED_TAIL_WAIT_US &&
                    !tts_speed_flush(&gate->speed)) {
                    ESP_LOGW("MEDIA", "TTS tail canceled or render failed (source=%u)", i);
                }
            }
            xSemaphoreGive(render_locks[i]);
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

/* Opus and DTLS need larger stacks than the library's generic defaults. */
static void media_thread_schedule(const char *name, media_lib_thread_cfg_t *config)
{
    if (strcmp(name, "aenc_0") == 0) {
        config->stack_size = 40 * 1024;
        config->priority = 10;
        config->core_id = 1;
    } else if (strcmp(name, "AUD_SRC") == 0 || strcmp(name, "Adec") == 0) {
        config->stack_size = 40 * 1024;
        config->priority = 15;
    } else if (strcmp(name, "pc_task") == 0) {
        config->stack_size = 25 * 1024;
        /* TLS and signaling must yield CPU time to Mic/AEC (17) and DAC (18). */
        config->priority = 12;
        config->core_id = 1;
    }
}

static void capture_thread_schedule(const char *name, esp_capture_thread_schedule_cfg_t *config)
{
    media_lib_thread_cfg_t schedule = {
        .stack_size = config->stack_size, .priority = config->priority,
        .core_id = config->core_id,
    };
    media_thread_schedule(name, &schedule);
    config->stack_size = schedule.stack_size;
    config->priority = schedule.priority;
    config->core_id = schedule.core_id;
    config->stack_in_ext = true;
}

static audio_render_handle_t gate_init(void *config, int size)
{
    if (size != sizeof(gated_render_t)) {
        return NULL;
    }
    gated_render_t *gate = calloc(1, sizeof(*gate));
    if (gate) {
        *gate = *(gated_render_t *)config;
        xSemaphoreTake(render_locks[gate->source], portMAX_DELAY);
        gates[gate->source] = gate;
        xSemaphoreGive(render_locks[gate->source]);
    }
    return gate;
}

static int gate_open(audio_render_handle_t handle, av_render_audio_frame_info_t *info)
{
    gated_render_t *gate = handle;
    if (!info || info->sample_rate != BOARD_AUDIO_RATE || info->bits_per_sample != 16 ||
        (info->channel != 1 && info->channel != 2)) return ESP_FAIL;
    xSemaphoreTake(render_locks[gate->source], portMAX_DELAY);
    tts_speed_close(&gate->speed);
    gate->info = *info;
    gate->generation = atomic_load(&render_generation[gate->source]);
    gate->opened = tts_speed_open(&gate->speed, gate_sink, gate);
    xSemaphoreGive(render_locks[gate->source]);
    return gate->opened ? ESP_OK : ESP_FAIL;
}

static int gate_write_locked(gated_render_t *gate, av_render_audio_frame_t *frame)
{
    gate_sync_generation(gate);
    if (!gate_allowed(gate)) return ESP_OK;
    if (!gate->opened || !frame || frame->size < 0 ||
        (frame->size && !frame->data) || frame->size % (gate->info.channel * sizeof(int16_t))) {
        return ESP_FAIL;
    }
    /* Each renderer owns its conversion scratch. Both speaker directions feed
     * bounded mixer inputs; only board_spk touches the physical DAC. */
    int16_t mono[240];
    const int16_t *input = (const int16_t *)frame->data;
    size_t frames = frame->size / (gate->info.channel * sizeof(int16_t));
    if (gate->source == MEDIA_SOURCE_ONBOARD_MIC && !atomic_load(&portable_mode)) {
        usb_audio_trace_microphone_frame(frame->pts, frame->data, frame->size);
    }
    for (size_t offset = 0; offset < frames;) {
        size_t count = frames - offset;
        if (count > 240) count = 240;
        for (size_t i = 0; i < count; ++i) {
            int32_t value = input[(offset + i) * gate->info.channel];
            if (gate->info.channel == 2) value = (value + input[(offset + i) * 2 + 1]) / 2;
            mono[i] = (int16_t)value;
        }
        size_t queued = gate->source == MEDIA_SOURCE_ONBOARD_MIC && !atomic_load(&portable_mode) ?
                        usb_audio_microphone_buffered() : board_audio_output_buffered(gate->source);
        if (!tts_speed_update_buffer(&gate->speed, queued) ||
            !tts_speed_write(&gate->speed, mono, count, esp_timer_get_time())) {
            return gate_allowed(gate) ? ESP_FAIL : ESP_OK;
        }
        offset += count;
    }
    if (frame->eos && !tts_speed_flush(&gate->speed)) return ESP_FAIL;
    int64_t now = esp_timer_get_time();
    if (frames && now >= gate->next_metrics_us) {
        bool usb = gate->source == MEDIA_SOURCE_ONBOARD_MIC && !atomic_load(&portable_mode);
        size_t queued = usb ? usb_audio_microphone_buffered() : board_audio_output_buffered(gate->source);
        ESP_LOGI("MEDIA", "TTS source=%u rate=%.2f changes=%" PRIu32
                 " queued=%u pcm_in=%" PRIu64 " pcm_out=%" PRIu64
                 " dac_silence_missing=%" PRIu64,
                 (unsigned)gate->source, (double)gate->speed.rate, gate->speed.rate_changes,
                 (unsigned)queued, gate->speed.input_samples, gate->speed.output_samples,
                 usb ? (uint64_t)0 : board_audio_output_missing(gate->source));
        gate->next_metrics_us = now + 5000000;
    }
    if (frames) atomic_fetch_add(&rendered_frames[gate->source], 1);
    return ESP_OK;
}

static int gate_write(audio_render_handle_t handle, av_render_audio_frame_t *frame)
{
    gated_render_t *gate = handle;
    xSemaphoreTake(render_locks[gate->source], portMAX_DELAY);
    int result = gate_write_locked(gate, frame);
    xSemaphoreGive(render_locks[gate->source]);
    return result;
}

static int gate_latency(audio_render_handle_t handle, uint32_t *latency)
{
    (void)handle;
    *latency = 60; /* TX DMA plus Sonic lookahead; sink queues remain bounded. */
    return ESP_OK;
}

static int gate_info(audio_render_handle_t handle, av_render_audio_frame_info_t *info)
{
    gated_render_t *gate = handle;
    if (!gate->opened || !info) return ESP_FAIL;
    *info = gate->info;
    return ESP_OK;
}

static int gate_speed(audio_render_handle_t handle, float speed)
{
    (void)handle;
    return speed == TTS_PLAYBACK_SPEED ? ESP_OK : ESP_ERR_NOT_SUPPORTED;
}

static int gate_close(audio_render_handle_t handle)
{
    gated_render_t *gate = handle;
    xSemaphoreTake(render_locks[gate->source], portMAX_DELAY);
    gate->opened = false;
    tts_speed_close(&gate->speed);
    xSemaphoreGive(render_locks[gate->source]);
    return ESP_OK;
}

static void gate_free(audio_render_handle_t handle)
{
    gated_render_t *gate = handle;
    gate_close(handle);
    xSemaphoreTake(render_locks[gate->source], portMAX_DELAY);
    gates[gate->source] = NULL;
    xSemaphoreGive(render_locks[gate->source]);
    free(gate);
}

esp_err_t media_init(void)
{
    esp_err_t result = media_lib_add_default_adapter();
    if (result != ESP_OK) {
        return result;
    }
    media_lib_thread_set_schedule_cb(media_thread_schedule);
    if (esp_capture_set_thread_scheduler(capture_thread_schedule) != ESP_CAPTURE_ERR_OK) {
        return ESP_FAIL;
    }
    if (esp_audio_enc_register_default() != ESP_AUDIO_ERR_OK ||
        esp_audio_dec_register_default() != ESP_AUDIO_ERR_OK) {
        return ESP_FAIL;
    }
    result = board_audio_init(atomic_load(&volume));
    if (result != ESP_OK) return result;
    for (unsigned i = 0; i < MEDIA_SOURCE_COUNT; ++i) {
        render_locks[i] = xSemaphoreCreateMutex();
        if (!render_locks[i]) return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(playback_tail_task, "tts_tail", 4096, NULL, 15, NULL) != pdPASS)
        return ESP_ERR_NO_MEM;
    atomic_store(&playback_ready, true);
    return ESP_OK;
}

static bool open_gate(media_source_t source)
{
    gated_render_t gate_context = {.source = source};
    audio_render_cfg_t config = {
        .ops = {.init = gate_init, .open = gate_open, .write = gate_write,
                .get_latency = gate_latency, .get_frame_info = gate_info,
                .set_speed = gate_speed, .close = gate_close, .deinit = gate_free},
        .cfg = &gate_context, .cfg_size = sizeof(gate_context),
    };
    gated_renderers[source] = audio_render_alloc_handle(&config);
    return gated_renderers[source] != NULL;
}

#ifdef MOSAICO_MEETING_CLOUD_3A
esp_err_t media_meeting_playback_open(void)
{
    media_source_t source = MEDIA_SOURCE_ONBOARD_MIC;
    if (!atomic_load(&playback_ready) || gated_renderers[source]) return ESP_ERR_INVALID_STATE;
    media_set_enabled(source, false);
    atomic_store(&rendered_frames[source], 0);
    if (!open_gate(source)) return ESP_ERR_NO_MEM;
    av_render_audio_frame_info_t format = {
        .sample_rate = BOARD_AUDIO_RATE, .channel = 1, .bits_per_sample = 16,
    };
    if (gate_open(gates[source], &format) == ESP_OK) return ESP_OK;
    media_session_close(source);
    return ESP_FAIL;
}

void media_meeting_playback_write(int16_t *samples, size_t count, uint32_t pts)
{
    gated_render_t *gate = gates[MEDIA_SOURCE_ONBOARD_MIC];
    if (!gate) return;
    av_render_audio_frame_t frame = {
        .data = (uint8_t *)samples, .size = count * sizeof(*samples), .pts = pts,
    };
    if (gate_write(gate, &frame) != ESP_OK) ESP_LOGW("MEDIA", "RTSA TTS write failed");
}
#endif

esp_err_t media_session_open(media_source_t source, esp_webrtc_media_provider_t *provider)
{
    if (source < 0 || source >= MEDIA_SOURCE_COUNT || !provider ||
        !atomic_load(&playback_ready) || !board_audio_ready() || gated_renderers[source]) {
        return ESP_ERR_INVALID_STATE;
    }
    media_set_enabled(source, false);
    atomic_store(&rendered_frames[source], 0);
    esp_capture_cfg_t capture_config = {
        .sync_mode = ESP_CAPTURE_SYNC_MODE_NONE,
        .audio_src = usb_capture_source(source == MEDIA_SOURCE_USB_SPEAKER ?
                                        USB_CAPTURE_SOURCE_SPEAKER :
                                        USB_CAPTURE_SOURCE_MICROPHONE),
    };
    if (esp_capture_open(&capture_config, &captures[source]) != ESP_CAPTURE_ERR_OK) {
        captures[source] = NULL;
        return ESP_FAIL;
    }
    if (!open_gate(source)) {
        media_session_close(source);
        return ESP_ERR_NO_MEM;
    }
    av_render_cfg_t config = {
        .audio_render = gated_renderers[source],
        .audio_raw_fifo_size = TTS_OPUS_FIFO_BYTES,
        .audio_render_fifo_size = 16 * 1024,
        .allow_drop_data = false,
    };
    players[source] = av_render_open(&config);
    /* Travel sends both directions to the DAC. Give its first sentence the
     * same 100 ms playout cushion as the USB speaker path. Live meeting's
     * reverse direction remains a low-latency USB microphone stream. */
    bool local_speaker = source == MEDIA_SOURCE_USB_SPEAKER ||
                         (source == MEDIA_SOURCE_ONBOARD_MIC && atomic_load(&portable_mode));
    uint32_t threshold = (local_speaker ? TTS_STARTUP_BUFFER_SAMPLES : 960) * sizeof(int16_t);
    if (!players[source] || av_render_set_audio_threshold(players[source], threshold) != 0) {
        media_session_close(source);
        return ESP_FAIL;
    }
    *provider = (esp_webrtc_media_provider_t) {
        .capture = captures[source], .player = players[source]
    };
    ESP_LOGI("MEDIA", "%s capture -> 48 kHz mono Opus; TTS playback=1.0-%.2fx adaptive pitch=1.0; downlink=%s",
             atomic_load(&portable_mode) ? "AEC onboard microphone (selected direction)" :
             source == MEDIA_SOURCE_USB_SPEAKER ? "USB speaker" : "AEC onboard microphone",
             (double)TTS_PLAYBACK_SPEED,
             atomic_load(&portable_mode) || source == MEDIA_SOURCE_USB_SPEAKER ?
             "ES8311 mono mixer" : "USB microphone");
    return ESP_OK;
}

void media_session_close(media_source_t source)
{
    if (source < 0 || source >= MEDIA_SOURCE_COUNT) {
        return;
    }
    media_set_enabled(source, false);
    if (captures[source]) {
        esp_capture_close(captures[source]);
        captures[source] = NULL;
    }
    if (players[source]) {
        av_render_close(players[source]);
        players[source] = NULL;
    }
    if (gated_renderers[source]) {
        audio_render_free_handle(gated_renderers[source]);
        gated_renderers[source] = NULL;
    }
}

bool media_flush(media_source_t source)
{
    if (source < 0 || source >= MEDIA_SOURCE_COUNT) return false;
    media_set_enabled(source, false);
    if (players[source] && av_render_flush(players[source]) != ESP_OK) return false;
    xSemaphoreTake(render_locks[source], portMAX_DELAY);
    if (gates[source]) tts_speed_reset(&gates[source]->speed);
    xSemaphoreGive(render_locks[source]);
    return true;
}

void media_set_enabled(media_source_t source, bool allow)
{
    if (source < 0 || source >= MEDIA_SOURCE_COUNT) {
        return;
    }
    allow = allow && session_playback_allowed();
    if (atomic_exchange(&enabled[source], allow) != allow)
        atomic_fetch_add(&render_generation[source], 1);
    /* Live meetings return the reverse translation to USB. Only the speaker-side
     * translation is local DAC output; travel mode mixes both directions. */
    board_audio_set_output_enabled(source, allow &&
                                   (atomic_load(&portable_mode) ||
                                    source == MEDIA_SOURCE_USB_SPEAKER));
    usb_capture_set_enabled(source, allow);
    bool usb_mode = !atomic_load(&portable_mode);
    usb_audio_set_forwarding(usb_mode && atomic_load(&enabled[MEDIA_SOURCE_USB_SPEAKER]),
                             usb_mode && atomic_load(&enabled[MEDIA_SOURCE_ONBOARD_MIC]));
}

void media_set_portable_mode(bool portable)
{
    atomic_store(&portable_mode, portable);
    usb_capture_set_portable_mode(portable);
    usb_capture_set_portable_input(-1);
    for (media_source_t source = MEDIA_SOURCE_USB_SPEAKER;
         source < MEDIA_SOURCE_COUNT; ++source) {
        board_audio_set_output_enabled(source, atomic_load(&enabled[source]) &&
                                       (portable || source == MEDIA_SOURCE_USB_SPEAKER));
    }
    usb_audio_set_forwarding(!portable && atomic_load(&enabled[MEDIA_SOURCE_USB_SPEAKER]),
                             !portable && atomic_load(&enabled[MEDIA_SOURCE_ONBOARD_MIC]));
}

void media_set_portable_input(media_source_t source)
{
    int selected = source >= 0 && source < MEDIA_SOURCE_COUNT ? (int)source : -1;
    usb_capture_set_portable_input(selected);
}

unsigned media_get_portable_input_level(void)
{
    return usb_capture_get_portable_level();
}

bool media_is_portable_mode(void)
{
    return atomic_load(&portable_mode);
}

void media_set_volume(unsigned value)
{
    atomic_store(&volume, value > 100 ? 100 : value);
    board_audio_set_volume(value);
}

unsigned media_get_volume(void)
{
    return atomic_load(&volume);
}

uint32_t media_rendered_frames(void)
{
    return atomic_load(&rendered_frames[MEDIA_SOURCE_USB_SPEAKER]) +
           atomic_load(&rendered_frames[MEDIA_SOURCE_ONBOARD_MIC]);
}

bool media_is_speaking(void)
{
    return session_requested() && board_audio_is_speaking();
}
