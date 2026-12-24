/* Exercise the streaming adapter with partial consumption and Sonic lookahead.
 * The DSP itself is the target's prebuilt library, validated by the IDF build. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tts_speed.h"

typedef struct {
    int16_t cached[4096];
    size_t count;
    float speed, pitch;
} fake_sonic_t;
static bool fail_process, stall_process, fail_pitch;
static unsigned open_handles;

esp_ae_err_t esp_ae_sonic_open(esp_ae_sonic_cfg_t *config, esp_ae_sonic_handle_t *handle)
{
    assert(config->sample_rate == 48000 && config->channel == 1 && config->bits_per_sample == 16);
    *handle = calloc(1, sizeof(fake_sonic_t));
    ++open_handles;
    return ESP_AE_ERR_OK;
}
esp_ae_err_t esp_ae_sonic_set_speed(esp_ae_sonic_handle_t handle, float speed)
{ assert(speed == 1.0f || speed == 1.5f); ((fake_sonic_t *)handle)->speed = speed; return ESP_AE_ERR_OK; }
esp_ae_err_t esp_ae_sonic_set_pitch(esp_ae_sonic_handle_t handle, float pitch)
{
    assert(pitch == 1.0f);
    ((fake_sonic_t *)handle)->pitch = pitch;
    return fail_pitch ? ESP_AE_ERR_INVALID_PARAMETER : ESP_AE_ERR_OK;
}
esp_ae_err_t esp_ae_sonic_process(esp_ae_sonic_handle_t handle, esp_ae_sonic_in_data_t *in,
                                 esp_ae_sonic_out_data_t *out)
{
    fake_sonic_t *sonic = handle;
    assert((sonic->speed == 1.0f || sonic->speed == 1.5f) && sonic->pitch == 1.0f);
    in->consume_num = out->out_num = 0;
    if (fail_process) return ESP_AE_ERR_MEM_LACK;
    if (stall_process) return ESP_AE_ERR_OK;
    /* Cached output can be returned without consuming any new input. */
    if (sonic->count > 80) {
        size_t count = sonic->count - 80;
        if (count > out->needed_num) count = out->needed_num;
        memcpy(out->samples, sonic->cached, count * sizeof(int16_t));
        sonic->count -= count;
        memmove(sonic->cached, sonic->cached + count, sonic->count * sizeof(int16_t));
        out->out_num = count;
    } else if (in->num) {
        in->consume_num = in->num > 17 ? 17 : in->num;
        assert(sonic->count + in->consume_num <= 4096);
        memcpy(sonic->cached + sonic->count, in->samples, in->consume_num * sizeof(int16_t));
        sonic->count += in->consume_num;
    }
    return ESP_AE_ERR_OK;
}
esp_ae_err_t esp_ae_sonic_reset(esp_ae_sonic_handle_t handle)
{ ((fake_sonic_t *)handle)->count = 0; return ESP_AE_ERR_OK; }
void esp_ae_sonic_close(esp_ae_sonic_handle_t handle) { --open_handles; free(handle); }

typedef struct { int16_t data[16000]; size_t count; bool canceled; } output_t;
static bool record(void *context, const int16_t *samples, size_t count)
{
    output_t *output = context;
    if (output->canceled) return false;
    assert(output->count + count <= 16000);
    memcpy(output->data + output->count, samples, count * sizeof(int16_t));
    output->count += count;
    return true;
}

int main(void)
{
    tts_speed_t first = {0}, second = {0};
    output_t a = {0}, b = {0};
    int16_t input[960];
    for (unsigned i = 0; i < 960; ++i) input[i] = i + 1;
    assert(tts_speed_open(&first, record, &a) && tts_speed_open(&second, record, &b));
    /* A paced 20 ms stream must retain every sample, without invoking Sonic
     * or accumulating a shortage caused by permanent accelerated playback. */
    for (unsigned frame = 0; frame < 100; ++frame) {
        assert(tts_speed_update_buffer(&first, TTS_SPEED_LOW_SAMPLES));
        assert(first.rate == 1.0f && !first.transformed);
        a.count = 0;
        assert(tts_speed_write(&first, input, 960, frame * 20000));
        assert(a.count == 960 && memcmp(a.data, input, sizeof(input)) == 0);
        assert(!first.pending);
    }
    a.count = 0;
    assert(tts_speed_update_buffer(&first, TTS_SPEED_HIGH_SAMPLES));
    assert(first.rate == 1.5f);
    assert(tts_speed_update_buffer(&first, TTS_SPEED_LOW_SAMPLES + 1));
    assert(first.rate == 1.5f);
    assert(tts_speed_update_buffer(&second, TTS_SPEED_HIGH_SAMPLES));
    assert(tts_speed_write(&first, input, 960, 1234));
    assert(first.pending && first.last_input_us == 1234 && a.count == 880);
    assert(memcmp(a.data, input, a.count * sizeof(int16_t)) == 0);
    assert(tts_speed_write(&second, input, 40, 2000));
    assert(!b.count && second.pending);
    assert(tts_speed_update_buffer(&second, TTS_SPEED_LOW_SAMPLES));
    assert(second.rate == 1.0f && second.transformed);
    assert(tts_speed_write(&second, input + 40, 40, 2500));
    assert(tts_speed_flush(&first) && !first.pending);
    assert(a.count >= 960 && memcmp(a.data, input, sizeof(input)) == 0);
    size_t before = a.count;
    assert(tts_speed_flush(&first) && a.count == before);
    assert(tts_speed_flush(&second) && b.count >= 80);
    assert(memcmp(b.data, input, 80 * sizeof(int16_t)) == 0);

    /* Reset discards a canceled phrase, including data retained as lookahead. */
    assert(tts_speed_update_buffer(&second, TTS_SPEED_HIGH_SAMPLES));
    assert(tts_speed_write(&second, input, 40, 3000));
    tts_speed_reset(&second);
    before = b.count;
    assert(tts_speed_flush(&second) && b.count == before);
    a.canceled = true;
    assert(tts_speed_update_buffer(&first, TTS_SPEED_HIGH_SAMPLES));
    assert(!tts_speed_write(&first, input, 960, 4000) && !first.pending);
    assert(((fake_sonic_t *)first.sonic)->count == 0);
    a.canceled = false;
    fail_process = true;
    assert(tts_speed_update_buffer(&first, TTS_SPEED_HIGH_SAMPLES));
    assert(!tts_speed_write(&first, input, 960, 5000) && !first.pending);
    fail_process = false;
    stall_process = true;
    assert(tts_speed_update_buffer(&first, TTS_SPEED_HIGH_SAMPLES));
    assert(!tts_speed_write(&first, input, 960, 6000));
    stall_process = false;
    tts_speed_close(&first);
    tts_speed_close(&second);
    tts_speed_close(&second);
    fail_pitch = true;
    assert(!tts_speed_open(&first, record, &a) && !first.sonic);
    assert(open_handles == 0);
    puts("PASS: paced PCM remains continuous at 1x, backlog enables 1.5x, partial consumption, independent streams, tails, cancellation and DSP errors");
}
