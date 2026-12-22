#pragma once

#include <stdbool.h>
#include "media.h"

esp_err_t cloud_3a_rtsa_start(media_source_t source, const char *channel, const char *device_uid);
void cloud_3a_rtsa_stop(void);
bool cloud_3a_rtsa_connected(media_source_t source);
bool cloud_3a_rtsa_failed(media_source_t source);
void cloud_3a_rtsa_query(media_source_t source);
