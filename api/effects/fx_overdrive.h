#ifndef FX_OVERDRIVE_H
#define FX_OVERDRIVE_H

/*
 * Overdrive: push the signal hard into a soft clipper, smooth off the fizz that
 * makes, then turn it back down.
 *
 *   input -> x drive gain -> fx_soft_clip -> tone filter -> x level gain -> output
 *
 * Knobs (0..1, like a pot):
 *   drive: 0 .. +40 dB of gain before the clipper (more = more distortion)
 *   tone:  700 Hz .. 10 kHz: highs above this are cut (low = dark, high = bright)
 *   level: -20 .. 0 dB output volume (heavy drive gets loud, this tames it)
 */

#include <stdint.h>

#include "fx_common.h"

#define OVERDRIVE_DRIVE_MIN_DB 0.0f
#define OVERDRIVE_DRIVE_MAX_DB 40.0f
#define OVERDRIVE_LEVEL_MIN_DB -20.0f
#define OVERDRIVE_LEVEL_MAX_DB 0.0f
#define OVERDRIVE_TONE_MIN_HZ 700.0f
#define OVERDRIVE_TONE_MAX_HZ 6500.0f

typedef struct {
    fx_smoothed_t drive_gain;  /* multiplier before the clipper, glides on change */
    fx_smoothed_t tone_amount; /* how much of each new sample the tone filter lets in (0..1) */
    float low_cut_state;       /* pre-clipping high-pass low-pass state */
    float low_cut;             /* pre-clipping high-pass coefficient */
    float prev_in;             /* previous sample for 2x oversampled clipping */
    float tone_output;         /* the tone filter's previous answer */
    float sample_rate;
    fx_smoothed_t level_gain;  /* multiplier after the clipper, glides on change */
} fx_overdrive_t;

void fx_overdrive_init(fx_overdrive_t *state, float sample_rate);
void fx_overdrive_set_drive(fx_overdrive_t *state, float knob);
void fx_overdrive_set_tone(fx_overdrive_t *state, float knob);
void fx_overdrive_set_level(fx_overdrive_t *state, float knob);
void fx_overdrive_process(fx_overdrive_t *state, const float *input, float *output,
                          uint32_t num_samples);

#endif
