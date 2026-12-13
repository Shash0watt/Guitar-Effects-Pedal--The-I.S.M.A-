#ifndef FX_ARP_H
#define FX_ARP_H

/*
 * Arpeggiator: pitch-tracked musical arpeggiator pedal.
 *
 * Tracks the played guitar note via api/tuner/pitch.c (pitch_measure_fast)
 * and automatically steps through musical chord/octave intervals in sync
 * with a per-step synth pluck envelope and rhythmic echo tail.
 *
 * Settings:
 *   rate:   3.0 .. 16.0 Hz   (arpeggio step speed; 8 Hz = 16th notes @ 120 BPM)
 *   mode:   MAJOR, MINOR, FIFTH, OCTAVE
 *   voice:  SYNTH (warm resonant saw pluck), CHIP (8-bit pulse), BELL (sparkling chime)
 *   mix:    0 .. 100 %       (dry guitar <-> arpeggiator blend)
 *
 * Memory: needs ARP_ECHO_SAMPLES int16_t samples (~32 KB) from api/pedal's
 * shared effect_memory[] pool for the rhythmic echo wash.
 */

#include <stdbool.h>
#include <stdint.h>

#include "fx_common.h"

#define ARP_ECHO_SAMPLES    16384U  /* ~350 ms @ 46.875 kHz (power of 2) */

typedef enum {
    ARP_MODE_MAJOR = 0,     /* Root, M3, P5, Oct, P5, M3 */
    ARP_MODE_MINOR,         /* Root, m3, P5, Oct, P5, m3 */
    ARP_MODE_FIFTH,         /* Root, P5, Oct, Oct+P5, Oct, P5 */
    ARP_MODE_OCTAVE,        /* Root, +1 Oct, +2 Oct, +1 Oct */
    ARP_MODE_COUNT
} fx_arp_mode_t;

typedef enum {
    ARP_VOICE_SYNTH = 0,    /* Detuned PolyBLEP saw + resonant pluck LPF */
    ARP_VOICE_CHIP,         /* Classic 8-bit 25% NES pulse */
    ARP_VOICE_BELL,         /* Sparkling harmonic chime pluck */
    ARP_VOICE_COUNT
} fx_arp_voice_t;

typedef struct {
    float sample_rate;
    float inv_sample_rate;

    /* Parameters (updated from main loop). */
    float rate_hz;
    volatile uint8_t mode;
    volatile uint8_t voice;
    fx_smoothed_t mix;

    /* Tracked root pitch from pedal_poll_synth(). */
    volatile float target_hz;
    volatile bool  pitch_valid;
    float root_hz;
    float last_note_hz;

    /* Sidechain 180 Hz HPF so 60/120 Hz hum can't trigger phantom arpeggios. */
    float det_lp;
    float det_hpf_coeff;

    /* Guitar input gate + overall sustain envelope. */
    float env_raw;
    float env_attack;
    float env_release;
    float gate_env;
    float gate_open_coeff;
    float gate_close_coeff;
    bool  note_on;

    /* Step sequencer & per-step percussive pluck envelope. */
    float step_phase;
    float step_inc;
    uint8_t step_index;
    float step_env;
    float step_attack_coeff;
    float step_decay_coeff;
    bool  step_attacking;

    /* Dual-oscillator phases (detuned pair for lush SYNTH voice). */
    float phase_a;
    float phase_b;

    /* 2-pole SVF low-pass filter swept per step for Juno/Moog synth pluck. */
    float svf_low;
    float svf_band;

    /* Rhythmic damped echo (int16_t ring buffer). */
    int16_t *echo_buf;
    uint32_t echo_write;
    uint32_t echo_delay;
    float    echo_damp_coeff;
    float    echo_damp_state;
} fx_arp_t;

void fx_arp_init(fx_arp_t *state, float sample_rate, int16_t *buffer, uint32_t length);
void fx_arp_set_rate(fx_arp_t *state, float rate_hz);
void fx_arp_set_mode(fx_arp_t *state, fx_arp_mode_t mode);
void fx_arp_set_voice(fx_arp_t *state, fx_arp_voice_t voice);
void fx_arp_set_mix(fx_arp_t *state, float mix_percent);
void fx_arp_set_pitch(fx_arp_t *state, bool valid, float hz);
void fx_arp_process(fx_arp_t *state, const float *input, float *output, uint32_t num_samples);

#endif /* FX_ARP_H */
