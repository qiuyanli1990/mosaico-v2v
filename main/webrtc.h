#pragma once
#include <stdbool.h>
#include "esp_err.h"

esp_err_t translator_webrtc_start(const char *channel);
void translator_webrtc_stop(void);
bool translator_webrtc_connected(void);
bool translator_webrtc_failed(void);
void translator_webrtc_query(void);

