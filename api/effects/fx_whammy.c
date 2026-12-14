#include "fx_whammy.h"

#include <string.h>

/* 1536 samples at 46.875 kHz = 32.8 ms window (~16.4 ms average latency):
 * ~2.7 full cycles of low E (82.4 Hz) for smooth low-octave tracking while
 * staying tight for live playing. */
#define WHAMMY_WINDOW_SAMPLES   1536.0f
#define WHAMMY_GLIDE_HZ         35.0f       /* crisp ~14 ms pitch glide */
#define WHAMMY_UPDATE_EVERY     16U         /* recompute exp2f at ~2.9 kHz */
#define WHAMMY_TONE_MIN_HZ      1500.0f
#define WHAMMY_TONE_MAX_HZ      12000.0f
#define WHAMMY_INT16_SCALE      32767.0f
#define WHAMMY_INV_INT16_SCALE  (1.0f / 32767.0f)

static float semitones_for_position(uint8_t mode, float position)
{
    position = fx_clamp(position, 0.0f, 1.0f);
    switch (mode) {
    case WHAMMY_MODE_UP_1_OCT:   return  12.0f * position;
    case WHAMMY_MODE_UP_2_OCT:   return  24.0f * position;
    case WHAMMY_MODE_DOWN_1_OCT: return -12.0f * position;
    case WHAMMY_MODE_DOWN_2_OCT: return -24.0f * position;
    case WHAMMY_MODE_UP_5TH:     return   7.0f * position;
    case WHAMMY_MODE_DOWN_4TH:   return  -5.0f * position;
    case WHAMMY_MODE_OCT_SWEEP:  return -12.0f + 24.0f * position;
    default:                     return  12.0f * position;
    }
}

/* 4-point Catmull-Rom / cubic Hermite fractional read from power-of-2 int16 buffer. */
static inline __attribute__((always_inline)) float read_cubic(
    const int16_t *buffer, uint32_t mask, uint32_t write_index, float delay_samples)
{
    const uint32_t d_int = (uint32_t)delay_samples;
    const float frac = delay_samples - (float)d_int;

    /* Index of sample at integer delay d_int; reading backward in time so
     * frac interpolates from y0 (delay d_int) toward y1 (delay d_int + 1). */
    const uint32_t idx0 = (write_index - d_int) & mask;
    const float ym1 = (float)buffer[(idx0 + 1U) & mask];
    const float y0  = (float)buffer[idx0];
    const float y1  = (float)buffer[(idx0 - 1U) & mask];
    const float y2  = (float)buffer[(idx0 - 2U) & mask];

    const float c0 = y0;
    const float c1 = 0.5f * (y1 - ym1);
    const float c2 = ym1 - 2.5f * y0 + 2.0f * y1 - 0.5f * y2;
    const float c3 = 0.5f * (y2 - ym1) + 1.5f * (y0 - y1);

    return (((c3 * frac + c2) * frac + c1) * frac + c0) * WHAMMY_INV_INT16_SCALE;
}

void fx_whammy_init(fx_whammy_t *state, float sample_rate, int16_t *buffer, uint32_t length)
{
    memset(state, 0, sizeof(*state));
    state->sample_rate = sample_rate;
    state->mode = WHAMMY_MODE_UP_1_OCT;
    state->manual_position = 1.0f;

    /* Require a power-of-2 buffer of at least 256 samples. */
    if (buffer != NULL && length >= 256U && (length & (length - 1U)) == 0U) {
        state->buffer = buffer;
        state->mask = length - 1U;
        memset(buffer, 0, length * sizeof(int16_t));
        const float max_window = (float)(length - 16U);
        state->window_samples = (WHAMMY_WINDOW_SAMPLES < max_window) ? WHAMMY_WINDOW_SAMPLES : max_window;
    }

    const float glide_coeff = 1.0f - expf(-FX_TWO_PI * WHAMMY_GLIDE_HZ / sample_rate);
    state->semitones.coefficient = glide_coeff;
    state->semitones.target = state->semitones.current = 0.0f;

    fx_smoothed_init(&state->mix, sample_rate, 1.0f);
    fx_whammy_set_tone(state, 7.0f);
}

void fx_whammy_set_mode(fx_whammy_t *state, fx_whammy_mode_t mode)
{
    state->mode = (mode < WHAMMY_MODE_COUNT) ? (uint8_t)mode : (uint8_t)WHAMMY_MODE_UP_1_OCT;
}

void fx_whammy_set_manual_position(fx_whammy_t *state, float pedal_percent)
{
    state->manual_position = fx_clamp(pedal_percent / 100.0f, 0.0f, 1.0f);
}

void fx_whammy_set_position(fx_whammy_t *state, float position)
{
    state->semitones.target = semitones_for_position(state->mode, position);
}

void fx_whammy_set_mix(fx_whammy_t *state, float mix_percent)
{
    state->mix.target = fx_clamp(mix_percent / 100.0f, 0.0f, 1.0f);
}

void fx_whammy_set_tone(fx_whammy_t *state, float tone_0_to_10)
{
    const float knob = fx_clamp(tone_0_to_10 / 10.0f, 0.0f, 1.0f);
    const float hz = fx_knob_to_hz(knob, WHAMMY_TONE_MIN_HZ, WHAMMY_TONE_MAX_HZ);
    state->tone_coeff = fx_one_pole_coefficient(hz, state->sample_rate);
}

__attribute__((optimize("O2")))
void fx_whammy_process(fx_whammy_t *state, const float *input, float *output, uint32_t num_samples)
{
    if (state->buffer == NULL) {
        for (uint32_t index = 0; index < num_samples; index++) { output[index] = input[index]; }
        return;
    }

    int16_t *const buf = state->buffer;
    const uint32_t mask = state->mask;
    const float win = state->window_samples;

    for (uint32_t index = 0; index < num_samples; index++) {
        const float x = input[index];

        /* Advance write head and store clamped 16-bit sample. */
        const uint32_t wr = (state->write_index + 1U) & mask;
        state->write_index = wr;
        buf[wr] = (int16_t)(fx_clamp(x, -1.0f, 1.0f) * WHAMMY_INT16_SCALE);

        const float st = fx_smoothed_next(&state->semitones);
        const float mix = fx_smoothed_next(&state->mix);

        if (state->countdown == 0U) {
            state->countdown = WHAMMY_UPDATE_EVERY;
            const float ratio = exp2f(st * (1.0f / 12.0f));
            state->phase_step = (1.0f - ratio) / win;
        }
        state->countdown--;

        float p1 = state->phase + state->phase_step;
        if (p1 >= 1.0f) { p1 -= 1.0f; }
        else if (p1 < 0.0f) { p1 += 1.0f; }
        state->phase = p1;

        float p2 = p1 + 0.5f;
        if (p2 >= 1.0f) { p2 -= 1.0f; }

        /* Raised-cosine constant-sum window: w1(0)=0, w1(0.5)=1, w1 + w2 == 1. */
        float c = p1 + 0.25f;
        if (c >= 1.0f) { c -= 1.0f; }
        const float w1 = 0.5f - 0.5f * fx_fast_sine(c);
        const float w2 = 1.0f - w1;

        const float d1 = 2.0f + p1 * win;
        const float d2 = 2.0f + p2 * win;
        const float shifted = w1 * read_cubic(buf, mask, wr, d1)
                            + w2 * read_cubic(buf, mask, wr, d2);

        /* Gentle post-shift tone filter to keep +2 OCT smooth and amp-like. */
        state->tone_state += state->tone_coeff * (shifted - state->tone_state);

        /* At 0 semitones (heel down), smoothly blend to zero-latency dry. */
        const float abs_st = fabsf(st);
        const float active = (abs_st < 0.15f) ? (abs_st * (1.0f / 0.15f)) : 1.0f;
        const float wet = x + active * (state->tone_state - x);

        output[index] = x + mix * (wet - x);
    }
}
