#include "ui.h"
#include <ctype.h>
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
static lv_obj_t *volume_slider;
static lv_obj_t *source_language_dropdown;
static lv_obj_t *target_language_dropdown;
static lv_obj_t *voice_dropdown;
static lv_obj_t *travel_source_tile;
static lv_obj_t *travel_target_tile;
static lv_obj_t *travel_source_abbreviation;
static lv_obj_t *travel_target_abbreviation;
static lv_obj_t *travel_source_flow;
static lv_obj_t *travel_target_flow;
static lv_obj_t *travel_source_speaker_icon;
static lv_obj_t *travel_target_speaker_icon;
static lv_obj_t *travel_source_state;
static lv_obj_t *travel_target_state;
static lv_obj_t *travel_source_meter;
static lv_obj_t *travel_target_meter;
static lv_obj_t *travel_volume_panel;
static lv_obj_t *travel_header;
static lv_obj_t *travel_status_label;
static lv_obj_t *travel_output_label;
static lv_obj_t *travel_setup_page;
static lv_obj_t *travel_source_dropdown;
static lv_obj_t *travel_target_dropdown;
static lv_obj_t *travel_voice_dropdown;
static lv_obj_t *travel_setup_status;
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
static lv_obj_t *scene_status_label;
static lv_obj_t *usb_mode_button;
static lv_obj_t *portable_mode_button;
static bool return_to_scenes_pending;
static bool wifi_return_to_travel;
static network_ap_t displayed_aps[NETWORK_MAX_APS];
static network_ap_t selected_ap;
static uint32_t displayed_generation;
static char language_options[TRANSLATION_LANGUAGE_COUNT * 32];
static char voice_options[512];
static char travel_voice_options[512];

static void language_abbreviation(const translation_language_t *language,
                                  char abbreviation[3])
{
    if (!language || !language->code || strlen(language->code) < 2) {
        strcpy(abbreviation, "??");
        return;
    }
    if (strncmp(language->code, "zh", 2) == 0) {
        strcpy(abbreviation, "cn");
        return;
    }
    abbreviation[0] = (char)tolower((unsigned char)language->code[0]);
    abbreviation[1] = (char)tolower((unsigned char)language->code[1]);
    abbreviation[2] = '\0';
}

static void update_travel_tiles(void)
{
    if (!travel_source_tile || !travel_target_tile) {
        return;
    }
    lv_obj_t *source_dropdown = travel_source_dropdown &&
        session_get_mode() == SESSION_MODE_PORTABLE ?
        travel_source_dropdown : source_language_dropdown;
    lv_obj_t *target_dropdown = travel_target_dropdown &&
        session_get_mode() == SESSION_MODE_PORTABLE ?
        travel_target_dropdown : target_language_dropdown;
    const translation_language_t *source = translation_language_at(
        lv_dropdown_get_selected(source_dropdown));
    const translation_language_t *target = translation_language_at(
        lv_dropdown_get_selected(target_dropdown));
    char source_code[3];
    char target_code[3];
    language_abbreviation(source, source_code);
    language_abbreviation(target, target_code);
    lv_label_set_text(travel_source_abbreviation, source_code);
    lv_label_set_text_fmt(travel_source_flow, "%s  >  %s", source_code, target_code);
    lv_label_set_text(travel_target_abbreviation, target_code);
    lv_label_set_text_fmt(travel_target_flow, "%s  >  %s", target_code, source_code);

    session_travel_turn_t active_turn = session_get_travel_turn();
    bool source_active = active_turn == SESSION_TRAVEL_SOURCE_LANGUAGE;
    bool target_active = active_turn == SESSION_TRAVEL_TARGET_LANGUAGE;
    unsigned source_color = source_active ? 0x147451 : 0x198A60;
    unsigned target_color = target_active ? 0xAA3D43 : 0xD34F52;
    lv_obj_set_style_bg_color(travel_source_tile, lv_color_hex(source_color), 0);
    lv_obj_set_style_bg_color(travel_target_tile, lv_color_hex(target_color), 0);
    app_snapshot_t state;
    app_get_snapshot(&state);
    lv_label_set_text(travel_source_state, source_active ? "LISTENING - TAP TO STOP" : "TAP TO SPEAK");
    lv_label_set_text(travel_target_state, target_active ? "LISTENING - TAP TO STOP" : "TAP TO SPEAK");
    if (source_active) {
        lv_obj_remove_flag(travel_source_speaker_icon, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(travel_source_speaker_icon, LV_OBJ_FLAG_HIDDEN);
    }
    if (target_active) {
        lv_obj_remove_flag(travel_target_speaker_icon, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(travel_target_speaker_icon, LV_OBJ_FLAG_HIDDEN);
    }
    const char *status = state.phase == APP_ERROR ? "CHANNEL CONNECTION FAILED" :
                         "TAP A SIDE TO SPEAK";
    lv_label_set_text(travel_status_label, status);
}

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
    update_travel_tiles();
    subtitles_clear();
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

static void build_travel_voice_options(const char *language_code)
{
    size_t used = 0;
    size_t count = translation_voice_count_for_language(language_code);
    travel_voice_options[0] = '\0';
    for (size_t i = 0; i < count; ++i) {
        const translation_voice_t *voice = translation_voice_for_language(language_code, i);
        int written = snprintf(travel_voice_options + used,
                               sizeof(travel_voice_options) - used, "%s%s", voice->name,
                               i + 1 < count ? "\n" : "");
        if (written < 0 || (size_t)written >= sizeof(travel_voice_options) - used) break;
        used += (size_t)written;
    }
    lv_dropdown_set_options(travel_voice_dropdown,
                            travel_voice_options[0] ? travel_voice_options : "No voices available");
    lv_dropdown_set_selected(travel_voice_dropdown, 0);
    const translation_voice_t *voice = translation_voice_for_language(language_code, 0);
    session_set_voice(voice ? voice->id : NULL);
}

static void travel_languages_changed(lv_event_t *event)
{
    (void)event;
    size_t source_index = lv_dropdown_get_selected(travel_source_dropdown);
    size_t target_index = lv_dropdown_get_selected(travel_target_dropdown);
    const translation_language_t *source = translation_language_at(source_index);
    const translation_language_t *target = translation_language_at(target_index);
    if (!source || !target) return;
    if (source_index == target_index) {
        lv_label_set_text(travel_setup_status, "Choose two different languages");
        return;
    }
    lv_label_set_text(travel_setup_status, "Both translation channels will start automatically");
    lv_dropdown_set_selected(source_language_dropdown, source_index);
    lv_dropdown_set_selected(target_language_dropdown, target_index);
    session_set_languages(source_index, target_index);
    if (!event || lv_event_get_target(event) == travel_target_dropdown) {
        build_travel_voice_options(target->code);
    }
    update_travel_tiles();
}

static void travel_voice_changed(lv_event_t *event)
{
    (void)event;
    const translation_language_t *target = translation_language_at(
        lv_dropdown_get_selected(travel_target_dropdown));
    const translation_voice_t *voice = target ? translation_voice_for_language(
        target->code, lv_dropdown_get_selected(travel_voice_dropdown)) : NULL;
    session_set_voice(voice ? voice->id : NULL);
}

static void begin_travel(lv_event_t *event)
{
    (void)event;
    size_t source_index = lv_dropdown_get_selected(travel_source_dropdown);
    size_t target_index = lv_dropdown_get_selected(travel_target_dropdown);
    if (source_index == target_index) {
        lv_label_set_text(travel_setup_status, "Choose two different languages");
        return;
    }
    session_set_languages(source_index, target_index);
    lv_dropdown_set_selected(source_language_dropdown, source_index);
    lv_dropdown_set_selected(target_language_dropdown, target_index);
    const translation_language_t *target = translation_language_at(target_index);
    const translation_voice_t *voice = target ? translation_voice_for_language(
        target->code, lv_dropdown_get_selected(travel_voice_dropdown)) : NULL;
    session_set_voice(voice ? voice->id : NULL);
    lv_obj_add_flag(travel_setup_page, LV_OBJ_FLAG_HIDDEN);
    subtitles_clear();
    session_set_travel_turn(SESSION_TRAVEL_NONE);
    session_request(true);
}

static void back_to_scenes(lv_event_t *event)
{
    (void)event;
    lv_obj_add_flag(travel_setup_page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(scene_page, LV_OBJ_FLAG_HIDDEN);
}

static void travel_tile_clicked(lv_event_t *event)
{
    session_travel_turn_t turn = (session_travel_turn_t)(uintptr_t)lv_event_get_user_data(event);
    if (session_get_travel_turn() == turn) {
        session_set_travel_turn(SESSION_TRAVEL_NONE);
    } else {
        session_set_travel_turn(turn);
        if (!session_requested()) {
            subtitles_clear();
            session_request(true);
        }
    }
    update_travel_tiles();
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
    app_snapshot_t state;
    app_get_snapshot(&state);
    if (session_requested() ||
        (state.phase != APP_IDLE && state.phase != APP_ERROR)) {
        return;
    }
    session_mode_t mode = (session_mode_t)(uintptr_t)lv_event_get_user_data(event);
    return_to_scenes_pending = false;
    session_set_mode(mode);
    lv_obj_add_flag(scene_page, LV_OBJ_FLAG_HIDDEN);
    if (mode == SESSION_MODE_PORTABLE) {
        lv_label_set_text(status_label, "Travel mode / Speak into Mosaico Mic");
        lv_label_set_text(meter_label, "ONBOARD MICROPHONE");
        lv_dropdown_set_selected(travel_source_dropdown,
                                 lv_dropdown_get_selected(source_language_dropdown));
        lv_dropdown_set_selected(travel_target_dropdown,
                                 lv_dropdown_get_selected(target_language_dropdown));
        travel_languages_changed(NULL);
        lv_obj_remove_flag(travel_setup_page, LV_OBJ_FLAG_HIDDEN);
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
        lv_obj_add_flag(wifi_page, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(password_page, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(travel_setup_page, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(scene_page, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_add_flag(wifi_page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(password_page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(scene_page, LV_OBJ_FLAG_HIDDEN);
}

static void continue_to_scenes(lv_event_t *event)
{
    (void)event;
    if (!wifi_return_to_travel && !network_is_connected()) {
        lv_label_set_text(wifi_status_label, "Connect to Wi-Fi before continuing");
        return;
    }
    lv_obj_add_flag(wifi_page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(password_page, LV_OBJ_FLAG_HIDDEN);
    if (!wifi_return_to_travel) {
        lv_obj_remove_flag(scene_page, LV_OBJ_FLAG_HIDDEN);
    }
    wifi_return_to_travel = false;
}

static void open_wifi(lv_event_t *event)
{
    (void)event;
    wifi_return_to_travel = session_get_mode() == SESSION_MODE_PORTABLE &&
                            session_requested();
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
    bool session_busy = session_requested() ||
                        (state.phase != APP_IDLE && state.phase != APP_ERROR);
    if (session_busy) {
        lv_obj_add_state(usb_mode_button, LV_STATE_DISABLED);
        lv_obj_add_state(portable_mode_button, LV_STATE_DISABLED);
        lv_label_set_text(scene_status_label, "Stopping translation channels...");
    } else {
        lv_obj_remove_state(usb_mode_button, LV_STATE_DISABLED);
        lv_obj_remove_state(portable_mode_button, LV_STATE_DISABLED);
        lv_label_set_text(scene_status_label, "Select a mode");
    }
    if (state.phase == APP_IDLE && session_get_mode() == SESSION_MODE_PORTABLE) {
        lv_label_set_text(status_label, "Travel mode / Speak into Mosaico Mic");
    } else if (state.phase == APP_IDLE) {
        lv_label_set_text(status_label, "PC mode / Select mosaico-mic on your computer");
    } else {
        lv_label_set_text(status_label, state.message);
    }
    bool portable = session_get_mode() == SESSION_MODE_PORTABLE;
    lv_label_set_text_fmt(connections, "Wi-Fi %s",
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
    if (portable) {
        lv_obj_add_flag(status_label, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(meter_label, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(meter, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(action, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(travel_volume_panel, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(travel_header, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(volume_label, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(volume_slider, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(travel_source_tile, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(travel_target_tile, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(travel_status_label, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(travel_output_label, LV_OBJ_FLAG_HIDDEN);
        update_travel_tiles();
        unsigned level = session_get_travel_turn() == SESSION_TRAVEL_NONE ? 0 :
                         media_get_portable_input_level();
        lv_bar_set_value(travel_source_meter,
                         session_get_travel_turn() == SESSION_TRAVEL_SOURCE_LANGUAGE ? level : 0,
                         LV_ANIM_OFF);
        lv_bar_set_value(travel_target_meter,
                         session_get_travel_turn() == SESSION_TRAVEL_TARGET_LANGUAGE ? level : 0,
                         LV_ANIM_OFF);
    } else {
        lv_obj_add_flag(travel_volume_panel, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(travel_header, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(status_label, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(meter_label, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(meter, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(action, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(volume_label, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(volume_slider, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(travel_source_tile, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(travel_target_tile, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(travel_status_label, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(travel_output_label, LV_OBJ_FLAG_HIDDEN);
    }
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
}

esp_err_t ui_init(void)
{
    if (!bsp_display_start() || !bsp_display_lock(-1)) {
        return ESP_FAIL;
    }
    lv_obj_t *screen = lv_screen_active();
    lv_obj_set_style_bg_color(screen, lv_color_hex(0xF5F7F8), 0);
    lv_obj_set_style_pad_all(screen, 0, 0);
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *title = label(screen, "MOSAICO  /  V4", 96, 44, &lv_font_montserrat_20, 0x173B3A);
    lv_obj_set_width(title, 288);
    lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
    build_language_options();
    label(screen, "SOURCE", 48, 102, LV_FONT_DEFAULT, 0x536359);
    label(screen, "TARGET", 252, 102, LV_FONT_DEFAULT, 0x536359);
    source_language_dropdown = lv_dropdown_create(screen);
    target_language_dropdown = lv_dropdown_create(screen);
    lv_dropdown_set_options(source_language_dropdown, language_options);
    lv_dropdown_set_options(target_language_dropdown, language_options);
    lv_obj_set_pos(source_language_dropdown, 44, 120);
    lv_obj_set_pos(target_language_dropdown, 244, 120);
    lv_obj_set_size(source_language_dropdown, 192, 42);
    lv_obj_set_size(target_language_dropdown, 192, 42);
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
    label(screen, "VOICE", 48, 178, LV_FONT_DEFAULT, 0x536359);
    voice_dropdown = lv_dropdown_create(screen);
    lv_obj_set_pos(voice_dropdown, 150, 174);
    lv_obj_set_size(voice_dropdown, 282, 40);
    lv_obj_set_style_text_font(voice_dropdown, LV_FONT_DEFAULT, LV_PART_MAIN);
    lv_obj_set_style_text_font(lv_dropdown_get_list(voice_dropdown),
                               LV_FONT_DEFAULT, LV_PART_MAIN);
    lv_obj_add_event_cb(voice_dropdown, voice_changed, LV_EVENT_VALUE_CHANGED, NULL);
    connections = label(screen, "Wi-Fi offline", 48, 224, LV_FONT_DEFAULT, 0x536359);
    lv_obj_set_width(connections, 384);
    lv_obj_set_style_text_align(connections, LV_TEXT_ALIGN_CENTER, 0);
    status_label = label(screen, "Select an audio direction to begin", 48, 253,
                         &lv_font_montserrat_20, 0x536359);
    lv_obj_set_width(status_label, 384);
    lv_obj_set_style_text_align(status_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(status_label, LV_LABEL_LONG_MODE_WRAP);
    meter_label = label(screen, "WAITING FOR AUDIO", 48, 296, LV_FONT_DEFAULT, 0x18847E);
    lv_obj_set_width(meter_label, 384);
    lv_obj_set_style_text_align(meter_label, LV_TEXT_ALIGN_CENTER, 0);
    meter = lv_bar_create(screen);
    lv_obj_set_pos(meter, 72, 318);
    lv_obj_set_size(meter, 336, 8);
    lv_obj_set_style_bg_color(meter, lv_color_hex(0xDDE5E7), LV_PART_MAIN);
    lv_obj_set_style_bg_color(meter, lv_color_hex(0x18847E), LV_PART_INDICATOR);
    travel_source_tile = button(screen, "", 0, 56, 240, 362, 0x198A60);
    lv_obj_set_style_radius(travel_source_tile, 0, 0);
    lv_obj_set_style_border_width(travel_source_tile, 0, 0);
    lv_obj_set_style_pad_all(travel_source_tile, 0, 0);
    lv_obj_set_style_bg_color(travel_source_tile, lv_color_hex(0x198A60), LV_STATE_PRESSED);
    travel_source_abbreviation = lv_obj_get_child(travel_source_tile, 0);
    lv_obj_set_style_text_font(travel_source_abbreviation, &lv_font_montserrat_40, 0);
    lv_obj_set_style_text_color(travel_source_abbreviation, lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(travel_source_abbreviation, LV_ALIGN_TOP_MID, 0, 32);
    travel_source_flow = label(travel_source_tile, "cn  >  en", 0, 90,
                               &lv_font_montserrat_20, 0xE0F3E8);
    lv_obj_set_width(travel_source_flow, 240);
    lv_obj_set_style_text_align(travel_source_flow, LV_TEXT_ALIGN_CENTER, 0);
    travel_source_speaker_icon = lv_label_create(travel_source_tile);
    lv_label_set_text(travel_source_speaker_icon, LV_SYMBOL_VOLUME_MAX);
    lv_obj_set_style_text_font(travel_source_speaker_icon, &lv_font_montserrat_40, 0);
    lv_obj_set_style_text_color(travel_source_speaker_icon, lv_color_hex(0xFFFFFF), 0);
    lv_obj_center(travel_source_speaker_icon);
    lv_obj_add_flag(travel_source_speaker_icon, LV_OBJ_FLAG_HIDDEN);
    travel_source_state = label(travel_source_tile, "TAP TO SPEAK", 0, 300,
                                LV_FONT_DEFAULT, 0xFFFFFF);
    lv_obj_set_width(travel_source_state, 240);
    lv_obj_set_style_text_align(travel_source_state, LV_TEXT_ALIGN_CENTER, 0);
    travel_source_meter = lv_bar_create(travel_source_tile);
    lv_obj_set_pos(travel_source_meter, 60, 338);
    lv_obj_set_size(travel_source_meter, 120, 8);
    lv_bar_set_range(travel_source_meter, 0, 100);
    lv_obj_set_style_bg_color(travel_source_meter, lv_color_hex(0x34795F), LV_PART_MAIN);
    lv_obj_set_style_bg_color(travel_source_meter, lv_color_hex(0xFFFFFF), LV_PART_INDICATOR);
    lv_obj_add_event_cb(travel_source_tile, travel_tile_clicked, LV_EVENT_CLICKED,
                        (void *)(uintptr_t)SESSION_TRAVEL_SOURCE_LANGUAGE);
    travel_target_tile = button(screen, "", 240, 56, 240, 362, 0xD34F52);
    lv_obj_set_style_radius(travel_target_tile, 0, 0);
    lv_obj_set_style_border_width(travel_target_tile, 0, 0);
    lv_obj_set_style_pad_all(travel_target_tile, 0, 0);
    lv_obj_set_style_bg_color(travel_target_tile, lv_color_hex(0xD34F52), LV_STATE_PRESSED);
    travel_target_abbreviation = lv_obj_get_child(travel_target_tile, 0);
    lv_obj_set_style_text_font(travel_target_abbreviation, &lv_font_montserrat_40, 0);
    lv_obj_set_style_text_color(travel_target_abbreviation, lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(travel_target_abbreviation, LV_ALIGN_TOP_MID, 0, 32);
    travel_target_flow = label(travel_target_tile, "en  >  cn", 0, 90,
                               &lv_font_montserrat_20, 0xFCE6E5);
    lv_obj_set_width(travel_target_flow, 240);
    lv_obj_set_style_text_align(travel_target_flow, LV_TEXT_ALIGN_CENTER, 0);
    travel_target_speaker_icon = lv_label_create(travel_target_tile);
    lv_label_set_text(travel_target_speaker_icon, LV_SYMBOL_VOLUME_MAX);
    lv_obj_set_style_text_font(travel_target_speaker_icon, &lv_font_montserrat_40, 0);
    lv_obj_set_style_text_color(travel_target_speaker_icon, lv_color_hex(0xFFFFFF), 0);
    lv_obj_center(travel_target_speaker_icon);
    lv_obj_add_flag(travel_target_speaker_icon, LV_OBJ_FLAG_HIDDEN);
    travel_target_state = label(travel_target_tile, "TAP TO SPEAK", 0, 300,
                                LV_FONT_DEFAULT, 0xFFFFFF);
    lv_obj_set_width(travel_target_state, 240);
    lv_obj_set_style_text_align(travel_target_state, LV_TEXT_ALIGN_CENTER, 0);
    travel_target_meter = lv_bar_create(travel_target_tile);
    lv_obj_set_pos(travel_target_meter, 60, 338);
    lv_obj_set_size(travel_target_meter, 120, 8);
    lv_bar_set_range(travel_target_meter, 0, 100);
    lv_obj_set_style_bg_color(travel_target_meter, lv_color_hex(0xA43D43), LV_PART_MAIN);
    lv_obj_set_style_bg_color(travel_target_meter, lv_color_hex(0xFFFFFF), LV_PART_INDICATOR);
    lv_obj_add_event_cb(travel_target_tile, travel_tile_clicked, LV_EVENT_CLICKED,
                        (void *)(uintptr_t)SESSION_TRAVEL_TARGET_LANGUAGE);
    travel_status_label = label(screen, "Tap a language to start speaking", 48, 330,
                                LV_FONT_DEFAULT, 0x536359);
    lv_obj_set_width(travel_status_label, 384);
    lv_obj_set_style_text_align(travel_status_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_add_flag(travel_status_label, LV_OBJ_FLAG_HIDDEN);
    travel_output_label = label(screen, "EN TRANSLATION", 72, 354,
                                LV_FONT_DEFAULT, 0x18847E);
    lv_obj_set_width(travel_output_label, 336);
    lv_obj_set_style_text_align(travel_output_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_add_flag(travel_output_label, LV_OBJ_FLAG_HIDDEN);
    action = lv_button_create(screen);
    lv_obj_set_pos(action, 70, 374);
    lv_obj_set_size(action, 340, 52);
    lv_obj_set_style_bg_color(action, lv_color_hex(0x18847E), 0);
    lv_obj_set_style_radius(action, 8, 0);
    lv_obj_set_style_shadow_width(action, 0, 0);
    action_label = lv_label_create(action);
    lv_obj_set_style_text_font(action_label, &lv_font_montserrat_20, 0);
    lv_label_set_text(action_label, "Start translation");
    lv_obj_center(action_label);
    lv_obj_add_event_cb(action, start_stop, LV_EVENT_CLICKED, NULL);
    travel_volume_panel = lv_obj_create(screen);
    lv_obj_set_pos(travel_volume_panel, 0, 418);
    lv_obj_set_size(travel_volume_panel, 480, 62);
    lv_obj_set_style_bg_color(travel_volume_panel, lv_color_hex(0x173B3A), 0);
    lv_obj_set_style_bg_opa(travel_volume_panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(travel_volume_panel, 0, 0);
    lv_obj_set_style_radius(travel_volume_panel, 0, 0);
    lv_obj_set_style_pad_all(travel_volume_panel, 0, 0);
    lv_obj_remove_flag(travel_volume_panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(travel_volume_panel, LV_OBJ_FLAG_HIDDEN);
    volume_label = label(screen, "", 24, 420, LV_FONT_DEFAULT, 0xFFFFFF);
    lv_obj_set_width(volume_label, 432);
    lv_obj_set_style_text_align(volume_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text_fmt(volume_label, "Speaker volume  %u%%", media_get_volume());
    volume_slider = lv_slider_create(screen);
    lv_obj_set_pos(volume_slider, 72, 454);
    lv_obj_set_size(volume_slider, 336, 8);
    lv_slider_set_range(volume_slider, 0, 100);
    lv_slider_set_value(volume_slider, media_get_volume(), LV_ANIM_OFF);
    lv_obj_set_style_bg_color(volume_slider, lv_color_hex(0xDDE5E7), LV_PART_MAIN);
    lv_obj_set_style_bg_color(volume_slider, lv_color_hex(0x18847E), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(volume_slider, lv_color_hex(0xC85B3A), LV_PART_KNOB);
    lv_obj_add_event_cb(volume_slider, volume_changed, LV_EVENT_VALUE_CHANGED, NULL);
    update_language_mode();
    travel_header = lv_obj_create(screen);
    lv_obj_set_pos(travel_header, 0, 0);
    lv_obj_set_size(travel_header, 480, 56);
    lv_obj_set_style_bg_color(travel_header, lv_color_hex(0x173B3A), 0);
    lv_obj_set_style_border_width(travel_header, 0, 0);
    lv_obj_set_style_radius(travel_header, 0, 0);
    lv_obj_set_style_pad_all(travel_header, 0, 0);
    lv_obj_remove_flag(travel_header, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *wifi_shortcut = button(travel_header, "Wi-Fi", 12, 10, 88, 36, 0x19685B);
    lv_obj_add_event_cb(wifi_shortcut, open_wifi, LV_EVENT_CLICKED, NULL);
    lv_obj_t *modes_shortcut = button(travel_header, "Return", 380, 10, 88, 36, 0x713A3D);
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
    usb_mode_button = button(scene_page, "PC audio device", 24, 106, 432, 86, 0x19685B);
    lv_obj_add_event_cb(usb_mode_button, choose_scene, LV_EVENT_CLICKED,
                        (void *)(uintptr_t)SESSION_MODE_USB);
    label(scene_page, "USB speaker in, translated mic audio out", 38, 201,
          LV_FONT_DEFAULT, 0x536359);
    portable_mode_button = button(scene_page, "Travel mode", 24, 262, 432, 86, 0xA34B32);
    lv_obj_add_event_cb(portable_mode_button, choose_scene, LV_EVENT_CLICKED,
                        (void *)(uintptr_t)SESSION_MODE_PORTABLE);
    label(scene_page, "Speak into Mosaico Mic; hear and read both translations", 38, 357,
          LV_FONT_DEFAULT, 0x536359);
    scene_status_label = label(scene_page, "Select a mode", 24, 418,
                               LV_FONT_DEFAULT, 0x536359);
    lv_obj_set_width(scene_status_label, 432);
    lv_obj_set_style_text_align(scene_status_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_add_flag(scene_page, LV_OBJ_FLAG_HIDDEN);

    travel_setup_page = lv_obj_create(screen);
    lv_obj_set_size(travel_setup_page, 480, 480);
    lv_obj_set_pos(travel_setup_page, 0, 0);
    lv_obj_set_style_bg_color(travel_setup_page, lv_color_hex(0xF3EEDD), 0);
    lv_obj_set_style_border_width(travel_setup_page, 0, 0);
    lv_obj_set_style_radius(travel_setup_page, 0, 0);
    lv_obj_set_style_pad_all(travel_setup_page, 0, 0);
    lv_obj_remove_flag(travel_setup_page, LV_OBJ_FLAG_SCROLLABLE);
    label(travel_setup_page, "Travel setup", 24, 22,
          &lv_font_montserrat_28, 0x203832);
    lv_obj_t *travel_back = button(travel_setup_page, "Back", 374, 18, 82, 42, 0x536359);
    lv_obj_add_event_cb(travel_back, back_to_scenes, LV_EVENT_CLICKED, NULL);
    label(travel_setup_page, "SOURCE LANGUAGE", 24, 102, LV_FONT_DEFAULT, 0x536359);
    label(travel_setup_page, "TARGET LANGUAGE", 248, 102, LV_FONT_DEFAULT, 0x536359);
    travel_source_dropdown = lv_dropdown_create(travel_setup_page);
    travel_target_dropdown = lv_dropdown_create(travel_setup_page);
    lv_dropdown_set_options(travel_source_dropdown, language_options);
    lv_dropdown_set_options(travel_target_dropdown, language_options);
    lv_obj_set_pos(travel_source_dropdown, 24, 124);
    lv_obj_set_pos(travel_target_dropdown, 248, 124);
    lv_obj_set_size(travel_source_dropdown, 208, 44);
    lv_obj_set_size(travel_target_dropdown, 208, 44);
    lv_obj_set_style_text_font(travel_source_dropdown, LV_FONT_DEFAULT, LV_PART_MAIN);
    lv_obj_set_style_text_font(travel_target_dropdown, LV_FONT_DEFAULT, LV_PART_MAIN);
    lv_obj_set_style_text_font(lv_dropdown_get_list(travel_source_dropdown),
                               LV_FONT_DEFAULT, LV_PART_MAIN);
    lv_obj_set_style_text_font(lv_dropdown_get_list(travel_target_dropdown),
                               LV_FONT_DEFAULT, LV_PART_MAIN);
    lv_dropdown_set_selected(travel_source_dropdown, source_index);
    lv_dropdown_set_selected(travel_target_dropdown, target_index);
    lv_obj_add_event_cb(travel_source_dropdown, travel_languages_changed,
                        LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(travel_target_dropdown, travel_languages_changed,
                        LV_EVENT_VALUE_CHANGED, NULL);
    label(travel_setup_page, "MINIMAX VOICE", 24, 198, LV_FONT_DEFAULT, 0x536359);
    travel_voice_dropdown = lv_dropdown_create(travel_setup_page);
    lv_obj_set_pos(travel_voice_dropdown, 24, 220);
    lv_obj_set_size(travel_voice_dropdown, 432, 44);
    lv_obj_set_style_text_font(travel_voice_dropdown, LV_FONT_DEFAULT, LV_PART_MAIN);
    lv_obj_set_style_text_font(lv_dropdown_get_list(travel_voice_dropdown),
                               LV_FONT_DEFAULT, LV_PART_MAIN);
    lv_obj_add_event_cb(travel_voice_dropdown, travel_voice_changed,
                        LV_EVENT_VALUE_CHANGED, NULL);
    travel_setup_status = label(travel_setup_page,
                                "Both translation channels will start automatically",
                                24, 290, LV_FONT_DEFAULT, 0x536359);
    lv_obj_set_width(travel_setup_status, 432);
    lv_obj_set_style_text_align(travel_setup_status, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(travel_setup_status, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_t *travel_start = button(travel_setup_page, "Start travel mode",
                                    24, 366, 432, 62, 0x19685B);
    lv_obj_add_event_cb(travel_start, begin_travel, LV_EVENT_CLICKED, NULL);
    lv_obj_add_flag(travel_setup_page, LV_OBJ_FLAG_HIDDEN);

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

