// The pedalboard's state and every action on it, ported from the prototype's
// core.js (state, act, values and the global part of PB.input).
#include "pedalboard.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

pb_state_t pb;
volatile bool pb_audio_dirty = true;
bool pb_save_wanted;

#define TOAST_MS            1500u
#define CONFETTI_MS         3400u
#define RESET_ARM_MS        3000u
#define ERASE_ARM_MS        3000u
#define LOOPER_VOLUME_STEP  5
#define CLIP_HOLD_MS        1000u

static int clamp_int(int value, int low, int high) { return value < low ? low : value > high ? high : value; }
static float clamp_float(float value, float low, float high) { return value < low ? low : value > high ? high : value; }
static uint32_t now(void) { return pb.time_ms; }


// ============================================================================
// Factory presets
// ============================================================================

static slot_t make_slot(fx_type_t type, bool on)
{
    slot_t slot;
    memset(&slot, 0, sizeof(slot));
    slot.type = (int8_t)type;
    slot.on = on;
    const fx_info_t *info = &FX_LIBRARY[type];
    for (int index = 0; index < info->param_count; index++) { slot.values[index] = info->params[index].default_value; }
    return slot;
}

// Changes one setting of a factory slot by its label: set(&slot, "TIME", 420).
static void set_value(slot_t *slot, const char *label, float value)
{
    const fx_info_t *info = &FX_LIBRARY[slot->type];
    for (int index = 0; index < info->param_count; index++) {
        if (strcmp(info->params[index].label, label) == 0) { slot->values[index] = value; return; }
    }
}

// Option index by name: option_index(FX_REVERB, "TYPE", "HALL").
static float option_index(fx_type_t type, const char *label, const char *option)
{
    const fx_info_t *info = &FX_LIBRARY[type];
    for (int index = 0; index < info->param_count; index++) {
        const fx_param_t *param = &info->params[index];
        if (strcmp(param->label, label) != 0 || !param->options) { continue; }
        for (int choice = 0; choice < param->option_count; choice++) {
            if (strcmp(param->options[choice], option) == 0) { return (float)choice; }
        }
    }
    return 0.0f;
}

static slot_t *add_slot(preset_t *preset, fx_type_t type, bool on)
{
    if (preset->count == PB_MAX_PEDALS) { return &preset->slots[PB_MAX_PEDALS - 1]; }    // full: never write past the end
    preset->slots[preset->count] = make_slot(type, on);
    return &preset->slots[preset->count++];
}

static void name_preset(preset_t *preset, const char *name)
{
    memset(preset, 0, sizeof(*preset));
    snprintf(preset->name, sizeof(preset->name), "%s", name);
}

static void load_factory_presets(void)
{
    preset_t *preset;
    slot_t *slot;

    // No pedals: the guitar passes straight through. Saving over it is not allowed.
    preset = &pb.presets[PB_PASSTHROUGH_PRESET]; name_preset(preset, "PASSTHROUGH");

    preset = &pb.presets[1]; name_preset(preset, "CLEAN");
    add_slot(preset, FX_COMP, true);
    add_slot(preset, FX_CHORUS, false);
    slot = add_slot(preset, FX_DELAY, true); set_value(slot, "TIME", 420); set_value(slot, "MIX", 25);
    add_slot(preset, FX_REVERB, true);

    preset = &pb.presets[2]; name_preset(preset, "CRUNCH");
    add_slot(preset, FX_GATE, true);
    slot = add_slot(preset, FX_DRIVE, true); set_value(slot, "DRIVE", 24);
    add_slot(preset, FX_EQ, true);
    slot = add_slot(preset, FX_REVERB, true); set_value(slot, "DECAY", 1.6f);

    preset = &pb.presets[3]; name_preset(preset, "LEAD");
    slot = add_slot(preset, FX_COMP, true); set_value(slot, "SUSTAIN", 6);
    slot = add_slot(preset, FX_DIST, true); set_value(slot, "GAIN", 8);
    slot = add_slot(preset, FX_DELAY, true); set_value(slot, "TIME", 380); set_value(slot, "FEEDBK", 40);
    add_slot(preset, FX_REVERB, true);

    preset = &pb.presets[4]; name_preset(preset, "AMBIENT");
    add_slot(preset, FX_COMP, true);
    add_slot(preset, FX_CHORUS, true);
    slot = add_slot(preset, FX_DELAY, true); set_value(slot, "TIME", 650); set_value(slot, "FEEDBK", 60); set_value(slot, "MIX", 45); set_value(slot, "MOD", 30);
    slot = add_slot(preset, FX_REVERB, true); set_value(slot, "DECAY", 7.5f); set_value(slot, "MIX", 45); set_value(slot, "TYPE", option_index(FX_REVERB, "TYPE", "HALL"));

    preset = &pb.presets[5]; name_preset(preset, "FUZZ");
    add_slot(preset, FX_FUZZ, true);
    add_slot(preset, FX_PHASER, true);
    add_slot(preset, FX_DELAY, false);
    add_slot(preset, FX_REVERB, true);

    // Fixed instrument presets. Saving over them is not allowed.
    preset = &pb.presets[PB_CHIPTUNE_PRESET]; name_preset(preset, "CHIPTUNE");
    add_slot(preset, FX_CHIPTUNE, true);

    preset = &pb.presets[PB_VIOLIN_PRESET]; name_preset(preset, "VIOLIN");
    add_slot(preset, FX_VIOLIN, true);

    preset = &pb.presets[8]; name_preset(preset, "ARPEGGIO");
    add_slot(preset, FX_ARP, true);
}

static void load_factory_settings(void)
{
    pb.settings[SETTING_FOOTSWITCH] = FOOTSWITCH_STOMP;
    pb.settings[SETTING_BYPASS] = 0;
    pb.settings[SETTING_INPUT_TRIM] = 0;
    pb.settings[SETTING_OUTPUT_LEVEL] = 0;
    pb.settings[SETTING_TUNER_MUTE] = TUNER_MUTE_ON;
    pb.settings[SETTING_SCREEN_SAVER] = 0;
    pb.settings[SETTING_LIGHT_MODE] = LIGHT_MODE_OFF;
}


// ============================================================================
// Edited flag
// ============================================================================

static bool slots_equal(const slot_t *a, const slot_t *b)
{
    if (a->type != b->type || a->on != b->on) { return false; }
    const fx_info_t *info = &FX_LIBRARY[a->type];
    for (int index = 0; index < info->param_count; index++) {
        if (fabsf(a->values[index] - b->values[index]) > 1e-4f) { return false; }
    }
    return true;
}

// The working board has changed: work out whether it still matches the stored preset.
static void mark_edited(void)
{
    const preset_t *stored = &pb.presets[pb.preset_index];
    bool same = stored->count == pb.board_count;
    for (int index = 0; same && index < pb.board_count; index++) { same = slots_equal(&stored->slots[index], &pb.board[index]); }
    pb.edited = !same;
    pb_audio_dirty = true;
}


// ============================================================================
// Start-up and time
// ============================================================================

void pb_init(void)
{
    memset(&pb, 0, sizeof(pb));
    load_factory_presets();
    load_factory_settings();
    pb.screen = SCREEN_HOME;
    pb.tuner_return = SCREEN_HOME;
    pb.eq_return = SCREEN_HOME;
    pb.cursor.presets = PB_PASSTHROUGH_PRESET;
    pb.tuner.reference = 440;
    snprintf(pb.tuner.note, sizeof(pb.tuner.note), "A");
    pb.tuner.octave = 2;
    pb.tuner.string = 1;
    pb.looper.volume_percent = 100;
    pb.global_eq.on = true;
    for (int i = 0; i < GLOBAL_EQ_BANDS; i++) { pb.global_eq.bands[i] = 0.0f; }
    pb.noise_filter = 1;        // hum filter + gentle -75 dB gate by default
    pb.preset_index = PB_PASSTHROUGH_PRESET;
    memcpy(pb.board, pb.presets[PB_PASSTHROUGH_PRESET].slots, sizeof(pb.board));
    pb.board_count = pb.presets[PB_PASSTHROUGH_PRESET].count;
    pb_audio_dirty = true;
}

void pb_set_time(uint32_t time_ms) { pb.time_ms = time_ms; }


// ============================================================================
// Screens and toasts
// ============================================================================

void pb_go(screen_id_t screen) { pb.screen = screen; pb_audio_dirty = true; }
void pb_go_home(void) { pb_go(SCREEN_HOME); }

void pb_toast(const char *text, uint32_t duration_ms)
{
    snprintf(pb.toast.text, sizeof(pb.toast.text), "%s", text);
    pb.toast.until = now() + duration_ms;
}

void pb_trigger_confetti(void)
{
    pb.confetti.start_ms = now();
    pb.confetti.until = now() + CONFETTI_MS;
    pb.confetti.seed = pb.confetti.seed * 1664525u + 1013904223u + now();
}

bool pb_confetti_active(void)
{
    if (pb.confetti.until == pb.confetti.start_ms) { return false; }
    return (int32_t)(pb.confetti.until - now()) > 0 &&
           (int32_t)(now() - pb.confetti.start_ms) >= 0;
}


// ============================================================================
// Presets
// ============================================================================

void pb_load_preset(int index)
{
    index = clamp_int(index, 0, PB_PRESET_COUNT - 1);
    pb.preset_index = index;
    memcpy(pb.board, pb.presets[index].slots, sizeof(pb.board));
    pb.board_count = pb.presets[index].count;
    pb.selected = 0;
    pb.page = 0;
    pb.edited = false;
    pb_audio_dirty = true;
    char text[40];
    snprintf(text, sizeof(text), "LOADED %02d %s", index + 1, pb.presets[index].name);
    pb_toast(text, TOAST_MS);
}

void pb_next_preset(void) { pb_load_preset((pb.preset_index + 1) % PB_PRESET_COUNT); }

bool pb_preset_is_locked(int index)
{
    return index == PB_PASSTHROUGH_PRESET
        || index == PB_CHIPTUNE_PRESET
        || index == PB_VIOLIN_PRESET;
}

void pb_save_preset(int index)
{
    index = clamp_int(index, 0, PB_PRESET_COUNT - 1);
    if (pb_preset_is_locked(index)) {
        char text[40];
        snprintf(text, sizeof(text), "%s CAN'T BE CHANGED", pb.presets[index].name);
        pb_toast(text, TOAST_MS);
        return;
    }
    char name[PB_NAME_LENGTH];
    if (pb.preset_index == PB_PASSTHROUGH_PRESET) { snprintf(name, sizeof(name), "USER %u", (uint8_t)(index + 1)); }
    else { snprintf(name, sizeof(name), "%s", pb.presets[pb.preset_index].name); }   // the loaded preset's name goes with it
    preset_t *preset = &pb.presets[index];
    memset(preset, 0, sizeof(*preset));
    snprintf(preset->name, sizeof(preset->name), "%s", name);
    memcpy(preset->slots, pb.board, sizeof(pb.board));
    preset->count = (uint8_t)pb.board_count;
    pb.preset_index = index;
    pb.edited = false;
    pb_save_wanted = true;
    char text[40];
    snprintf(text, sizeof(text), "SAVED TO %02d", index + 1);
    pb_toast(text, TOAST_MS);
}


// ============================================================================
// What is kept on the SD card
// ============================================================================

void pb_get_saved(pb_saved_t *saved)
{
    memcpy(saved->presets, pb.presets, sizeof(saved->presets));
    memcpy(saved->settings, pb.settings, sizeof(saved->settings));
    saved->tuner_reference = pb.tuner.reference;
    saved->looper_volume_percent = pb.looper.volume_percent;
    saved->preset_index = pb.preset_index;
    saved->global_eq_on = pb.global_eq.on;
    memcpy(saved->global_eq_bands, pb.global_eq.bands, sizeof(saved->global_eq_bands));
    saved->noise_filter = pb.noise_filter;
}

// load_last_preset: go back to the preset that was in use (at power-on).
// Otherwise the board being played stays as it is.
void pb_restore(const pb_saved_t *saved, bool load_last_preset)
{
    for (int index = 0; index < PB_PRESET_COUNT; index++) {
        if (!pb_preset_is_locked(index)) { pb.presets[index] = saved->presets[index]; }
    }
    memcpy(pb.settings, saved->settings, sizeof(pb.settings));
    pb.tuner.reference = saved->tuner_reference;
    pb.looper.volume_percent = saved->looper_volume_percent;
    pb.global_eq.on = saved->global_eq_on;
    memcpy(pb.global_eq.bands, saved->global_eq_bands, sizeof(pb.global_eq.bands));
    pb.noise_filter = clamp_int(saved->noise_filter, 0, NOISE_FILTER_MAX);
    pb_audio_dirty = true;
    if (load_last_preset) {
        pb_load_preset(saved->preset_index);
        pb.cursor.presets = pb.preset_index;
    } else {
        mark_edited();      // the loaded preset may be a different one now
    }
}


// ============================================================================
// Pedals on the board
// ============================================================================

void pb_select_pedal(int index)
{
    if (!pb.board_count) { return; }
    pb.selected = clamp_int(index, 0, pb.board_count - 1);
    pb.page = 0;
}

void pb_next_pedal(void)
{
    if (pb.board_count) { pb_select_pedal((pb.selected + 1) % pb.board_count); }
}

void pb_toggle_pedal(int index)
{
    if (index < 0 || index >= pb.board_count) { return; }
    pb.board[index].on = !pb.board[index].on;
    mark_edited();
}

void pb_next_page(void)
{
    if (pb.selected >= pb.board_count) { return; }
    pb.page = (pb.page + 1) % pb_pages(&pb.board[pb.selected]);
}

bool pb_change_param(int slot_index, int param_index, int dir)
{
    if (slot_index < 0 || slot_index >= pb.board_count) { return false; }
    slot_t *slot = &pb.board[slot_index];
    const fx_param_t *param = pb_param(slot, param_index);
    if (!param) { return false; }
    if (param->options) {
        slot->values[param_index] = (float)clamp_int((int)slot->values[param_index] + dir, 0, param->option_count - 1);
    } else {
        const float next = roundf((slot->values[param_index] + (float)dir * param->step) / param->step) * param->step;
        slot->values[param_index] = clamp_float(roundf(next * 1000.0f) / 1000.0f, param->minimum, param->maximum);
    }
    mark_edited();
    return true;
}

void pb_set_pedal_type(int slot_index, int type)
{
    if (type == FX_EMPTY) {
        if (slot_index >= 0 && slot_index < pb.board_count) {
            memmove(&pb.board[slot_index], &pb.board[slot_index + 1], sizeof(slot_t) * (size_t)(pb.board_count - slot_index - 1));
            pb.board_count--;
            memset(&pb.board[pb.board_count], 0, sizeof(slot_t));
        }
    } else if (type >= 0 && type < FX_TYPE_COUNT) {
        if (slot_index >= pb.board_count) {
            if (pb.board_count < PB_MAX_PEDALS) { pb.board[pb.board_count++] = make_slot((fx_type_t)type, true); }
        } else if (slot_index >= 0) {
            pb.board[slot_index] = make_slot((fx_type_t)type, pb.board[slot_index].on);
        }
    }
    pb.selected = clamp_int(pb.selected, 0, pb.board_count > 0 ? pb.board_count - 1 : 0);
    pb.page = 0;
    mark_edited();
}

int pb_move_pedal(int slot_index, int dir)
{
    const int other = slot_index + dir;
    if (slot_index < 0 || other < 0 || slot_index >= pb.board_count || other >= pb.board_count) { return slot_index; }
    const slot_t moving = pb.board[slot_index];
    pb.board[slot_index] = pb.board[other];
    pb.board[other] = moving;
    if (pb.selected == slot_index) { pb.selected = other; }
    else if (pb.selected == other) { pb.selected = slot_index; }
    mark_edited();
    return other;
}


// ============================================================================
// Tuner
// ============================================================================

void pb_open_tuner(void)
{
    if (pb.screen == SCREEN_TUNER) { return; }
    pb.tuner_return = pb.screen;
    pb.screen = SCREEN_TUNER;
    pb_audio_dirty = true;      // the output may mute while tuning
}

void pb_leave_tuner(void)
{
    if (pb.screen != SCREEN_TUNER) { return; }
    pb.screen = pb.tuner_return;
    pb_audio_dirty = true;
}

void pb_change_reference(int dir) { pb.tuner.reference = clamp_int(pb.tuner.reference + dir, TUNER_REFERENCE_MIN, TUNER_REFERENCE_MAX); }

void pb_set_tuner_reading(bool signal, float hz)
{
    static const char *const NOTE_NAMES[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    pb.tuner.signal = signal && hz > 20.0f;
    if (!pb.tuner.signal) { return; }
    // Semitones from A4 at the reference pitch, then the nearest note and how far off it is.
    const float semitones = 12.0f * log2f(hz / (float)pb.tuner.reference);
    const int nearest = (int)lroundf(semitones);
    const int midi = 69 + nearest;
    snprintf(pb.tuner.note, sizeof(pb.tuner.note), "%s", NOTE_NAMES[((midi % 12) + 12) % 12]);
    pb.tuner.octave = midi / 12 - 1;
    pb.tuner.cents = roundf((semitones - (float)nearest) * 1000.0f) / 10.0f;
    pb.tuner.hz = roundf(hz * 100.0f) / 100.0f;
    // Nearest open string, by pitch distance (scaled to the active A4 reference).
    const float ref_scale = (float)pb.tuner.reference / 440.0f;
    int best = 0;
    float best_distance = 1e9f;
    for (int index = 0; index < GUITAR_STRING_COUNT; index++) {
        const float distance = fabsf(log2f(hz / (GUITAR_STRINGS[index].hz * ref_scale)));
        if (distance < best_distance) { best_distance = distance; best = index; }
    }
    pb.tuner.string = best;
}


// ============================================================================
// Global 4-band EQ and noise filter (Knob 5)
// ============================================================================

void pb_open_eq(void)
{
    if (pb.screen == SCREEN_EQ) { return; }
    pb.eq_return = (pb.screen == SCREEN_TUNER) ? pb.tuner_return : pb.screen;
    pb.screen = SCREEN_EQ;
    pb_audio_dirty = true;
}

void pb_leave_eq(void)
{
    if (pb.screen != SCREEN_EQ) { return; }
    pb.screen = pb.eq_return;
    pb_audio_dirty = true;
}

void pb_toggle_global_eq(void)
{
    pb.global_eq.on = !pb.global_eq.on;
    pb_audio_dirty = true;
    pb_toast(pb.global_eq.on ? "GLOBAL EQ ON" : "GLOBAL EQ BYPASSED", TOAST_MS);
}

void pb_change_global_eq_band(int band, int dir)
{
    if (band < 0 || band >= GLOBAL_EQ_BANDS) { return; }
    const float next = roundf((pb.global_eq.bands[band] + (float)dir * GLOBAL_EQ_STEP_DB) / GLOBAL_EQ_STEP_DB)
                     * GLOBAL_EQ_STEP_DB;
    pb.global_eq.bands[band] = clamp_float(roundf(next * 10.0f) / 10.0f, GLOBAL_EQ_MIN_DB, GLOBAL_EQ_MAX_DB);
    if (!pb.global_eq.on) { pb.global_eq.on = true; }   // turning a band engages EQ
    pb_audio_dirty = true;
}

void pb_reset_global_eq(void)
{
    for (int i = 0; i < GLOBAL_EQ_BANDS; i++) { pb.global_eq.bands[i] = 0.0f; }
    pb_audio_dirty = true;
    pb_toast("GLOBAL EQ FLAT", TOAST_MS);
}

float pb_noise_filter_threshold_db(int level)
{
    level = clamp_int(level, 1, NOISE_FILTER_MAX);
    return -80.0f + 5.0f * (float)level;    // 1 -> -75 dB .. 10 -> -30 dB
}

void pb_change_noise_filter(int dir)
{
    pb.noise_filter = clamp_int(pb.noise_filter + dir, 0, NOISE_FILTER_MAX);
    pb_audio_dirty = true;
    char text[40];
    if (pb.noise_filter == 0) {
        snprintf(text, sizeof(text), "NOISE FILTER: OFF");
    } else {
        snprintf(text, sizeof(text), "NOISE FILTER: %d (%d dB)",
                 pb.noise_filter, (int)pb_noise_filter_threshold_db(pb.noise_filter));
    }
    pb_toast(text, TOAST_MS);
}


// ============================================================================
// Settings and system
// ============================================================================

void pb_change_setting(int setting, int dir)
{
    if (setting < 0 || setting >= SETTING_COUNT) { return; }
    const setting_info_t *info = &SETTINGS[setting];
    if (info->options) {
        pb.settings[setting] = (float)clamp_int((int)pb.settings[setting] + dir, 0, info->option_count - 1);
    } else {
        const float next = roundf((pb.settings[setting] + (float)dir * info->step) * 1000.0f) / 1000.0f;
        pb.settings[setting] = clamp_float(next, info->minimum, info->maximum);
    }
    pb_audio_dirty = true;
}

bool pb_output_is_muted(void)
{
    return pb.settings[SETTING_OUTPUT_LEVEL] <= OUTPUT_LEVEL_MUTE_DB + 0.01f;
}

void pb_change_volume(int dir)
{
    pb_change_setting(SETTING_OUTPUT_LEVEL, dir);
    char value[20];
    char text[40];
    pb_setting_text(SETTING_OUTPUT_LEVEL, value, sizeof(value));
    snprintf(text, sizeof(text), "VOLUME: %s", value);
    pb_toast(text, TOAST_MS);
}

void pb_change_test_signal(int dir)
{
    pb.system.test_signal = clamp_int(pb.system.test_signal + dir, 0, TEST_SIGNAL_COUNT - 1);
    pb_audio_dirty = true;
}

void pb_factory_reset(void)
{
    if (now() < pb.system.reset_armed_until) {
        load_factory_presets();
        load_factory_settings();
        pb.global_eq.on = true;
        for (int i = 0; i < GLOBAL_EQ_BANDS; i++) { pb.global_eq.bands[i] = 0.0f; }
        pb.noise_filter = 1;
        pb.system.reset_armed_until = 0;
        pb_load_preset(PB_PASSTHROUGH_PRESET);
        pb_save_wanted = true;
        pb_toast("FACTORY SETTINGS RESTORED", 2000);
    } else {
        pb.system.reset_armed_until = now() + RESET_ARM_MS;
    }
}

// ============================================================================
// Looper
// ============================================================================

void pb_looper_do(looper_action_t action)
{
    pb.looper.erase_armed_until = 0;
    pb.looper.erase_all_armed_until = 0;
    pb.looper.wanted = action;
}

bool pb_looper_erase_is_armed(void) { return now() < pb.looper.erase_armed_until; }
bool pb_looper_erase_all_is_armed(void) { return now() < pb.looper.erase_all_armed_until; }

void pb_looper_erase(void)
{
    if (pb.looper.loop_seconds <= 0.0f) { return; }
    pb.looper.erase_all_armed_until = 0;
    if (pb_looper_erase_is_armed()) { pb_looper_do(LOOPER_ACTION_ERASE); }
    else                            { pb.looper.erase_armed_until = now() + ERASE_ARM_MS; }
}

void pb_looper_erase_all(void)
{
    if (pb.looper.occupied_mask == 0U && pb.looper.loop_seconds <= 0.0f) { return; }
    pb.looper.erase_armed_until = 0;
    if (pb_looper_erase_all_is_armed()) { pb_looper_do(LOOPER_ACTION_ERASE_ALL); }
    else                                { pb.looper.erase_all_armed_until = now() + ERASE_ARM_MS; }
}

void pb_change_looper_volume(int dir)
{
    pb.looper.volume_percent = clamp_int(pb.looper.volume_percent + dir * LOOPER_VOLUME_STEP, 0, 100);
}

void pb_set_looper(looper_state_t state, float position_seconds, float loop_seconds,
                   int slot, uint8_t occupied_mask,
                   const looper_state_t slot_states[LOOPER_SLOT_COUNT])
{
    if (pb.looper.slot != slot) { pb.looper.erase_armed_until = 0; }
    pb.looper.state = state;
    pb.looper.position_seconds = position_seconds;
    pb.looper.loop_seconds = loop_seconds;
    pb.looper.slot = slot;
    pb.looper.occupied_mask = occupied_mask;
    if (slot_states != NULL) {
        for (int i = 0; i < (int)LOOPER_SLOT_COUNT; i++) {
            pb.looper.slot_states[i] = slot_states[i];
        }
    }
}

void pb_set_levels(float input_level, float output_level, bool clipped)
{
    pb.meters.in = clamp_float(input_level, 0.0f, 1.0f);
    pb.meters.out = clamp_float(output_level, 0.0f, 1.0f);
    if (clipped) { pb.meters.clip_until = now() + CLIP_HOLD_MS; }
}


// ============================================================================
// Input that works on every screen
// ============================================================================

bool pb_handle_global_input(const pb_event_t *event)
{
    if (event->type == PB_EVENT_TURN)  { pb.last_turn = (pb_moment_t){ true, event->knob, event->dir, now() }; }
    if (event->type == PB_EVENT_PRESS) { pb.last_press = (pb_moment_t){ true, event->knob, 0, now() }; }

    switch (event->type) {
    case PB_EVENT_TURN:
        if (event->knob == 4) {
            if (pb.screen == SCREEN_HOME || pb.screen == SCREEN_MENU ||
                pb.screen == SCREEN_PRESETS || pb.screen == SCREEN_SYSTEM) {
                pb_change_volume(event->dir);
                return true;
            }
            return false;
        }
        return false;
    case PB_EVENT_PRESS:
        if (event->knob == 4) { pb_trigger_confetti(); return true; }
        return false;
    case PB_EVENT_FOOTSWITCH:
        if (pb.screen == SCREEN_TUNER) { pb_leave_tuner(); return true; }
        if (event->knob == 0 && (int)pb.settings[SETTING_FOOTSWITCH] == FOOTSWITCH_PRESET) { pb_next_preset(); }
        else { pb_toggle_pedal(event->knob); }
        return true;
    case PB_EVENT_BUTTON2:
        // On home it selects the next pedal (the home screen handles that).
        if (pb.screen == SCREEN_HOME) { return false; }
        pb_go_home();
        return true;
    default:
        return false;
    }
}


// ============================================================================
// Values, for drawing
// ============================================================================

void format_fixed(char *out, size_t size, float value, int decimals, bool show_plus)
{
    int scale = 1;
    for (int index = 0; index < decimals; index++) { scale *= 10; }
    const long scaled = lroundf(value * (float)scale);
    const char *sign = scaled < 0 ? "-" : (show_plus && scaled > 0 ? "+" : "");
    const long magnitude = scaled < 0 ? -scaled : scaled;
    if (decimals == 0) {
        snprintf(out, size, "%s%ld", sign, magnitude);
    } else {
        snprintf(out, size, "%s%ld.%0*ld", sign, magnitude / scale, decimals, magnitude % scale);
    }
}

const fx_param_t *pb_param(const slot_t *slot, int param_index)
{
    if (!slot || slot->type < 0 || slot->type >= FX_TYPE_COUNT) { return NULL; }
    const fx_info_t *info = &FX_LIBRARY[slot->type];
    return param_index >= 0 && param_index < info->param_count ? &info->params[param_index] : NULL;
}

static int decimals_for_step(float step) { return step >= 1.0f ? 0 : step >= 0.1f ? 1 : 2; }

void pb_value_text(const slot_t *slot, int param_index, char *out, size_t size)
{
    const fx_param_t *param = pb_param(slot, param_index);
    if (!param) { if (size) { out[0] = '\0'; } return; }
    if (param->options) {
        snprintf(out, size, "%s", param->options[clamp_int((int)slot->values[param_index], 0, param->option_count - 1)]);
        return;
    }
    format_fixed(out, size, slot->values[param_index], decimals_for_step(param->step), param->show_plus);
}

const char *pb_value_unit(const slot_t *slot, int param_index)
{
    const fx_param_t *param = pb_param(slot, param_index);
    return param ? param->unit : "";
}

float pb_value_fraction(const slot_t *slot, int param_index)
{
    const fx_param_t *param = pb_param(slot, param_index);
    if (!param) { return 0.0f; }
    if (param->options) { return param->option_count > 1 ? slot->values[param_index] / (float)(param->option_count - 1) : 0.0f; }
    return clamp_float((slot->values[param_index] - param->minimum) / (param->maximum - param->minimum), 0.0f, 1.0f);
}

int pb_pages(const slot_t *slot)
{
    if (!slot || slot->type < 0 || slot->type >= FX_TYPE_COUNT) { return 1; }
    int pages = (FX_LIBRARY[slot->type].param_count + 3) / 4;
    return pages > 0 ? pages : 1;
}

void pb_setting_text(int setting, char *out, size_t size)
{
    const setting_info_t *info = &SETTINGS[setting];
    if (info->options) {
        snprintf(out, size, "%s", info->options[clamp_int((int)pb.settings[setting], 0, info->option_count - 1)]);
        return;
    }
    if (setting == SETTING_OUTPUT_LEVEL && pb_output_is_muted()) {
        snprintf(out, size, "MUTE");
        return;
    }
    char number[16];
    format_fixed(number, sizeof(number), pb.settings[setting], decimals_for_step(info->step), info->show_plus);
    if (info->unit && info->unit[0]) { snprintf(out, size, "%s %s", number, info->unit); }
    else { snprintf(out, size, "%s", number); }
}
