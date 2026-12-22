#include "cloud_3a_rtsa.h"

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
#include "session.h"
#include "settings.h"
#include "subtitles.h"

#define TTS_QUEUE_FRAMES (10000 / BOARD_CLOUD_3A_FRAME_MS)

typedef struct {
    uint32_t pts;
    int16_t pcm[BOARD_CLOUD_3A_SAMPLES];
} tts_frame_t;

typedef struct {
    connection_id_t connection;
    QueueHandle_t tts_queue;
    bool connection_created;
    bool playback_open;
    atomic_bool running;
    atomic_bool connected;
    atomic_bool failed;
    atomic_uint ul_frames, ul_errors, dl_frames, dl_drops, dl_bad_format;
    int64_t started_us;
} rtc_channel_t;

static const char *TAG = "CLOUD_3A_RTSA";
static rtc_channel_t channels[MEDIA_SOURCE_COUNT];
static SemaphoreHandle_t workers_done;
static unsigned worker_count;
static bool initialized;
static atomic_bool capturing;

static rtc_channel_t *find_channel(connection_id_t id)
{
    for (media_source_t source = MEDIA_SOURCE_USB_SPEAKER; source < MEDIA_SOURCE_COUNT; ++source) {
        rtc_channel_t *channel = &channels[source];
        if (atomic_load(&channel->running) && channel->connection == id) return channel;
    }
    return NULL;
}

static void on_connected(connection_id_t id, uint32_t uid, int elapsed_ms)
{
    (void)uid;
    rtc_channel_t *channel = find_channel(id);
    if (!channel) return;
    atomic_store(&channel->connected, true);
    ESP_LOGI(TAG, "Source %d connected in %d ms", (int)(channel - channels), elapsed_ms);
}

static void on_lost(connection_id_t id)
{
    rtc_channel_t *channel = find_channel(id);
    if (!channel) return;
    atomic_store(&channel->connected, false);
    atomic_store(&channel->failed, true);
}

static void on_error(connection_id_t id, int code, const char *message)
{
    (void)message;
    if (!find_channel(id)) return;
    ESP_LOGE(TAG, "RTC error %d", code);
    on_lost(id);
}

static void on_audio(connection_id_t id, uint32_t uid, uint16_t timestamp, const void *data,
                     size_t bytes, const audio_frame_info_t *info)
{
    (void)uid;
    rtc_channel_t *channel = find_channel(id);
    if (!channel || !session_playback_allowed()) return;
    tts_frame_t frame = {.pts = timestamp};
    if (!data || !info || info->data_type != AUDIO_DATA_TYPE_PCM || bytes != sizeof(frame.pcm)) {
        atomic_fetch_add(&channel->dl_bad_format, 1);
        return;
    }
    memcpy(frame.pcm, data, sizeof(frame.pcm));
    if (xQueueSend(channel->tts_queue, &frame, 0) == pdTRUE) atomic_fetch_add(&channel->dl_frames, 1);
    else atomic_fetch_add(&channel->dl_drops, 1);
}

static void on_message(connection_id_t id, uint32_t uid, int stream_id, const char *data,
                       size_t length, uint64_t timestamp)
{
    (void)uid;
    (void)stream_id;
    (void)timestamp;
    rtc_channel_t *channel = find_channel(id);
    if (channel && data && length) {
        subtitles_handle_data_for_channel(channel == &channels[MEDIA_SOURCE_ONBOARD_MIC],
                                          (const uint8_t *)data, length);
    }
}

static const agora_rtc_event_handler_t handlers = {
    .on_error = on_error,
    .on_join_channel_success = on_connected,
    .on_rejoin_channel_success = on_connected,
    .on_connection_lost = on_lost,
    .on_audio_data = on_audio,
    .on_stream_message = on_message,
};

static void send_frame(rtc_channel_t *channel, const int16_t *pcm)
{
    if (!atomic_load(&channel->connected)) return;
    audio_frame_info_t info = {.data_type = AUDIO_DATA_TYPE_PCM};
    size_t bytes = sizeof(*pcm) * BOARD_CLOUD_3A_SAMPLES * 2;
    if (agora_rtc_send_audio_data(channel->connection, pcm, bytes, &info) == 0)
        atomic_fetch_add(&channel->ul_frames, 1);
    else
        atomic_fetch_add(&channel->ul_errors, 1);
}

static void capture_task(void *arg)
{
    (void)arg;
    static const int16_t silence[BOARD_CLOUD_3A_SAMPLES * 2] = {0};
    int16_t pcm[BOARD_CLOUD_3A_SAMPLES * 2];
    const TickType_t period = pdMS_TO_TICKS(BOARD_CLOUD_3A_FRAME_MS);
    TickType_t next = xTaskGetTickCount();
    while (atomic_load(&capturing)) {
        if (session_playback_allowed()) {
            int source = board_audio_read_cloud_3a(pcm);
            if (media_is_portable_mode()) {
                /* Keep silence flowing after a Travel turn ends so the Agent can finish the utterance. */
                for (int route = 0; route < MEDIA_SOURCE_COUNT; ++route)
                    send_frame(&channels[route], source == route ? pcm : silence);
            } else if (source >= 0) {
                send_frame(&channels[source], pcm);
            }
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
    rtc_channel_t *channel = arg;
    media_source_t source = channel - channels;
    tts_frame_t frame;
    int16_t pcm[BOARD_CLOUD_3A_SAMPLES * 3];
    int32_t previous = 0;
    while (atomic_load(&channel->running)) {
        if (xQueueReceive(channel->tts_queue, &frame, pdMS_TO_TICKS(20)) != pdTRUE) continue;
        if (!atomic_load(&channel->running)) break;
        for (size_t i = 0; i < BOARD_CLOUD_3A_SAMPLES; ++i) {
            int32_t next = frame.pcm[i];
            pcm[3 * i] = (2 * previous + next) / 3;
            pcm[3 * i + 1] = (previous + 2 * next) / 3;
            pcm[3 * i + 2] = next;
            previous = next;
        }
        media_rtsa_playback_write(source, pcm, sizeof(pcm) / sizeof(*pcm), frame.pts);
    }
    xSemaphoreGive(workers_done);
    vTaskDelete(NULL);
}

static esp_err_t start_service(void)
{
    if (initialized) return ESP_OK;
    workers_done = xSemaphoreCreateCounting(1 + MEDIA_SOURCE_COUNT, 0);
    if (!workers_done) return ESP_ERR_NO_MEM;

    rtc_service_option_t service = {
        .area_code = AREA_CODE_GLOB,
        .use_string_uid = true,
        .log_cfg = {.log_level = RTC_LOG_WARNING},
    };
    int ret = agora_rtc_init(CONFIG_TRANSLATOR_APP_ID, &handlers, &service);
    if (ret != 0) {
        ESP_LOGE(TAG, "RTC init failed (%d)", ret);
        return ESP_FAIL;
    }
    initialized = true;
    board_audio_set_cloud_3a(true);
    atomic_store(&capturing, true);
    if (xTaskCreate(capture_task, "rtsa_mic", 6144, NULL, 10, NULL) != pdPASS) return ESP_ERR_NO_MEM;
    ++worker_count;
    return ESP_OK;
}

esp_err_t cloud_3a_rtsa_start(media_source_t source, const char *name, const char *device_uid)
{
    if (source < 0 || source >= MEDIA_SOURCE_COUNT || !name || !device_uid) return ESP_ERR_INVALID_ARG;
    rtc_channel_t *channel = &channels[source];
    if (channel->playback_open) return ESP_ERR_INVALID_STATE;
    esp_err_t result = start_service();
    if (result != ESP_OK) return result;
    result = media_rtsa_playback_open(source);
    if (result != ESP_OK) return result;
    channel->playback_open = true;
    channel->tts_queue = xQueueCreateWithCaps(TTS_QUEUE_FRAMES, sizeof(tts_frame_t),
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!channel->tts_queue) return ESP_ERR_NO_MEM;

    int ret = agora_rtc_create_connection(&channel->connection);
    if (ret != 0) goto fail;
    channel->connection_created = true;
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
    atomic_store(&channel->ul_frames, 0);
    atomic_store(&channel->ul_errors, 0);
    atomic_store(&channel->dl_frames, 0);
    atomic_store(&channel->dl_drops, 0);
    atomic_store(&channel->dl_bad_format, 0);
    atomic_store(&channel->connected, false);
    atomic_store(&channel->failed, false);
    channel->started_us = esp_timer_get_time();
    atomic_store(&channel->running, true);
    ret = agora_rtc_join_channel_with_user_account(channel->connection, name, device_uid, NULL, &options);
    if (ret != 0) goto fail;
    if (xTaskCreate(playback_task, "rtsa_tts", 6144, channel, 14, NULL) != pdPASS) return ESP_ERR_NO_MEM;
    ++worker_count;
    ESP_LOGI(TAG, "Source %d: 16 kHz S16 Mic/Ref, 20 ms; G.722 downlink", (int)source);
    return ESP_OK;

fail:
    ESP_LOGE(TAG, "RTC source %d start failed (%d)", (int)source, ret);
    return ESP_FAIL;
}

void cloud_3a_rtsa_stop(void)
{
    if (!workers_done) return;
    atomic_store(&capturing, false);
    for (media_source_t source = MEDIA_SOURCE_USB_SPEAKER; source < MEDIA_SOURCE_COUNT; ++source) {
        atomic_store(&channels[source].running, false);
        if (channels[source].playback_open) media_set_enabled(source, false);
    }
    while (worker_count) {
        xSemaphoreTake(workers_done, portMAX_DELAY);
        --worker_count;
    }
    for (media_source_t source = MEDIA_SOURCE_USB_SPEAKER; source < MEDIA_SOURCE_COUNT; ++source) {
        rtc_channel_t *channel = &channels[source];
        if (channel->connection_created) {
            agora_rtc_leave_channel(channel->connection);
            agora_rtc_destroy_connection(channel->connection);
            channel->connection_created = false;
        }
    }
    if (initialized) {
        agora_rtc_fini();
        initialized = false;
        board_audio_set_cloud_3a(false);
    }
    for (media_source_t source = MEDIA_SOURCE_USB_SPEAKER; source < MEDIA_SOURCE_COUNT; ++source) {
        rtc_channel_t *channel = &channels[source];
        if (channel->tts_queue) {
            vQueueDeleteWithCaps(channel->tts_queue);
            channel->tts_queue = NULL;
        }
        if (channel->playback_open) {
            media_session_close(source);
            channel->playback_open = false;
        }
        atomic_store(&channel->connected, false);
        atomic_store(&channel->failed, false);
        channel->started_us = 0;
    }
    vSemaphoreDelete(workers_done);
    workers_done = NULL;
}

bool cloud_3a_rtsa_connected(media_source_t source)
{
    return atomic_load(&channels[source].connected);
}

bool cloud_3a_rtsa_failed(media_source_t source)
{
    rtc_channel_t *channel = &channels[source];
    return atomic_load(&channel->failed) || (channel->started_us && !atomic_load(&channel->connected) &&
           esp_timer_get_time() - channel->started_us > 30000000);
}

void cloud_3a_rtsa_query(media_source_t source)
{
    rtc_channel_t *channel = &channels[source];
    ESP_LOGI(TAG, "Source %d: Mic/Ref frames=%u send_errors=%u TTS frames=%u drops=%u bad_format=%u",
             (int)source, atomic_load(&channel->ul_frames), atomic_load(&channel->ul_errors),
             atomic_load(&channel->dl_frames), atomic_load(&channel->dl_drops),
             atomic_load(&channel->dl_bad_format));
}
