#ifndef FX_EQ_H
#define FX_EQ_H

/*
 * Three-band EQ.
 *
 *   input -> bass shelf (120 Hz) -> mid peak (800 Hz) -> treble shelf (3.2 kHz)
 *         -> x level -> output
 *
 * Settings, in real units, each -12 .. +12 dB: bass, mid, treble, level.
 *
 * A setter works out new coefficients in the spare set and then flips to it,
 * so the audio interrupt never runs a filter on a half-written set.
 */

#include <stdint.h>

#include "fx_biquad.h"

typedef enum { EQ_BASS, EQ_MID, EQ_TREBLE, EQ_BAND_COUNT } fx_eq_band_t;

typedef struct {
    float sample_rate;
    float gain_db[EQ_BAND_COUNT];
    fx_biquad_coefficients_t sets[2][EQ_BAND_COUNT];
    volatile uint8_t live_set;          /* which of the two the interrupt uses */
    fx_biquad_state_t filters[EQ_BAND_COUNT];
    fx_smoothed_t level_gain;
} fx_eq_t;

void fx_eq_init(fx_eq_t *state, float sample_rate);
void fx_eq_set_band(fx_eq_t *state, fx_eq_band_t band, float gain_db);
void fx_eq_set_level(fx_eq_t *state, float level_db);
void fx_eq_process(fx_eq_t *state, const float *input, float *output, uint32_t num_samples);

#endif
