#include "fx_delay.h"

#include <string.h>

#define STORE_SCALE      16384.0f   /* +-2 fits in 16 bits: room for loud repeats */
#define ANTI_ALIAS_HZ    9500.0f
#define MOD_RATE_HZ      0.7f
#define MOD_MAX_MS       2.0f
#define TIME_GLIDE_HZ    3.0f       /* slower than a knob: a smooth pitch bend */

void fx_delay_init(fx_delay_t *state, float sample_rate, int16_t *buffer, uint32_t length)
{
    memset(state, 0, sizeof(*state));
    state->sample_rate = sample_rate;
    state->buffer = buffer;
    state->length = length;
    if (buffer) memset(buffer, 0, length * sizeof(int16_t));
    fx_biquad_low_pass(&state->anti_alias, sample_rate, ANTI_ALIAS_HZ, 0.7071f);
    state->mod_step = MOD_RATE_HZ / sample_rate;
    fx_smoothed_init(&state->time, sample_rate, 1.0f);
    state->time.coefficient = fx_one_pole_coefficient(TIME_GLIDE_HZ, sample_rate);
    fx_smoothed_init(&state->feedback, sample_rate, 0.0f);
    fx_smoothed_init(&state->mix, sample_rate, 0.0f);
    fx_smoothed_init(&state->tone, sample_rate, 0.5f);
    fx_smoothed_init(&state->mod_depth, sample_rate, 0.0f);
}

/* Leaves room for the interpolation and the wobble. */
static float longest_delay(const fx_delay_t *state)
{
    float samples = (float)state->length - 4.0f - MOD_MAX_MS * 0.001f * state->sample_rate / 2.0f;
    return samples > 1.0f ? samples : 1.0f;
}

float fx_delay_max_ms(const fx_delay_t *state)
{
    if (!state->buffer) return 0.0f;
    return longest_delay(state) * 2000.0f / state->sample_rate;
}

/* The first time is set straight away, so a new delay doesn't sweep in. */
void fx_delay_set_time(fx_delay_t *state, float time_ms)
{
    float samples = fx_clamp(time_ms * 0.001f * state->sample_rate / 2.0f, 1.0f, longest_delay(state));
    state->time.target = samples;
    if (!state->time_is_set) fx_smoothed_skip_to_target(&state->time);
    state->time_is_set = true;
}

void fx_delay_set_feedback(fx_delay_t *state, float feedback_percent)
{
    state->feedback.target = fx_clamp(feedback_percent / 100.0f, 0.0f, 0.95f);
}

void fx_delay_set_mix(fx_delay_t *state, float mix_percent)
{
    state->mix.target = fx_clamp(mix_percent / 100.0f, 0.0f, 1.0f);
}

void fx_delay_set_tone(fx_delay_t *state, float tone)
{
    float cutoff_hz = fx_knob_to_hz(tone / 10.0f, 1200.0f, 9000.0f);
    state->tone.target = fx_one_pole_coefficient(cutoff_hz, state->sample_rate);
}

void fx_delay_set_mod(fx_delay_t *state, float mod_percent)
{
    float max_samples = MOD_MAX_MS * 0.001f * state->sample_rate / 2.0f;
    state->mod_depth.target = fx_clamp(mod_percent / 100.0f, 0.0f, 1.0f) * max_samples;
}

/* Reads `delay` half-rate samples back from the write position, which sits
 * half a sample further on during the second sample of each pair. */
static inline __attribute__((always_inline)) float read_echo(const fx_delay_t *state, float delay)
{
    float position = (float)state->write_index + 0.5f * (float)state->half - delay;
    if (position < 0.0f) position += (float)state->length;
    uint32_t index = (uint32_t)position;
    if (index >= state->length) index -= state->length;
    float fraction = position - (float)index;
    uint32_t next = (index + 1U == state->length) ? 0U : index + 1U;
    float a = (float)state->buffer[index], b = (float)state->buffer[next];
    return (a + fraction * (b - a)) / STORE_SCALE;
}

__attribute__((optimize("O2")))
void fx_delay_process(fx_delay_t *state, const float *input, float *output, uint32_t num_samples)
{
    for (uint32_t index = 0; index < num_samples; index++) {
        float x = input[index];
        float time = fx_smoothed_next(&state->time);
        float feedback = fx_smoothed_next(&state->feedback);
        float mix = fx_smoothed_next(&state->mix);
        float tone = fx_smoothed_next(&state->tone);
        float mod = fx_smoothed_next(&state->mod_depth);
        if (!state->buffer) { output[index] = x; continue; }

        float wobble = mod * (0.5f + 0.5f * fx_fast_sine(fx_phase_advance(&state->mod_phase, state->mod_step)));
        float echo = read_echo(state, time + wobble);
        state->tone_state += tone * (echo - state->tone_state);
        echo = state->tone_state;

        /* Every sample goes through the anti-alias filter; every other one is stored. */
        float stored = fx_biquad_process(&state->anti_alias, &state->anti_alias_state, x + feedback * echo);
        if (state->half) {
            float scaled = fx_clamp(stored, -1.99f, 1.99f) * STORE_SCALE;
            state->buffer[state->write_index] = (int16_t)scaled;
            if (++state->write_index == state->length) state->write_index = 0;
        }
        state->half ^= 1U;

        output[index] = x + mix * echo;
    }
}
