#pragma once

#include <stdbool.h>
#include "esp_err.h"

esp_err_t meeting_rtsa_start(const char *channel, const char *device_uid);
void meeting_rtsa_stop(void);
bool meeting_rtsa_connected(void);
bool meeting_rtsa_failed(void);
void meeting_rtsa_query(void);
