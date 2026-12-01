#include "fx_biquad.h"

/* Every design ends by dividing through by a0, so a0 = 1 in the filter. */
static void store(fx_biquad_coefficients_t *c, float b0, float b1, float b2,
                  float a0, float a1, float a2)
{
    c->b0 = b0 / a0; c->b1 = b1 / a0; c->b2 = b2 / a0;
    c->a1 = a1 / a0; c->a2 = a2 / a0;
}

void fx_biquad_low_pass(fx_biquad_coefficients_t *c, float sample_rate, float hz, float q)
{
    float w = FX_TWO_PI * hz / sample_rate;
    float cos_w = cosf(w), alpha = sinf(w) / (2.0f * q);
    store(c, (1.0f - cos_w) / 2.0f, 1.0f - cos_w, (1.0f - cos_w) / 2.0f,
          1.0f + alpha, -2.0f * cos_w, 1.0f - alpha);
}

void fx_biquad_peaking(fx_biquad_coefficients_t *c, float sample_rate, float hz, float q, float gain_db)
{
    float a = powf(10.0f, gain_db / 40.0f);
    float w = FX_TWO_PI * hz / sample_rate;
    float cos_w = cosf(w), alpha = sinf(w) / (2.0f * q);
    store(c, 1.0f + alpha * a, -2.0f * cos_w, 1.0f - alpha * a,
          1.0f + alpha / a, -2.0f * cos_w, 1.0f - alpha / a);
}

/* Shelves with slope S = 1: as steep as they go without a bump. */
void fx_biquad_low_shelf(fx_biquad_coefficients_t *c, float sample_rate, float hz, float gain_db)
{
    float a = powf(10.0f, gain_db / 40.0f);
    float w = FX_TWO_PI * hz / sample_rate;
    float cos_w = cosf(w), alpha = sinf(w) / 2.0f * sqrtf(2.0f);
    float root = 2.0f * sqrtf(a) * alpha;
    store(c, a * ((a + 1.0f) - (a - 1.0f) * cos_w + root),
             2.0f * a * ((a - 1.0f) - (a + 1.0f) * cos_w),
             a * ((a + 1.0f) - (a - 1.0f) * cos_w - root),
             (a + 1.0f) + (a - 1.0f) * cos_w + root,
             -2.0f * ((a - 1.0f) + (a + 1.0f) * cos_w),
             (a + 1.0f) + (a - 1.0f) * cos_w - root);
}

void fx_biquad_high_shelf(fx_biquad_coefficients_t *c, float sample_rate, float hz, float gain_db)
{
    float a = powf(10.0f, gain_db / 40.0f);
    float w = FX_TWO_PI * hz / sample_rate;
    float cos_w = cosf(w), alpha = sinf(w) / 2.0f * sqrtf(2.0f);
    float root = 2.0f * sqrtf(a) * alpha;
    store(c, a * ((a + 1.0f) + (a - 1.0f) * cos_w + root),
             -2.0f * a * ((a - 1.0f) + (a + 1.0f) * cos_w),
             a * ((a + 1.0f) + (a - 1.0f) * cos_w - root),
             (a + 1.0f) - (a - 1.0f) * cos_w + root,
             2.0f * ((a - 1.0f) - (a + 1.0f) * cos_w),
             (a + 1.0f) - (a - 1.0f) * cos_w - root);
}
