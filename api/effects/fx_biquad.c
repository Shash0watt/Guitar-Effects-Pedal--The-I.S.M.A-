#include "fx_biquad.h"

#define BIQUAD_TWO_PI 6.28318530717958647692

/* Designs run only at init or on knob changes, never per sample, so doing the
 * trig in double avoids precision loss in 1 - cos(w) for low-frequency filters
 * (like 60 Hz hum notches at 46.875 kHz). Every design divides through by a0. */
static void store(fx_biquad_coefficients_t *c, double b0, double b1, double b2,
                  double a0, double a1, double a2)
{
    c->b0 = (float)(b0 / a0); c->b1 = (float)(b1 / a0); c->b2 = (float)(b2 / a0);
    c->a1 = (float)(a1 / a0); c->a2 = (float)(a2 / a0);
}

void fx_biquad_low_pass(fx_biquad_coefficients_t *c, float sample_rate, float hz, float q)
{
    double w = BIQUAD_TWO_PI * (double)hz / (double)sample_rate;
    double cos_w = cos(w), alpha = sin(w) / (2.0 * (double)q);
    store(c, (1.0 - cos_w) / 2.0, 1.0 - cos_w, (1.0 - cos_w) / 2.0,
          1.0 + alpha, -2.0 * cos_w, 1.0 - alpha);
}

void fx_biquad_high_pass(fx_biquad_coefficients_t *c, float sample_rate, float hz, float q)
{
    double w = BIQUAD_TWO_PI * (double)hz / (double)sample_rate;
    double cos_w = cos(w), alpha = sin(w) / (2.0 * (double)q);
    store(c, (1.0 + cos_w) / 2.0, -(1.0 + cos_w), (1.0 + cos_w) / 2.0,
          1.0 + alpha, -2.0 * cos_w, 1.0 - alpha);
}

void fx_biquad_notch(fx_biquad_coefficients_t *c, float sample_rate, float hz, float q)
{
    double w = BIQUAD_TWO_PI * (double)hz / (double)sample_rate;
    double cos_w = cos(w), alpha = sin(w) / (2.0 * (double)q);
    store(c, 1.0, -2.0 * cos_w, 1.0,
          1.0 + alpha, -2.0 * cos_w, 1.0 - alpha);
}

void fx_biquad_peaking(fx_biquad_coefficients_t *c, float sample_rate, float hz, float q, float gain_db)
{
    double a = pow(10.0, (double)gain_db / 40.0);
    double w = BIQUAD_TWO_PI * (double)hz / (double)sample_rate;
    double cos_w = cos(w), alpha = sin(w) / (2.0 * (double)q);
    store(c, 1.0 + alpha * a, -2.0 * cos_w, 1.0 - alpha * a,
          1.0 + alpha / a, -2.0 * cos_w, 1.0 - alpha / a);
}

/* Shelves with slope S = 1: as steep as they go without a bump. */
void fx_biquad_low_shelf(fx_biquad_coefficients_t *c, float sample_rate, float hz, float gain_db)
{
    double a = pow(10.0, (double)gain_db / 40.0);
    double w = BIQUAD_TWO_PI * (double)hz / (double)sample_rate;
    double cos_w = cos(w), alpha = sin(w) / 2.0 * sqrt(2.0);
    double root = 2.0 * sqrt(a) * alpha;
    store(c, a * ((a + 1.0) - (a - 1.0) * cos_w + root),
             2.0 * a * ((a - 1.0) - (a + 1.0) * cos_w),
             a * ((a + 1.0) - (a - 1.0) * cos_w - root),
             (a + 1.0) + (a - 1.0) * cos_w + root,
             -2.0 * ((a - 1.0) + (a + 1.0) * cos_w),
             (a + 1.0) + (a - 1.0) * cos_w - root);
}

void fx_biquad_high_shelf(fx_biquad_coefficients_t *c, float sample_rate, float hz, float gain_db)
{
    double a = pow(10.0, (double)gain_db / 40.0);
    double w = BIQUAD_TWO_PI * (double)hz / (double)sample_rate;
    double cos_w = cos(w), alpha = sin(w) / 2.0 * sqrt(2.0);
    double root = 2.0 * sqrt(a) * alpha;
    store(c, a * ((a + 1.0) + (a - 1.0) * cos_w + root),
             -2.0 * a * ((a - 1.0) + (a + 1.0) * cos_w),
             a * ((a + 1.0) + (a - 1.0) * cos_w - root),
             (a + 1.0) - (a - 1.0) * cos_w + root,
             2.0 * ((a - 1.0) - (a + 1.0) * cos_w),
             (a + 1.0) - (a - 1.0) * cos_w - root);
}
