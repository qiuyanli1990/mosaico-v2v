#include "session.h"
#include <stdatomic.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "app_state.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "media.h"
#include "network.h"
#include "nvs.h"
#include "settings.h"
#include "translation_protocol.h"
#include "usb_audio.h"
#include "v2v_client.h"
#include "webrtc.h"

#define SESSION_COUNT 2
#define LEGACY_AGENT_INDEX SESSION_COUNT

static const char *TAG = "SESSION";
static atomic_bool requested;
/* Only the session task owns the journal, cloud calls and WebRTC lifetimes. */
static nvs_handle_t journal;
static char pending_agents[SESSION_COUNT + 1][128];
static const char *const agent_keys[SESSION_COUNT + 1] = {
    "speaker_agent", "mic_agent", "agent_id",
};
static atomic_uint source_language_index;
static atomic_uint target_language_index;
static char selected_voice_id[64] = "fm_02_male-qn-qingse";
static atomic_uint selected_mode;
static bool active;
static bool running;
static int64_t cleanup_retry_after_us;

typedef struct {
    media_source_t source;
    const char *name;
    const char *suffix;
    const char *device_uid;
} worker_t;

static const worker_t workers[SESSION_COUNT] = {
    {MEDIA_SOURCE_USB_SPEAKER, "speaker", "_speaker", TRANSLATOR_SPEAKER_DEVICE_UID},
    {MEDIA_SOURCE_ONBOARD_MIC, "mic", "_mic", TRANSLATOR_MIC_DEVICE_UID},
};

bool session_requested(void)
{
    return atomic_load(&requested);
}

void session_set_languages(size_t source_index, size_t target_index)
{
    if (translation_language_at(source_index) && translation_language_at(target_index)) {
        atomic_store(&source_language_index, (unsigned)source_index);
        atomic_store(&target_language_index, (unsigned)target_index);
    }
}

void session_set_voice(const char *voice_id)
{
    if (!voice_id || !*voice_id) {
        return;
    }
    const char *raw_id = strncmp(voice_id, "fm_02_", 6) == 0 ? voice_id + 6 : voice_id;
    size_t length = strlen(raw_id);
    if (length + 6 < sizeof(selected_voice_id)) {
        memcpy(selected_voice_id, "fm_02_", 6);
        memcpy(selected_voice_id + 6, raw_id, length + 1);
    }
}

void session_set_mode(session_mode_t mode)
{
    atomic_store(&selected_mode, mode);
    media_set_portable_mode(mode == SESSION_MODE_PORTABLE);
}

session_mode_t session_get_mode(void)
{
    return atomic_load(&selected_mode) == SESSION_MODE_PORTABLE ?
           SESSION_MODE_PORTABLE : SESSION_MODE_USB;
}

void session_request(bool start)
{
    atomic_store(&requested, start);
    if (!start) {
        media_set_enabled(MEDIA_SOURCE_USB_SPEAKER, false);
        media_set_enabled(MEDIA_SOURCE_ONBOARD_MIC, false);
    }
}

static esp_err_t cleanup_agent(unsigned index)
{
    char *agent = pending_agents[index];
    if (!agent[0]) {
        return ESP_OK;
    }
    if (!network_is_connected() || !network_time_ready()) {
        return ESP_ERR_INVALID_STATE;
    }
    cleanup_retry_after_us = esp_timer_get_time() + 15000000;
    esp_err_t result = v2v_leave(agent);
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "%s Agent cleanup is pending (%s)",
                 index < SESSION_COUNT ? workers[index].name : "legacy",
                 esp_err_to_name(result));
        return result;
    }
    result = nvs_erase_key(journal, agent_keys[index]);
    if (result == ESP_ERR_NVS_NOT_FOUND) {
        result = ESP_OK;
    }
    if (result == ESP_OK) {
        result = nvs_commit(journal);
    }
    if (result == ESP_OK) {
        agent[0] = '\0';
    }
    return result;
}

static esp_err_t cleanup_all_agents(void)
{
    esp_err_t overall = ESP_OK;
    for (unsigned i = 0; i < SESSION_COUNT + 1; ++i) {
        esp_err_t result = cleanup_agent(i);
        if (result != ESP_OK) {
            overall = result;
        }
    }
    return overall;
}

static esp_err_t stop_workers(void)
{
    media_set_enabled(MEDIA_SOURCE_USB_SPEAKER, false);
    media_set_enabled(MEDIA_SOURCE_ONBOARD_MIC, false);
    translator_webrtc_stop(MEDIA_SOURCE_USB_SPEAKER);
    translator_webrtc_stop(MEDIA_SOURCE_ONBOARD_MIC);
    active = false;
    running = false;
    return cleanup_all_agents();
}

static void fail_session(const char *message)
{
    session_request(false);
    app_set_status(APP_STOPPING, "Closing both translation channels");
    stop_workers();
    app_set_status(APP_ERROR, message);
    ESP_LOGE(TAG, "%s", message);
}

static bool make_channels(char *speaker_channel, size_t speaker_capacity,
                          char *mic_channel, size_t mic_capacity)
{
    unsigned char random[16];
    char base[AGORA_DEMO_CHANNEL_SIZE];
    esp_fill_random(random, sizeof(random));
    if (!translation_channel_from_random(random, base, sizeof(base))) {
        return false;
    }
    int speaker_length = snprintf(speaker_channel, speaker_capacity, "%s%s",
                                  base, workers[0].suffix);
    int mic_length = snprintf(mic_channel, mic_capacity, "%s%s",
                              base, workers[1].suffix);
    return speaker_length > 0 && (size_t)speaker_length < speaker_capacity &&
           mic_length > 0 && (size_t)mic_length < mic_capacity;
}

static esp_err_t start_worker(const worker_t *worker, const char *channel,
                              const translation_language_t *source_language,
                              const translation_language_t *target_language)
{
    char *agent = pending_agents[worker->source];
    char voice_id[64];
    const translation_voice_t *voice = NULL;
    size_t voice_count = translation_voice_count_for_language(target_language->code);
    for (size_t i = 0; i < voice_count; ++i) {
        const translation_voice_t *candidate =
            translation_voice_for_language(target_language->code, i);
        if (candidate && strcmp(selected_voice_id + 6, candidate->id) == 0) {
            voice = candidate;
            break;
        }
    }
    if (!voice && voice_count) {
        voice = translation_voice_for_language(target_language->code, 0);
    }
    snprintf(voice_id, sizeof(voice_id), "fm_02_%s",
             voice ? voice->id : "male-qn-qingse");
    ESP_LOGI(TAG, "New %s channel=%s device_uid=%s agent_uid=%s", worker->name,
             channel, worker->device_uid, TRANSLATOR_AGENT_UID);
    esp_err_t result = v2v_join(channel, source_language->code, worker->device_uid,
                                target_language->code, voice_id,
                                agent, sizeof(pending_agents[0]));
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "%s V2V /join failed: %s", worker->name, esp_err_to_name(result));
        return result;
    }
    result = nvs_set_str(journal, agent_keys[worker->source], agent);
    if (result == ESP_OK) {
        result = nvs_commit(journal);
    }
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "%s Agent journal write failed: %s", worker->name,
                 esp_err_to_name(result));
        return result;
    }
    result = translator_webrtc_start(worker->source, channel, worker->device_uid);
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "%s WebRTC start failed: %s", worker->name, esp_err_to_name(result));
    }
    return result;
}

static void start_session(void)
{
    if (!network_is_connected()) {
        fail_session("Wi-Fi is not connected; check local configuration");
        return;
    }
    if (!network_time_ready()) {
        fail_session("Waiting for network time; please try again");
        return;
    }
    if (!CONFIG_TRANSLATOR_APP_ID[0]) {
        fail_session("Set Agora App ID in sdkconfig.local, then rebuild");
        return;
    }
    if (CONFIG_TRANSLATOR_APP_CERT[0]) {
        fail_session("App Certificate requires RTC Token support; leave it empty for this demo");
        return;
    }
    if (!v2v_configured()) {
        fail_session("Set Agora customer ID and secret, then rebuild");
        return;
    }
    if (cleanup_all_agents() != ESP_OK) {
        session_request(false);
        app_set_status(APP_IDLE, "Ready");
        return;
    }

    const translation_language_t *source_language =
        translation_language_at(atomic_load(&source_language_index));
    const translation_language_t *target_language =
        translation_language_at(atomic_load(&target_language_index));
    char speaker_channel[AGORA_DEMO_CHANNEL_SIZE];
    char mic_channel[AGORA_DEMO_CHANNEL_SIZE];
    if (!source_language || !target_language ||
        !make_channels(speaker_channel, sizeof(speaker_channel),
                       mic_channel, sizeof(mic_channel))) {
        fail_session("Could not create unique translation channels");
        return;
    }
    app_set_channel(speaker_channel);
    char message[128];
    snprintf(message, sizeof(message), "Starting speaker and mic: %s to %s",
             source_language->english_name, target_language->english_name);
    app_set_status(APP_STARTING, message);

    esp_err_t result = start_worker(&workers[0], speaker_channel,
                                    source_language, target_language);
    if (result == ESP_OK && session_requested() && network_is_connected()) {
        result = start_worker(&workers[1], mic_channel, target_language, source_language);
    } else if (result == ESP_OK) {
        result = ESP_ERR_INVALID_STATE;
    }
    if (result != ESP_OK) {
        fail_session("Could not start both V2V workers; check the log");
        return;
    }
    if (!session_requested() || !network_is_connected()) {
        session_request(false);
        result = stop_workers();
        if (result != ESP_OK) {
            ESP_LOGW(TAG, "Stopped; Agent cleanup will retry when online");
        }
        app_set_status(APP_IDLE, "Stopped");
        return;
    }
    app_set_status(APP_CONNECTING, "Connecting speaker and mic WebRTC channels");
    active = true;
}

static void session_task(void *argument)
{
    (void)argument;
    bool auto_started = false;
    int64_t next_query_us = 0;
    int64_t next_metrics_us = 0;
    unsigned query_failures[SESSION_COUNT] = {0};
    while (true) {
        usb_audio_stats_t usb;
        usb_audio_get_stats(&usb);
        int64_t now = esp_timer_get_time();
        if (CONFIG_TRANSLATOR_AUTO_START && !auto_started &&
            network_is_connected() && network_time_ready() && v2v_configured()) {
            auto_started = true;
            session_request(true);
        }
        if (active && !network_is_connected()) {
            fail_session("Connection lost. Reconnect, then press Start");
        }
        if (active && !session_requested()) {
            app_set_status(APP_STOPPING, "Stopping both translation channels");
            esp_err_t result = stop_workers();
            if (result != ESP_OK) {
                ESP_LOGW(TAG, "Stopped; Agent cleanup will retry when online");
            }
            app_set_status(APP_IDLE, "Stopped");
        }
        if (!active && session_requested()) {
            start_session();
            next_query_us = esp_timer_get_time() + 15000000;
            query_failures[0] = query_failures[1] = 0;
        }
        bool failed = false;
        bool both_connected = true;
        for (unsigned i = 0; i < SESSION_COUNT; ++i) {
            failed |= translator_webrtc_failed(workers[i].source);
            both_connected &= translator_webrtc_connected(workers[i].source);
        }
        if (active && session_requested() && failed) {
            fail_session("A WebRTC channel disconnected. Press Start to retry both channels");
        }
        if (active && session_requested() && !running && both_connected) {
            media_set_enabled(MEDIA_SOURCE_USB_SPEAKER, true);
            media_set_enabled(MEDIA_SOURCE_ONBOARD_MIC, true);
            running = true;
            app_set_status(APP_RUNNING, session_get_mode() == SESSION_MODE_PORTABLE ?
                           "Travel mode: speak to Mosaico; read and hear both directions" :
                           "PC mode: Mac speaker -> translation -> mosaico-mic");
        }
        if (active && session_requested() && now >= next_query_us) {
            bool query_failed = false;
            for (unsigned i = 0; i < SESSION_COUNT; ++i) {
                char status[32];
                esp_err_t result = v2v_query(pending_agents[i], status, sizeof(status));
                if (result == ESP_ERR_NOT_FOUND || (result == ESP_OK &&
                    strcmp(status, "RUNNING") != 0 && strcmp(status, "STARTING") != 0)) {
                    fail_session("A translation worker stopped. Press Start to retry both channels");
                    query_failed = true;
                    break;
                }
                if (result != ESP_OK && ++query_failures[i] >= 3) {
                    fail_session("Could not verify both V2V workers. Please retry");
                    query_failed = true;
                    break;
                }
                if (result == ESP_OK) {
                    query_failures[i] = 0;
                }
            }
            (void)query_failed;
            next_query_us = esp_timer_get_time() + 15000000;
        }
        if (active && session_requested() && running && now >= next_metrics_us) {
            usb_audio_get_stats(&usb);
            ESP_LOGI(TAG, "USB input bytes=%" PRIu64 " queued=%u dropped=%" PRIu64
                     " TTS frames=%" PRIu32, usb.bytes_received,
                     (unsigned)usb.buffered_samples, usb.dropped_samples,
                     media_rendered_frames());
            translator_webrtc_query(MEDIA_SOURCE_USB_SPEAKER);
            translator_webrtc_query(MEDIA_SOURCE_ONBOARD_MIC);
            next_metrics_us = esp_timer_get_time() + 10000000;
        }
        if (!active && !session_requested() && now >= cleanup_retry_after_us &&
            network_is_connected() && network_time_ready() && v2v_configured()) {
            cleanup_all_agents();
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

esp_err_t session_init(void)
{
    esp_err_t result = nvs_open("translator", NVS_READWRITE, &journal);
    if (result != ESP_OK) {
        return result;
    }
    for (unsigned i = 0; i < SESSION_COUNT + 1; ++i) {
        size_t capacity = sizeof(pending_agents[i]);
        result = nvs_get_str(journal, agent_keys[i], pending_agents[i], &capacity);
        if (result != ESP_OK && result != ESP_ERR_NVS_NOT_FOUND) {
            nvs_close(journal);
            return result;
        }
        if (pending_agents[i][0] && !translation_valid_agent_id(pending_agents[i])) {
            nvs_close(journal);
            return ESP_ERR_INVALID_STATE;
        }
    }
    if (xTaskCreate(session_task, "translation", 12288, NULL, 4, NULL) != pdPASS) {
        nvs_close(journal);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
