#include "ui.h"
#include <stdio.h>
#include <string.h>
#include "app_state.h"
#include "bsp/esp_mosaico.h"
#include "esp_wifi.h"
#include "lvgl.h"
#include "media.h"
#include "network.h"
#include "session.h"
#include "subtitles.h"
#include "translation_protocol.h"
#include "usb_audio.h"
#include "v2v_client.h"

static lv_obj_t *status_label;
static lv_obj_t *connections;
static lv_obj_t *meter;
static lv_obj_t *meter_label;
static lv_obj_t *action;
static lv_obj_t *action_label;
static lv_obj_t *volume_label;
static lv_obj_t *source_language_dropdown;
static lv_obj_t *target_language_dropdown;
static lv_obj_t *voice_dropdown;
static lv_obj_t *subtitle_label;
static lv_obj_t *wifi_page;
static lv_obj_t *scene_page;
static lv_obj_t *password_page;
static lv_obj_t *wifi_status_label;
static lv_obj_t *password_status_label;
static lv_obj_t *scan_button;
static lv_obj_t *scan_button_label;
static lv_obj_t *ap_list;
static lv_obj_t *selected_label;
static lv_obj_t *password_input;
static lv_obj_t *wifi_continue_button;
static bool return_to_scenes_pending;
static network_ap_t displayed_aps[NETWORK_MAX_APS];
static network_ap_t selected_ap;
static uint32_t displayed_generation;
static uint32_t displayed_subtitle_generation;
static char language_options[TRANSLATION_LANGUAGE_COUNT * 32];
static char voice_options[512];

static void build_voice_options(const char *language_code)
{
    size_t used = 0;
    size_t count = translation_voice_count_for_language(language_code);
    voice_options[0] = '\0';
    for (size_t i = 0; i < count; ++i) {
        const translation_voice_t *voice = translation_voice_for_language(language_code, i);
        int written = snprintf(voice_options + used, sizeof(voice_options) - used,
                               "%s%s", voice->name, i + 1 < count ? "\n" : "");
        if (written < 0 || (size_t)written >= sizeof(voice_options) - used) break;
        used += (size_t)written;
    }
    lv_dropdown_set_options(voice_dropdown, voice_options[0] ? voice_options : "No voices available");
    lv_dropdown_set_selected(voice_dropdown, 0);
    const translation_voice_t *voice = translation_voice_for_language(language_code, 0);
    session_set_voice(voice ? voice->id : NULL);
}

static void build_language_options(void)
{
    size_t used = 0;
    language_options[0] = '\0';
    for (size_t i = 0; i < TRANSLATION_LANGUAGE_COUNT; ++i) {
        const translation_language_t *language = translation_language_at(i);
        int written = snprintf(language_options + used, sizeof(language_options) - used,
                               "%s%s", language->english_name,
                               i + 1 < TRANSLATION_LANGUAGE_COUNT ? "\n" : "");
        if (written < 0 || (size_t)written >= sizeof(language_options) - used) {
            break;
        }
        used += (size_t)written;
    }
}

static void update_language_mode(void)
{
    if (!target_language_dropdown) {
        return;
    }
    size_t target_index = lv_dropdown_get_selected(target_language_dropdown);
    const translation_language_t *target = translation_language_at(target_index);
    if (!target) {
        return;
    }
    session_set_languages(lv_dropdown_get_selected(source_language_dropdown), target_index);
    build_voice_options(target->code);
    subtitles_clear();
    lv_obj_remove_flag(subtitle_label, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(meter_label, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(meter, LV_OBJ_FLAG_HIDDEN);
}

static void language_changed(lv_event_t *event)
{
    (void)event;
    update_language_mode();
}

static void voice_changed(lv_event_t *event)
{
    (void)event;
    const translation_language_t *target =
        translation_language_at(lv_dropdown_get_selected(target_language_dropdown));
    const translation_voice_t *voice = target ?
        translation_voice_for_language(target->code, lv_dropdown_get_selected(voice_dropdown)) : NULL;
    session_set_voice(voice ? voice->id : NULL);
}

static lv_obj_t *label(lv_obj_t *parent, const char *text, int x, int y,
                       const lv_font_t *font, unsigned color)
{
    lv_obj_t *object = lv_label_create(parent);
    lv_label_set_text(object, text);
    lv_obj_set_pos(object, x, y);
    lv_obj_set_style_text_font(object, font, 0);
    lv_obj_set_style_text_color(object, lv_color_hex(color), 0);
    return object;
}

static lv_obj_t *button(lv_obj_t *parent, const char *text, int x, int y,
                        int width, int height, unsigned color)
{
    lv_obj_t *object = lv_button_create(parent);
    lv_obj_set_pos(object, x, y);
    lv_obj_set_size(object, width, height);
    lv_obj_set_style_bg_color(object, lv_color_hex(color), 0);
    lv_obj_set_style_radius(object, 10, 0);
    lv_obj_set_style_shadow_width(object, 0, 0);
    lv_obj_t *caption = lv_label_create(object);
    lv_label_set_text(caption, text);
    lv_obj_center(caption);
    return object;
}

static void show_wifi_page(bool scan)
{
    lv_textarea_set_text(password_input, "");
    lv_obj_add_flag(password_page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(wifi_page, LV_OBJ_FLAG_HIDDEN);
    if (scan) {
        network_scan_start();
    }
}

static void choose_scene(lv_event_t *event)
{
    session_mode_t mode = (session_mode_t)(uintptr_t)lv_event_get_user_data(event);
    return_to_scenes_pending = false;
    session_set_mode(mode);
    lv_obj_add_flag(scene_page, LV_OBJ_FLAG_HIDDEN);
    if (mode == SESSION_MODE_PORTABLE) {
        lv_label_set_text(status_label, "Travel mode / Speak into Mosaico Mic");
        lv_label_set_text(meter_label, "ONBOARD MICROPHONE");
    } else {
        lv_label_set_text(status_label, "PC mode / Select mosaico-mic on your computer");
        lv_label_set_text(meter_label, "mosaico-speaker input");
    }
}

static void return_to_scenes(lv_event_t *event)
{
    (void)event;
    app_snapshot_t state;
    app_get_snapshot(&state);
    if (session_requested() ||
        (state.phase != APP_IDLE && state.phase != APP_ERROR)) {
        return_to_scenes_pending = true;
        session_request(false);
        return;
    }
    lv_obj_add_flag(wifi_page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(password_page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(scene_page, LV_OBJ_FLAG_HIDDEN);
}

static void continue_to_scenes(lv_event_t *event)
{
    (void)event;
    if (!network_is_connected()) {
        lv_label_set_text(wifi_status_label, "Connect to Wi-Fi before continuing");
        return;
    }
    lv_obj_add_flag(wifi_page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(password_page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(scene_page, LV_OBJ_FLAG_HIDDEN);
}

static void open_wifi(lv_event_t *event)
{
    (void)event;
    show_wifi_page(true);
}

static void refresh_scan(lv_event_t *event)
{
    (void)event;
    network_scan_start();
}

static void connect_selected(void)
{
    char password[65] = {0};
    if (selected_ap.secure) {
        const char *entered = lv_textarea_get_text(password_input);
        if (strlen(entered) < 8 || strlen(entered) > 63) {
            lv_label_set_text(password_status_label, "Password must be 8-63 characters");
            return;
        }
        strcpy(password, entered);
    }
    esp_err_t result = network_connect(selected_ap.ssid, password);
    memset(password, 0, sizeof(password));
    lv_textarea_set_text(password_input, "");
    if (result == ESP_OK) {
        show_wifi_page(false);
    } else {
        lv_label_set_text_fmt(password_status_label, "Connection could not start (%s)",
                              esp_err_to_name(result));
    }
}

static void connect_pressed(lv_event_t *event)
{
    (void)event;
    connect_selected();
}

static void password_ready(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_READY) {
        connect_selected();
    }
}

static void select_ap(lv_event_t *event)
{
    network_status_t network;
    network_get_status(&network);
    if (network.scanning) {
        lv_label_set_text(wifi_status_label, "Wait for the scan to finish");
        return;
    }
    if (network.connection == NETWORK_CONNECTING) {
        lv_label_set_text(wifi_status_label, "Wait for the current connection attempt");
        return;
    }
    network_ap_t *ap = lv_event_get_user_data(event);
    selected_ap = *ap;
    if (!selected_ap.secure) {
        connect_selected();
        return;
    }
    lv_label_set_text_fmt(selected_label, "Password for %s", selected_ap.ssid);
    lv_label_set_text(password_status_label, "Enter the Wi-Fi password");
    lv_textarea_set_text(password_input, "");
    lv_obj_add_flag(wifi_page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(password_page, LV_OBJ_FLAG_HIDDEN);
}

static void show_scan_results(void)
{
    size_t count = network_get_scan_results(displayed_aps, NETWORK_MAX_APS);
    lv_obj_clean(ap_list);
    if (!count) {
        label(ap_list, "No networks found. Tap Scan again.", 12, 12,
              LV_FONT_DEFAULT, 0x536359);
        return;
    }
    for (size_t i = 0; i < count; ++i) {
        lv_obj_t *row = button(ap_list, "", 6, 6 + (int)i * 56, 396, 50, 0xE5EEE7);
        lv_obj_set_style_text_color(row, lv_color_hex(0x203832), 0);
        lv_obj_t *name = label(row, displayed_aps[i].ssid, 10, 4,
                               LV_FONT_DEFAULT, 0x203832);
        lv_obj_set_width(name, 300);
        lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_t *detail = label(row, displayed_aps[i].secure ? "Password" : "Open",
                                 10, 27, LV_FONT_DEFAULT, 0x536359);
        (void)detail;
        lv_obj_t *signal = lv_label_create(row);
        lv_label_set_text_fmt(signal, "%d dBm", displayed_aps[i].rssi);
        lv_obj_align(signal, LV_ALIGN_RIGHT_MID, -10, 0);
        lv_obj_add_event_cb(row, select_ap, LV_EVENT_CLICKED, &displayed_aps[i]);
    }
}

static void refresh_wifi_status(void)
{
    network_status_t network;
    network_get_status(&network);
    char message[128];
    if (network.connection == NETWORK_CONNECTED) {
        snprintf(message, sizeof(message), "Connected to %s", network.ssid);
    } else if (network.connection == NETWORK_CONNECTING) {
        snprintf(message, sizeof(message), "Connecting to %s...", network.ssid);
    } else if (network.connection == NETWORK_FAILED) {
        if (network.disconnect_reason == WIFI_REASON_AUTH_FAIL ||
            network.disconnect_reason == WIFI_REASON_HANDSHAKE_TIMEOUT ||
            network.disconnect_reason == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT) {
            strcpy(message, "Connection failed. Check the password and retry.");
        } else if (network.disconnect_reason == WIFI_REASON_NO_AP_FOUND) {
            strcpy(message, "Network not found. Scan and select it again.");
        } else {
            snprintf(message, sizeof(message), "Connection failed (reason %d). Select a network to retry.",
                     network.disconnect_reason);
        }
    } else {
        strcpy(message, "Select a Wi-Fi network to connect");
    }
    if (!network.scanning && network.scan_error != ESP_OK &&
        network.connection != NETWORK_CONNECTED) {
        lv_label_set_text_fmt(wifi_status_label, "Scan failed (%s). Tap Scan to retry.",
                              esp_err_to_name(network.scan_error));
    } else {
        lv_label_set_text(wifi_status_label, message);
    }
    lv_label_set_text(scan_button_label, network.scanning ? "Scanning..." : "Scan networks");
    if (network.scanning) {
        lv_obj_add_state(scan_button, LV_STATE_DISABLED);
    } else {
        lv_obj_remove_state(scan_button, LV_STATE_DISABLED);
    }
    if (network.connection == NETWORK_CONNECTED) {
        lv_obj_remove_state(wifi_continue_button, LV_STATE_DISABLED);
    } else {
        lv_obj_add_state(wifi_continue_button, LV_STATE_DISABLED);
    }
    if (network.scan_generation != displayed_generation) {
        displayed_generation = network.scan_generation;
        show_scan_results();
    }
}

static void start_stop(lv_event_t *event)
{
    (void)event;
    app_snapshot_t state;
    app_get_snapshot(&state);
    if (state.phase == APP_IDLE || state.phase == APP_ERROR) {
        subtitles_clear();
        session_request(!session_requested());
    } else {
        subtitles_clear();
        session_request(false);
    }
}

static void volume_changed(lv_event_t *event)
{
    lv_obj_t *slider = lv_event_get_target(event);
    unsigned value = lv_slider_get_value(slider);
    media_set_volume(value);
    lv_label_set_text_fmt(volume_label, "Speaker volume  %u%%", value);
}

static void refresh(lv_timer_t *timer)
{
    (void)timer;
    refresh_wifi_status();
    app_snapshot_t state;
    usb_audio_stats_t usb;
    app_get_snapshot(&state);
    usb_audio_get_stats(&usb);
    if (return_to_scenes_pending && !session_requested() &&
        (state.phase == APP_IDLE || state.phase == APP_ERROR)) {
        return_to_scenes_pending = false;
        lv_obj_add_flag(wifi_page, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(password_page, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(scene_page, LV_OBJ_FLAG_HIDDEN);
    }
    if (state.phase == APP_IDLE && session_get_mode() == SESSION_MODE_PORTABLE) {
        lv_label_set_text(status_label, "Travel mode / Speak into Mosaico Mic");
    } else if (state.phase == APP_IDLE) {
        lv_label_set_text(status_label, "PC mode / Select mosaico-mic on your computer");
    } else {
        lv_label_set_text(status_label, state.message);
    }
    lv_label_set_text_fmt(connections, "mosaico-speaker + mosaico-mic   /   Wi-Fi %s",
                         network_is_connected() ? (network_time_ready() ? "connected" : "time sync") : "offline");
    lv_bar_set_value(meter, usb.level, LV_ANIM_OFF);
    if (session_get_mode() == SESSION_MODE_PORTABLE) {
        lv_label_set_text(meter_label, media_is_speaking() ? "TRANSLATION PLAYING" :
                          "ONBOARD MICROPHONE");
    } else {
        lv_label_set_text(meter_label, media_is_speaking() ? "TRANSLATION PLAYING" :
                          !usb.mounted ? "USB AUDIO DISCONNECTED" :
                          usb.host_muted ? "MAC OUTPUT MUTED" :
                          usb.streaming ? "RECEIVING MAC AUDIO" : "WAITING FOR MAC AUDIO");
    }
    bool stopping = state.phase == APP_STOPPING;
    if (stopping) {
        lv_obj_add_state(action, LV_STATE_DISABLED);
    } else {
        lv_obj_remove_state(action, LV_STATE_DISABLED);
    }
    lv_label_set_text(action_label, session_requested() ? "Stop translation" :
                      stopping ? "Stopping..." : "Start translation");
    lv_obj_set_style_bg_color(action, lv_color_hex(session_requested() ? 0xA34B32 : 0x19685B), 0);
    bool language_locked = state.phase != APP_IDLE && state.phase != APP_ERROR;
    if (language_locked) {
        lv_obj_add_state(source_language_dropdown, LV_STATE_DISABLED);
        lv_obj_add_state(target_language_dropdown, LV_STATE_DISABLED);
        lv_obj_add_state(voice_dropdown, LV_STATE_DISABLED);
    } else {
        lv_obj_remove_state(source_language_dropdown, LV_STATE_DISABLED);
        lv_obj_remove_state(target_language_dropdown, LV_STATE_DISABLED);
        lv_obj_remove_state(voice_dropdown, LV_STATE_DISABLED);
    }
    uint32_t subtitle_generation = subtitles_generation();
    if (subtitle_generation != displayed_subtitle_generation) {
        displayed_subtitle_generation = subtitle_generation;
        char subtitle[SUBTITLE_TEXT_CAPACITY];
        if (subtitles_copy(subtitle, sizeof(subtitle))) {
            lv_label_set_text(subtitle_label, subtitle);
        } else {
            lv_label_set_text(subtitle_label, "Waiting for translated speech");
        }
    }
}

esp_err_t ui_init(void)
{
    if (!bsp_display_start() || !bsp_display_lock(-1)) {
        return ESP_FAIL;
    }
    lv_obj_t *screen = lv_screen_active();
    lv_obj_set_style_bg_color(screen, lv_color_hex(0xF3EEDD), 0);
    lv_obj_set_style_pad_all(screen, 0, 0);
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    label(screen, "MOSAICO  /  V3 TRANSLATOR", 28, 24, &lv_font_montserrat_20, 0x19685B);
    build_language_options();
    label(screen, "Source language", 28, 60, LV_FONT_DEFAULT, 0x536359);
    label(screen, "Target language", 254, 60, LV_FONT_DEFAULT, 0x536359);
    source_language_dropdown = lv_dropdown_create(screen);
    target_language_dropdown = lv_dropdown_create(screen);
    lv_dropdown_set_options(source_language_dropdown, language_options);
    lv_dropdown_set_options(target_language_dropdown, language_options);
    lv_obj_set_pos(source_language_dropdown, 28, 78);
    lv_obj_set_pos(target_language_dropdown, 254, 78);
    lv_obj_set_size(source_language_dropdown, 198, 40);
    lv_obj_set_size(target_language_dropdown, 198, 40);
    lv_obj_set_style_text_font(source_language_dropdown, LV_FONT_DEFAULT, LV_PART_MAIN);
    lv_obj_set_style_text_font(target_language_dropdown, LV_FONT_DEFAULT, LV_PART_MAIN);
    lv_obj_set_style_text_font(lv_dropdown_get_list(source_language_dropdown),
                               LV_FONT_DEFAULT, LV_PART_MAIN);
    lv_obj_set_style_text_font(lv_dropdown_get_list(target_language_dropdown),
                               LV_FONT_DEFAULT, LV_PART_MAIN);
    size_t source_index = translation_language_index("zh-CN");
    size_t target_index = translation_language_index("en-US");
    lv_dropdown_set_selected(source_language_dropdown, source_index);
    lv_dropdown_set_selected(target_language_dropdown, target_index);
    session_set_languages(source_index, target_index);
    lv_obj_add_event_cb(source_language_dropdown, language_changed, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(target_language_dropdown, language_changed, LV_EVENT_VALUE_CHANGED, NULL);
    label(screen, "MiniMax voice", 28, 126, LV_FONT_DEFAULT, 0x536359);
    voice_dropdown = lv_dropdown_create(screen);
    lv_obj_set_pos(voice_dropdown, 158, 120);
    lv_obj_set_size(voice_dropdown, 294, 40);
    lv_obj_set_style_text_font(voice_dropdown, LV_FONT_DEFAULT, LV_PART_MAIN);
    lv_obj_set_style_text_font(lv_dropdown_get_list(voice_dropdown),
                               LV_FONT_DEFAULT, LV_PART_MAIN);
    lv_obj_add_event_cb(voice_dropdown, voice_changed, LV_EVENT_VALUE_CHANGED, NULL);
    connections = label(screen, "mosaico-speaker + mosaico-mic", 28, 169, LV_FONT_DEFAULT, 0x536359);
    status_label = label(screen, "Connect your Mac or use the Mosaico microphone", 28, 229,
                         &lv_font_montserrat_20, 0x536359);
    lv_obj_set_width(status_label, 424);
    lv_label_set_long_mode(status_label, LV_LABEL_LONG_MODE_WRAP);
    meter_label = label(screen, "WAITING FOR AUDIO", 28, 276, LV_FONT_DEFAULT, 0x19685B);
    meter = lv_bar_create(screen);
    lv_obj_set_pos(meter, 28, 298);
    lv_obj_set_size(meter, 424, 8);
    lv_obj_set_style_bg_color(meter, lv_color_hex(0xD9DECF), LV_PART_MAIN);
    lv_obj_set_style_bg_color(meter, lv_color_hex(0x19685B), LV_PART_INDICATOR);
    subtitle_label = label(screen, "Waiting for translated speech", 28, 309,
                           LV_FONT_DEFAULT, 0x203832);
    lv_obj_set_width(subtitle_label, 424);
    lv_label_set_long_mode(subtitle_label, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_add_flag(subtitle_label, LV_OBJ_FLAG_HIDDEN);
    action = lv_button_create(screen);
    lv_obj_set_pos(action, 28, 366);
    lv_obj_set_size(action, 424, 60);
    lv_obj_set_style_radius(action, 12, 0);
    lv_obj_set_style_shadow_width(action, 0, 0);
    action_label = lv_label_create(action);
    lv_obj_set_style_text_font(action_label, &lv_font_montserrat_20, 0);
    lv_label_set_text(action_label, "Start translation");
    lv_obj_center(action_label);
    lv_obj_add_event_cb(action, start_stop, LV_EVENT_CLICKED, NULL);
    volume_label = label(screen, "", 28, 434, LV_FONT_DEFAULT, 0x536359);
    lv_label_set_text_fmt(volume_label, "Speaker volume  %u%%", media_get_volume());
    lv_obj_t *slider = lv_slider_create(screen);
    lv_obj_set_pos(slider, 36, 464);
    lv_obj_set_size(slider, 408, 8);
    lv_slider_set_range(slider, 0, 100);
    lv_slider_set_value(slider, media_get_volume(), LV_ANIM_OFF);
    lv_obj_set_style_bg_color(slider, lv_color_hex(0x19685B), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, lv_color_hex(0x19685B), LV_PART_KNOB);
    lv_obj_add_event_cb(slider, volume_changed, LV_EVENT_VALUE_CHANGED, NULL);
    update_language_mode();
    lv_obj_t *wifi_shortcut = button(screen, "Wi-Fi", 382, 14, 72, 42, 0x19685B);
    lv_obj_add_event_cb(wifi_shortcut, open_wifi, LV_EVENT_CLICKED, NULL);
    lv_obj_t *modes_shortcut = button(screen, "Modes", 348, 428, 104, 34, 0x536359);
    lv_obj_add_event_cb(modes_shortcut, return_to_scenes, LV_EVENT_CLICKED, NULL);

    scene_page = lv_obj_create(screen);
    lv_obj_set_size(scene_page, 480, 480);
    lv_obj_set_pos(scene_page, 0, 0);
    lv_obj_set_style_bg_color(scene_page, lv_color_hex(0xF3EEDD), 0);
    lv_obj_set_style_border_width(scene_page, 0, 0);
    lv_obj_set_style_radius(scene_page, 0, 0);
    lv_obj_set_style_pad_all(scene_page, 0, 0);
    lv_obj_remove_flag(scene_page, LV_OBJ_FLAG_SCROLLABLE);
    label(scene_page, "Choose a mode", 24, 26, &lv_font_montserrat_28, 0x203832);
    lv_obj_t *usb_mode_button = button(scene_page, "PC audio device", 24, 106, 432, 86, 0x19685B);
    lv_obj_add_event_cb(usb_mode_button, choose_scene, LV_EVENT_CLICKED,
                        (void *)(uintptr_t)SESSION_MODE_USB);
    label(scene_page, "USB speaker in, translated mic audio out", 38, 201,
          LV_FONT_DEFAULT, 0x536359);
    lv_obj_t *portable_mode_button = button(scene_page, "Travel mode", 24, 262, 432, 86, 0xA34B32);
    lv_obj_add_event_cb(portable_mode_button, choose_scene, LV_EVENT_CLICKED,
                        (void *)(uintptr_t)SESSION_MODE_PORTABLE);
    label(scene_page, "Speak into Mosaico Mic; hear and read both translations", 38, 357,
          LV_FONT_DEFAULT, 0x536359);
    lv_obj_add_flag(scene_page, LV_OBJ_FLAG_HIDDEN);

    wifi_page = lv_obj_create(screen);
    lv_obj_set_size(wifi_page, 480, 480);
    lv_obj_set_pos(wifi_page, 0, 0);
    lv_obj_set_style_bg_color(wifi_page, lv_color_hex(0xF3EEDD), 0);
    lv_obj_set_style_border_width(wifi_page, 0, 0);
    lv_obj_set_style_radius(wifi_page, 0, 0);
    lv_obj_set_style_pad_all(wifi_page, 0, 0);
    lv_obj_remove_flag(wifi_page, LV_OBJ_FLAG_SCROLLABLE);
    label(wifi_page, "Wi-Fi setup", 24, 20, &lv_font_montserrat_28, 0x203832);
    wifi_continue_button = button(wifi_page, "Continue", 356, 18, 100, 42, 0x19685B);
    lv_obj_add_event_cb(wifi_continue_button, continue_to_scenes, LV_EVENT_CLICKED, NULL);
    wifi_status_label = label(wifi_page, "Select a Wi-Fi network to connect", 24, 69,
                              LV_FONT_DEFAULT, 0x536359);
    lv_obj_set_width(wifi_status_label, 432);
    lv_label_set_long_mode(wifi_status_label, LV_LABEL_LONG_MODE_WRAP);
    scan_button = button(wifi_page, "Scan networks", 24, 112, 432, 46, 0x19685B);
    scan_button_label = lv_obj_get_child(scan_button, 0);
    lv_obj_add_event_cb(scan_button, refresh_scan, LV_EVENT_CLICKED, NULL);
    ap_list = lv_obj_create(wifi_page);
    lv_obj_set_pos(ap_list, 24, 169);
    lv_obj_set_size(ap_list, 432, 284);
    lv_obj_set_style_bg_color(ap_list, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_width(ap_list, 0, 0);
    lv_obj_set_style_radius(ap_list, 12, 0);
    lv_obj_set_style_pad_all(ap_list, 0, 0);
    label(ap_list, "Scanning for networks...", 12, 12, LV_FONT_DEFAULT, 0x536359);
    lv_obj_add_flag(wifi_page, LV_OBJ_FLAG_HIDDEN);

    password_page = lv_obj_create(screen);
    lv_obj_set_size(password_page, 480, 480);
    lv_obj_set_pos(password_page, 0, 0);
    lv_obj_set_style_bg_color(password_page, lv_color_hex(0xF3EEDD), 0);
    lv_obj_set_style_border_width(password_page, 0, 0);
    lv_obj_set_style_radius(password_page, 0, 0);
    lv_obj_set_style_pad_all(password_page, 0, 0);
    lv_obj_remove_flag(password_page, LV_OBJ_FLAG_SCROLLABLE);
    label(password_page, "Join Wi-Fi", 24, 20, &lv_font_montserrat_28, 0x203832);
    lv_obj_t *back = button(password_page, "Back", 374, 18, 82, 42, 0x536359);
    lv_obj_add_event_cb(back, open_wifi, LV_EVENT_CLICKED, NULL);
    selected_label = label(password_page, "Password", 24, 70,
                           LV_FONT_DEFAULT, 0x536359);
    lv_obj_set_width(selected_label, 432);
    lv_label_set_long_mode(selected_label, LV_LABEL_LONG_MODE_DOTS);
    password_input = lv_textarea_create(password_page);
    lv_obj_set_pos(password_input, 24, 99);
    lv_obj_set_size(password_input, 432, 50);
    lv_textarea_set_one_line(password_input, true);
    lv_textarea_set_password_mode(password_input, true);
    lv_textarea_set_max_length(password_input, 63);
    lv_textarea_set_placeholder_text(password_input, "Wi-Fi password");
    lv_obj_add_event_cb(password_input, password_ready, LV_EVENT_READY, NULL);
    password_status_label = label(password_page, "Enter the Wi-Fi password", 24, 157,
                                  LV_FONT_DEFAULT, 0x536359);
    lv_obj_set_width(password_status_label, 286);
    lv_label_set_long_mode(password_status_label, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_t *join = button(password_page, "Connect", 322, 153, 134, 42, 0x19685B);
    lv_obj_add_event_cb(join, connect_pressed, LV_EVENT_CLICKED, NULL);
    lv_obj_t *keyboard = lv_keyboard_create(password_page);
    /* lv_keyboard defaults to bottom alignment; reset it before using x/y coordinates. */
    lv_obj_set_align(keyboard, LV_ALIGN_TOP_LEFT);
    lv_obj_set_pos(keyboard, 12, 204);
    lv_obj_set_size(keyboard, 456, 264);
    lv_keyboard_set_textarea(keyboard, password_input);
    lv_obj_add_flag(password_page, LV_OBJ_FLAG_HIDDEN);

    lv_timer_create(refresh, 100, NULL);
    show_wifi_page(true);
    bsp_display_unlock();
    return ESP_OK;
}

void ui_show_wifi_settings(void)
{
    if (bsp_display_lock(-1)) {
        show_wifi_page(true);
        bsp_display_unlock();
    }
}

