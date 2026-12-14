#ifndef FX_CHIPTUNE_H
#define FX_CHIPTUNE_H

/*
 * Chiptune: pitch-tracked 8-bit NES / Game Boy retro video-game synthesizer.
 *
 * Replaces the guitar audio with clean retro game-console voices driven by
 * the live guitar's tracked pitch (via api/tuner/pitch.c) and playing
 * envelope:
 *   - PolyBLEP band-limited 25% duty pulse wave (classic NES lead channel)
 *     with gentle animated pulse width
 *   - 4-bit quantized triangle sub-octave wave (classic NES bass channel)
 *   - Classic 8-bit pitch vibrato on held notes
 *   - Crisp retro slapback echo
 *
 * Memory: needs CHIPTUNE_ECHO_SAMPLES int16_t samples (~16 KB) from
 * api/pedal's shared effect_memory[] pool.
 */

#include <stdbool.h>
#include <stdint.h>

#include "fx_common.h"

#define CHIPTUNE_ECHO_SAMPLES   8192U   /* ~175 ms @ 46.875 kHz */

typedef struct {
    float sample_rate;
    float inv_sample_rate;

    /* Tracked frequency written from the main loop. */
    volatile float target_hz;
    volatile bool  pitch_valid;
    float current_hz;
    float pitch_glide_coeff;

    /* Sidechain 180 Hz HPF so 60/120 Hz hum can't trigger phantom notes. */
    float det_lp;
    float det_hpf_coeff;

    /* Snappy retro envelope following guitar dynamics. */
    float env_raw;
    float env_attack;
    float env_release;
    float amp_env;
    float amp_attack;
    float amp_release;
    float hold_env;
    float hold_attack;
    bool  note_on;

    /* Oscillators: lead pulse, sub-octave triangle, PWM LFO, vibrato LFO. */
    float phase_pulse;
    float phase_sub;
    float pwm_phase;
    float pwm_step;
    float vib_phase;
    float vib_step;

    /* Gentle anti-harshness output smoothing LPF. */
    float tone_coeff;
    float tone_state;

    /* Crisp retro slapback echo. */
    int16_t *echo_buf;
    uint32_t echo_write;
    uint32_t echo_delay;
} fx_chiptune_t;

void fx_chiptune_init(fx_chiptune_t *state, float sample_rate, int16_t *buffer, uint32_t length);
void fx_chiptune_set_pitch(fx_chiptune_t *state, bool valid, float hz);
void fx_chiptune_process(fx_chiptune_t *state, const float *input, float *output, uint32_t num_samples);

#endif /* FX_CHIPTUNE_H */
