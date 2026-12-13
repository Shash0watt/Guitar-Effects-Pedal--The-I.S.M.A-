// The pedal's audio: runs the pedalboard's chain (api/pedalboard) on the live
// sound, one sample at a time, inside the audio interrupt.
//
//   input -> input trim -> each pedal that is on, in board order -> global EQ
//         -> output level -> expression volume (when no Wah/Whammy is active) -> output
//
// Every pedal in the library has DSP (api/effects). The settings on the
// screen are in real units (dB, ms, %...) and go to the effects as they are,
// except BOOST and DRIVE, whose setters take a 0..1 knob.
//
// The interrupt only reads `stages` and the effect states; the main loop
// changes them in pedal_apply_board(). A settings change is a few floats,
// each written whole. A change of which pedals are on the board sets every
// pedal up again: the chain is emptied first (stage_count = 0), so the
// interrupt passes the sound straight through for the moment that takes.
//
// Effect memory: chorus, flanger, reverb and delay need sample memory, and
// there is little RAM to spare (the looper and the screen use most of it).
// They share effect_memory[]: the fixed-size ones take theirs first, then the
// delays split what is left. With nothing else needing memory, a delay can
// reach about 1.1 s. A pedal that finds no memory left passes the sound
// through.
#include "../board.h"
#include "../effects/fx_arp.h"
#include "../effects/fx_biquad.h"
#include "../effects/fx_boost.h"
#include "../effects/fx_chiptune.h"
#include "../effects/fx_chorus.h"
#include "../effects/fx_compressor.h"
#include "../effects/fx_delay.h"
#include "../effects/fx_distortion.h"
#include "../effects/fx_eq.h"
#include "../effects/fx_flanger.h"
#include "../effects/fx_fuzz.h"
#include "../effects/fx_gate.h"
#include "../effects/fx_overdrive.h"
#include "../effects/fx_phaser.h"
#include "../effects/fx_reverb.h"
#include "../effects/fx_tremolo.h"
#include "../effects/fx_violin.h"
#include "../effects/fx_wah.h"
#include "../effects/fx_whammy.h"
#include "../pedalboard/pedalboard.h"
#include "../tuner/pitch.h"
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
    fx_gate_t gate;
    fx_compressor_t compressor;
    fx_boost_t boost;
    fx_overdrive_t overdrive;
    fx_distortion_t distortion;
    fx_fuzz_t fuzz;
    fx_eq_t eq;
    fx_wah_t wah;
    fx_whammy_t whammy;
    fx_chorus_t chorus;
    fx_flanger_t flanger;
    fx_phaser_t phaser;
    fx_tremolo_t tremolo;
    fx_delay_t delay;
    fx_reverb_t reverb;
    fx_chiptune_t chiptune;
    fx_violin_t violin;
    fx_arp_t arp;
} effect_state_t;

#define EFFECT_MEMORY_BYTES (52U * 1024U)
static uint8_t effect_memory[EFFECT_MEMORY_BYTES] __attribute__((aligned(4)));
static uint32_t effect_memory_used;

static volatile int stage_count;
static volatile bool synth_active;
static volatile bool expr_fx_active;
static stage_t stages[PB_MAX_PEDALS];
static effect_state_t effect_states[PB_MAX_PEDALS];
static int8_t state_types[PB_MAX_PEDALS];       // what each state was set up for (main loop only)
static fx_smoothed_t input_gain;
static fx_smoothed_t output_gain;
static fx_smoothed_t expression_gain;
static int applied_test_signal = TEST_SIGNAL_OFF;

// Global input noise gate (Knob 5): 0 = off, 1..10 = sidechain gate (-75..-30 dB).
#define INPUT_GATE_RELEASE_MS   100.0f
static volatile bool input_filter_active;
static fx_gate_t     input_gate;
static int           applied_noise_filter = -1;

// Global 4-band Graphic EQ (post-chain, pre-output level). Double-buffered
// coefficients so the audio ISR never reads a half-written biquad.
#define GLOBAL_EQ_B0_HZ     100.0f
#define GLOBAL_EQ_B1_HZ     400.0f
#define GLOBAL_EQ_B2_HZ     1600.0f
#define GLOBAL_EQ_B3_HZ     4500.0f
#define GLOBAL_EQ_MID_Q     1.0f

static volatile bool            global_eq_active;
static volatile uint8_t         global_eq_live_set;
static fx_biquad_coefficients_t global_eq_sets[2][GLOBAL_EQ_BANDS];
static fx_biquad_state_t        global_eq_state[GLOBAL_EQ_BANDS];
static float                    applied_global_eq[GLOBAL_EQ_BANDS];
static bool                     global_eq_initialized;


// --- Audio interrupt side ---------------------------------------------------

__attribute__((optimize("O2")))
static void process_stage(int index, float *sample)
{
    effect_state_t *state = &effect_states[index];
    switch (stages[index].type) {
    case FX_GATE:   fx_gate_process(&state->gate, sample, sample, 1);             break;
    case FX_COMP:   fx_compressor_process(&state->compressor, sample, sample, 1); break;
    case FX_BOOST:  fx_boost_process(&state->boost, sample, sample, 1);           break;
    case FX_DRIVE:  fx_overdrive_process(&state->overdrive, sample, sample, 1);   break;
    case FX_DIST:   fx_distortion_process(&state->distortion, sample, sample, 1); break;
    case FX_FUZZ:   fx_fuzz_process(&state->fuzz, sample, sample, 1);             break;
    case FX_EQ:     fx_eq_process(&state->eq, sample, sample, 1);                 break;
    case FX_WAH:
        fx_wah_set_position(&state->wah, expression_pedal_is_connected()
                                         ? expression_pedal_position()
                                         : state->wah.manual_position);
        fx_wah_process(&state->wah, sample, sample, 1);
        break;
    case FX_WHAMMY:
        fx_whammy_set_position(&state->whammy, expression_pedal_is_connected()
                                               ? expression_pedal_position()
                                               : state->whammy.manual_position);
        fx_whammy_process(&state->whammy, sample, sample, 1);
        break;
    case FX_CHORUS: fx_chorus_process(&state->chorus, sample, sample, 1);         break;
    case FX_FLANGE: fx_flanger_process(&state->flanger, sample, sample, 1);       break;
    case FX_PHASER: fx_phaser_process(&state->phaser, sample, sample, 1);         break;
    case FX_TREM:   fx_tremolo_process(&state->tremolo, sample, sample, 1);       break;
    case FX_DELAY:    fx_delay_process(&state->delay, sample, sample, 1);           break;
    case FX_REVERB:   fx_reverb_process(&state->reverb, sample, sample, 1);         break;
    case FX_CHIPTUNE: fx_chiptune_process(&state->chiptune, sample, sample, 1);     break;
    case FX_VIOLIN:   fx_violin_process(&state->violin, sample, sample, 1);         break;
    case FX_ARP:      fx_arp_process(&state->arp, sample, sample, 1);               break;
    default:          break;
    }
}

// Expression pedal: by default controls volume post-effects / pre-looper (foot
// off or unplugged = unity, fully pressed = silent). Whenever an active WAH or
// WHAMMY pedal is on the board, the expression pedal drives it instead and
// volume stays at unity.

__attribute__((optimize("O2")))
static int32_t process_chain(int32_t sample)
{
    float value = (float)sample / SAMPLE_FULL_SCALE;
    // Tuner captures pre-gate dry input so very quiet strings still tune cleanly.
    if (pb.screen == SCREEN_TUNER) {
        pitch_capture_sample((int32_t)(value * (32768.0f * 4.0f)));
    }
    if (input_filter_active) {
        fx_gate_process(&input_gate, &value, &value, 1);
    }
    // Pitch-tracked synths (Chiptune / Arpeggiator) capture post-gate so Knob 5's
    // noise filter completely silences idle 60/120 Hz hum from triggering notes.
    if (synth_active && pb.screen != SCREEN_TUNER) {
        pitch_capture_sample((int32_t)(value * (32768.0f * 4.0f)));
    }
    value *= fx_smoothed_next(&input_gain);
    const int count = stage_count;
    for (int index = 0; index < count; index++) {
        if (stages[index].on) { process_stage(index, &value); }
    }
    if (global_eq_active) {
        const fx_biquad_coefficients_t *eq = global_eq_sets[global_eq_live_set];
        for (int band = 0; band < GLOBAL_EQ_BANDS; band++) {
            value = fx_biquad_process(&eq[band], &global_eq_state[band], value);
        }
    }
    value *= fx_smoothed_next(&output_gain);
    expression_gain.target = expr_fx_active ? 1.0f : expression_pedal_volume();
    value *= fx_smoothed_next(&expression_gain);
    return (int32_t)(value * SAMPLE_FULL_SCALE);
}


// --- Main loop side ---------------------------------------------------------

// The dials hold real units (dB); the effects take a 0..1 knob over their range.
static float knob_for(float value, float minimum, float maximum)
{
    return (value - minimum) / (maximum - minimum);
}

// --- Effect memory ---

// The fixed amount each memory-using pedal takes, in bytes (0: none).
static uint32_t fixed_memory_bytes(int type)
{
    switch (type) {
    case FX_WHAMMY: return WHAMMY_BUFFER_SAMPLES * sizeof(int16_t);
    case FX_CHORUS: return CHORUS_BUFFER_SAMPLES * sizeof(float);
    case FX_FLANGE: return FLANGER_BUFFER_SAMPLES * sizeof(float);
    case FX_REVERB:   return fx_reverb_memory_samples((float)AUDIO_SAMPLE_RATE_HZ) * sizeof(int16_t);
    case FX_CHIPTUNE: return CHIPTUNE_ECHO_SAMPLES * sizeof(int16_t);
    case FX_VIOLIN:   return VIOLIN_MEMORY_BYTES;
    case FX_ARP:      return ARP_ECHO_SAMPLES * sizeof(int16_t);
    default:          return 0;
    }
}

// NULL when there isn't enough left.
static void *take_memory(uint32_t bytes)
{
    bytes = (bytes + 3U) & ~3U;
    if (bytes == 0 || effect_memory_used + bytes > EFFECT_MEMORY_BYTES) { return NULL; }
    void *memory = &effect_memory[effect_memory_used];
    effect_memory_used += bytes;
    return memory;
}

static void set_up_state(int index, int type, void *memory, uint32_t memory_bytes)
{
    const float sample_rate = (float)AUDIO_SAMPLE_RATE_HZ;
    effect_state_t *state = &effect_states[index];
    switch (type) {
    case FX_GATE:   fx_gate_init(&state->gate, sample_rate);             break;
    case FX_COMP:   fx_compressor_init(&state->compressor, sample_rate); break;
    case FX_BOOST:  fx_boost_init(&state->boost, sample_rate);           break;
    case FX_DRIVE:  fx_overdrive_init(&state->overdrive, sample_rate);   break;
    case FX_DIST:   fx_distortion_init(&state->distortion, sample_rate); break;
    case FX_FUZZ:   fx_fuzz_init(&state->fuzz, sample_rate);             break;
    case FX_EQ:     fx_eq_init(&state->eq, sample_rate);                 break;
    case FX_WAH:    fx_wah_init(&state->wah, sample_rate);               break;
    case FX_WHAMMY: fx_whammy_init(&state->whammy, sample_rate, memory, memory_bytes / sizeof(int16_t)); break;
    case FX_CHORUS: fx_chorus_init(&state->chorus, sample_rate, memory, CHORUS_BUFFER_SAMPLES);   break;
    case FX_FLANGE: fx_flanger_init(&state->flanger, sample_rate, memory, FLANGER_BUFFER_SAMPLES); break;
    case FX_PHASER: fx_phaser_init(&state->phaser, sample_rate);         break;
    case FX_TREM:   fx_tremolo_init(&state->tremolo, sample_rate);       break;
    case FX_DELAY:    fx_delay_init(&state->delay, sample_rate, memory, memory_bytes / sizeof(int16_t)); break;
    case FX_REVERB:   fx_reverb_init(&state->reverb, sample_rate, memory); break;
    case FX_CHIPTUNE: fx_chiptune_init(&state->chiptune, sample_rate, memory, memory_bytes / sizeof(int16_t)); break;
    case FX_VIOLIN:   fx_violin_init(&state->violin, sample_rate, memory, memory_bytes); break;
    case FX_ARP:      fx_arp_init(&state->arp, sample_rate, memory, memory_bytes / sizeof(int16_t)); break;
    default:          break;
    }
    state_types[index] = (int8_t)type;
}

// Sets up every pedal on the board from scratch and shares out the memory.
// The caller has emptied the chain, so the interrupt isn't using any of it.
static void set_up_board(void)
{
    void *memory[PB_MAX_PEDALS] = { 0 };
    uint32_t memory_bytes[PB_MAX_PEDALS] = { 0 };
    int delay_count = 0;

    effect_memory_used = 0;
    for (int index = 0; index < pb.board_count; index++) {
        const int type = pb.board[index].type;
        if (type == FX_DELAY) { delay_count++; continue; }
        memory_bytes[index] = fixed_memory_bytes(type);
        memory[index] = take_memory(memory_bytes[index]);
    }
    // The delays split what's left evenly.
    const uint32_t delay_share = delay_count ? ((EFFECT_MEMORY_BYTES - effect_memory_used) / delay_count) & ~3U : 0U;
    for (int index = 0; index < pb.board_count; index++) {
        if (pb.board[index].type != FX_DELAY) { continue; }
        memory[index] = take_memory(delay_share);
        memory_bytes[index] = memory[index] ? delay_share : 0U;
    }

    for (int index = 0; index < pb.board_count; index++) {
        set_up_state(index, pb.board[index].type, memory[index], memory_bytes[index]);
    }
    for (int index = pb.board_count; index < PB_MAX_PEDALS; index++) { state_types[index] = -1; }
}

static bool board_types_changed(void)
{
    for (int index = 0; index < pb.board_count; index++) {
        if (state_types[index] != pb.board[index].type) { return true; }
    }
    return false;
}


// --- Settings ---

// The drive pedal's TONE dial is marked 0..10 (DRIVE_PARAMS in fx_library.c),
// and so is the boost's.
#define DIAL_TONE_MIN 0.0f
#define DIAL_TONE_MAX 10.0f

static const int PHASER_STAGE_COUNTS[] = { 4, 6, 8, 12 };    // PHASER_STAGES in fx_library.c

static int option_index(float value) { return (int)(value + 0.5f); }

// Each slot's values[] are in the order of that pedal's settings in fx_library.c.
static void send_settings_to_effect(int index, const slot_t *slot)
{
    effect_state_t *state = &effect_states[index];
    const float *v = slot->values;
    switch (slot->type) {
    case FX_GATE:
        fx_gate_set_threshold(&state->gate, v[0]);
        fx_gate_set_release(&state->gate, v[1]);
        break;
    case FX_COMP:
        fx_compressor_set_sustain(&state->compressor, v[0]);
        fx_compressor_set_attack(&state->compressor, v[1]);
        fx_compressor_set_level(&state->compressor, v[2]);
        fx_compressor_set_blend(&state->compressor, v[3]);
        break;
    case FX_BOOST:
        fx_boost_set_gain(&state->boost, knob_for(v[0], BOOST_MIN_DB, BOOST_MAX_DB));
        fx_boost_set_tone(&state->boost, knob_for(v[1], DIAL_TONE_MIN, DIAL_TONE_MAX));
        break;
    case FX_DRIVE:
        fx_overdrive_set_drive(&state->overdrive, knob_for(v[0], OVERDRIVE_DRIVE_MIN_DB, OVERDRIVE_DRIVE_MAX_DB));
        fx_overdrive_set_tone(&state->overdrive, knob_for(v[1], DIAL_TONE_MIN, DIAL_TONE_MAX));
        fx_overdrive_set_level(&state->overdrive, knob_for(v[2], OVERDRIVE_LEVEL_MIN_DB, OVERDRIVE_LEVEL_MAX_DB));
        break;
    case FX_DIST:
        fx_distortion_set_gain(&state->distortion, v[0]);
        fx_distortion_set_tone(&state->distortion, v[1]);
        fx_distortion_set_level(&state->distortion, v[2]);
        break;
    case FX_FUZZ:
        fx_fuzz_set_fuzz(&state->fuzz, v[0]);
        fx_fuzz_set_tone(&state->fuzz, v[1]);
        fx_fuzz_set_level(&state->fuzz, v[2]);
        break;
    case FX_EQ:
        fx_eq_set_band(&state->eq, EQ_BASS, v[0]);
        fx_eq_set_band(&state->eq, EQ_MID, v[1]);
        fx_eq_set_band(&state->eq, EQ_TREBLE, v[2]);
        fx_eq_set_level(&state->eq, v[3]);
        break;
    case FX_WAH:
        fx_wah_set_manual_position(&state->wah, v[0]);
        fx_wah_set_q(&state->wah, v[1]);
        fx_wah_set_range(&state->wah, (fx_wah_range_t)option_index(v[2]));
        fx_wah_set_mix(&state->wah, v[3]);
        break;
    case FX_WHAMMY:
        fx_whammy_set_mode(&state->whammy, (fx_whammy_mode_t)option_index(v[0]));
        fx_whammy_set_manual_position(&state->whammy, v[1]);
        fx_whammy_set_mix(&state->whammy, v[2]);
        fx_whammy_set_tone(&state->whammy, v[3]);
        break;
    case FX_CHORUS:
        fx_chorus_set_rate(&state->chorus, v[0]);
        fx_chorus_set_depth(&state->chorus, v[1]);
        fx_chorus_set_mix(&state->chorus, v[2]);
        fx_chorus_set_tone(&state->chorus, v[3]);
        break;
    case FX_FLANGE:
        fx_flanger_set_rate(&state->flanger, v[0]);
        fx_flanger_set_depth(&state->flanger, v[1]);
        fx_flanger_set_feedback(&state->flanger, v[2]);
        fx_flanger_set_mix(&state->flanger, v[3]);
        break;
    case FX_PHASER: {
        fx_phaser_set_rate(&state->phaser, v[0]);
        fx_phaser_set_depth(&state->phaser, v[1]);
        fx_phaser_set_feedback(&state->phaser, v[2]);
        const int choice = option_index(v[3]);
        const int count = (int)(sizeof(PHASER_STAGE_COUNTS) / sizeof(PHASER_STAGE_COUNTS[0]));
        fx_phaser_set_stages(&state->phaser, PHASER_STAGE_COUNTS[(choice >= 0 && choice < count) ? choice : 0]);
        break;
    }
    case FX_TREM:
        fx_tremolo_set_rate(&state->tremolo, v[0]);
        fx_tremolo_set_depth(&state->tremolo, v[1]);
        fx_tremolo_set_shape(&state->tremolo, (fx_tremolo_shape_t)option_index(v[2]));
        break;
    case FX_DELAY:
        fx_delay_set_time(&state->delay, v[0]);
        fx_delay_set_feedback(&state->delay, v[1]);
        fx_delay_set_mix(&state->delay, v[2]);
        fx_delay_set_tone(&state->delay, v[3]);
        fx_delay_set_mod(&state->delay, v[4]);
        break;
    case FX_REVERB:
        fx_reverb_set_type(&state->reverb, (fx_reverb_type_t)option_index(v[4]));
        fx_reverb_set_decay(&state->reverb, v[0]);
        fx_reverb_set_mix(&state->reverb, v[1]);
        fx_reverb_set_tone(&state->reverb, v[2]);
        fx_reverb_set_pre_delay(&state->reverb, v[3]);
        break;
    case FX_CHIPTUNE:
    case FX_VIOLIN:
        break;
    case FX_ARP:
        fx_arp_set_rate(&state->arp, v[0]);
        fx_arp_set_mode(&state->arp, (fx_arp_mode_t)option_index(v[1]));
        fx_arp_set_voice(&state->arp, (fx_arp_voice_t)option_index(v[2]));
        fx_arp_set_mix(&state->arp, v[3]);
        break;
    default:
        break;
    }
}

static float db_to_gain(float decibels) { return fx_db_to_gain(decibels); }

static bool output_is_muted(void)
{
    const bool tuning = pb.screen == SCREEN_TUNER && (int)pb.settings[SETTING_TUNER_MUTE] == TUNER_MUTE_ON;
    return tuning || pb_output_is_muted();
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

static void apply_global_eq(void)
{
    bool changed = !global_eq_initialized;
    bool any_non_zero = false;
    for (int band = 0; band < GLOBAL_EQ_BANDS; band++) {
        if (pb.global_eq.bands[band] != applied_global_eq[band]) { changed = true; }
        if (pb.global_eq.bands[band] != 0.0f) { any_non_zero = true; }
    }
    if (changed) {
        const float sample_rate = (float)AUDIO_SAMPLE_RATE_HZ;
        const uint8_t spare = global_eq_live_set ^ 1U;
        fx_biquad_coefficients_t *set = global_eq_sets[spare];
        fx_biquad_low_shelf(&set[0],  sample_rate, GLOBAL_EQ_B0_HZ, pb.global_eq.bands[0]);
        fx_biquad_peaking(&set[1],    sample_rate, GLOBAL_EQ_B1_HZ, GLOBAL_EQ_MID_Q, pb.global_eq.bands[1]);
        fx_biquad_peaking(&set[2],    sample_rate, GLOBAL_EQ_B2_HZ, GLOBAL_EQ_MID_Q, pb.global_eq.bands[2]);
        fx_biquad_high_shelf(&set[3], sample_rate, GLOBAL_EQ_B3_HZ, pb.global_eq.bands[3]);
        global_eq_live_set = spare;
        for (int band = 0; band < GLOBAL_EQ_BANDS; band++) {
            applied_global_eq[band] = pb.global_eq.bands[band];
        }
        global_eq_initialized = true;
    }
    global_eq_active = pb.global_eq.on && any_non_zero;
}

static void apply_noise_filter(void)
{
    if (pb.noise_filter == applied_noise_filter) { return; }
    applied_noise_filter = pb.noise_filter;
    if (pb.noise_filter <= 0) {
        input_filter_active = false;
    } else {
        fx_gate_set_threshold(&input_gate, pb_noise_filter_threshold_db(pb.noise_filter));
        input_filter_active = true;
    }
}

void pedal_apply_board(void)
{
    if (board_types_changed()) {
        stage_count = 0;            // the interrupt stops using the effects (it can't be mid-chain: it preempts this)
        set_up_board();
    }
    for (int index = 0; index < pb.board_count; index++) {
        send_settings_to_effect(index, &pb.board[index]);
    }

    bool any_synth = false;
    bool any_expr_fx = false;
    __disable_irq();
    for (int index = 0; index < pb.board_count; index++) {
        stages[index].type = pb.board[index].type;
        stages[index].on = pb.board[index].on;
        if (stages[index].on && (stages[index].type == FX_CHIPTUNE || stages[index].type == FX_ARP)) {
            any_synth = true;
        }
        if (stages[index].on && (stages[index].type == FX_WAH || stages[index].type == FX_WHAMMY)) {
            any_expr_fx = true;
        }
    }
    stage_count = pb.board_count;
    synth_active = any_synth;
    expr_fx_active = any_expr_fx;
    __enable_irq();

    input_gain.target = db_to_gain(pb.settings[SETTING_INPUT_TRIM]);
    float out_db = pb.settings[SETTING_OUTPUT_LEVEL];
    if (out_db > OUTPUT_LEVEL_MAX_DB) { out_db = OUTPUT_LEVEL_MAX_DB; }
    output_gain.target = output_is_muted() ? 0.0f : db_to_gain(out_db);
    apply_global_eq();
    apply_noise_filter();
    apply_test_signal();
}

void pedal_poll_synth(uint32_t now_ms)
{
    enum {
        SYNTH_POLL_INTERVAL_MS = 4u,
        SYNTH_PITCH_HOLD_MS    = 250u,
    };
    static uint32_t last_poll_ms;
    static uint32_t last_valid_ms;
    static bool     has_lock;
    static float    locked_hz;
    static bool     has_pending;
    static float    pending_hz;

    if (!synth_active || pb.screen == SCREEN_TUNER) {
        has_lock = false;
        has_pending = false;
        return;
    }
    if (now_ms - last_poll_ms < SYNTH_POLL_INTERVAL_MS) { return; }
    last_poll_ms = now_ms;

    float hz = 0.0f;
    float dip = 1.0f;
    bool measured = pitch_measure_fast(&hz, &dip);
    if (measured) {
        last_valid_ms = now_ms;
        if (!has_lock) {
            /* Coming from silence: lock immediately on the first clean YIN frame. */
            locked_hz = hz;
            has_lock = true;
            has_pending = false;
        } else if (hz >= locked_hz * 0.922f && hz <= locked_hz * 1.084f) {
            /* Within ~140 cents: smooth bends and vibrato immediately. */
            locked_hz = 0.72f * hz + 0.28f * locked_hz;
            has_pending = false;
        } else if (dip < 0.075f) {
            /* Very clean periodic waveform: snap immediately to the new note. */
            locked_hz = hz;
            has_pending = false;
        } else if (has_pending && hz >= pending_hz * 0.957f && hz <= pending_hz * 1.045f) {
            /* Two agreeing frames (~4 ms apart): snap cleanly to the new note. */
            locked_hz = 0.5f * (pending_hz + hz);
            has_pending = false;
        } else {
            pending_hz = hz;
            has_pending = true;
        }
    } else if (has_lock && (now_ms - last_valid_ms > SYNTH_PITCH_HOLD_MS)) {
        has_lock = false;
        has_pending = false;
    }

    const int count = stage_count;
    for (int i = 0; i < count; i++) {
        if (!stages[i].on) { continue; }
        if (stages[i].type == FX_CHIPTUNE) {
            fx_chiptune_set_pitch(&effect_states[i].chiptune, has_lock, locked_hz);
        } else if (stages[i].type == FX_ARP) {
            fx_arp_set_pitch(&effect_states[i].arp, has_lock, locked_hz);
        }
    }
}

void init_pedal(void)
{
    const float sample_rate = (float)AUDIO_SAMPLE_RATE_HZ;
    memset(state_types, -1, sizeof(state_types));
    fx_gate_init(&input_gate, sample_rate);
    fx_gate_set_release(&input_gate, INPUT_GATE_RELEASE_MS);
    applied_noise_filter = -1;
    memset(global_eq_state, 0, sizeof(global_eq_state));
    global_eq_live_set = 0;
    global_eq_initialized = false;
    fx_smoothed_init(&input_gain, sample_rate, 1.0f);
    fx_smoothed_init(&output_gain, sample_rate, 1.0f);
    fx_smoothed_init(&expression_gain, sample_rate, 1.0f);
    pedal_apply_board();
    audio_set_effect(process_chain);
}
