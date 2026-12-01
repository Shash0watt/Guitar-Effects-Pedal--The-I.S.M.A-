// The pedal's audio: runs the pedalboard's chain (api/pedalboard) on the live
// sound, one sample at a time, inside the audio interrupt.
//
//   input -> input trim -> each pedal that is on, in board order -> output level
//         -> expression pedal volume -> output
//
// Effects with DSP so far: CLEAN BOOST (GAIN) and OVERDRIVE (DRIVE, TONE, LEVEL).
// The other pedals on the board pass the sound through unchanged until their
// DSP is written; their screens and settings already work.
//
// The interrupt only reads `stages` and the effect states; the main loop
// changes them in pedal_apply_board(), with interrupts held off for the few
// cycles a change takes, so the interrupt never sees a half-changed chain.
#include "../board.h"
#include "../effects/fx_boost.h"
#include "../effects/fx_overdrive.h"
#include "../pedalboard/pedalboard.h"
#include "cybsp.h"
#include <string.h>

// The audio engine's samples are integers, -AUDIO_FULL_SCALE..AUDIO_FULL_SCALE-1.
// The effects work in float, -1..1.
#define SAMPLE_FULL_SCALE ((float)AUDIO_FULL_SCALE)

typedef struct {
    int8_t type;        // fx_type_t
    bool on;
} stage_t;

typedef union {
    fx_boost_t boost;
    fx_overdrive_t overdrive;
} effect_state_t;

static volatile int stage_count;
static stage_t stages[PB_MAX_PEDALS];
static effect_state_t effect_states[PB_MAX_PEDALS];
static int8_t state_types[PB_MAX_PEDALS];       // what each state was set up for (main loop only)
static fx_smoothed_t input_gain;
static fx_smoothed_t output_gain;
static fx_smoothed_t expression_gain;
static int applied_test_signal = TEST_SIGNAL_OFF;


// --- Audio interrupt side ---------------------------------------------------

static void process_stage(int index, float *sample)
{
    switch (stages[index].type) {
    case FX_BOOST: fx_boost_process(&effect_states[index].boost, sample, sample, 1); break;
    case FX_DRIVE: fx_overdrive_process(&effect_states[index].overdrive, sample, sample, 1); break;
    default:       break;   // no DSP yet: straight through
    }
}

// Foot off: the volume is unchanged. Fully pressed: silent.
// Read straight from the pedal, not stored in the pedalboard: moving it isn't
// an edit to the preset. Squared because ears hear loudness roughly in dB:
// halfway down is -12 dB, which feels more even than a straight line.
static float expression_volume(void)
{
    if (!expression_pedal_is_connected()) { return 1.0f; }
    const float volume = 1.0f - expression_pedal_position();
    return volume * volume;
}

static int32_t process_chain(int32_t sample)
{
    float value = (float)sample / SAMPLE_FULL_SCALE * fx_smoothed_next(&input_gain);
    const int count = stage_count;
    for (int index = 0; index < count; index++) {
        if (stages[index].on) { process_stage(index, &value); }
    }
    value *= fx_smoothed_next(&output_gain);
    expression_gain.target = expression_volume();
    value *= fx_smoothed_next(&expression_gain);
    return (int32_t)(value * SAMPLE_FULL_SCALE);
}


// --- Main loop side ---------------------------------------------------------

// The dials hold real units (dB); the effects take a 0..1 knob over their range.
static float knob_for(float value, float minimum, float maximum)
{
    return (value - minimum) / (maximum - minimum);
}

static void set_up_state(int index, int type)
{
    const float sample_rate = (float)AUDIO_SAMPLE_RATE_HZ;
    if (type == FX_BOOST) { fx_boost_init(&effect_states[index].boost, sample_rate); }
    if (type == FX_DRIVE) { fx_overdrive_init(&effect_states[index].overdrive, sample_rate); }
    state_types[index] = (int8_t)type;
}

// The drive pedal's TONE dial is marked 0..10 (DRIVE_PARAMS in fx_library.c).
#define DRIVE_TONE_MIN 0.0f
#define DRIVE_TONE_MAX 10.0f

static void send_settings_to_effect(int index, const slot_t *slot)
{
    if (slot->type == FX_BOOST) {
        fx_boost_set_gain(&effect_states[index].boost, knob_for(slot->values[0], BOOST_MIN_DB, BOOST_MAX_DB));
    }
    if (slot->type == FX_DRIVE) {
        fx_overdrive_set_drive(&effect_states[index].overdrive, knob_for(slot->values[0], OVERDRIVE_DRIVE_MIN_DB, OVERDRIVE_DRIVE_MAX_DB));
        fx_overdrive_set_tone(&effect_states[index].overdrive, knob_for(slot->values[1], DRIVE_TONE_MIN, DRIVE_TONE_MAX));
        fx_overdrive_set_level(&effect_states[index].overdrive, knob_for(slot->values[2], OVERDRIVE_LEVEL_MIN_DB, OVERDRIVE_LEVEL_MAX_DB));
    }
}

static float db_to_gain(float decibels) { return fx_db_to_gain(decibels); }

static bool output_is_muted(void)
{
    const bool tuning = pb.screen == SCREEN_TUNER && (int)pb.settings[SETTING_TUNER_MUTE] == TUNER_MUTE_ON;
    return tuning;
}

// The System screen's test signal replaces the guitar at the output. Only
// sent when it changes, so it doesn't cut short the boot beep.
static void apply_test_signal(void)
{
    if (pb.system.test_signal == applied_test_signal) { return; }
    applied_test_signal = pb.system.test_signal;
    static const audio_test_mode_t TEST_MODES[TEST_SIGNAL_COUNT] = {
        [TEST_SIGNAL_OFF] = AUDIO_TEST_NONE, [TEST_SIGNAL_TONE] = AUDIO_TEST_SINE_1K, [TEST_SIGNAL_MUTE] = AUDIO_TEST_MIDSCALE,
    };
    audio_set_test_mode(TEST_MODES[applied_test_signal]);
}

void pedal_apply_board(void)
{
    for (int index = 0; index < pb.board_count; index++) {
        const slot_t *slot = &pb.board[index];
        if (state_types[index] != slot->type) {
            // A new effect in this slot: start its state fresh. Held off from the
            // interrupt so it never runs on a half-set-up state.
            __disable_irq();
            stages[index].on = false;
            set_up_state(index, slot->type);
            stages[index].type = slot->type;
            __enable_irq();
        }
        send_settings_to_effect(index, slot);
    }

    __disable_irq();
    for (int index = 0; index < pb.board_count; index++) {
        stages[index].type = pb.board[index].type;
        stages[index].on = pb.board[index].on;
    }
    stage_count = pb.board_count;
    __enable_irq();

    input_gain.target = db_to_gain(pb.settings[SETTING_INPUT_TRIM]);
    output_gain.target = output_is_muted() ? 0.0f : db_to_gain(pb.settings[SETTING_OUTPUT_LEVEL]);
    apply_test_signal();
}

void init_pedal(void)
{
    memset(state_types, -1, sizeof(state_types));
    fx_smoothed_init(&input_gain, (float)AUDIO_SAMPLE_RATE_HZ, 1.0f);
    fx_smoothed_init(&output_gain, (float)AUDIO_SAMPLE_RATE_HZ, 1.0f);
    fx_smoothed_init(&expression_gain, (float)AUDIO_SAMPLE_RATE_HZ, 1.0f);
    pedal_apply_board();
    audio_set_effect(process_chain);
}
