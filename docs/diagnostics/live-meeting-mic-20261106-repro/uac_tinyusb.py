from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
tinyusb = root / 'managed_components/espressif__tinyusb/src'
uac = root / 'managed_components/espressif__usb_device_uac/tusb_uac'
with tempfile.TemporaryDirectory(prefix='mosaico-mic-analysis-') as tmp:
    tmp = Path(tmp)
    config = (root / 'sdkconfig').read_text().splitlines()
    (tmp / 'sdkconfig.h').write_text('\n'.join(
        line for line in config if line.startswith('CONFIG_UAC_') or
        line.startswith('CONFIG_USB_DEVICE_UAC_AS_PART='))
        .replace('CONFIG_', '#define CONFIG_').replace('=y', ' 1').replace('=', ' ') + '\n')
    (tmp / 'esp_timer.h').write_text('#include <stdint.h>\nint64_t esp_timer_get_time(void);\n')
    overlay = tmp / 'audio_device.c'
    subprocess.run(['python3', str(root / 'scripts/prepare_tinyusb_audio.py'),
                    str(tinyusb / 'class/audio/audio_device.c'), str(overlay)], check=True)
    uac_overlay = tmp / 'usb_device_uac.c'
    subprocess.run(['python3', str(root / 'scripts/prepare_uac_audio.py'),
                    str(root / 'managed_components/espressif__usb_device_uac/usb_device_uac.c'),
                    str(uac_overlay)], check=True)
    source = uac_overlay.read_text()
    if 'static void usb_mic_task(' not in source:
        raise SystemExit('Historical rev0109 reproduction requires the old task-fed UAC overlay. '
                         'For rev0110 and later, run python3 scripts/test_host.py; '
                         'the saved rev0109 results remain in results.log.')
    functions = []
    for signature in ['bool tud_audio_tx_done_isr(', 'static void usb_mic_task(']:
        start = source.index(signature)
        end = source.index('\n}', start) + 2
        functions.append(source[start:end])
    (tmp / 'uac_functions.inc').write_text('\n\n'.join(functions))
    base = (root / 'tests/test_usb_audio_driver.c').read_text()
    base = base[:base.index('static void check_mic_short_read(')]
    harness = base + r'''
#include <setjmp.h>
#include <limits.h>
typedef int esp_err_t;
typedef int BaseType_t;
#define ESP_OK 0
#define pdTRUE 1
#define pdFALSE 0
#define portMAX_DELAY UINT32_MAX
#define UAC_ENTER_CRITICAL() ((void)0)
#define UAC_EXIT_CRITICAL() ((void)0)
#define portYIELD_FROM_ISR(wake) ((void)(wake))
typedef struct {
    struct {
        esp_err_t (*input_cb)(uint8_t *, size_t, size_t *, void *);
        void *cb_ctx;
    } user_cfg;
    uint8_t buf1[CFG_TUD_AUDIO_FUNC_1_EP_IN_SW_BUF_SZ];
    uint8_t buf2[CFG_TUD_AUDIO_FUNC_1_EP_IN_SW_BUF_SZ];
    uint8_t *mic_buf_write, *mic_buf_read;
    int mic_data_size;
    uint32_t mic_generation;
    size_t mic_bytes_per_ms;
    bool mic_active;
    void *mic_task_handle;
} uac_device_t;
static uac_device_t device, *s_uac_device = &device;
static jmp_buf yield_task;
static bool task_pending, stall_used;
static int64_t task_due, last_input, max_input_gap, first_empty, stall_time;
static unsigned configured_delay, empty_count, empty_run, maximum_empty_run;
static unsigned recorded_samples, sequence_gaps, failure_bytes, notifications;
static uint16_t next_input, next_output;
static void ulTaskNotifyTake(int clear, unsigned timeout)
{
    assert(clear == pdTRUE && timeout == portMAX_DELAY);
    longjmp(yield_task, 1);
}
static void vTaskDelay(unsigned ticks) { (void)ticks; assert(false); }
static void vTaskNotifyGiveFromISR(void *handle, BaseType_t *wake)
{
    (void)handle;
    *wake = pdTRUE;
    assert(!task_pending);
    task_pending = true;
    task_due = now_us;
    ++notifications;
    if (!stall_used && now_us >= 300000 && configured_delay) {
        stall_used = true;
        stall_time = now_us;
        task_due += configured_delay * 1000;
    }
}
#include "uac_functions.inc"
static esp_err_t input_cb(uint8_t *data, size_t length, size_t *read, void *ctx)
{
    (void)ctx;
    assert(length == 960);
    if (last_input && now_us - last_input > max_input_gap) max_input_gap = now_us - last_input;
    last_input = now_us;
    for (unsigned at = 0; at < length; at += 2) {
        memcpy(data + at, &next_input, 2);
        ++next_input;
    }
    *read = length;
    return ESP_OK;
}
static void run_task(void)
{
    if (task_pending && now_us >= task_due) {
        task_pending = false;
        if (setjmp(yield_task) == 0) usb_mic_task(NULL);
    }
}
static void fixture(unsigned delay)
{
    memset(&device, 0, sizeof(device));
    device.mic_active = true;
    device.mic_bytes_per_ms = 96;
    device.mic_buf_write = device.buf1;
    device.mic_buf_read = device.buf2;
    device.user_cfg.input_cb = input_cb;
    next_input = next_output = 0;
    recorded_samples = sequence_gaps = failure_bytes = notifications = 0;
    empty_count = empty_run = maximum_empty_run = 0;
    last_input = max_input_gap = 0;
    first_empty = stall_time = -1;
    configured_delay = delay;
    stall_used = false;
    now_us = 0;
    task_pending = true;
    task_due = 0;
    open_microphone(TUSB_SPEED_HIGH);
    run_task();
}
static void capture(bool failed)
{
    if (failed) { failure_bytes += mic_size; return; }
    if (!mic_size) {
        if (now_us >= 200000) {
            if (first_empty < 0) first_empty = now_us;
            ++empty_count;
            if (++empty_run > maximum_empty_run) maximum_empty_run = empty_run;
        }
        return;
    }
    empty_run = 0;
    for (unsigned at = 0; at < mic_size; at += 2) {
        uint16_t sample;
        memcpy(&sample, mic_packet + at, 2);
        sequence_gaps += (uint16_t)(sample - next_output);
        next_output = sample + 1;
        ++recorded_samples;
    }
}
static void run_case(unsigned delay, bool inject_failure)
{
    fixture(delay);
    bool injected = false;
    for (unsigned tick = 0; tick < 1200; ++tick) {
        now_us = tick * 1000;
        run_task();
        bool fail = inject_failure && !injected && tick >= 500 && mic_size == 96;
        if (fail) injected = true;
        capture(fail);
        assert(audiod_xfer_isr(0, 0x82, fail ? XFER_RESULT_FAILED : XFER_RESULT_SUCCESS,
                              fail ? 0 : mic_size));
        run_task();
    }
    assert(sequence_gaps == failure_bytes / 2);
    if (!delay) assert(empty_count == 0);
    printf("HS source always available; one producer delay=%u ms; warmup=200 ms, measured=1000 ms: "
           "ZLPs=%u, max consecutive ZLPs=%u, callback_max=%.3f ms, "
           "first ZLP after notification=%.3f ms; injected payload failures=%u, missing samples=%u\n",
           delay, empty_count, maximum_empty_run, max_input_gap / 1000.,
           first_empty < 0 ? -1. : (first_empty - stall_time) / 1000.,
           injected, sequence_gaps);
}
int main(void)
{
    printf("Prepared production UAC task/ISR + real prepared TinyUSB audio/FIFO; FIFO=%u bytes, block=960 bytes\n",
           CFG_TUD_AUDIO_FUNC_1_EP_IN_SW_BUF_SZ);
    const unsigned delays[] = {0, 1, 5, 10, 12, 15, 25, 49};
    for (unsigned i = 0; i < sizeof(delays) / sizeof(delays[0]); ++i) run_case(delays[i], false);
    run_case(0, true);
}
'''
    (tmp / 'diagnose.c').write_text(harness)
    binary = tmp / 'diagnose'
    subprocess.run([
        'cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-g',
        '-fsanitize=address,undefined', '-DCFG_TUSB_CONFIG_FILE="usb_config.h"',
        '-I', str(tmp), '-I', str(root / 'tests'), '-I', str(root / 'main'),
        '-I', str(tinyusb), '-I', str(tinyusb / 'class/audio'), '-I', str(uac),
        str(tmp / 'diagnose.c'), str(overlay), str(root / 'main/usb_descriptors.c'),
        str(root / 'main/usb_uac_trace.c'), str(tinyusb / 'common/tusb_fifo.c'),
        '-o', str(binary),
    ], check=True)
    subprocess.run([str(binary)], check=True)
