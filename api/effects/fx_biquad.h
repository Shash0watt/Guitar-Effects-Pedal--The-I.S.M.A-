#ifndef FX_BIQUAD_H
#define FX_BIQUAD_H

/*
 * Biquad: the standard two-pole, two-zero filter. The designs are the
 * "Audio EQ Cookbook" ones (Robert Bristow-Johnson).
 *
 * Uses Transposed Direct Form II:
 *   y  = b0 * x + z1
 *   z1 = b1 * x - a1 * y + z2
 *   z2 = b2 * x - a2 * y
 * Better single-precision numerical accuracy at low frequencies (e.g. 60 Hz
 * hum notches and 72 Hz high-pass at 46.875 kHz) and half the state size.
 *
 * The design functions use sin, cos and pow: call them when a knob changes,
 * never per sample.
 *
 * Changing coefficients while the audio interrupt runs the filter: an
 * effect keeps two sets and flips between them (fx_biquad_bank_t), so the
 * interrupt never reads a half-written set.
 */

#include "fx_common.h"

typedef struct {
    float b0, b1, b2, a1, a2;
} fx_biquad_coefficients_t;

typedef struct {
    float z1, z2;
} fx_biquad_state_t;

static inline float fx_biquad_process(const fx_biquad_coefficients_t *c,
                                      fx_biquad_state_t *s, float x)
{
    float y = c->b0 * x + s->z1;
    s->z1 = c->b1 * x - c->a1 * y + s->z2;
    s->z2 = c->b2 * x - c->a2 * y;
    return y;
}

void fx_biquad_low_pass(fx_biquad_coefficients_t *c, float sample_rate, float hz, float q);
void fx_biquad_high_pass(fx_biquad_coefficients_t *c, float sample_rate, float hz, float q);
void fx_biquad_notch(fx_biquad_coefficients_t *c, float sample_rate, float hz, float q);
void fx_biquad_peaking(fx_biquad_coefficients_t *c, float sample_rate, float hz, float q, float gain_db);
void fx_biquad_low_shelf(fx_biquad_coefficients_t *c, float sample_rate, float hz, float gain_db);
void fx_biquad_high_shelf(fx_biquad_coefficients_t *c, float sample_rate, float hz, float gain_db);

#endif
