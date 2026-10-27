#pragma once
#include "esp_capture_audio_src_if.h"
#include "esp_codec_dev.h"

/* Selects USB speaker PCM when mounted, otherwise the board microphone. */
void usb_capture_set_microphone(esp_codec_dev_handle_t microphone);
esp_capture_audio_src_if_t *usb_capture_source(void);

