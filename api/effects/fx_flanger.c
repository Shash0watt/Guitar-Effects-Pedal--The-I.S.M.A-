#include "fx_flanger.h"

#include <string.h>

#define MIN_DELAY_MS    0.3f
#define MAX_SWEEP_MS    4.7f

void fx_flanger_init(fx_flanger_t *state, float sample_rate, float *buffer, uint32_t length)
{
    memset(state, 0, sizeof(*state));
    state->sample_rate = sample_rate;
    state->line.buffer = buffer;
    state->line.length = length;
    if (buffer) memset(buffer, 0, length * sizeof(float));
    fx_smoothed_init(&state->depth, sample_rate, 0.0f);
    fx_smoothed_init(&state->feedback, sample_rate, 0.0f);
    fx_smoothed_init(&state->mix, sample_rate, 0.5f);
    fx_flanger_set_rate(state, 0.3f);
}

void fx_flanger_set_rate(fx_flanger_t *state, float rate_hz)
{
    state->phase_step = rate_hz / state->sample_rate;
}

void fx_flanger_set_depth(fx_flanger_t *state, float depth_percent)
{
    float sweep_samples = MAX_SWEEP_MS * 0.001f * state->sample_rate;
    state->depth.target = fx_clamp(depth_percent / 100.0f, 0.0f, 1.0f) * sweep_samples;
}

void fx_flanger_set_feedback(fx_flanger_t *state, float feedback_percent)
{
    state->feedback.target = fx_clamp(feedback_percent / 100.0f, 0.0f, 0.95f);
}

void fx_flanger_set_mix(fx_flanger_t *state, float mix_percent)
{
    state->mix.target = fx_clamp(mix_percent / 100.0f, 0.0f, 1.0f);
}

__attribute__((optimize("O2")))
void fx_flanger_process(fx_flanger_t *state, const float *input, float *output, uint32_t num_samples)
{
    const float min_delay = MIN_DELAY_MS * 0.001f * state->sample_rate;
    for (uint32_t index = 0; index < num_samples; index++) {
        float x = input[index];
        /* The clamp keeps high feedback from running away on loud notes. */
        float fed_back = x + fx_smoothed_next(&state->feedback) * state->last_wet;
        fx_delay_line_write(&state->line, fx_clamp(fed_back, -1.5f, 1.5f));
        float sweep = 0.5f + 0.5f * fx_triangle(fx_phase_advance(&state->phase, state->phase_step));
        float wet = fx_delay_line_read(&state->line, min_delay + sweep * fx_smoothed_next(&state->depth));
        state->last_wet = wet;
        float mix = fx_smoothed_next(&state->mix);
        output[index] = x + mix * (wet - x);
    }
}
