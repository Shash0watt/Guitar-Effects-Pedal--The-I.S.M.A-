#ifndef FX_WHAMMY_H
#define FX_WHAMMY_H

/*
 * Whammy / Octavizer: real-time DigiTech Whammy-style pitch bender and
 * octave shifter driven by the expression pedal (0 = heel, 1 = toe).
 *
 * Uses a dual-tap crossfading delay line (4-point cubic Hermite interpolation
 * with a raised-cosine constant-sum window) so both single notes and chords
 * shift smoothly with low latency (~16 ms) and zero pitch-detection glitches.
 * At heel down (0 semitones) it smoothly crossfades to zero-latency dry.
 *
 * Memory: WHAMMY_BUFFER_SAMPLES int16_t samples (4 KB) from effect_memory[].
 */

#include <stdint.h>

#include "fx_common.h"

#define WHAMMY_BUFFER_SAMPLES 2048U     /* power of 2: 4 KB of int16_t */

typedef enum {
    WHAMMY_MODE_UP_1_OCT   = 0, /* 0 .. +12 st (1x .. 2x) */
    WHAMMY_MODE_UP_2_OCT   = 1, /* 0 .. +24 st (1x .. 4x) */
    WHAMMY_MODE_DOWN_1_OCT = 2, /* 0 .. -12 st (1x .. 0.5x) */
    WHAMMY_MODE_DOWN_2_OCT = 3, /* 0 .. -24 st (1x .. 0.25x) */
    WHAMMY_MODE_UP_5TH     = 4, /* 0 .. +7 st  (1x .. 1.5x) */
    WHAMMY_MODE_DOWN_4TH   = 5, /* 0 .. -5 st  (1x .. 0.75x) */
    WHAMMY_MODE_OCT_SWEEP  = 6, /* -12 st (heel) .. 0 (mid) .. +12 st (toe) */
    WHAMMY_MODE_COUNT      = 7,
} fx_whammy_mode_t;

typedef struct {
    int16_t *buffer;            /* circular delay buffer, or NULL if no memory */
    uint32_t mask;              /* buffer_length - 1 (power of 2) */
    uint32_t write_index;
    float sample_rate;
    float window_samples;       /* crossfade window length (< buffer_length) */
    float phase;                /* head 1 normalized delay in [0, 1) */
    float phase_step;           /* (1 - ratio) / window_samples */
    float manual_position;      /* 0..1 fallback from PEDAL knob when unplugged */
    uint8_t mode;               /* fx_whammy_mode_t */
    uint8_t countdown;          /* samples until next exp2f ratio update */
    fx_smoothed_t semitones;    /* current pitch bend in semitones */
    fx_smoothed_t mix;          /* 0 = dry, 1 = wet (50% = octavizer blend) */
    float tone_coeff;           /* post-shift smoothing LP coefficient */
    float tone_state;           /* post-shift LP state */
} fx_whammy_t;

void fx_whammy_init(fx_whammy_t *state, float sample_rate, int16_t *buffer, uint32_t length);
void fx_whammy_set_mode(fx_whammy_t *state, fx_whammy_mode_t mode);
void fx_whammy_set_manual_position(fx_whammy_t *state, float pedal_percent);
void fx_whammy_set_position(fx_whammy_t *state, float position);
void fx_whammy_set_mix(fx_whammy_t *state, float mix_percent);
void fx_whammy_set_tone(fx_whammy_t *state, float tone_0_to_10);
void fx_whammy_process(fx_whammy_t *state, const float *input, float *output, uint32_t num_samples);

#endif /* FX_WHAMMY_H */
