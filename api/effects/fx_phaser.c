#include "fx_phaser.h"

#include <string.h>

#define SWEEP_BOTTOM_HZ     250.0f
#define MAX_SWEEP_OCTAVES   3.5f     /* 250 Hz .. 2.8 kHz at full depth */
/* The coefficient needs exp2f, so it's worked out every 32nd sample: ~1.46 kHz,
 * far faster than the LFO sweep moves. */
#define UPDATE_EVERY        32U

void fx_phaser_init(fx_phaser_t *state, float sample_rate)
{
    memset(state, 0, sizeof(*state));
    state->sample_rate = sample_rate;
    state->stage_count = 4;
    fx_smoothed_init(&state->depth, sample_rate, 0.0f);
    fx_smoothed_init(&state->feedback, sample_rate, 0.0f);
    fx_phaser_set_rate(state, 0.6f);
}

void fx_phaser_set_rate(fx_phaser_t *state, float rate_hz)
{
    state->phase_step = rate_hz / state->sample_rate;
}

void fx_phaser_set_depth(fx_phaser_t *state, float depth_percent)
{
    state->depth.target = fx_clamp(depth_percent / 100.0f, 0.0f, 1.0f) * MAX_SWEEP_OCTAVES;
}

void fx_phaser_set_feedback(fx_phaser_t *state, float feedback_percent)
{
    state->feedback.target = fx_clamp(feedback_percent / 100.0f, 0.0f, 0.95f);
}

void fx_phaser_set_stages(fx_phaser_t *state, int stage_count)
{
    if (stage_count < 2) stage_count = 2;
    if (stage_count > PHASER_MAX_STAGES) stage_count = PHASER_MAX_STAGES;
    state->stage_count = (uint8_t)stage_count;
}

/* The all-pass coefficient for a break frequency: (1 - t) / (1 + t), with
 * t = tan(pi f / fs). Below 3 kHz, tan(x) ~ x is within 1%. */
static void update_coefficient(fx_phaser_t *state, float sweep)
{
    float hz = SWEEP_BOTTOM_HZ * exp2f(sweep * state->depth.current);
    float t = 3.14159265f * hz / state->sample_rate;
    state->coefficient = (1.0f - t) / (1.0f + t);
}

__attribute__((optimize("O2")))
void fx_phaser_process(fx_phaser_t *state, const float *input, float *output, uint32_t num_samples)
{
    for (uint32_t index = 0; index < num_samples; index++) {
        float x = input[index];
        float sweep = 0.5f + 0.5f * fx_fast_sine(fx_phase_advance(&state->phase, state->phase_step));
        fx_smoothed_next(&state->depth);
        if (state->countdown == 0) {
            state->countdown = UPDATE_EVERY;
            update_coefficient(state, sweep);
        }
        state->countdown--;

        /* Each stage: y = -a x + x[-1] + a y[-1] */
        const float a = state->coefficient;
        float signal = fx_clamp(x + fx_smoothed_next(&state->feedback) * state->last_output, -1.5f, 1.5f);
        const int stages = state->stage_count;
        for (int stage = 0; stage < stages; stage++) {
            float y = -a * signal + state->stage_input[stage] + a * state->stage_output[stage];
            state->stage_input[stage] = signal;
            state->stage_output[stage] = y;
            signal = y;
        }
        state->last_output = signal;
        output[index] = 0.5f * (x + signal);
    }
}
