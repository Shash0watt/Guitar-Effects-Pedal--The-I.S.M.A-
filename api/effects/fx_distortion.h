#ifndef FX_DISTORTION_H
#define FX_DISTORTION_H

/*
 * Distortion: tighter and harder than the overdrive.
 *
 *   input -> cut lows (120 Hz) -> x gain -> hard clipper with a rounded knee
 *         -> tone (two-pole low-pass) -> x level -> output
 *
 * Cutting the lows before the clipper keeps palm mutes tight instead of
 * flubby. The clipper is a little lopsided (a small offset going in), which
 * adds the even harmonics that make it sound like a transistor, not a
 * calculator; a DC blocker takes the offset back out.
 *
 * Settings, in real units:
 *   gain:  0 .. 10   (+12 .. +54 dB into the clipper)
 *   tone:  0 .. 10   (cutoff 1 kHz .. 9 kHz)
 *   level: -20 .. 0 dB
 */

#include <stdint.h>

#include "fx_biquad.h"
#include "fx_common.h"

typedef struct {
    float sample_rate;
    fx_biquad_coefficients_t low_cut;       /* 2-pole pre-clipping high-pass */
    fx_biquad_state_t low_cut_state;
    float prev_in;                          /* previous sample for 2x oversampled clipping */
    float dc_state;
    float dc_coefficient;
    float tone_state[2];                    /* two one-pole low-passes in a row */
    fx_smoothed_t tone;                     /* their coefficient */
    fx_smoothed_t drive_gain;
    fx_smoothed_t level_gain;
} fx_distortion_t;

void fx_distortion_init(fx_distortion_t *state, float sample_rate);
void fx_distortion_set_gain(fx_distortion_t *state, float gain);
void fx_distortion_set_tone(fx_distortion_t *state, float tone);
void fx_distortion_set_level(fx_distortion_t *state, float level_db);
void fx_distortion_process(fx_distortion_t *state, const float *input, float *output,
                           uint32_t num_samples);

#endif
