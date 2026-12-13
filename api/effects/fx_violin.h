#ifndef FX_VIOLIN_H
#define FX_VIOLIN_H

/*
 * Bowed Violin: polyphonic (works on both single notes and chords!) orchestral
 * string transformation with zero fuzz/distortion.
 *
 * Signal flow:
 *   input -> pick-erasing auto-swell (~95 ms quadratic bow fade-in)
 *         -> transparent clean sustainer + soft noise gate
 *         -> 5-biquad Stradivarius wood-body formant bank (A0, B1, bridge hill)
 *         -> 3-voice bowed string ensemble chorus + subtle bow vibrato
 *         -> warm 4-comb + 2-allpass concert hall reverb
 *
 * Memory: allocates chorus + Schroeder hall buffers from api/pedal's shared
 * effect_memory[] pool (~25 KB total).
 */

#include <stdbool.h>
#include <stdint.h>

#include "fx_biquad.h"
#include "fx_common.h"
#include "fx_delay_line.h"

#define VIOLIN_BODY_STAGES      5U
#define VIOLIN_CHORUS_SAMPLES   2048U   /* float buffer (8 KB) */
#define VIOLIN_COMBS            4U
#define VIOLIN_ALLPASSES        2U

/* Mutually-prime hall comb & all-pass lengths (sized for 46.875 kHz). */
#define VIOLIN_COMB0_LEN        1453U
#define VIOLIN_COMB1_LEN        1693U
#define VIOLIN_COMB2_LEN        1931U
#define VIOLIN_COMB3_LEN        2161U
#define VIOLIN_AP0_LEN          557U
#define VIOLIN_AP1_LEN          761U
#define VIOLIN_HALL_SAMPLES     (VIOLIN_COMB0_LEN + VIOLIN_COMB1_LEN + VIOLIN_COMB2_LEN + VIOLIN_COMB3_LEN + VIOLIN_AP0_LEN + VIOLIN_AP1_LEN)

#define VIOLIN_MEMORY_BYTES     (VIOLIN_CHORUS_SAMPLES * sizeof(float) + VIOLIN_HALL_SAMPLES * sizeof(int16_t))

typedef struct {
    float sample_rate;

    /* 2-pole 260 Hz sidechain HPF so 60/120 Hz hum can't open the gate or swell. */
    fx_biquad_coefficients_t det_hpf_coeff;
    fx_biquad_state_t        det_hpf_state;

    /* Pick-erasing bow auto-swell + transparent clean sustainer. */
    float env_fast;
    float env_slow;
    float fast_attack;
    float fast_release;
    float slow_attack;
    float slow_release;
    float swell_pos;            /* 0..1 linear ramp -> squared for silky bow fade-in */
    float swell_step;
    uint32_t retrigger_lockout;
    uint32_t retrigger_lockout_samples;
    bool  note_active;
    float gate_env;
    float gate_open_coeff;
    float gate_close_coeff;
    uint32_t gain_countdown;
    fx_smoothed_t sustain_gain;

    /* Stradivarius violin wood-body formant bank + silky top-end rolloff. */
    fx_biquad_coefficients_t body_coeff[VIOLIN_BODY_STAGES];
    fx_biquad_state_t        body_state[VIOLIN_BODY_STAGES];
    float silk_lpf_coeff;
    float silk_lpf_state;

    /* 3-voice bowed string ensemble chorus + subtle bow vibrato. */
    fx_delay_line_t chorus_line;
    float phase_a, step_a, center_a, depth_a;
    float phase_b, step_b, center_b, depth_b;
    float phase_v, step_v, center_v, depth_v;

    /* Concert hall reverb (4 damped combs + 2 all-passes, int16_t). */
    int16_t *comb_buf[VIOLIN_COMBS];
    uint32_t comb_len[VIOLIN_COMBS];
    uint32_t comb_idx[VIOLIN_COMBS];
    float    comb_damp[VIOLIN_COMBS];
    float    comb_damp_coeff;

    int16_t *ap_buf[VIOLIN_ALLPASSES];
    uint32_t ap_len[VIOLIN_ALLPASSES];
    uint32_t ap_idx[VIOLIN_ALLPASSES];
} fx_violin_t;

void fx_violin_init(fx_violin_t *state, float sample_rate, void *memory, uint32_t memory_bytes);
void fx_violin_process(fx_violin_t *state, const float *input, float *output, uint32_t num_samples);

#endif /* FX_VIOLIN_H */
