#include "fx_compressor.h"

#define COMPRESSOR_RELEASE_MS   200.0f
/* The gain is worked out in dB (log10f, powf: slow on M4F), so only every 32nd
 * sample (~0.68 ms = 1.46 kHz, still >14x faster than the fastest attack). */
#define GAIN_EVERY_SAMPLES      32U
#define GAIN_GLIDE_HZ           400.0f  /* smooths the steps between computations */

static float coefficient_for_ms(float ms, float sample_rate)
{
    return 1.0f - expf(-1000.0f / (ms * sample_rate));
}

void fx_compressor_init(fx_compressor_t *state, float sample_rate)
{
    state->sample_rate = sample_rate;
    state->level = 0.0f;
    state->countdown = 0;
    state->release = coefficient_for_ms(COMPRESSOR_RELEASE_MS, sample_rate);
    fx_smoothed_init(&state->gain, sample_rate, 1.0f);
    /* The gain follows the computer quickly, not at knob speed. */
    state->gain.coefficient = fx_one_pole_coefficient(GAIN_GLIDE_HZ, sample_rate);
    fx_smoothed_init(&state->blend, sample_rate, 0.7f);
    fx_smoothed_init(&state->output_gain, sample_rate, 1.0f);
    fx_compressor_set_sustain(state, 5.0f);
    fx_compressor_set_attack(state, 12.0f);
}

void fx_compressor_set_sustain(fx_compressor_t *state, float sustain)
{
    sustain = fx_clamp(sustain, 0.0f, 10.0f);
    float ratio = 1.0f + 0.9f * sustain;                 /* 1:1 .. 10:1 */
    state->threshold_db = -10.0f - 3.0f * sustain;       /* -10 .. -40 dB */
    state->slope = 1.0f / ratio - 1.0f;
    state->makeup_db = -0.5f * state->threshold_db * -state->slope;
}

void fx_compressor_set_attack(fx_compressor_t *state, float attack_ms)
{
    state->attack = coefficient_for_ms(fx_clamp(attack_ms, 0.1f, 1000.0f), state->sample_rate);
}

void fx_compressor_set_level(fx_compressor_t *state, float level_db)
{
    state->output_gain.target = fx_db_to_gain(level_db);
}

void fx_compressor_set_blend(fx_compressor_t *state, float blend_percent)
{
    state->blend.target = fx_clamp(blend_percent / 100.0f, 0.0f, 1.0f);
}

static float wanted_gain(const fx_compressor_t *state)
{
    float level_db = 20.0f * log10f(state->level + 1e-9f);
    float over_db = level_db - state->threshold_db;
    float reduction_db = (over_db > 0.0f) ? over_db * state->slope : 0.0f;
    return powf(10.0f, (reduction_db + state->makeup_db) / 20.0f);
}

__attribute__((optimize("O2")))
void fx_compressor_process(fx_compressor_t *state, const float *input, float *output,
                           uint32_t num_samples)
{
    for (uint32_t index = 0; index < num_samples; index++) {
        float x = input[index];
        float magnitude = fabsf(x);
        float rate = (magnitude > state->level) ? state->attack : state->release;
        state->level += rate * (magnitude - state->level);

        if (state->countdown == 0) {
            state->countdown = GAIN_EVERY_SAMPLES;
            state->gain.target = wanted_gain(state);
        }
        state->countdown--;

        float gain = fx_smoothed_next(&state->gain);
        float blend = fx_smoothed_next(&state->blend);
        float mixed = x * (1.0f + blend * (gain - 1.0f));   /* dry + blend * (wet - dry) */
        output[index] = mixed * fx_smoothed_next(&state->output_gain);
    }
}
