#include "fx_overdrive.h"

void fx_overdrive_init(fx_overdrive_t *state, float sample_rate)
{
    state->sample_rate = sample_rate;
    state->tone_output = 0.0f;
    fx_smoothed_init(&state->drive_gain, sample_rate, 1.0f);
    fx_smoothed_init(&state->tone_amount, sample_rate, 1.0f);
    fx_smoothed_init(&state->level_gain, sample_rate, 1.0f);

    /* Start with every knob at noon (+20 dB drive, 2.6 kHz tone, -10 dB
     * level: a medium crunch), and skip the glide so the effect doesn't fade in at power-on. */
    fx_overdrive_set_drive(state, 0.5f);
    fx_overdrive_set_tone(state, 0.5f);
    fx_overdrive_set_level(state, 0.5f);
    fx_smoothed_skip_to_target(&state->drive_gain);
    fx_smoothed_skip_to_target(&state->tone_amount);
    fx_smoothed_skip_to_target(&state->level_gain);
}

void fx_overdrive_set_drive(fx_overdrive_t *state, float knob)
{
    state->drive_gain.target =
        fx_knob_to_gain(knob, OVERDRIVE_DRIVE_MIN_DB, OVERDRIVE_DRIVE_MAX_DB);
}

/* The knob sweeps the cutoff by ratio, so every click sounds like an equal step.
 * Uses powf and expf: slow, so for knob changes only. */
void fx_overdrive_set_tone(fx_overdrive_t *state, float knob)
{
    float tone_range = OVERDRIVE_TONE_MAX_HZ / OVERDRIVE_TONE_MIN_HZ;
    float cutoff_hz = OVERDRIVE_TONE_MIN_HZ * powf(tone_range, fx_clamp(knob, 0.0f, 1.0f));
    state->tone_amount.target = 1.0f - expf(-FX_TWO_PI * cutoff_hz / state->sample_rate);
}

void fx_overdrive_set_level(fx_overdrive_t *state, float knob)
{
    state->level_gain.target =
        fx_knob_to_gain(knob, OVERDRIVE_LEVEL_MIN_DB, OVERDRIVE_LEVEL_MAX_DB);
}

void fx_overdrive_process(fx_overdrive_t *state, const float *input, float *output,
                          uint32_t num_samples)
{
    for (uint32_t sample_index = 0; sample_index < num_samples; sample_index++) {
        float drive = fx_smoothed_next(&state->drive_gain);
        float tone_amount = fx_smoothed_next(&state->tone_amount);
        float level = fx_smoothed_next(&state->level_gain);
        float clipped = fx_soft_clip(input[sample_index] * drive);
        /* Blend the new sample with the previous answer. Quick wiggles (fizz)
         * average away; slow ones (the note) stay. */
        state->tone_output += tone_amount * (clipped - state->tone_output);
        output[sample_index] = state->tone_output * level;
    }
}
