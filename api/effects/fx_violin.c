#include "fx_violin.h"

#include <string.h>

/* Bow swell & clean sustainer tuning (hum-immune sidechain detector) */
#define VIOLIN_SIDECHAIN_HPF_HZ     260.0f      /* 2-pole HPF: -25 dB @ 60 Hz, -14 dB @ 120 Hz */
#define VIOLIN_FAST_ATTACK_MS       1.5f
#define VIOLIN_FAST_RELEASE_MS      80.0f
#define VIOLIN_SLOW_ATTACK_MS       45.0f
#define VIOLIN_SLOW_RELEASE_MS      220.0f
#define VIOLIN_SWELL_TIME_MS        90.0f       /* completely erases guitar pick snap */
#define VIOLIN_RETRIGGER_LOCK_MS    130.0f
#define VIOLIN_GATE_ON_THRESH       0.0012f     /* ~-58 dBFS (post-180 Hz sidechain HPF) */
#define VIOLIN_GATE_OFF_THRESH      0.00055f    /* ~-65 dBFS */
#define VIOLIN_GATE_OPEN_MS         8.0f
#define VIOLIN_GATE_CLOSE_MS        120.0f      /* smooth decay into hall reverb */
#define VIOLIN_GAIN_EVERY_SAMPLES   8U
#define VIOLIN_GAIN_GLIDE_HZ        120.0f
#define VIOLIN_TARGET_LEVEL         0.16f
#define VIOLIN_MAX_SUSTAIN_GAIN     12.0f       /* +21.5 dB clean lift without boosting floor hum */
#define VIOLIN_MIN_SUSTAIN_GAIN     0.55f

/* Concert hall reverb tuning */
#define VIOLIN_COMB_FEEDBACK        0.855f      /* ~2.4 s lush concert hall decay */
#define VIOLIN_COMB_DAMP_HZ         3000.0f
#define VIOLIN_AP_GAIN              0.52f
#define VIOLIN_HALL_MIX             0.46f

#define VIOLIN_INT16_SCALE          32767.0f
#define VIOLIN_INV_INT16_SCALE      (1.0f / 32767.0f)

static float ms_coeff(float ms, float sample_rate)
{
    return 1.0f - expf(-1000.0f / (ms * sample_rate));
}

static inline __attribute__((always_inline)) int16_t float_to_i16(float x)
{
    x = fx_clamp(x, -1.0f, 1.0f);
    return (int16_t)(x * VIOLIN_INT16_SCALE);
}

void fx_violin_init(fx_violin_t *state, float sample_rate, void *memory, uint32_t memory_bytes)
{
    memset(state, 0, sizeof(*state));
    state->sample_rate = sample_rate;

    /* 2-pole sidechain hum rejection + envelopes & bow auto-swell */
    fx_biquad_high_pass(&state->det_hpf_coeff, sample_rate, VIOLIN_SIDECHAIN_HPF_HZ, 0.7071f);
    state->fast_attack               = ms_coeff(VIOLIN_FAST_ATTACK_MS, sample_rate);
    state->fast_release              = ms_coeff(VIOLIN_FAST_RELEASE_MS, sample_rate);
    state->slow_attack               = ms_coeff(VIOLIN_SLOW_ATTACK_MS, sample_rate);
    state->slow_release              = ms_coeff(VIOLIN_SLOW_RELEASE_MS, sample_rate);
    state->swell_step                = 1000.0f / (VIOLIN_SWELL_TIME_MS * sample_rate);
    state->retrigger_lockout_samples = (uint32_t)(VIOLIN_RETRIGGER_LOCK_MS * 0.001f * sample_rate);
    state->gate_open_coeff           = ms_coeff(VIOLIN_GATE_OPEN_MS, sample_rate);
    state->gate_close_coeff          = ms_coeff(VIOLIN_GATE_CLOSE_MS, sample_rate);

    fx_smoothed_init(&state->sustain_gain, sample_rate, 1.0f);
    state->sustain_gain.coefficient = fx_one_pole_coefficient(VIOLIN_GAIN_GLIDE_HZ, sample_rate);

    /* Stradivarius violin wood-body formant bank */
    fx_biquad_high_pass(&state->body_coeff[0], sample_rate, 180.0f, 0.75f);         /* violin G3 floor */
    fx_biquad_peaking(&state->body_coeff[1],   sample_rate, 290.0f, 2.0f,  3.5f);   /* A0 air cavity */
    fx_biquad_peaking(&state->body_coeff[2],   sample_rate, 530.0f, 2.2f,  3.0f);   /* B1 wood body */
    fx_biquad_peaking(&state->body_coeff[3],   sample_rate, 1050.0f, 1.4f, -3.5f);  /* remove guitar honk */
    fx_biquad_peaking(&state->body_coeff[4],   sample_rate, 2650.0f, 1.8f,  4.5f);  /* violin bridge hill */
    state->silk_lpf_coeff = fx_one_pole_coefficient(5600.0f, sample_rate);

    /* 3-voice bowed string ensemble + gentle vibrato */
    float max_c = (float)(VIOLIN_CHORUS_SAMPLES - 8U);
    state->center_a = fx_clamp(8.5f  * 0.001f * sample_rate, 8.0f, max_c * 0.45f);
    state->depth_a  = fx_clamp(1.6f  * 0.001f * sample_rate, 0.0f, state->center_a - 2.0f);
    state->step_a   = 0.68f / sample_rate;
    state->phase_a  = 0.0f;

    state->center_b = fx_clamp(14.5f * 0.001f * sample_rate, 8.0f, max_c * 0.65f);
    state->depth_b  = fx_clamp(2.0f  * 0.001f * sample_rate, 0.0f, state->center_b - 2.0f);
    state->step_b   = 1.07f / sample_rate;
    state->phase_b  = 0.37f;

    state->center_v = fx_clamp(5.0f  * 0.001f * sample_rate, 4.0f, max_c * 0.25f);
    state->depth_v  = fx_clamp(0.18f * 0.001f * sample_rate, 0.0f, state->center_v - 2.0f);
    state->step_v   = 5.15f / sample_rate;
    state->phase_v  = 0.61f;

    state->comb_damp_coeff = fx_one_pole_coefficient(VIOLIN_COMB_DAMP_HZ, sample_rate);

    /* Slice shared effect_memory[] into chorus float buffer + int16 hall reverb buffers */
    if (memory && memory_bytes >= VIOLIN_MEMORY_BYTES) {
        memset(memory, 0, VIOLIN_MEMORY_BYTES);
        uint8_t *ptr = (uint8_t *)memory;

        state->chorus_line.buffer = (float *)ptr;
        state->chorus_line.length = VIOLIN_CHORUS_SAMPLES;
        ptr += VIOLIN_CHORUS_SAMPLES * sizeof(float);

        int16_t *hall = (int16_t *)ptr;
        static const uint32_t COMB_LENS[VIOLIN_COMBS] = {
            VIOLIN_COMB0_LEN, VIOLIN_COMB1_LEN, VIOLIN_COMB2_LEN, VIOLIN_COMB3_LEN
        };
        static const uint32_t AP_LENS[VIOLIN_ALLPASSES] = {
            VIOLIN_AP0_LEN, VIOLIN_AP1_LEN
        };
        for (uint32_t c = 0; c < VIOLIN_COMBS; c++) {
            state->comb_buf[c] = hall;
            state->comb_len[c] = COMB_LENS[c];
            hall += COMB_LENS[c];
        }
        for (uint32_t a = 0; a < VIOLIN_ALLPASSES; a++) {
            state->ap_buf[a] = hall;
            state->ap_len[a] = AP_LENS[a];
            hall += AP_LENS[a];
        }
    }
}

__attribute__((optimize("O2")))
void fx_violin_process(fx_violin_t *state, const float *input, float *output, uint32_t num_samples)
{
    for (uint32_t index = 0; index < num_samples; index++) {
        float x = input[index];
        /* 2-pole 260 Hz sidechain HPF: detector ignores 60/120 Hz mains hum */
        float det = fx_biquad_process(&state->det_hpf_coeff, &state->det_hpf_state, x);
        float mag = fabsf(det);

        /* 1. Envelope followers + pick-onset bow auto-swell */
        float frate = (mag > state->env_fast) ? state->fast_attack : state->fast_release;
        state->env_fast += frate * (mag - state->env_fast);

        float srate = (mag > state->env_slow) ? state->slow_attack : state->slow_release;
        state->env_slow += srate * (mag - state->env_slow);

        if (state->retrigger_lockout > 0U) {
            state->retrigger_lockout--;
        }

        bool was_active = state->note_active;
        if (state->note_active) {
            if (state->env_fast < VIOLIN_GATE_OFF_THRESH) state->note_active = false;
        } else {
            if (state->env_fast > VIOLIN_GATE_ON_THRESH) state->note_active = true;
        }

        /* Trigger a fresh bow fade-in on note start OR sharp new pick over ringing strings */
        bool fresh_note = state->note_active && !was_active;
        bool fresh_pick = state->note_active && (state->retrigger_lockout == 0U)
                          && (state->env_fast > 2.4f * state->env_slow)
                          && (state->env_fast > 0.0025f);
        if (fresh_note || fresh_pick) {
            state->swell_pos = 0.0f;
            state->retrigger_lockout = state->retrigger_lockout_samples;
        }

        if (state->note_active) {
            state->swell_pos += state->swell_step;
            if (state->swell_pos > 1.0f) state->swell_pos = 1.0f;
        } else {
            state->swell_pos = 0.0f;
        }

        float gate_target = state->note_active ? 1.0f : 0.0f;
        float grate = state->note_active ? state->gate_open_coeff : state->gate_close_coeff;
        state->gate_env += grate * (gate_target - state->gate_env);

        /* Transparent clean sustain leveling (no distortion/clipping) */
        if (state->gain_countdown == 0U) {
            state->gain_countdown = VIOLIN_GAIN_EVERY_SAMPLES;
            float env_ref = (state->env_slow > state->env_fast) ? state->env_slow : state->env_fast;
            float lift = VIOLIN_TARGET_LEVEL / (env_ref + 0.006f);
            lift = fx_clamp(lift, VIOLIN_MIN_SUSTAIN_GAIN, VIOLIN_MAX_SUSTAIN_GAIN);
            /* Quadratic bow fade-in erases the sharp pick attack completely */
            float bow_gain = state->swell_pos * state->swell_pos;
            state->sustain_gain.target = lift * bow_gain * state->gate_env;
        }
        state->gain_countdown--;

        float y = x * fx_smoothed_next(&state->sustain_gain);

        /* 2. Stradivarius violin wood-body formant bank */
        for (uint32_t s = 0; s < VIOLIN_BODY_STAGES; s++) {
            y = fx_biquad_process(&state->body_coeff[s], &state->body_state[s], y);
        }
        state->silk_lpf_state += state->silk_lpf_coeff * (y - state->silk_lpf_state);
        y = state->silk_lpf_state * 0.85f;

        /* 3. Bowed string ensemble chorus + subtle vibrato */
        if (state->chorus_line.buffer) {
            fx_delay_line_write(&state->chorus_line, y);
            float la = fx_fast_sine(fx_phase_advance(&state->phase_a, state->step_a));
            float lb = fx_fast_sine(fx_phase_advance(&state->phase_b, state->step_b));
            float lv = fx_fast_sine(fx_phase_advance(&state->phase_v, state->step_v));

            float tap_a = fx_delay_line_read(&state->chorus_line, state->center_a + la * state->depth_a);
            float tap_b = fx_delay_line_read(&state->chorus_line, state->center_b + lb * state->depth_b);
            float tap_v = fx_delay_line_read(&state->chorus_line, state->center_v + lv * state->depth_v);

            /* Blend vibrato lead + two detuned ensemble violin voices */
            y = 0.44f * tap_v + 0.30f * tap_a + 0.26f * tap_b;
        }

        /* 4. Lush warm concert hall reverb (4 parallel damped combs -> 2 all-passes) */
        float out = y;
        if (state->comb_buf[0]) {
            float hall_in = y * 0.30f;
            float comb_sum = 0.0f;
            for (uint32_t c = 0; c < VIOLIN_COMBS; c++) {
                uint32_t idx = state->comb_idx[c];
                float delayed = (float)state->comb_buf[c][idx] * VIOLIN_INV_INT16_SCALE;
                state->comb_damp[c] += state->comb_damp_coeff * (delayed - state->comb_damp[c]);
                state->comb_buf[c][idx] = float_to_i16(hall_in + VIOLIN_COMB_FEEDBACK * state->comb_damp[c]);
                if (++idx == state->comb_len[c]) idx = 0U;
                state->comb_idx[c] = idx;
                comb_sum += delayed;
            }

            float wet = comb_sum;
            for (uint32_t a = 0; a < VIOLIN_ALLPASSES; a++) {
                uint32_t idx = state->ap_idx[a];
                float delayed = (float)state->ap_buf[a][idx] * VIOLIN_INV_INT16_SCALE;
                float v = wet + VIOLIN_AP_GAIN * delayed;
                state->ap_buf[a][idx] = float_to_i16(v);
                if (++idx == state->ap_len[a]) idx = 0U;
                state->ap_idx[a] = idx;
                wet = delayed - VIOLIN_AP_GAIN * v;
            }

            out = y + VIOLIN_HALL_MIX * wet;
        }

        output[index] = fx_soft_clip(out * 1.50f);
    }
}
