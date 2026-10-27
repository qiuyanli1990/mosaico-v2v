#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_webrtc.h"

#define MEDIA_DEFAULT_SPEAKER_VOLUME 70U

esp_err_t media_init(void);
esp_err_t media_session_open(esp_webrtc_media_provider_t *provider);
void media_session_close(void);
void media_set_enabled(bool enabled);
void media_set_volume(unsigned volume);
unsigned media_get_volume(void);
uint32_t media_rendered_frames(void);
bool media_is_speaking(void);

