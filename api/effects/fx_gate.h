#ifndef FX_GATE_H
#define FX_GATE_H

/*
 * Noise gate: mutes the hiss and hum between notes.
 *
 *   input -> level follower -> open above THRESH, closed 6 dB below it
 *         -> gain glides to 1 (in 1 ms) or to 0 (over RELEASE) -> output
 *
 * The 6 dB gap (hysteresis) stops a note that's dying away right at the
 * threshold from chattering the gate open and shut.
 *
 * Settings, in real units:
 *   threshold: -80 .. -20 dB (of full scale)
 *   release:   10 .. 500 ms, how long the gate takes to close
 */

#include <stdint.h>

#include "fx_common.h"

typedef struct {
    float sample_rate;
    float sidechain_lp;      /* low-pass state for the detector's high-pass filter */
    float sidechain_coeff;   /* cutoff coefficient for the detector high-pass */
    float level;             /* the level follower's output */
    float gain;              /* 0 = closed, 1 = open */
    float open_threshold;    /* as a multiplier, not dB */
    float close_threshold;
    float close_coefficient; /* the gain's glide toward 0 */
    float open_coefficient;  /* ... and toward 1 */
    float level_rise;        /* how fast the follower catches a louder input */
    float level_fall;
    uint16_t hold_samples;      /* samples to stay open after falling below close_threshold */
    uint16_t hold_samples_left;
    uint8_t is_open;
} fx_gate_t;

void fx_gate_init(fx_gate_t *state, float sample_rate);
void fx_gate_set_threshold(fx_gate_t *state, float threshold_db);
void fx_gate_set_release(fx_gate_t *state, float release_ms);
void fx_gate_process(fx_gate_t *state, const float *input, float *output, uint32_t num_samples);

#endif
