#include "fx_tremolo.h"

#include <string.h>

#define EDGE_ROUNDING_HZ 120.0f   /* ~2 ms edges on the square wave */

void fx_tremolo_init(fx_tremolo_t *state, float sample_rate)
{
    memset(state, 0, sizeof(*state));
    state->sample_rate = sample_rate;
    state->rounding = fx_one_pole_coefficient(EDGE_ROUNDING_HZ, sample_rate);
    fx_smoothed_init(&state->depth, sample_rate, 0.0f);
    fx_tremolo_set_rate(state, 4.5f);
}

void fx_tremolo_set_rate(fx_tremolo_t *state, float rate_hz)
{
    state->phase_step = rate_hz / state->sample_rate;
}

void fx_tremolo_set_depth(fx_tremolo_t *state, float depth_percent)
{
    state->depth.target = fx_clamp(depth_percent / 100.0f, 0.0f, 1.0f);
}

void fx_tremolo_set_shape(fx_tremolo_t *state, fx_tremolo_shape_t shape)
{
    state->shape = (uint8_t)shape;
}

/* 0..1 */
static inline __attribute__((always_inline)) float lfo_value(uint8_t shape, float phase)
{
    switch (shape) {
    case TREMOLO_TRIANGLE: return 0.5f + 0.5f * fx_triangle(phase);
    case TREMOLO_SQUARE:   return phase < 0.5f ? 1.0f : 0.0f;
    default:               return 0.5f + 0.5f * fx_fast_sine(phase);
    }
}

__attribute__((optimize("O2")))
void fx_tremolo_process(fx_tremolo_t *state, const float *input, float *output, uint32_t num_samples)
{
    for (uint32_t index = 0; index < num_samples; index++) {
        float lfo = lfo_value(state->shape, fx_phase_advance(&state->phase, state->phase_step));
        state->rounded_lfo += state->rounding * (lfo - state->rounded_lfo);
        output[index] = input[index] * (1.0f - fx_smoothed_next(&state->depth) * state->rounded_lfo);
    }
}
