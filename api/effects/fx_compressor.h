#ifndef FX_COMPRESSOR_H
#define FX_COMPRESSOR_H

/*
 * Compressor: turns loud notes down and leaves quiet ones alone, so the
 * picking evens out and notes ring longer.
 *
 *   input -> level follower -> gain reduction -> x make-up -> blend with dry
 *         -> x level -> output
 *
 * SUSTAIN sets the threshold and ratio together, like the one knob on a
 * stompbox compressor: 0 is off (ratio 1:1), 10 is -40 dB at 10:1. Make-up gain
 * puts back half of what the compressor takes off a full-scale note.
 *
 * Settings, in real units:
 *   sustain: 0 .. 10
 *   attack:  1 .. 50 ms, how fast it clamps down on a new note (slower lets
 *            the pick's snap through)
 *   level:   -12 .. +12 dB
 *   blend:   0 .. 100 % compressed (the rest is the dry signal: "parallel"
 *            compression keeps the pick attack)
 */

#include <stdint.h>

#include "fx_common.h"

typedef struct {
    float sample_rate;
    float level;              /* the level follower's output */
    float attack;             /* follower coefficients */
    float release;
    float threshold_db;
    float slope;              /* dB of reduction per dB over: 1/ratio - 1 */
    float makeup_db;
    fx_smoothed_t gain;       /* the gain the computer asked for, glided */
    fx_smoothed_t blend;
    fx_smoothed_t output_gain;
    uint32_t countdown;       /* samples until the next gain computation */
} fx_compressor_t;

void fx_compressor_init(fx_compressor_t *state, float sample_rate);
void fx_compressor_set_sustain(fx_compressor_t *state, float sustain);
void fx_compressor_set_attack(fx_compressor_t *state, float attack_ms);
void fx_compressor_set_level(fx_compressor_t *state, float level_db);
void fx_compressor_set_blend(fx_compressor_t *state, float blend_percent);
void fx_compressor_process(fx_compressor_t *state, const float *input, float *output,
                           uint32_t num_samples);

#endif
