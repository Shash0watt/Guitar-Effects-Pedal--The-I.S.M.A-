#include "fx_gate.h"

#define GATE_OPEN_MS        1.0f
#define GATE_HOLD_MS        30.0f   /* stay open briefly before releasing to prevent chatter */
#define GATE_HYSTERESIS     0.5f    /* closes 6 dB below the threshold */
#define FOLLOWER_RISE_MS    0.5f
#define FOLLOWER_FALL_MS    20.0f
#define SIDECHAIN_HPF_HZ    180.0f  /* detector ignores 60/120 Hz hum; audio stays full-range */

/* A glide that gets ~63% of the way in `ms`. */
static float coefficient_for_ms(float ms, float sample_rate)
{
    return 1.0f - expf(-1000.0f / (ms * sample_rate));
}

void fx_gate_init(fx_gate_t *state, float sample_rate)
{
    state->sample_rate = sample_rate;
    state->sidechain_lp = 0.0f;
    state->sidechain_coeff = fx_one_pole_coefficient(SIDECHAIN_HPF_HZ, sample_rate);
    state->level = 0.0f;
    state->gain = 0.0f;
    state->is_open = 0;
    state->open_coefficient = coefficient_for_ms(GATE_OPEN_MS, sample_rate);
    state->level_rise = coefficient_for_ms(FOLLOWER_RISE_MS, sample_rate);
    state->level_fall = coefficient_for_ms(FOLLOWER_FALL_MS, sample_rate);
    state->hold_samples = (uint16_t)(GATE_HOLD_MS * 0.001f * sample_rate);
    state->hold_samples_left = 0;
    fx_gate_set_threshold(state, -55.0f);
    fx_gate_set_release(state, 120.0f);
}

void fx_gate_set_threshold(fx_gate_t *state, float threshold_db)
{
    float threshold = fx_db_to_gain(threshold_db);
    state->open_threshold = threshold;
    state->close_threshold = threshold * GATE_HYSTERESIS;
}

/* Closing over `release_ms`: about 5 time constants to silence. */
void fx_gate_set_release(fx_gate_t *state, float release_ms)
{
    state->close_coefficient = coefficient_for_ms(release_ms / 5.0f, state->sample_rate);
}

__attribute__((optimize("O2")))
void fx_gate_process(fx_gate_t *state, const float *input, float *output, uint32_t num_samples)
{
    for (uint32_t index = 0; index < num_samples; index++) {
        float x = input[index];
        state->sidechain_lp += state->sidechain_coeff * (x - state->sidechain_lp);
        float magnitude = fabsf(x - state->sidechain_lp);
        float rate = (magnitude > state->level) ? state->level_rise : state->level_fall;
        state->level += rate * (magnitude - state->level);

        if (state->level > state->open_threshold) {
            state->is_open = 1;
            state->hold_samples_left = state->hold_samples;
        } else if (state->level < state->close_threshold) {
            if (state->hold_samples_left > 0) state->hold_samples_left--;
            else                              state->is_open = 0;
        }

        if (state->is_open) state->gain += state->open_coefficient * (1.0f - state->gain);
        else                state->gain -= state->close_coefficient * state->gain;
        output[index] = x * state->gain;
    }
}
