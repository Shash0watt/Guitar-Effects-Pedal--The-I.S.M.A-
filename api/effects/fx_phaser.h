#ifndef FX_PHASER_H
#define FX_PHASER_H

/*
 * Phaser: a chain of all-pass filters, each of which shifts the phase of the
 * signal without changing its level. Mixed back with the dry signal, the
 * shifted copy cancels it at a few frequencies (one notch per two stages).
 * An LFO sweeps the filters, and the notches sweep with them.
 *
 *   input + feedback -> 4..12 all-pass stages (swept 250 Hz .. up to 2.8 kHz)
 *   output = (dry + swept) / 2
 *
 * Settings, in real units:
 *   rate:     0.05 .. 5 Hz
 *   depth:    0 .. 100 %   (how far up the sweep goes)
 *   feedback: 0 .. 95 %    (deeper, more vocal notches)
 *   stages:   4, 6, 8 or 12
 */

#include <stdint.h>

#include "fx_common.h"

#define PHASER_MAX_STAGES 12

typedef struct {
    float sample_rate;
    float phase;
    float phase_step;
    float coefficient;        /* every stage shares it */
    float stage_input[PHASER_MAX_STAGES];
    float stage_output[PHASER_MAX_STAGES];
    float last_output;
    fx_smoothed_t depth;      /* sweep, in octaves */
    fx_smoothed_t feedback;
    volatile uint8_t stage_count;
    uint8_t countdown;        /* samples until the next coefficient update */
} fx_phaser_t;

void fx_phaser_init(fx_phaser_t *state, float sample_rate);
void fx_phaser_set_rate(fx_phaser_t *state, float rate_hz);
void fx_phaser_set_depth(fx_phaser_t *state, float depth_percent);
void fx_phaser_set_feedback(fx_phaser_t *state, float feedback_percent);
void fx_phaser_set_stages(fx_phaser_t *state, int stage_count);
void fx_phaser_process(fx_phaser_t *state, const float *input, float *output, uint32_t num_samples);

#endif
