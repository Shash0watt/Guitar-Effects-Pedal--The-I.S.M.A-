#include "fx_distortion.h"

#define LOW_CUT_HZ      120.0f
#define DC_BLOCK_HZ     10.0f
#define CLIP_OFFSET     0.15f    /* lopsided clipping: even harmonics */
/* A clipped signal is much louder than a clean one at the same peak level:
 * this pad puts the factory settings near the overdrive's loudness. */
#define OUTPUT_PAD      0.35f    /* -9 dB */

void fx_distortion_init(fx_distortion_t *state, float sample_rate)
{
    state->sample_rate = sample_rate;
    state->low_cut_state = 0.0f;
    state->dc_state = 0.0f;
    state->tone_state[0] = state->tone_state[1] = 0.0f;
    state->low_cut = fx_one_pole_coefficient(LOW_CUT_HZ, sample_rate);
    state->dc_coefficient = fx_one_pole_coefficient(DC_BLOCK_HZ, sample_rate);
    fx_smoothed_init(&state->tone, sample_rate, 0.5f);
    fx_smoothed_init(&state->drive_gain, sample_rate, 1.0f);
    fx_smoothed_init(&state->level_gain, sample_rate, 1.0f);
    fx_distortion_set_gain(state, 7.0f);
    fx_distortion_set_tone(state, 6.0f);
    fx_distortion_set_level(state, -8.0f);
    fx_smoothed_skip_to_target(&state->tone);
    fx_smoothed_skip_to_target(&state->drive_gain);
    fx_smoothed_skip_to_target(&state->level_gain);
}

void fx_distortion_set_gain(fx_distortion_t *state, float gain)
{
    state->drive_gain.target = fx_db_to_gain(12.0f + 4.2f * fx_clamp(gain, 0.0f, 10.0f));
}

void fx_distortion_set_tone(fx_distortion_t *state, float tone)
{
    float cutoff_hz = fx_knob_to_hz(tone / 10.0f, 1000.0f, 9000.0f);
    state->tone.target = fx_one_pole_coefficient(cutoff_hz, state->sample_rate);
}

void fx_distortion_set_level(fx_distortion_t *state, float level_db)
{
    state->level_gain.target = fx_db_to_gain(level_db);
}

/* Straight up to +-1.5, rounded into a flat +-1 by a cubic, flat beyond. */
static inline float clip_with_knee(float x)
{
    x = fx_clamp(x, -1.5f, 1.5f);
    return x - x * x * x / 6.75f;
}

void fx_distortion_process(fx_distortion_t *state, const float *input, float *output,
                           uint32_t num_samples)
{
    for (uint32_t index = 0; index < num_samples; index++) {
        float x = input[index];
        state->low_cut_state += state->low_cut * (x - state->low_cut_state);
        x -= state->low_cut_state;

        float clipped = clip_with_knee(x * fx_smoothed_next(&state->drive_gain) + CLIP_OFFSET);
        state->dc_state += state->dc_coefficient * (clipped - state->dc_state);
        clipped -= state->dc_state;

        float tone = fx_smoothed_next(&state->tone);
        state->tone_state[0] += tone * (clipped - state->tone_state[0]);
        state->tone_state[1] += tone * (state->tone_state[0] - state->tone_state[1]);
        output[index] = state->tone_state[1] * fx_smoothed_next(&state->level_gain) * OUTPUT_PAD;
    }
}
