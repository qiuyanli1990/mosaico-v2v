#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

typedef enum {
    SESSION_MODE_USB,
    SESSION_MODE_PORTABLE,
} session_mode_t;

esp_err_t session_init(void);
void session_request(bool start);
bool session_requested(void);
void session_set_languages(size_t source_index, size_t target_index);
void session_set_voice(const char *voice_id);
void session_set_mode(session_mode_t mode);
session_mode_t session_get_mode(void);

