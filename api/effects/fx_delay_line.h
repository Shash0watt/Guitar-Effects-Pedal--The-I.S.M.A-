#ifndef FX_DELAY_LINE_H
#define FX_DELAY_LINE_H

/*
 * A delay line: a ring buffer of past samples, read some time back with
 * linear interpolation, so the delay can be a fraction of a sample and can
 * move smoothly (chorus, flanger).
 *
 * The buffer comes from the caller (api/pedal hands out effect memory).
 * A NULL buffer is allowed: the line then reads back silence.
 */

#include <stdint.h>

#include "fx_common.h"

typedef struct {
    float *buffer;
    uint32_t length;
    uint32_t write_index;     /* where the next sample goes */
} fx_delay_line_t;

static inline __attribute__((always_inline)) void fx_delay_line_write(fx_delay_line_t *line, float sample)
{
    if (!line->buffer) return;
    line->buffer[line->write_index] = sample;
    if (++line->write_index == line->length) line->write_index = 0;
}

/* The sample written `delay` samples before the newest one (1 = the newest).
 * delay must be 1 .. length - 2. */
static inline __attribute__((always_inline)) float fx_delay_line_read(const fx_delay_line_t *line, float delay)
{
    if (!line->buffer) return 0.0f;
    float position = (float)line->write_index - delay;
    if (position < 0.0f) position += (float)line->length;
    uint32_t index = (uint32_t)position;
    float fraction = position - (float)index;
    uint32_t next = (index + 1U == line->length) ? 0U : index + 1U;
    return line->buffer[index] + fraction * (line->buffer[next] - line->buffer[index]);
}

#endif
