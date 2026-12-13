#ifndef FX_WAH_H
#define FX_WAH_H

/*
 * Wah: Cry Baby / Vox-style resonant bandpass sweep.
 *
 * Uses a Cytomic / Andrew Simper Zero-Delay Feedback (TPT) State-Variable
 * Filter so rapid expression-pedal sweeps stay unconditionally stable with
 * zero zipper noise. Controlled live by the expression pedal when plugged in,
 * or parked at the SWEEP knob ("cocked wah") when unplugged.
 */

#include <stdint.h>

#include "fx_common.h"

typedef enum {
    WAH_RANGE_CLASSIC = 0,  /* Cry Baby GCB95: 350 .. 2300 Hz */
    WAH_RANGE_DEEP    = 1,  /* Deep / bass wah: 240 .. 1600 Hz */
    WAH_RANGE_BRIGHT  = 2,  /* Vox V847 / bright: 450 .. 2900 Hz */
    WAH_RANGE_COUNT   = 3,
} fx_wah_range_t;

typedef struct {
    float sample_rate;
    float manual_position;      /* 0..1 fallback from the SWEEP knob */
    float last_position;        /* -1 until computed */
    float q_heel;               /* resonance at heel (0.0) */
    uint8_t range;              /* fx_wah_range_t */
    uint8_t dirty;              /* forces target recompute when Q/range changes */
    fx_smoothed_t g;            /* tan(pi * fc / fs), smoothed per sample */
    fx_smoothed_t k;            /* damping = 1 / Q, smoothed per sample */
    fx_smoothed_t mix;          /* 0 = dry, 1 = full wah */
    float ic1eq;                /* SVF integrator 1 state */
    float ic2eq;                /* SVF integrator 2 state */
} fx_wah_t;

void fx_wah_init(fx_wah_t *state, float sample_rate);
void fx_wah_set_manual_position(fx_wah_t *state, float sweep_percent);
void fx_wah_set_position(fx_wah_t *state, float position);
void fx_wah_set_q(fx_wah_t *state, float q);
void fx_wah_set_range(fx_wah_t *state, fx_wah_range_t range);
void fx_wah_set_mix(fx_wah_t *state, float mix_percent);
void fx_wah_process(fx_wah_t *state, const float *input, float *output, uint32_t num_samples);

#endif /* FX_WAH_H */
