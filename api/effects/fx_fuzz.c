#include "fx_fuzz.h"

#include <string.h>

#define LOW_CUT_HZ      100.0f   /* strips sub-100 Hz hum before +60 dB fuzz gain */
#define LOW_CUT_Q       0.7071f
#define CAB_LPF_HZ      5200.0f  /* rolls off >5.2 kHz hiss/aliasing from the HP tone branch */
#define CAB_LPF_Q       0.7071f
#define DC_BLOCK_HZ     15.0f
#define TONE_LOW_HZ     700.0f
#define TONE_HIGH_HZ    1200.0f
#define NEGATIVE_LIMIT  0.4f     /* tighter negative saturation knee */
/* A clipped signal is much louder than a clean one at the same peak level:
 * this pad puts the factory settings near the overdrive's loudness. */
#define OUTPUT_PAD      0.35f    /* -9 dB */

void fx_fuzz_init(fx_fuzz_t *state, float sample_rate)
{
    memset(state, 0, sizeof(*state));
    fx_biquad_high_pass(&state->low_cut, sample_rate, LOW_CUT_HZ, LOW_CUT_Q);
    fx_biquad_low_pass(&state->cab_lpf, sample_rate, CAB_LPF_HZ, CAB_LPF_Q);
    state->dc_coefficient = fx_one_pole_coefficient(DC_BLOCK_HZ, sample_rate);
    state->low_coefficient = fx_one_pole_coefficient(TONE_LOW_HZ, sample_rate);
    state->high_coefficient = fx_one_pole_coefficient(TONE_HIGH_HZ, sample_rate);
    fx_smoothed_init(&state->fuzz_gain, sample_rate, 1.0f);
    fx_smoothed_init(&state->tone, sample_rate, 0.4f);
    fx_smoothed_init(&state->level_gain, sample_rate, 1.0f);
    fx_fuzz_set_fuzz(state, 8.0f);
    fx_fuzz_set_level(state, -6.0f);
    fx_smoothed_skip_to_target(&state->fuzz_gain);
    fx_smoothed_skip_to_target(&state->level_gain);
}

void fx_fuzz_set_fuzz(fx_fuzz_t *state, float fuzz)
{
    state->fuzz_gain.target = fx_db_to_gain(20.0f + 4.0f * fx_clamp(fuzz, 0.0f, 10.0f));
}

void fx_fuzz_set_tone(fx_fuzz_t *state, float tone)
{
    state->tone.target = fx_clamp(tone / 10.0f, 0.0f, 1.0f);
}

void fx_fuzz_set_level(fx_fuzz_t *state, float level_db)
{
    state->level_gain.target = fx_db_to_gain(level_db);
}

/* Smooth asymmetric saturation: same 2x negative slope and -0.8 ceiling as
 * before, but without a hard corner that produces heavy aliasing hash. */
static inline __attribute__((always_inline)) float lopsided_clip(float x)
{
    if (x >= 0.0f) return x / (1.0f + x);
    return (0.8f * x) / (NEGATIVE_LIMIT - x);
}

__attribute__((optimize("O2")))
void fx_fuzz_process(fx_fuzz_t *state, const float *input, float *output, uint32_t num_samples)
{
    for (uint32_t index = 0; index < num_samples; index++) {
        float pre = fx_biquad_process(&state->low_cut, &state->low_cut_state, input[index]);
        float gain = fx_smoothed_next(&state->fuzz_gain);

        /* 2x oversampled clipping reduces aliased fuzz hash. */
        float mid = 0.5f * (state->prev_in + pre);
        state->prev_in = pre;
        float x = 0.5f * (lopsided_clip(mid * gain) + lopsided_clip(pre * gain));

        state->dc_state += state->dc_coefficient * (x - state->dc_state);
        x -= state->dc_state;

        state->low_state += state->low_coefficient * (x - state->low_state);
        state->high_state += state->high_coefficient * (x - state->high_state);
        float high = x - state->high_state;
        float tone = fx_smoothed_next(&state->tone);
        float shaped = state->low_state + tone * (high - state->low_state);
        shaped = fx_biquad_process(&state->cab_lpf, &state->cab_lpf_state, shaped);
        output[index] = shaped * fx_smoothed_next(&state->level_gain) * OUTPUT_PAD;
    }
}
