#ifndef FX_REVERB_H
#define FX_REVERB_H

/*
 * Reverb: the sound of a room. A Schroeder-Moorer reverb (the design behind
 * Freeverb):
 *
 *   input -> pre-delay -> 4 comb filters side by side -> 2 all-passes in a row -> wet
 *   output = input + mix x wet
 *
 * Each comb is a delay line fed back on itself through a low-pass: a train
 * of echoes that gets darker as it fades, like sound bouncing off walls. The
 * four lengths don't share factors, so their echoes don't line up and buzz.
 * The all-passes smear the echoes into a smooth wash.
 *
 * Memory is tight, so the lines hold 16-bit samples. TYPE scales the line
 * lengths (the size of the room) and the damping:
 *   ROOM    small and short
 *   HALL    the full lengths
 *   PLATE   medium size, bright (little damping)
 *   SPRING  small, dark, with stronger all-passes for the "drip"
 *
 * Settings, in real units:
 *   decay:     0.2 .. 10 s   (time to fall by 60 dB)
 *   mix:       0 .. 100 %
 *   tone:      0 .. 10       (0 = dark, heavily damped; 10 = bright)
 *   pre-delay: 0 .. 100 ms   (gap before the reverb starts)
 *   type:      ROOM, HALL, PLATE, SPRING
 */

#include <stdbool.h>
#include <stdint.h>

#include "fx_common.h"

#define REVERB_COMBS        4
#define REVERB_ALL_PASSES   2
#define REVERB_MAX_PRE_DELAY_MS 100.0f

typedef enum { REVERB_ROOM, REVERB_HALL, REVERB_PLATE, REVERB_SPRING, REVERB_TYPE_COUNT } fx_reverb_type_t;

typedef struct {
    int16_t *buffer;
    uint32_t capacity;        /* the most it can hold */
    volatile uint32_t length; /* the length in use: depends on TYPE */
    uint32_t index;
} fx_reverb_line_t;

typedef struct {
    float sample_rate;
    fx_reverb_line_t combs[REVERB_COMBS];
    fx_reverb_line_t all_passes[REVERB_ALL_PASSES];
    fx_reverb_line_t pre_delay;
    float comb_feedback[REVERB_COMBS];
    float comb_damping_state[REVERB_COMBS];
    float damping;            /* 0 = bright, near 1 = dark */
    float all_pass_gain;
    float decay_seconds;
    float tone;
    uint8_t type;
    bool has_memory;
    fx_smoothed_t mix;
} fx_reverb_t;

/* How many int16_t samples of memory fx_reverb_init() wants. */
uint32_t fx_reverb_memory_samples(float sample_rate);
/* buffer: fx_reverb_memory_samples() samples, or NULL (the reverb is then silent). */
void fx_reverb_init(fx_reverb_t *state, float sample_rate, int16_t *buffer);
void fx_reverb_set_decay(fx_reverb_t *state, float decay_seconds);
void fx_reverb_set_mix(fx_reverb_t *state, float mix_percent);
void fx_reverb_set_tone(fx_reverb_t *state, float tone);
void fx_reverb_set_pre_delay(fx_reverb_t *state, float pre_delay_ms);
void fx_reverb_set_type(fx_reverb_t *state, fx_reverb_type_t type);
void fx_reverb_process(fx_reverb_t *state, const float *input, float *output, uint32_t num_samples);

#endif
