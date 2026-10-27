#include "app_state.h"
#include "esp_log.h"
#include "media.h"
#include "network.h"
#include "nvs_flash.h"
#include "session.h"
#include "ui.h"
#include "usb_audio.h"

void app_main(void)
{
    esp_err_t result = nvs_flash_init();
    if (result != ESP_OK) {
        ESP_LOGE("APP", "NVS init failed (%s); existing NVS was not erased", esp_err_to_name(result));
        return;
    }
    if (ui_init() != ESP_OK) {
        ESP_LOGE("APP", "Display initialization failed");
        return;
    }
    if (media_init() != ESP_OK) {
        app_set_status(APP_ERROR, "Speaker initialization failed");
        return;
    }
    if (usb_audio_init() != ESP_OK) {
        app_set_status(APP_ERROR, "USB audio initialization failed");
        return;
    }
    if (session_init() != ESP_OK) {
        app_set_status(APP_ERROR, "Session journal initialization failed");
        return;
    }
    result = network_start();
    if (result != ESP_OK) {
        app_set_status(APP_ERROR, "Wi-Fi initialization failed; check UART log");
        return;
    }
    if (!network_has_credentials()) {
        ui_show_wifi_settings();
    }
    app_set_status(APP_IDLE, "Connect your Mac or use the Mosaico microphone");
}
