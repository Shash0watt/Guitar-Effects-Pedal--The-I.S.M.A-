#include "fx_wah.h"

#include <string.h>

/* Classic Cry Baby / Vox sweep ranges (min Hz and sweep span in octaves). */
static const float WAH_MIN_HZ[WAH_RANGE_COUNT] = {
    [WAH_RANGE_CLASSIC] = 350.0f,   /* 350 .. 2300 Hz */
    [WAH_RANGE_DEEP]    = 240.0f,   /* 240 .. 1600 Hz */
    [WAH_RANGE_BRIGHT]  = 450.0f,   /* 450 .. 2900 Hz */
};
static const float WAH_OCTAVES[WAH_RANGE_COUNT] = {
    [WAH_RANGE_CLASSIC] = 2.7162072f,   /* log2(2300 / 350) */
    [WAH_RANGE_DEEP]    = 2.7369656f,   /* log2(1600 / 240) */
    [WAH_RANGE_BRIGHT]  = 2.6880560f,   /* log2(2900 / 450) */
};

/* Bandpass peak + subtle dry body: ~+4.4 dB peak at resonance and ~-16 dB
 * off-peak floor (~20 dB contrast), keeping low strings musical at heel down. */
#define WAH_DRY_FLOOR       0.16f
#define WAH_PEAK_GAIN       1.50f

/* Fast per-sample glide (~12 ms) removes 1 kHz ADC steps without adding lag. */
#define WAH_SWEEP_SMOOTH_HZ 40.0f
#define WAH_LIMIT_THRESH    0.85f

static inline __attribute__((always_inline)) float wah_soft_limit(float y)
{
    const float a = fabsf(y);
    if (a <= WAH_LIMIT_THRESH) { return y; }
    const float headroom = 1.0f - WAH_LIMIT_THRESH;
    const float excess = a - WAH_LIMIT_THRESH;
    const float limited = WAH_LIMIT_THRESH + headroom * excess / (excess + headroom);
    return (y < 0.0f) ? -limited : limited;
}

static void compute_targets(const fx_wah_t *state, float position, float *g_out, float *k_out)
{
    position = fx_clamp(position, 0.0f, 1.0f);
    const uint8_t range = (state->range < WAH_RANGE_COUNT) ? state->range : WAH_RANGE_CLASSIC;
    float hz = WAH_MIN_HZ[range] * exp2f(position * WAH_OCTAVES[range]);
    const float max_hz = 0.25f * state->sample_rate;
    if (hz > max_hz) { hz = max_hz; }

    /* w = pi * fc / fs (<= 0.20 rad at 46.875 kHz). 3-term Maclaurin series
     * for tan(w) is accurate to < 0.001% without calling tanf(). */
    const float w = 3.14159265f * hz / state->sample_rate;
    const float w2 = w * w;
    *g_out = w * (1.0f + w2 * (0.33333333f + w2 * 0.13333333f));

    /* Slightly broaden Q toward toe down (like a real inductor wah) so top
     * notes cut through without getting shrill. */
    const float q_toe = state->q_heel * 0.62f;
    const float q = state->q_heel + position * (q_toe - state->q_heel);
    *k_out = 1.0f / fx_clamp(q, 0.8f, 10.0f);
}

void fx_wah_init(fx_wah_t *state, float sample_rate)
{
    memset(state, 0, sizeof(*state));
    state->sample_rate = sample_rate;
    state->manual_position = 0.5f;
    state->last_position = -1.0f;
    state->q_heel = 4.5f;
    state->range = WAH_RANGE_CLASSIC;
    state->dirty = 1U;

    float g0, k0;
    compute_targets(state, state->manual_position, &g0, &k0);

    const float sweep_coeff = 1.0f - expf(-FX_TWO_PI * WAH_SWEEP_SMOOTH_HZ / sample_rate);
    state->g.target = state->g.current = g0;
    state->g.coefficient = sweep_coeff;
    state->k.target = state->k.current = k0;
    state->k.coefficient = sweep_coeff;

    fx_smoothed_init(&state->mix, sample_rate, 1.0f);
}

void fx_wah_set_manual_position(fx_wah_t *state, float sweep_percent)
{
    state->manual_position = fx_clamp(sweep_percent / 100.0f, 0.0f, 1.0f);
}

void fx_wah_set_q(fx_wah_t *state, float q)
{
    q = fx_clamp(q, 1.5f, 8.0f);
    if (fabsf(q - state->q_heel) > 1e-3f) {
        state->q_heel = q;
        state->dirty = 1U;
    }
}

void fx_wah_set_range(fx_wah_t *state, fx_wah_range_t range)
{
    const uint8_t clamped = (range < WAH_RANGE_COUNT) ? (uint8_t)range : (uint8_t)WAH_RANGE_CLASSIC;
    if (clamped != state->range) {
        state->range = clamped;
        state->dirty = 1U;
    }
}

void fx_wah_set_mix(fx_wah_t *state, float mix_percent)
{
    state->mix.target = fx_clamp(mix_percent / 100.0f, 0.0f, 1.0f);
}

void fx_wah_set_position(fx_wah_t *state, float position)
{
    position = fx_clamp(position, 0.0f, 1.0f);
    if (!state->dirty && fabsf(position - state->last_position) < 1e-4f) { return; }
    state->last_position = position;
    state->dirty = 0U;

    float g, k;
    compute_targets(state, position, &g, &k);
    state->g.target = g;
    state->k.target = k;
}

__attribute__((optimize("O2")))
void fx_wah_process(fx_wah_t *state, const float *input, float *output, uint32_t num_samples)
{
    for (uint32_t index = 0; index < num_samples; index++) {
        const float sample = input[index];
        const float g = fx_smoothed_next(&state->g);
        const float k = fx_smoothed_next(&state->k);
        const float mix = fx_smoothed_next(&state->mix);

        /* Cytomic / TPT state-variable filter */
        const float a1 = 1.0f / (1.0f + g * (g + k));
        const float a2 = g * a1;
        const float a3 = g * a2;

        const float v3 = sample - state->ic2eq;
        const float v1 = a1 * state->ic1eq + a2 * v3;
        const float v2 = state->ic2eq + a2 * state->ic1eq + a3 * v3;
        state->ic1eq = 2.0f * v1 - state->ic1eq;
        state->ic2eq = 2.0f * v2 - state->ic2eq;

        /* k * v1 is a 0 dB-peak bandpass centered at fc. */
        const float wah = wah_soft_limit(WAH_DRY_FLOOR * sample + WAH_PEAK_GAIN * (k * v1));
        output[index] = sample + mix * (wah - sample);
    }
}
