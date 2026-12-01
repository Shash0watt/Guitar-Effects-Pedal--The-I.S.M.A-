#ifndef FX_BIQUAD_H
#define FX_BIQUAD_H

/*
 * Biquad: the standard two-pole, two-zero filter. The designs are the
 * "Audio EQ Cookbook" ones (Robert Bristow-Johnson).
 *
 *   y = b0 x + b1 x[-1] + b2 x[-2] - a1 y[-1] - a2 y[-2]
 *
 * The design functions use sinf, cosf and powf: call them when a knob
 * changes, never per sample.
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
    float x1, x2, y1, y2;
} fx_biquad_state_t;

static inline float fx_biquad_process(const fx_biquad_coefficients_t *c,
                                      fx_biquad_state_t *s, float x)
{
    float y = c->b0 * x + c->b1 * s->x1 + c->b2 * s->x2 - c->a1 * s->y1 - c->a2 * s->y2;
    s->x2 = s->x1; s->x1 = x;
    s->y2 = s->y1; s->y1 = y;
    return y;
}

void fx_biquad_low_pass(fx_biquad_coefficients_t *c, float sample_rate, float hz, float q);
void fx_biquad_peaking(fx_biquad_coefficients_t *c, float sample_rate, float hz, float q, float gain_db);
void fx_biquad_low_shelf(fx_biquad_coefficients_t *c, float sample_rate, float hz, float gain_db);
void fx_biquad_high_shelf(fx_biquad_coefficients_t *c, float sample_rate, float hz, float gain_db);

#endif
