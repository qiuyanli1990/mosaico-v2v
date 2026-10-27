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

static const char *TAG = "SESSION";
static atomic_bool requested;
/* Only the session task owns the journal, cloud calls and WebRTC lifetime. */
static nvs_handle_t journal;
static char pending_agent[128];
static bool active;
static bool running;
static int64_t cleanup_retry_after_us;
static atomic_uint source_language_index;
static atomic_uint target_language_index;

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

void session_request(bool start)
{
    atomic_store(&requested, start);
    if (!start) {
        /* No network work here: UI and disconnect callbacks can stop audio immediately. */
        media_set_enabled(false);
    }
}

static esp_err_t cleanup_agent(void)
{
    if (!pending_agent[0]) {
        return ESP_OK;
    }
    if (!network_is_connected() || !network_time_ready()) {
        return ESP_ERR_INVALID_STATE;
    }
    cleanup_retry_after_us = esp_timer_get_time() + 15000000;
    esp_err_t result = v2v_leave(pending_agent);
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "Agent cleanup is pending (%s)", esp_err_to_name(result));
        return result;
    }
    result = nvs_erase_key(journal, "agent_id");
    if (result == ESP_ERR_NVS_NOT_FOUND) {
        result = ESP_OK;
    }
    if (result == ESP_OK) {
        result = nvs_commit(journal);
    }
    if (result == ESP_OK) {
        pending_agent[0] = '\0';
    }
    return result;
}

static esp_err_t stop_session(void)
{
    media_set_enabled(false);
    translator_webrtc_stop();
    active = false;
    running = false;
    return cleanup_agent();
}

static void fail_session(const char *message)
{
    session_request(false);
    app_set_status(APP_STOPPING, "Closing translation session");
    stop_session();
    app_set_status(APP_ERROR, message);
    ESP_LOGE(TAG, "%s", message);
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
    if (cleanup_agent() != ESP_OK) {
        session_request(false);
        app_set_status(APP_ERROR, "Previous Agent cleanup pending; retry after reconnecting");
        return;
    }
    unsigned char random[16];
    char channel[AGORA_DEMO_CHANNEL_SIZE];
    esp_fill_random(random, sizeof(random));
    if (!translation_channel_from_random(random, channel, sizeof(channel))) {
        fail_session("Could not create a unique channel");
        return;
    }
    size_t source_index = atomic_load(&source_language_index);
    size_t target_index = atomic_load(&target_language_index);
    const translation_language_t *source_language = translation_language_at(source_index);
    const translation_language_t *target_language = translation_language_at(target_index);
    if (!source_language || !target_language) {
        fail_session("Select valid source and target languages");
        return;
    }
    app_set_channel(channel);
    char start_message[128];
    snprintf(start_message, sizeof(start_message), "Starting %s to %s translation",
             source_language->english_name, target_language->english_name);
    app_set_status(APP_STARTING, start_message);
    ESP_LOGI(TAG, "New channel=%s device_uid=%s agent_uid=%s", channel,
             TRANSLATOR_DEVICE_UID, TRANSLATOR_AGENT_UID);
    esp_err_t result = v2v_join(channel, source_language->code, target_language->code,
                                pending_agent, sizeof(pending_agent));
    if (result != ESP_OK) {
        fail_session("V2V Join failed; check HTTP status in UART log");
        return;
    }
    result = nvs_set_str(journal, "agent_id", pending_agent);
    if (result == ESP_OK) {
        result = nvs_commit(journal);
    }
    if (result != ESP_OK) {
        fail_session("Could not save Agent for reliable cleanup");
        return;
    }
    if (!session_requested() || !network_is_connected()) {
        session_request(false);
        result = stop_session();
        app_set_status(result == ESP_OK ? APP_IDLE : APP_ERROR,
                       result == ESP_OK ? "Stopped" : "Stopped; Agent cleanup will retry online");
        return;
    }
    app_set_status(APP_CONNECTING, "Connecting duplex WebRTC audio");
    result = translator_webrtc_start(channel);
    if (result != ESP_OK) {
        fail_session("WebRTC start failed; check UART log");
        return;
    }
    active = true;
}

static void session_task(void *argument)
{
    (void)argument;
    bool auto_started = false;
    int64_t next_query_us = 0;
    int64_t next_metrics_us = 0;
    unsigned query_failures = 0;
    bool reported_usb_mode = false;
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
            app_set_status(APP_STOPPING, "Stopping translation");
            esp_err_t result = stop_session();
            app_set_status(result == ESP_OK ? APP_IDLE : APP_ERROR,
                           result == ESP_OK ? "Stopped" : "Stopped; Agent cleanup will retry online");
        }
        if (!active && session_requested()) {
            start_session();
            next_query_us = esp_timer_get_time() + 15000000;
            query_failures = 0;
        }
        if (active && session_requested() && translator_webrtc_failed()) {
            fail_session("WebRTC disconnected or timed out. Press Start to retry");
        }
        if (active && session_requested() && !running && translator_webrtc_connected()) {
            media_set_enabled(true);
            running = true;
            reported_usb_mode = usb.mounted;
            app_set_status(APP_RUNNING, reported_usb_mode ?
                           "Using Mac audio through USB" :
                           "Using Mosaico onboard microphone");
        }
        if (active && session_requested() && running && usb.mounted != reported_usb_mode) {
            reported_usb_mode = usb.mounted;
            app_set_status(APP_RUNNING, reported_usb_mode ?
                           "Using Mac audio through USB" :
                           "Using Mosaico onboard microphone");
        }
        if (active && session_requested() && now >= next_query_us) {
            char status[32];
            esp_err_t result = v2v_query(pending_agent, status, sizeof(status));
            next_query_us = esp_timer_get_time() + 15000000;
            if (result == ESP_ERR_NOT_FOUND || (result == ESP_OK &&
                strcmp(status, "RUNNING") != 0 && strcmp(status, "STARTING") != 0)) {
                fail_session("Translation Agent stopped. Press Start for a new session");
            } else if (result != ESP_OK && ++query_failures >= 3) {
                fail_session("Could not verify Agent status. Please retry");
            } else if (result == ESP_OK) {
                query_failures = 0;
            }
        }
        if (active && session_requested() && now >= next_metrics_us) {
            usb_audio_get_stats(&usb);
            ESP_LOGI(TAG, "USB bytes=%" PRIu64 " queued=%u dropped=%" PRIu64 " TTS frames=%" PRIu32,
                     usb.bytes_received, (unsigned)usb.buffered_samples,
                     usb.dropped_samples, media_rendered_frames());
            translator_webrtc_query();
            next_metrics_us = esp_timer_get_time() + 10000000;
        }
        if (!active && pending_agent[0] && !session_requested() && now >= cleanup_retry_after_us &&
            network_is_connected() && network_time_ready() && v2v_configured()) {
            cleanup_agent();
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
    size_t capacity = sizeof(pending_agent);
    result = nvs_get_str(journal, "agent_id", pending_agent, &capacity);
    if (result != ESP_OK && result != ESP_ERR_NVS_NOT_FOUND) {
        nvs_close(journal);
        return result;
    }
    if (pending_agent[0] && !translation_valid_agent_id(pending_agent)) {
        nvs_close(journal);
        return ESP_ERR_INVALID_STATE;
    }
    if (xTaskCreate(session_task, "translation", 12288, NULL, 4, NULL) != pdPASS) {
        nvs_close(journal);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

