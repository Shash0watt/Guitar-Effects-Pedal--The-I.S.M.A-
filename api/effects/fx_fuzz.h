#ifndef FX_FUZZ_H
#define FX_FUZZ_H

/*
 * Fuzz: huge gain into a lopsided clipper, like a two-transistor fuzz.
 *
 *   input -> x fuzz gain -> clipper (soft on top, hard and early on the
 *         bottom) -> DC blocker -> tone -> x level -> output
 *
 * The tone works like the one on a Big Muff: it fades between a low-pass
 * (dark, at 0) and a high-pass (bright, at 10). In the middle both are half
 * there, which scoops the mids.
 *
 * Settings, in real units:
 *   fuzz:  0 .. 10   (+20 .. +60 dB)
 *   tone:  0 .. 10
 *   level: -20 .. 0 dB
 */

#include <stdint.h>

#include "fx_common.h"

typedef struct {
    float dc_state;
    float dc_coefficient;
    float low_state;          /* the tone's low-pass */
    float low_coefficient;
    float high_state;         /* the low-pass inside the tone's high-pass */
    float high_coefficient;
    fx_smoothed_t fuzz_gain;
    fx_smoothed_t tone;       /* 0 = all low-pass, 1 = all high-pass */
    fx_smoothed_t level_gain;
} fx_fuzz_t;

void fx_fuzz_init(fx_fuzz_t *state, float sample_rate);
void fx_fuzz_set_fuzz(fx_fuzz_t *state, float fuzz);
void fx_fuzz_set_tone(fx_fuzz_t *state, float tone);
void fx_fuzz_set_level(fx_fuzz_t *state, float level_db);
void fx_fuzz_process(fx_fuzz_t *state, const float *input, float *output, uint32_t num_samples);

#endif
