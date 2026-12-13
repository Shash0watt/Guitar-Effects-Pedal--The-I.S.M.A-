#include "fx_arp.h"

#include <string.h>

#define ARP_SIDECHAIN_HPF_HZ    180.0f      /* detector ignores 60/120 Hz mains hum */
#define ARP_ENV_ATTACK_MS       1.5f
#define ARP_ENV_RELEASE_MS      55.0f
#define ARP_NOTE_ON_THRESH      0.0012f     /* ~-58 dBFS (post-180 Hz sidechain HPF) */
#define ARP_NOTE_OFF_THRESH     0.00055f    /* ~-65 dBFS */
#define ARP_GATE_OPEN_MS        4.0f
#define ARP_GATE_CLOSE_MS       60.0f

#define ARP_STEP_ATTACK_MS      2.5f
#define ARP_ECHO_FEEDBACK       0.38f
#define ARP_ECHO_DAMP_HZ        3200.0f
#define ARP_ECHO_WET            0.36f
#define ARP_ECHO_MASK           (ARP_ECHO_SAMPLES - 1U)

#define ARP_INT16_SCALE         32767.0f
#define ARP_INV_INT16_SCALE     (1.0f / 32767.0f)

_Static_assert((ARP_ECHO_SAMPLES & ARP_ECHO_MASK) == 0U, "arp echo buffer must be power of 2");

/* Precomputed frequency ratios 2^(semitones/12) for zero-powf step lookups. */
#define SEMI_0   1.0000000f     /* Root */
#define SEMI_3   1.1892071f     /* Minor 3rd */
#define SEMI_4   1.2599210f     /* Major 3rd */
#define SEMI_7   1.4983071f     /* Perfect 5th */
#define SEMI_12  2.0000000f     /* +1 Octave */
#define SEMI_19  2.9966142f     /* +1 Octave + 5th */
#define SEMI_24  4.0000000f     /* +2 Octaves */

#define ARP_MAX_STEPS 6U

typedef struct {
    uint8_t length;
    float   ratios[ARP_MAX_STEPS];
} arp_pattern_t;

static const arp_pattern_t ARP_PATTERNS[ARP_MODE_COUNT] = {
    [ARP_MODE_MAJOR]  = { 6U, { SEMI_0, SEMI_4,  SEMI_7,  SEMI_12, SEMI_7,  SEMI_4 } },
    [ARP_MODE_MINOR]  = { 6U, { SEMI_0, SEMI_3,  SEMI_7,  SEMI_12, SEMI_7,  SEMI_3 } },
    [ARP_MODE_FIFTH]  = { 6U, { SEMI_0, SEMI_7,  SEMI_12, SEMI_19, SEMI_12, SEMI_7 } },
    [ARP_MODE_OCTAVE] = { 4U, { SEMI_0, SEMI_12, SEMI_24, SEMI_12, SEMI_0,  SEMI_0 } },
};

static float ms_coeff(float ms, float sample_rate)
{
    return 1.0f - expf(-1000.0f / (ms * sample_rate));
}

static inline __attribute__((always_inline)) float poly_blep(float t, float dt)
{
    if (t < dt) {
        t /= dt;
        return t + t - t * t - 1.0f;
    } else if (t > 1.0f - dt) {
        t = (t - 1.0f) / dt;
        return t * t + t + t + 1.0f;
    }
    return 0.0f;
}

static inline __attribute__((always_inline)) int16_t float_to_i16(float x)
{
    x = fx_clamp(x, -1.0f, 1.0f);
    return (int16_t)(x * ARP_INT16_SCALE);
}

static void update_echo_delay(fx_arp_t *state)
{
    /* Dotted-eighth style sync (1.5 steps) clamped cleanly inside the echo buffer. */
    float delay_sec = 1.5f / state->rate_hz;
    uint32_t samples = (uint32_t)(delay_sec * state->sample_rate);
    if (samples < 64U) samples = 64U;
    if (samples >= ARP_ECHO_SAMPLES) samples = ARP_ECHO_SAMPLES - 1U;
    state->echo_delay = samples;
}

void fx_arp_init(fx_arp_t *state, float sample_rate, int16_t *buffer, uint32_t length)
{
    memset(state, 0, sizeof(*state));
    state->sample_rate     = sample_rate;
    state->inv_sample_rate = 1.0f / sample_rate;

    state->target_hz    = 220.0f;
    state->root_hz      = 220.0f;
    state->last_note_hz = 220.0f;

    state->det_hpf_coeff     = fx_one_pole_coefficient(ARP_SIDECHAIN_HPF_HZ, sample_rate);
    state->env_attack        = ms_coeff(ARP_ENV_ATTACK_MS, sample_rate);
    state->env_release       = ms_coeff(ARP_ENV_RELEASE_MS, sample_rate);
    state->gate_open_coeff   = ms_coeff(ARP_GATE_OPEN_MS, sample_rate);
    state->gate_close_coeff  = ms_coeff(ARP_GATE_CLOSE_MS, sample_rate);
    state->step_attack_coeff = ms_coeff(ARP_STEP_ATTACK_MS, sample_rate);

    fx_smoothed_init(&state->mix, sample_rate, 0.80f);
    fx_arp_set_rate(state, 8.0f);
    fx_arp_set_mode(state, ARP_MODE_MINOR);
    fx_arp_set_voice(state, ARP_VOICE_SYNTH);
    fx_arp_set_mix(state, 80.0f);
    fx_smoothed_skip_to_target(&state->mix);

    if (buffer && length >= ARP_ECHO_SAMPLES) {
        memset(buffer, 0, ARP_ECHO_SAMPLES * sizeof(int16_t));
        state->echo_buf = buffer;
    }
    state->echo_damp_coeff = fx_one_pole_coefficient(ARP_ECHO_DAMP_HZ, sample_rate);
}

void fx_arp_set_rate(fx_arp_t *state, float rate_hz)
{
    rate_hz = fx_clamp(rate_hz, 2.0f, 20.0f);
    state->rate_hz  = rate_hz;
    state->step_inc = rate_hz * state->inv_sample_rate;
    /* Step decay scales with tempo so notes stay crisp at fast rates & lush at slow rates. */
    float decay_ms = fx_clamp(650.0f / rate_hz, 35.0f, 220.0f);
    state->step_decay_coeff = ms_coeff(decay_ms, state->sample_rate);
    update_echo_delay(state);
}

void fx_arp_set_mode(fx_arp_t *state, fx_arp_mode_t mode)
{
    if (mode >= ARP_MODE_COUNT) mode = ARP_MODE_MINOR;
    state->mode = (uint8_t)mode;
}

void fx_arp_set_voice(fx_arp_t *state, fx_arp_voice_t voice)
{
    if (voice >= ARP_VOICE_COUNT) voice = ARP_VOICE_SYNTH;
    state->voice = (uint8_t)voice;
}

void fx_arp_set_mix(fx_arp_t *state, float mix_percent)
{
    state->mix.target = fx_clamp(mix_percent / 100.0f, 0.0f, 1.0f);
}

void fx_arp_set_pitch(fx_arp_t *state, bool valid, float hz)
{
    if (valid && hz >= 60.0f && hz <= 1200.0f) {
        state->target_hz = hz;
        state->pitch_valid = true;
    } else if (!valid) {
        state->pitch_valid = false;
    }
}

__attribute__((optimize("O2")))
void fx_arp_process(fx_arp_t *state, const float *input, float *output, uint32_t num_samples)
{
    const float inv_sr = state->inv_sample_rate;

    for (uint32_t index = 0; index < num_samples; index++) {
        float x = input[index];

        /* 1. Hum-immune envelope gate from live guitar input */
        state->det_lp += state->det_hpf_coeff * (x - state->det_lp);
        float mag = fabsf(x - state->det_lp);
        float erate = (mag > state->env_raw) ? state->env_attack : state->env_release;
        state->env_raw += erate * (mag - state->env_raw);

        bool prev_on = state->note_on;
        if (state->note_on) {
            if (state->env_raw < ARP_NOTE_OFF_THRESH) state->note_on = false;
        } else {
            if (state->env_raw > ARP_NOTE_ON_THRESH && state->pitch_valid) state->note_on = true;
        }

        /* Restart arpeggio cleanly on Step 0 (Root) when a fresh note starts or pitch jumps */
        float target = state->target_hz;
        bool pitch_jumped = state->note_on && (target < state->last_note_hz * 0.93f || target > state->last_note_hz * 1.075f);
        if ((state->note_on && !prev_on) || pitch_jumped) {
            state->root_hz        = target;
            state->last_note_hz   = target;
            state->step_index     = 0U;
            state->step_phase     = 0.0f;
            state->step_env       = 0.0f;
            state->step_attacking = true;
        } else if (state->note_on) {
            /* Gentle tracking of bends/vibrato without restarting the pattern */
            state->root_hz += 0.002f * (target - state->root_hz);
        }

        float gate_target = state->note_on ? 1.0f : 0.0f;
        float grate = state->note_on ? state->gate_open_coeff : state->gate_close_coeff;
        state->gate_env += grate * (gate_target - state->gate_env);

        /* 2. Step sequencer clock + per-step pluck envelope */
        const arp_pattern_t *pat = &ARP_PATTERNS[state->mode < ARP_MODE_COUNT ? state->mode : 0U];
        float dry_arp = 0.0f;

        if (state->gate_env > 1e-5f) {
            state->step_phase += state->step_inc;
            if (state->step_phase >= 1.0f) {
                state->step_phase -= 1.0f;
                state->step_index++;
                if (state->step_index >= pat->length) state->step_index = 0U;
                state->step_attacking = true;
            }

            if (state->step_attacking) {
                state->step_env += state->step_attack_coeff * (1.05f - state->step_env);
                if (state->step_env >= 0.98f) {
                    state->step_env = 1.0f;
                    state->step_attacking = false;
                }
            } else {
                state->step_env -= state->step_decay_coeff * state->step_env;
            }

            uint8_t step = (state->step_index < pat->length) ? state->step_index : 0U;
            float freq = state->root_hz * pat->ratios[step];
            /* Guard upper frequency well below Nyquist */
            if (freq > 6000.0f) freq *= 0.5f;

            float dt = freq * inv_sr;
            float pa = fx_phase_advance(&state->phase_a, dt);
            float voice = 0.0f;

            switch (state->voice) {
            case ARP_VOICE_CHIP: {
                /* Crisp 8-bit NES 25% duty pulse */
                const float duty = 0.25f;
                float pulse = (pa < duty) ? 1.0f : -1.0f;
                pulse += poly_blep(pa, dt);
                float ps = pa - duty;
                if (ps < 0.0f) ps += 1.0f;
                pulse -= poly_blep(ps, dt);
                voice = (pulse + 0.5f) * 0.52f;
                break;
            }
            case ARP_VOICE_BELL: {
                /* Sparkling crystalline bell chime (harmonics decay faster than fundamental) */
                float pb = fx_phase_advance(&state->phase_b, (freq * 2.002f) * inv_sr);
                float h1 = fx_fast_sine(pa);
                float h2 = fx_fast_sine(pb);
                float h3_phase = pa * 3.0f;
                h3_phase -= (float)((int)h3_phase);
                float h3 = fx_fast_sine(h3_phase);
                float shimmer = state->step_env * state->step_env;
                voice = 0.60f * h1 + 0.30f * shimmer * h2 + 0.18f * shimmer * h3;
                break;
            }
            case ARP_VOICE_SYNTH:
            default: {
                /* Warm detuned analog saw pair through a per-step resonant SVF pluck filter */
                float dt_b = (freq * 1.0045f) * inv_sr;
                float pb = fx_phase_advance(&state->phase_b, dt_b);
                float saw_a = (2.0f * pa - 1.0f) - poly_blep(pa, dt);
                float saw_b = (2.0f * pb - 1.0f) - poly_blep(pb, dt_b);
                float raw = 0.5f * (saw_a + saw_b);

                /* Sweep SVF cutoff from ~550 Hz up to ~4.2 kHz on each step pluck */
                float f = 0.075f + 0.44f * (state->step_env * state->step_env);
                const float q_damp = 0.58f;     /* warm analog resonance without self-oscillation */
                state->svf_low  += f * state->svf_band;
                float high       = raw - state->svf_low - q_damp * state->svf_band;
                state->svf_band += f * high;
                voice = state->svf_low * 0.65f;
                break;
            }
            }

            dry_arp = voice * state->step_env * state->gate_env * 0.62f;
        }

        /* 3. Tempo-synced damped echo wash (power-of-2 bitmask, zero UDIV) */
        float wet_arp = dry_arp;
        if (state->echo_buf) {
            uint32_t w = state->echo_write;
            uint32_t r = (w - state->echo_delay) & ARP_ECHO_MASK;
            float tap = (float)state->echo_buf[r] * ARP_INV_INT16_SCALE;
            state->echo_damp_state += state->echo_damp_coeff * (tap - state->echo_damp_state);
            state->echo_buf[w] = float_to_i16(dry_arp + ARP_ECHO_FEEDBACK * state->echo_damp_state);
            state->echo_write = (w + 1U) & ARP_ECHO_MASK;
            wet_arp = dry_arp + ARP_ECHO_WET * tap;
        }

        /* Blend dry guitar and arpeggiator */
        float mix = fx_smoothed_next(&state->mix);
        float out = x * (1.0f - mix) + wet_arp * mix;
        output[index] = fx_soft_clip(out * 1.15f);
    }
}
