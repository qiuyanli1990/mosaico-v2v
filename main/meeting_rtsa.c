#include "meeting_rtsa.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <string.h>
#include "agora_rtc_api.h"
#include "board_audio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "media.h"
#include "session.h"
#include "settings.h"
#include "subtitles.h"

#define TTS_QUEUE_FRAMES (10000 / BOARD_CLOUD_3A_FRAME_MS)

typedef struct {
    uint32_t pts;
    int16_t pcm[BOARD_CLOUD_3A_SAMPLES];
} tts_frame_t;

static const char *TAG = "MEETING_RTSA";
static QueueHandle_t tts_queue;
static SemaphoreHandle_t workers_done;
static unsigned worker_count;
static connection_id_t connection;
static bool initialized, connection_created;
static atomic_bool running, connected, failed;
static atomic_uint ul_frames, ul_errors, dl_frames, dl_drops, dl_bad_format;
static int64_t started_us;

static bool is_current(connection_id_t id)
{
    return atomic_load(&running) && id == connection;
}

static void on_connected(connection_id_t id, uint32_t uid, int elapsed_ms)
{
    (void)uid;
    if (!is_current(id)) return;
    atomic_store(&connected, true);
    ESP_LOGI(TAG, "Mic channel connected in %d ms", elapsed_ms);
}

static void on_lost(connection_id_t id)
{
    if (!is_current(id)) return;
    atomic_store(&connected, false);
    atomic_store(&failed, true);
}

static void on_error(connection_id_t id, int code, const char *message)
{
    (void)message;
    if (!is_current(id)) return;
    ESP_LOGE(TAG, "RTC error %d", code);
    on_lost(id);
}

static void on_audio(connection_id_t id, uint32_t uid, uint16_t timestamp, const void *data,
                     size_t bytes, const audio_frame_info_t *info)
{
    (void)uid;
    if (!is_current(id) || !session_playback_allowed()) return;
    tts_frame_t frame = {.pts = timestamp};
    if (!data || !info || info->data_type != AUDIO_DATA_TYPE_PCM || bytes != sizeof(frame.pcm)) {
        atomic_fetch_add(&dl_bad_format, 1);
        return;
    }
    memcpy(frame.pcm, data, sizeof(frame.pcm));
    if (xQueueSend(tts_queue, &frame, 0) == pdTRUE) atomic_fetch_add(&dl_frames, 1);
    else atomic_fetch_add(&dl_drops, 1);
}

static void on_message(connection_id_t id, uint32_t uid, int stream_id, const char *data,
                       size_t length, uint64_t timestamp)
{
    (void)uid;
    (void)stream_id;
    (void)timestamp;
    if (is_current(id) && data && length) subtitles_handle_data_for_channel(true, (const uint8_t *)data, length);
}

static const agora_rtc_event_handler_t handlers = {
    .on_error = on_error,
    .on_join_channel_success = on_connected,
    .on_rejoin_channel_success = on_connected,
    .on_connection_lost = on_lost,
    .on_audio_data = on_audio,
    .on_stream_message = on_message,
};

static void capture_task(void *arg)
{
    (void)arg;
    int16_t pcm[BOARD_CLOUD_3A_SAMPLES * 2];
    audio_frame_info_t info = {.data_type = AUDIO_DATA_TYPE_PCM};
    const TickType_t period = pdMS_TO_TICKS(BOARD_CLOUD_3A_FRAME_MS);
    TickType_t next = xTaskGetTickCount();
    while (atomic_load(&running)) {
        if (atomic_load(&connected) && session_playback_allowed() && board_audio_read_cloud_3a(pcm)) {
            if (agora_rtc_send_audio_data(connection, pcm, sizeof(pcm), &info) == 0)
                atomic_fetch_add(&ul_frames, 1);
            else
                atomic_fetch_add(&ul_errors, 1);
        }
        TickType_t now = xTaskGetTickCount();
        if (now - next > period) next = now;
        vTaskDelayUntil(&next, period);
    }
    xSemaphoreGive(workers_done);
    vTaskDelete(NULL);
}

static void playback_task(void *arg)
{
    (void)arg;
    tts_frame_t frame;
    int16_t pcm[BOARD_CLOUD_3A_SAMPLES * 3];
    int32_t previous = 0;
    while (atomic_load(&running)) {
        if (xQueueReceive(tts_queue, &frame, pdMS_TO_TICKS(20)) != pdTRUE) continue;
        if (!atomic_load(&running)) break;
        for (size_t i = 0; i < BOARD_CLOUD_3A_SAMPLES; ++i) {
            int32_t next = frame.pcm[i];
            pcm[3 * i] = (2 * previous + next) / 3;
            pcm[3 * i + 1] = (previous + 2 * next) / 3;
            pcm[3 * i + 2] = next;
            previous = next;
        }
        media_meeting_playback_write(pcm, sizeof(pcm) / sizeof(*pcm), frame.pts);
    }
    xSemaphoreGive(workers_done);
    vTaskDelete(NULL);
}

esp_err_t meeting_rtsa_start(const char *channel, const char *device_uid)
{
    if (initialized || !channel || !device_uid) return ESP_ERR_INVALID_STATE;
    esp_err_t result = media_meeting_playback_open();
    if (result != ESP_OK) return result;
    tts_queue = xQueueCreateWithCaps(TTS_QUEUE_FRAMES, sizeof(tts_frame_t),
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    workers_done = xSemaphoreCreateCounting(2, 0);
    if (!tts_queue || !workers_done) {
        meeting_rtsa_stop();
        return ESP_ERR_NO_MEM;
    }
    rtc_service_option_t service = {
        .area_code = AREA_CODE_GLOB,
        .use_string_uid = true,
        .log_cfg = {.log_level = RTC_LOG_WARNING},
    };
    int ret = agora_rtc_init(CONFIG_TRANSLATOR_APP_ID, &handlers, &service);
    if (ret != 0) goto fail;
    initialized = true;
    ret = agora_rtc_create_connection(&connection);
    if (ret != 0) goto fail;
    connection_created = true;
    rtc_channel_options_t options = {
        .auto_subscribe_audio = true,
        .enable_audio_decode = true,
        .enable_audio_jitter_buffer = true,
        .enable_audio_downlink_aec = true,
        .audio_codec_opt = {
            .audio_codec_type = AUDIO_CODEC_TYPE_G722, .pcm_sample_rate = BOARD_CLOUD_3A_RATE,
            .pcm_channel_num = 1, .pcm_duration = BOARD_CLOUD_3A_FRAME_MS,
        },
    };
    atomic_store(&ul_frames, 0);
    atomic_store(&ul_errors, 0);
    atomic_store(&dl_frames, 0);
    atomic_store(&dl_drops, 0);
    atomic_store(&dl_bad_format, 0);
    atomic_store(&failed, false);
    board_audio_set_cloud_3a(true);
    atomic_store(&running, true);
    started_us = esp_timer_get_time();
    ret = agora_rtc_join_channel_with_user_account(connection, channel, device_uid, NULL, &options);
    if (ret != 0) goto fail;
    if (xTaskCreate(capture_task, "rtsa_mic", 6144, NULL, 10, NULL) != pdPASS) goto no_memory;
    ++worker_count;
    if (xTaskCreate(playback_task, "rtsa_tts", 6144, NULL, 14, NULL) != pdPASS) goto no_memory;
    ++worker_count;
    ESP_LOGI(TAG, "Cloud 3A uplink: 16 kHz S16 Mic/Ref, 20 ms; G.722 downlink");
    return ESP_OK;

no_memory:
    meeting_rtsa_stop();
    return ESP_ERR_NO_MEM;
fail:
    ESP_LOGE(TAG, "RTC start failed (%d)", ret);
    meeting_rtsa_stop();
    return ESP_FAIL;
}

void meeting_rtsa_stop(void)
{
    media_set_enabled(MEDIA_SOURCE_ONBOARD_MIC, false);
    atomic_store(&running, false);
    atomic_store(&connected, false);
    board_audio_set_cloud_3a(false);
    while (worker_count) {
        xSemaphoreTake(workers_done, portMAX_DELAY);
        --worker_count;
    }
    if (connection_created) {
        agora_rtc_leave_channel(connection);
        agora_rtc_destroy_connection(connection);
        connection_created = false;
    }
    if (initialized) {
        agora_rtc_fini();
        initialized = false;
    }
    if (tts_queue) {
        vQueueDeleteWithCaps(tts_queue);
        tts_queue = NULL;
    }
    if (workers_done) {
        vSemaphoreDelete(workers_done);
        workers_done = NULL;
    }
    media_session_close(MEDIA_SOURCE_ONBOARD_MIC);
    started_us = 0;
}

bool meeting_rtsa_connected(void)
{
    return atomic_load(&connected);
}

bool meeting_rtsa_failed(void)
{
    return atomic_load(&failed) || (started_us && !atomic_load(&connected) &&
           esp_timer_get_time() - started_us > 30000000);
}

void meeting_rtsa_query(void)
{
    ESP_LOGI(TAG, "Mic/Ref frames=%u send_errors=%u TTS frames=%u drops=%u bad_format=%u",
             atomic_load(&ul_frames), atomic_load(&ul_errors), atomic_load(&dl_frames),
             atomic_load(&dl_drops), atomic_load(&dl_bad_format));
}
