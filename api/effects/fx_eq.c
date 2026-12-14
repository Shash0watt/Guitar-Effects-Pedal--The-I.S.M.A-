#include "fx_eq.h"

#include <string.h>

#define BASS_HZ     120.0f
#define MID_HZ      800.0f
#define MID_Q       0.8f
#define TREBLE_HZ   3200.0f

static void design(fx_eq_t *state, fx_biquad_coefficients_t *set)
{
    fx_biquad_low_shelf(&set[EQ_BASS], state->sample_rate, BASS_HZ, state->gain_db[EQ_BASS]);
    fx_biquad_peaking(&set[EQ_MID], state->sample_rate, MID_HZ, MID_Q, state->gain_db[EQ_MID]);
    fx_biquad_high_shelf(&set[EQ_TREBLE], state->sample_rate, TREBLE_HZ, state->gain_db[EQ_TREBLE]);
}

void fx_eq_init(fx_eq_t *state, float sample_rate)
{
    memset(state, 0, sizeof(*state));
    state->sample_rate = sample_rate;
    design(state, state->sets[0]);      /* all bands flat */
    fx_smoothed_init(&state->level_gain, sample_rate, 1.0f);
}

void fx_eq_set_band(fx_eq_t *state, fx_eq_band_t band, float gain_db)
{
    if (state->gain_db[band] == gain_db) return;     /* nothing to redo */
    state->gain_db[band] = gain_db;
    uint8_t spare = state->live_set ^ 1U;
    design(state, state->sets[spare]);
    state->live_set = spare;
}

void fx_eq_set_level(fx_eq_t *state, float level_db)
{
    state->level_gain.target = fx_db_to_gain(level_db);
}

__attribute__((optimize("O2")))
void fx_eq_process(fx_eq_t *state, const float *input, float *output, uint32_t num_samples)
{
    const fx_biquad_coefficients_t *set = state->sets[state->live_set];
    for (uint32_t index = 0; index < num_samples; index++) {
        float x = input[index];
        for (int band = 0; band < EQ_BAND_COUNT; band++) {
            x = fx_biquad_process(&set[band], &state->filters[band], x);
        }
        output[index] = x * fx_smoothed_next(&state->level_gain);
    }
}
