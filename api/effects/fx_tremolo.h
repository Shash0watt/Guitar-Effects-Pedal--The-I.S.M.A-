#ifndef FX_TREMOLO_H
#define FX_TREMOLO_H

/*
 * Tremolo: the volume rises and falls with an LFO.
 *
 *   output = input x (1 - depth x lfo), lfo 0..1
 *
 * The square wave's edges are rounded off over about 2 ms so they don't click.
 *
 * Settings, in real units:
 *   rate:  0.5 .. 12 Hz
 *   depth: 0 .. 100 %   (100 % goes all the way to silence)
 *   shape: sine, triangle or square
 */

#include <stdint.h>

#include "fx_common.h"

typedef enum { TREMOLO_SINE, TREMOLO_TRIANGLE, TREMOLO_SQUARE } fx_tremolo_shape_t;

typedef struct {
    float phase;
    float phase_step;
    float sample_rate;
    float rounded_lfo;        /* the LFO after the edge rounding */
    float rounding;
    fx_smoothed_t depth;
    volatile uint8_t shape;
} fx_tremolo_t;

void fx_tremolo_init(fx_tremolo_t *state, float sample_rate);
void fx_tremolo_set_rate(fx_tremolo_t *state, float rate_hz);
void fx_tremolo_set_depth(fx_tremolo_t *state, float depth_percent);
void fx_tremolo_set_shape(fx_tremolo_t *state, fx_tremolo_shape_t shape);
void fx_tremolo_process(fx_tremolo_t *state, const float *input, float *output, uint32_t num_samples);

#endif
