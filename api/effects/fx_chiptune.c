#include "fx_chiptune.h"

#include <string.h>

#define CHIP_SIDECHAIN_HPF_HZ   180.0f      /* detector ignores 60/120 Hz mains hum */
#define CHIP_ENV_ATTACK_MS      1.2f
#define CHIP_ENV_RELEASE_MS     40.0f
#define CHIP_NOTE_ON_THRESH     0.0012f     /* ~-58 dBFS (post-180 Hz sidechain HPF) */
#define CHIP_NOTE_OFF_THRESH    0.00055f    /* ~-65 dBFS */
#define CHIP_AMP_ATTACK_MS      2.0f        /* razor-sharp retro note start */
#define CHIP_AMP_RELEASE_MS     28.0f       /* crisp arcade cutoff */

#define CHIP_ECHO_MASK          (CHIPTUNE_ECHO_SAMPLES - 1U)
_Static_assert((CHIPTUNE_ECHO_SAMPLES & CHIP_ECHO_MASK) == 0U, "echo buffer must be power of 2");
#define CHIP_HOLD_VIB_MS        180.0f

#define CHIP_PWM_RATE_HZ        2.4f
#define CHIP_VIB_RATE_HZ        6.2f
#define CHIP_VIB_DEPTH          0.0065f     /* +-11 cents classic NES vibrato */

#define CHIP_ECHO_MS            155.0f
#define CHIP_ECHO_FEEDBACK      0.30f
#define CHIP_ECHO_WET           0.26f

#define CHIP_INT16_SCALE        32767.0f
#define CHIP_INV_INT16_SCALE    (1.0f / 32767.0f)

static float ms_coeff(float ms, float sample_rate)
{
    return 1.0f - expf(-1000.0f / (ms * sample_rate));
}

/* PolyBLEP residual to anti-alias pulse wave edges at phase 0 and duty. */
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
    return (int16_t)(x * CHIP_INT16_SCALE);
}

void fx_chiptune_init(fx_chiptune_t *state, float sample_rate, int16_t *buffer, uint32_t length)
{
    memset(state, 0, sizeof(*state));
    state->sample_rate     = sample_rate;
    state->inv_sample_rate = 1.0f / sample_rate;

    state->target_hz         = 220.0f;
    state->current_hz        = 220.0f;
    state->pitch_glide_coeff = ms_coeff(1.5f, sample_rate);

    state->det_hpf_coeff = fx_one_pole_coefficient(CHIP_SIDECHAIN_HPF_HZ, sample_rate);
    state->env_attack    = ms_coeff(CHIP_ENV_ATTACK_MS, sample_rate);
    state->env_release = ms_coeff(CHIP_ENV_RELEASE_MS, sample_rate);
    state->amp_attack  = ms_coeff(CHIP_AMP_ATTACK_MS, sample_rate);
    state->amp_release = ms_coeff(CHIP_AMP_RELEASE_MS, sample_rate);
    state->hold_attack = ms_coeff(CHIP_HOLD_VIB_MS, sample_rate);

    state->pwm_step   = CHIP_PWM_RATE_HZ / sample_rate;
    state->vib_step   = CHIP_VIB_RATE_HZ / sample_rate;
    state->tone_coeff = fx_one_pole_coefficient(7500.0f, sample_rate);

    if (buffer && length >= CHIPTUNE_ECHO_SAMPLES) {
        memset(buffer, 0, CHIPTUNE_ECHO_SAMPLES * sizeof(int16_t));
        state->echo_buf = buffer;
    }
    uint32_t d = (uint32_t)(CHIP_ECHO_MS * 0.001f * sample_rate);
    if (d >= CHIPTUNE_ECHO_SAMPLES) d = CHIPTUNE_ECHO_SAMPLES - 1U;
    state->echo_delay = d;
}

void fx_chiptune_set_pitch(fx_chiptune_t *state, bool valid, float hz)
{
    if (valid && hz >= 60.0f && hz <= 1200.0f) {
        state->target_hz = hz;
        state->pitch_valid = true;
    } else if (!valid) {
        state->pitch_valid = false;
    }
}

__attribute__((optimize("O2")))
void fx_chiptune_process(fx_chiptune_t *state, const float *input, float *output, uint32_t num_samples)
{
    const float inv_sr = state->inv_sample_rate;

    for (uint32_t index = 0; index < num_samples; index++) {
        /* 1. Hum-immune envelope gate from live guitar input */
        float x = input[index];
        state->det_lp += state->det_hpf_coeff * (x - state->det_lp);
        float mag = fabsf(x - state->det_lp);
        float erate = (mag > state->env_raw) ? state->env_attack : state->env_release;
        state->env_raw += erate * (mag - state->env_raw);

        bool prev_on = state->note_on;
        if (state->note_on) {
            if (state->env_raw < CHIP_NOTE_OFF_THRESH) state->note_on = false;
        } else {
            if (state->env_raw > CHIP_NOTE_ON_THRESH && state->pitch_valid) state->note_on = true;
        }
        if (state->note_on && !prev_on) {
            state->hold_env = 0.0f;
            if (state->amp_env < 0.08f) {
                state->current_hz = state->target_hz;
            }
        }

        float amp_target = state->note_on ? 1.0f : 0.0f;
        float arate = state->note_on ? state->amp_attack : state->amp_release;
        state->amp_env += arate * (amp_target - state->amp_env);
        state->hold_env += state->hold_attack * (amp_target - state->hold_env);

        /* 2. Synthesize 8-bit voices only while audible (saves ISR cycles during pauses) */
        float dry = 0.0f;
        if (state->amp_env > 1e-5f) {
            state->current_hz += state->pitch_glide_coeff * (state->target_hz - state->current_hz);
            float vib = fx_fast_sine(fx_phase_advance(&state->vib_phase, state->vib_step));
            float freq = state->current_hz * (1.0f + CHIP_VIB_DEPTH * state->hold_env * vib);

            float lead_hz = (freq < 140.0f) ? (freq * 2.0f) : freq;
            float dt = lead_hz * inv_sr;
            float p = fx_phase_advance(&state->phase_pulse, dt);

            float pwm = fx_fast_sine(fx_phase_advance(&state->pwm_phase, state->pwm_step));
            float duty = 0.27f + 0.05f * pwm;

            float pulse = (p < duty) ? 1.0f : -1.0f;
            pulse += poly_blep(p, dt);
            float p_shifted = p - duty;
            if (p_shifted < 0.0f) p_shifted += 1.0f;
            pulse -= poly_blep(p_shifted, dt);
            pulse -= (2.0f * duty - 1.0f);

            float ps = fx_phase_advance(&state->phase_sub, (lead_hz * 0.5f) * inv_sr);
            float tri = fx_triangle(ps);
            float tri_4bit = (float)((int)(tri * 7.5f)) * (1.0f / 7.5f);

            float voice = (0.56f * pulse + 0.44f * tri_4bit) * state->amp_env;
            state->tone_state += state->tone_coeff * (voice - state->tone_state);
            dry = state->tone_state * 0.42f;
        }

        /* 3. Crisp retro slapback echo (power-of-2 bitmask, zero UDIV) */
        float out = dry;
        if (state->echo_buf) {
            uint32_t w = state->echo_write;
            uint32_t r = (w - state->echo_delay) & CHIP_ECHO_MASK;
            float tap = (float)state->echo_buf[r] * CHIP_INV_INT16_SCALE;
            state->echo_buf[w] = float_to_i16(dry + CHIP_ECHO_FEEDBACK * tap);
            state->echo_write = (w + 1U) & CHIP_ECHO_MASK;
            out = dry + CHIP_ECHO_WET * tap;
        }

        output[index] = fx_soft_clip(out * 1.15f);
    }
}
