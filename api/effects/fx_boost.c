#include "fx_boost.h"

#define BOOST_SPLIT_HZ 800.0f

void fx_boost_init(fx_boost_t *state, float sample_rate)
{
    /* x1 (0 dB) and flat: no change until the knobs are set */
    fx_smoothed_init(&state->gain, sample_rate, 1.0f);
    fx_smoothed_init(&state->tilt, sample_rate, 1.0f);
    state->split_state = 0.0f;
    state->split_coefficient = fx_one_pole_coefficient(BOOST_SPLIT_HZ, sample_rate);
}

void fx_boost_set_gain(fx_boost_t *state, float knob)
{
    state->gain.target = fx_knob_to_gain(knob, BOOST_MIN_DB, BOOST_MAX_DB);
}

void fx_boost_set_tone(fx_boost_t *state, float knob)
{
    state->tilt.target = fx_knob_to_gain(knob, -BOOST_TILT_DB, BOOST_TILT_DB);
}

__attribute__((optimize("O2")))
void fx_boost_process(fx_boost_t *state, const float *input, float *output,
                      uint32_t num_samples)
{
    for (uint32_t sample_index = 0; sample_index < num_samples; sample_index++) {
        float x = input[sample_index];
        state->split_state += state->split_coefficient * (x - state->split_state);
        float low = state->split_state;
        float high = x - low;
        float tilt = fx_smoothed_next(&state->tilt);
        float gain = fx_smoothed_next(&state->gain);
        output[sample_index] = (low / tilt + high * tilt) * gain;
    }
}
