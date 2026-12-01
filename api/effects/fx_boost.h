#ifndef FX_BOOST_H
#define FX_BOOST_H

/*
 * Clean boost: multiplies the signal by a gain, no distortion, with a tilt
 * tone control.
 *
 *   input -> split at 800 Hz -> lows x (1/tilt), highs x tilt -> x gain -> output
 *
 * Knobs (0..1, like a pot):
 *   gain: 0 .. +20 dB
 *   tone: 0.5 is flat. Below: darker (lows up to +6 dB, highs down to -6 dB);
 *         above: brighter.
 */

#include <stdint.h>

#include "fx_common.h"

#define BOOST_MIN_DB 0.0f
#define BOOST_MAX_DB 20.0f
#define BOOST_TILT_DB 6.0f

typedef struct {
    fx_smoothed_t gain;       /* multiplier applied to every sample, glides on change */
    fx_smoothed_t tilt;       /* the highs' multiplier; the lows get 1 / tilt */
    float split_state;        /* low-pass at the split frequency */
    float split_coefficient;
} fx_boost_t;

void fx_boost_init(fx_boost_t *state, float sample_rate);
void fx_boost_set_gain(fx_boost_t *state, float knob);
void fx_boost_set_tone(fx_boost_t *state, float knob);
void fx_boost_process(fx_boost_t *state, const float *input, float *output,
                      uint32_t num_samples);

#endif
