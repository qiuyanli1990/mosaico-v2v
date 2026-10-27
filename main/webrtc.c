#include "webrtc.h"
#include <stdatomic.h>
#include "agora_auth.h"
#include "agora_signaling.h"
#include "esp_log.h"
#include "esp_peer_default.h"
#include "esp_timer.h"
#include "esp_webrtc.h"
#include "media.h"
#include "settings.h"
#include "subtitles.h"

static esp_webrtc_handle_t rtc;
static atomic_bool connected;
static atomic_bool failed;
static int64_t started_us;
static char session_url[AGORA_DEMO_URL_SIZE];
static char session_jwt[AGORA_DEMO_TOKEN_SIZE];

static int rtc_event(esp_webrtc_event_t *event, void *context)
{
    (void)context;
    switch (event->type) {
    case ESP_WEBRTC_EVENT_CONNECTED:
        atomic_store(&connected, true);
        ESP_LOGI("WEBRTC", "Duplex WebRTC connected");
        break;
    case ESP_WEBRTC_EVENT_CONNECT_FAILED:
    case ESP_WEBRTC_EVENT_DISCONNECTED:
        atomic_store(&connected, false);
        atomic_store(&failed, true);
        media_set_enabled(false);
        break;
    default:
        break;
    }
    return 0;
}

static int rtc_data(esp_peer_data_frame_t *frame, void *context)
{
    (void)context;
    if (frame && frame->data && frame->size > 0) {
        subtitles_handle_data(frame->data, (size_t)frame->size);
    }
    return 0;
}

static int rtc_channel_open(esp_peer_data_channel_info_t *channel, void *context)
{
    (void)context;
    ESP_LOGI("WEBRTC", "Data channel opened: %s", channel && channel->label ? channel->label : "unknown");
    return 0;
}

static int rtc_channel_close(esp_peer_data_channel_info_t *channel, void *context)
{
    (void)context;
    ESP_LOGI("WEBRTC", "Data channel closed: %s", channel && channel->label ? channel->label : "unknown");
    return 0;
}

esp_err_t translator_webrtc_start(const char *channel)
{
    if (rtc || agora_auth_create_session(channel, TRANSLATOR_DEVICE_UID,
                                        session_url, sizeof(session_url),
                                        session_jwt, sizeof(session_jwt)) != 0) {
        return ESP_ERR_INVALID_STATE;
    }
    atomic_store(&connected, false);
    atomic_store(&failed, false);
    esp_peer_default_cfg_t peer_config = {
        .rtp_cfg.audio_recv_jitter = {.cache_timeout = 200, .resend_delay = 20},
    };
    agora_signaling_cfg_t signaling = {.bearer_token = session_jwt};
    esp_webrtc_cfg_t config = {
        .peer_cfg = {
            .audio_info = {.codec = ESP_PEER_AUDIO_CODEC_OPUS, .sample_rate = 48000, .channel = 1},
            .audio_dir = ESP_PEER_MEDIA_DIR_SEND_RECV,
            .video_dir = ESP_PEER_MEDIA_DIR_NONE,
            .enable_data_channel = true,
            .on_data = rtc_data,
            .on_channel_open = rtc_channel_open,
            .on_channel_close = rtc_channel_close,
            .no_auto_reconnect = true,
            .extra_cfg = &peer_config, .extra_size = sizeof(peer_config),
        },
        .signaling_cfg = {
            .signal_url = session_url, .extra_cfg = &signaling, .extra_size = sizeof(signaling),
        },
        .peer_impl = esp_peer_get_default_impl(),
        .signaling_impl = agora_signaling_get_impl(),
    };
    esp_webrtc_media_provider_t provider;
    esp_err_t result = media_session_open(&provider);
    if (result != ESP_OK) {
        return result;
    }
    if (esp_webrtc_open(&config, &rtc) != ESP_PEER_ERR_NONE ||
        esp_webrtc_set_media_provider(rtc, &provider) != ESP_PEER_ERR_NONE ||
        esp_webrtc_set_event_handler(rtc, rtc_event, NULL) != ESP_PEER_ERR_NONE) {
        translator_webrtc_stop();
        return ESP_FAIL;
    }
    started_us = esp_timer_get_time();
    if (esp_webrtc_start(rtc) != ESP_PEER_ERR_NONE) {
        translator_webrtc_stop();
        return ESP_FAIL;
    }
    return ESP_OK;
}

void translator_webrtc_stop(void)
{
    media_set_enabled(false);
    if (rtc) {
        esp_webrtc_close(rtc);
        rtc = NULL;
    }
    media_session_close();
    atomic_store(&connected, false);
    atomic_store(&failed, false);
    started_us = 0;
}

bool translator_webrtc_connected(void)
{
    return atomic_load(&connected);
}

bool translator_webrtc_failed(void)
{
    return atomic_load(&failed) || (started_us && !atomic_load(&connected) &&
                                   esp_timer_get_time() - started_us > 30000000);
}

void translator_webrtc_query(void)
{
    if (rtc) {
        esp_webrtc_query(rtc);
    }
}
