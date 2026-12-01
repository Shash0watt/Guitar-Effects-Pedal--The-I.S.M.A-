#ifndef FX_CHORUS_H
#define FX_CHORUS_H

/*
 * Chorus: mixes in a copy delayed by a slowly wobbling 2 .. 14 ms. The wobble
 * bends the copy's pitch up and down a little, so it sounds like a second
 * player not quite in tune.
 *
 *   input -> delay line (8 ms +- depth, swept by a sine) -> tone -> wet
 *   output = dry and wet blended by MIX
 *
 * Settings, in real units:
 *   rate:  0.1 .. 5 Hz
 *   depth: 0 .. 100 %   (sweep of +-6 ms at 100 %)
 *   mix:   0 .. 100 %   (50 % is the classic chorus; 100 % is pure vibrato)
 *   tone:  0 .. 10      (the copy's highs: cutoff 1.5 kHz .. 12 kHz)
 */

#include <stdint.h>

#include "fx_delay_line.h"

#define CHORUS_BUFFER_SAMPLES 1024U   /* 21.8 ms at 46.875 kHz */

typedef struct {
    float sample_rate;
    fx_delay_line_t line;
    float phase;
    float phase_step;
    float tone_state;
    fx_smoothed_t tone;
    fx_smoothed_t depth;      /* sweep, in samples */
    fx_smoothed_t mix;
} fx_chorus_t;

void fx_chorus_init(fx_chorus_t *state, float sample_rate, float *buffer, uint32_t length);
void fx_chorus_set_rate(fx_chorus_t *state, float rate_hz);
void fx_chorus_set_depth(fx_chorus_t *state, float depth_percent);
void fx_chorus_set_mix(fx_chorus_t *state, float mix_percent);
void fx_chorus_set_tone(fx_chorus_t *state, float tone);
void fx_chorus_process(fx_chorus_t *state, const float *input, float *output, uint32_t num_samples);

#endif
