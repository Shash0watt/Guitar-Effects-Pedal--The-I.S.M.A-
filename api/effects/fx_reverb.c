#include "fx_reverb.h"

#include <string.h>

/* Freeverb's line lengths, in samples at 44.1 kHz (scaled to the real rate). */
static const uint16_t COMB_LENGTHS_44K[REVERB_COMBS] = { 1116, 1277, 1422, 1617 };
static const uint16_t ALL_PASS_LENGTHS_44K[REVERB_ALL_PASSES] = { 556, 441 };

#define STORE_SCALE     16384.0f   /* +-2 fits in 16 bits */
#define COMB_INPUT_GAIN 0.2f       /* headroom: the combs pile echoes up */
#define WET_GAIN        0.6f

typedef struct {
    float size;               /* line length scale */
    float damping_scale;
    float all_pass_gain;
} type_shape_t;

static const type_shape_t TYPE_SHAPES[REVERB_TYPE_COUNT] = {
    [REVERB_ROOM]   = { 0.60f, 1.0f, 0.5f },
    [REVERB_HALL]   = { 1.00f, 1.0f, 0.5f },
    [REVERB_PLATE]  = { 0.80f, 0.4f, 0.5f },
    [REVERB_SPRING] = { 0.45f, 1.3f, 0.7f },
};

static uint32_t scaled_length(uint16_t length_44k, float sample_rate)
{
    return (uint32_t)((float)length_44k * sample_rate / 44100.0f) + 1U;
}

static uint32_t pre_delay_capacity(float sample_rate)
{
    return (uint32_t)(REVERB_MAX_PRE_DELAY_MS * 0.001f * sample_rate) + 1U;
}

uint32_t fx_reverb_memory_samples(float sample_rate)
{
    uint32_t total = pre_delay_capacity(sample_rate);
    for (int i = 0; i < REVERB_COMBS; i++) total += scaled_length(COMB_LENGTHS_44K[i], sample_rate);
    for (int i = 0; i < REVERB_ALL_PASSES; i++) total += scaled_length(ALL_PASS_LENGTHS_44K[i], sample_rate);
    return total;
}

static int16_t *take_line(fx_reverb_line_t *line, int16_t *memory, uint32_t capacity)
{
    line->buffer = memory;
    line->capacity = capacity;
    line->length = capacity;
    line->index = 0;
    return memory + capacity;
}

/* A line's index can be past a new, shorter length for a moment: wrap it. */
static inline __attribute__((always_inline)) int16_t *line_slot(fx_reverb_line_t *line)
{
    if (line->index >= line->length) line->index = 0;
    return &line->buffer[line->index];
}

static inline __attribute__((always_inline)) void line_step(fx_reverb_line_t *line)
{
    if (++line->index >= line->length) line->index = 0;
}

static inline __attribute__((always_inline)) int16_t to_stored(float value)
{
    return (int16_t)(fx_clamp(value, -1.99f, 1.99f) * STORE_SCALE);
}

/* Works out each comb's feedback for the decay time and its length: the gain
 * that makes an echo fall 60 dB in decay_seconds. Uses powf. */
static void update_feedback(fx_reverb_t *state)
{
    for (int i = 0; i < REVERB_COMBS; i++) {
        float seconds_per_pass = (float)state->combs[i].length / state->sample_rate;
        state->comb_feedback[i] = powf(10.0f, -3.0f * seconds_per_pass / state->decay_seconds);
    }
}

static void update_damping(fx_reverb_t *state)
{
    float damping = (0.7f - 0.065f * state->tone) * TYPE_SHAPES[state->type].damping_scale;
    state->damping = fx_clamp(damping, 0.0f, 0.9f);
}

void fx_reverb_init(fx_reverb_t *state, float sample_rate, int16_t *buffer)
{
    memset(state, 0, sizeof(*state));
    state->sample_rate = sample_rate;
    state->decay_seconds = 2.4f;
    state->tone = 5.0f;
    state->type = REVERB_HALL;
    state->all_pass_gain = TYPE_SHAPES[REVERB_HALL].all_pass_gain;
    fx_smoothed_init(&state->mix, sample_rate, 0.0f);
    if (buffer) {
        memset(buffer, 0, fx_reverb_memory_samples(sample_rate) * sizeof(int16_t));
        int16_t *memory = buffer;
        for (int i = 0; i < REVERB_COMBS; i++)
            memory = take_line(&state->combs[i], memory, scaled_length(COMB_LENGTHS_44K[i], sample_rate));
        for (int i = 0; i < REVERB_ALL_PASSES; i++)
            memory = take_line(&state->all_passes[i], memory, scaled_length(ALL_PASS_LENGTHS_44K[i], sample_rate));
        take_line(&state->pre_delay, memory, pre_delay_capacity(sample_rate));
        state->has_memory = true;
    }
    update_feedback(state);
    update_damping(state);
}

void fx_reverb_set_decay(fx_reverb_t *state, float decay_seconds)
{
    state->decay_seconds = fx_clamp(decay_seconds, 0.1f, 20.0f);
    update_feedback(state);
}

void fx_reverb_set_mix(fx_reverb_t *state, float mix_percent)
{
    state->mix.target = fx_clamp(mix_percent / 100.0f, 0.0f, 1.0f);
}

void fx_reverb_set_tone(fx_reverb_t *state, float tone)
{
    state->tone = fx_clamp(tone, 0.0f, 10.0f);
    update_damping(state);
}

void fx_reverb_set_pre_delay(fx_reverb_t *state, float pre_delay_ms)
{
    if (!state->has_memory) return;
    uint32_t samples = (uint32_t)(fx_clamp(pre_delay_ms, 0.0f, REVERB_MAX_PRE_DELAY_MS) * 0.001f * state->sample_rate);
    if (samples < 1U) samples = 1U;
    if (samples > state->pre_delay.capacity) samples = state->pre_delay.capacity;
    state->pre_delay.length = samples;
}

void fx_reverb_set_type(fx_reverb_t *state, fx_reverb_type_t type)
{
    if (type >= REVERB_TYPE_COUNT) type = REVERB_HALL;
    state->type = (uint8_t)type;
    if (state->has_memory) {
        const float size = TYPE_SHAPES[type].size;
        for (int i = 0; i < REVERB_COMBS; i++)
            state->combs[i].length = (uint32_t)((float)state->combs[i].capacity * size);
        for (int i = 0; i < REVERB_ALL_PASSES; i++)
            state->all_passes[i].length = (uint32_t)((float)state->all_passes[i].capacity * size);
    }
    state->all_pass_gain = TYPE_SHAPES[type].all_pass_gain;
    update_feedback(state);
    update_damping(state);
}

__attribute__((optimize("O2")))
void fx_reverb_process(fx_reverb_t *state, const float *input, float *output, uint32_t num_samples)
{
    for (uint32_t index = 0; index < num_samples; index++) {
        float x = input[index];
        float mix = fx_smoothed_next(&state->mix);
        if (!state->has_memory) { output[index] = x; continue; }

        /* Pre-delay: read the oldest sample, then put the new one in its place. */
        int16_t *slot = line_slot(&state->pre_delay);
        float delayed = (float)*slot / STORE_SCALE;
        *slot = to_stored(x);
        line_step(&state->pre_delay);

        const float comb_input = delayed * COMB_INPUT_GAIN;
        const float damping = state->damping;
        float wet = 0.0f;
        for (int i = 0; i < REVERB_COMBS; i++) {
            slot = line_slot(&state->combs[i]);
            float echo = (float)*slot / STORE_SCALE;
            state->comb_damping_state[i] = echo + damping * (state->comb_damping_state[i] - echo);
            *slot = to_stored(comb_input + state->comb_feedback[i] * state->comb_damping_state[i]);
            line_step(&state->combs[i]);
            wet += echo;
        }

        const float gain = state->all_pass_gain;
        for (int i = 0; i < REVERB_ALL_PASSES; i++) {
            slot = line_slot(&state->all_passes[i]);
            float stored = (float)*slot / STORE_SCALE;
            *slot = to_stored(wet + gain * stored);
            line_step(&state->all_passes[i]);
            wet = stored - wet;
        }

        output[index] = x + mix * WET_GAIN * wet;
    }
}
