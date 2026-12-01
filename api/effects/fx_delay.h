#ifndef FX_DELAY_H
#define FX_DELAY_H

/*
 * Delay: echoes.
 *
 *   input + feedback -> anti-alias filter -> echo memory (half rate, 16-bit)
 *   echo memory -> read TIME back (wobbled by MOD) -> tone -> echo
 *   output = input + mix x echo;   feedback = echo x FEEDBK
 *
 * Memory is the limit on this chip, so the echoes are stored at half the
 * sample rate (23.4 kHz, which still carries everything up to ~10 kHz) in 16
 * bits: 2 s would otherwise take 375 KB. The longest delay is whatever the
 * memory handed to init() holds (fx_delay_max_ms()); TIME above that plays
 * at the longest. Each echo also passes through the tone filter, so repeats
 * get darker as they fade, like an analog delay.
 *
 * Settings, in real units:
 *   time:     20 .. max ms
 *   feedback: 0 .. 95 %     (how many repeats)
 *   mix:      0 .. 100 %    (100 % = echo as loud as the dry note)
 *   tone:     0 .. 10       (echo cutoff 1.2 kHz .. 9 kHz)
 *   mod:      0 .. 100 %    (tape-like wobble of the echo's pitch)
 */

#include <stdbool.h>
#include <stdint.h>

#include "fx_biquad.h"

typedef struct {
    float sample_rate;
    int16_t *buffer;          /* echo memory, at half rate. NULL: no echoes */
    uint32_t length;
    uint32_t write_index;
    uint8_t half;             /* which full-rate sample of the pair this is */
    bool time_is_set;         /* false until the first fx_delay_set_time() */
    float tone_state;
    fx_biquad_coefficients_t anti_alias;
    fx_biquad_state_t anti_alias_state;
    float mod_phase;
    float mod_step;
    fx_smoothed_t time;       /* in half-rate samples; glides, so a change bends the pitch instead of clicking */
    fx_smoothed_t feedback;
    fx_smoothed_t mix;
    fx_smoothed_t tone;
    fx_smoothed_t mod_depth;  /* in half-rate samples */
} fx_delay_t;

void fx_delay_init(fx_delay_t *state, float sample_rate, int16_t *buffer, uint32_t length);
float fx_delay_max_ms(const fx_delay_t *state);
void fx_delay_set_time(fx_delay_t *state, float time_ms);
void fx_delay_set_feedback(fx_delay_t *state, float feedback_percent);
void fx_delay_set_mix(fx_delay_t *state, float mix_percent);
void fx_delay_set_tone(fx_delay_t *state, float tone);
void fx_delay_set_mod(fx_delay_t *state, float mod_percent);
void fx_delay_process(fx_delay_t *state, const float *input, float *output, uint32_t num_samples);

#endif
