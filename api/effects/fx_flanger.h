#ifndef FX_FLANGER_H
#define FX_FLANGER_H

/*
 * Flanger: like the chorus, but the copy is only 0.3 .. 5 ms late and some of
 * it is fed back in. Mixing a signal with a copy that close cancels a comb
 * of frequencies; sweeping the delay sweeps the comb: the "jet plane".
 *
 *   input + feedback -> delay line (swept by a triangle) -> wet
 *   output = dry and wet blended by MIX
 *
 * Settings, in real units:
 *   rate:     0.05 .. 3 Hz
 *   depth:    0 .. 100 %   (how far the delay sweeps)
 *   feedback: 0 .. 95 %    (more = sharper, more resonant sweep)
 *   mix:      0 .. 100 %   (50 % gives the deepest notches)
 */

#include <stdint.h>

#include "fx_delay_line.h"

#define FLANGER_BUFFER_SAMPLES 320U   /* 6.8 ms at 46.875 kHz */

typedef struct {
    float sample_rate;
    fx_delay_line_t line;
    float phase;
    float phase_step;
    float last_wet;
    fx_smoothed_t depth;      /* sweep, in samples */
    fx_smoothed_t feedback;
    fx_smoothed_t mix;
} fx_flanger_t;

void fx_flanger_init(fx_flanger_t *state, float sample_rate, float *buffer, uint32_t length);
void fx_flanger_set_rate(fx_flanger_t *state, float rate_hz);
void fx_flanger_set_depth(fx_flanger_t *state, float depth_percent);
void fx_flanger_set_feedback(fx_flanger_t *state, float feedback_percent);
void fx_flanger_set_mix(fx_flanger_t *state, float mix_percent);
void fx_flanger_process(fx_flanger_t *state, const float *input, float *output, uint32_t num_samples);

#endif
