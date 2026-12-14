#include "fx_chorus.h"

#include <string.h>

#define CENTER_MS   8.0f
#define SWEEP_MS    6.0f

void fx_chorus_init(fx_chorus_t *state, float sample_rate, float *buffer, uint32_t length)
{
    memset(state, 0, sizeof(*state));
    state->sample_rate = sample_rate;
    state->line.buffer = buffer;
    state->line.length = length;
    if (buffer) memset(buffer, 0, length * sizeof(float));
    fx_smoothed_init(&state->tone, sample_rate, 0.5f);
    fx_smoothed_init(&state->depth, sample_rate, 0.0f);
    fx_smoothed_init(&state->mix, sample_rate, 0.5f);
    fx_chorus_set_rate(state, 0.8f);
}

void fx_chorus_set_rate(fx_chorus_t *state, float rate_hz)
{
    state->phase_step = rate_hz / state->sample_rate;
}

void fx_chorus_set_depth(fx_chorus_t *state, float depth_percent)
{
    float sweep_samples = SWEEP_MS * 0.001f * state->sample_rate;
    state->depth.target = fx_clamp(depth_percent / 100.0f, 0.0f, 1.0f) * sweep_samples;
}

void fx_chorus_set_mix(fx_chorus_t *state, float mix_percent)
{
    state->mix.target = fx_clamp(mix_percent / 100.0f, 0.0f, 1.0f);
}

void fx_chorus_set_tone(fx_chorus_t *state, float tone)
{
    float cutoff_hz = fx_knob_to_hz(tone / 10.0f, 1500.0f, 12000.0f);
    state->tone.target = fx_one_pole_coefficient(cutoff_hz, state->sample_rate);
}

__attribute__((optimize("O2")))
void fx_chorus_process(fx_chorus_t *state, const float *input, float *output, uint32_t num_samples)
{
    const float center = CENTER_MS * 0.001f * state->sample_rate;
    for (uint32_t index = 0; index < num_samples; index++) {
        float x = input[index];
        fx_delay_line_write(&state->line, x);
        float lfo = fx_fast_sine(fx_phase_advance(&state->phase, state->phase_step));
        float wet = fx_delay_line_read(&state->line, center + lfo * fx_smoothed_next(&state->depth));
        state->tone_state += fx_smoothed_next(&state->tone) * (wet - state->tone_state);
        float mix = fx_smoothed_next(&state->mix);
        output[index] = x + mix * (state->tone_state - x);
    }
}
