#include <stdarg.h>
#include <stdio.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "tusb.h"

static vprintf_like_t previous_vprintf;
static portMUX_TYPE log_lock = portMUX_INITIALIZER_UNLOCKED;

static int usb_log_vprintf(const char *format, va_list args)
{
    int result = 0;
    va_list uart_args;
    va_list usb_args;

    // Keep UART output for recovery/debug adapters, and mirror the same line to CDC.
    va_copy(uart_args, args);
    if (previous_vprintf) {
        result = previous_vprintf(format, uart_args);
    }
    va_end(uart_args);

    // Some serial monitors do not assert DTR consistently. The CDC endpoint is
    // still usable once the device is enumerated, so do not gate logs on DTR.
    if (!tud_cdc_n_ready(0)) {
        return result;
    }

    char line[768];
    va_copy(usb_args, args);
    int length = vsnprintf(line, sizeof(line), format, usb_args);
    va_end(usb_args);
    if (length <= 0) {
        return result;
    }
    if ((size_t)length >= sizeof(line)) {
        length = sizeof(line) - 1;
    }

    portENTER_CRITICAL(&log_lock);
    uint32_t available = tud_cdc_n_write_available(0);
    if (available > 0) {
        uint32_t count = (uint32_t)length < available ? (uint32_t)length : available;
        tud_cdc_n_write(0, line, count);
        tud_cdc_n_write_flush(0);
    }
    portEXIT_CRITICAL(&log_lock);
    return result;
}

void usb_console_init(void)
{
    previous_vprintf = esp_log_set_vprintf(usb_log_vprintf);
    ESP_LOGI("USB_CONSOLE", "CDC runtime log channel ready");
}
