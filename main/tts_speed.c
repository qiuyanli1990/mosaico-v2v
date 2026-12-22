#include "tts_speed.h"
#include "board_audio.h"

static bool process(tts_speed_t *speed, const int16_t *samples, size_t count)
{
    int16_t output[240];
    esp_ae_sonic_in_data_t in = {.samples = (void *)samples, .num = count};
    esp_ae_sonic_out_data_t out = {.samples = output, .needed_num = 240};
    for (;;) {
        in.consume_num = out.out_num = 0;
        if (esp_ae_sonic_process(speed->sonic, &in, &out) != ESP_AE_ERR_OK ||
            in.consume_num > in.num || out.out_num > out.needed_num) return false;
        if (out.out_num && !speed->sink(speed->context, output, out.out_num)) return false;
        speed->output_samples += out.out_num;
        in.samples = (int16_t *)in.samples + in.consume_num;
        in.num -= in.consume_num;
        if (!in.consume_num && !out.out_num) return in.num == 0;
        /* Drain cached output even when the last call consumed all input. */
    }
}

bool tts_speed_open(tts_speed_t *speed, tts_speed_sink_t sink, void *context)
{
    esp_ae_sonic_cfg_t config = {
        .sample_rate = BOARD_AUDIO_RATE, .channel = 1, .bits_per_sample = 16,
    };
    *speed = (tts_speed_t){.sink = sink, .context = context, .rate = 1.0f};
    if (esp_ae_sonic_open(&config, &speed->sonic) != ESP_AE_ERR_OK) return false;
    if (esp_ae_sonic_set_speed(speed->sonic, speed->rate) != ESP_AE_ERR_OK ||
        esp_ae_sonic_set_pitch(speed->sonic, 1.0f) != ESP_AE_ERR_OK) {
        tts_speed_close(speed);
        return false;
    }
    return true;
}

bool tts_speed_update_buffer(tts_speed_t *speed, size_t buffered_samples)
{
    float rate = speed->rate;
    if (buffered_samples <= TTS_SPEED_LOW_SAMPLES) rate = 1.0f;
    else if (buffered_samples >= TTS_SPEED_HIGH_SAMPLES) rate = TTS_PLAYBACK_SPEED;
    if (rate == speed->rate) return true;
    if (!speed->sonic || esp_ae_sonic_set_speed(speed->sonic, rate) != ESP_AE_ERR_OK) return false;
    speed->rate = rate;
    ++speed->rate_changes;
    return true;
}

bool tts_speed_write(tts_speed_t *speed, const int16_t *samples, size_t count, int64_t now_us)
{
    if (!speed->sonic || !samples || !count) return false;
    speed->input_samples += count;
    /* Real-time input cannot sustain permanent accelerated consumption. Preserve the
     * original PCM path until a backlog actually requires time compression. */
    if (speed->rate == 1.0f && !speed->transformed) {
        if (!speed->sink(speed->context, samples, count)) return false;
        speed->output_samples += count;
        return true;
    }
    speed->transformed = true;
    speed->pending = true;
    speed->last_input_us = now_us;
    if (process(speed, samples, count)) return true;
    tts_speed_reset(speed);
    return false;
}

bool tts_speed_flush(tts_speed_t *speed)
{
    if (!speed->sonic || !speed->pending) return true;
    /* Sonic has no flush API. Silence releases its pitch-analysis lookahead,
     * including a short final syllable when RTC stops delivering PCM. */
    const int16_t silence[240] = {0};
    bool ok = true;
    for (unsigned i = 0; i < BOARD_AUDIO_RATE / 10 / 240 && ok; ++i)
        ok = process(speed, silence, 240);
    tts_speed_reset(speed);
    return ok;
}

void tts_speed_reset(tts_speed_t *speed)
{
    if (speed->sonic) esp_ae_sonic_reset(speed->sonic);
    speed->pending = false;
    speed->transformed = false;
    speed->last_input_us = 0;
    if (speed->sonic && speed->rate != 1.0f) {
        esp_ae_sonic_set_speed(speed->sonic, 1.0f);
        speed->rate = 1.0f;
        ++speed->rate_changes;
    }
}

void tts_speed_close(tts_speed_t *speed)
{
    if (speed->sonic) esp_ae_sonic_close(speed->sonic);
    speed->sonic = NULL;
    speed->pending = false;
}
