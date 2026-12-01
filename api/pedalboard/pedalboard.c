// The pedalboard's state and every action on it, ported from the prototype's
// core.js (state, act, values and the global part of PB.input).
#include "pedalboard.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

pb_state_t pb;
volatile bool pb_audio_dirty = true;

#define TOAST_MS            1500u
#define RESET_ARM_MS        3000u
#define ERASE_ARM_MS        3000u
#define LOOPER_VOLUME_STEP  5
#define TAP_WINDOW_MS       2500u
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

    preset = &pb.presets[0]; name_preset(preset, "CLEAN");
    add_slot(preset, FX_COMP, true);
    add_slot(preset, FX_CHORUS, false);
    slot = add_slot(preset, FX_DELAY, true); set_value(slot, "TIME", 420); set_value(slot, "MIX", 25);
    add_slot(preset, FX_REVERB, true);

    preset = &pb.presets[1]; name_preset(preset, "CRUNCH");
    add_slot(preset, FX_GATE, true);
    slot = add_slot(preset, FX_DRIVE, true); set_value(slot, "DRIVE", 24);
    add_slot(preset, FX_EQ, true);
    add_slot(preset, FX_DELAY, false);
    slot = add_slot(preset, FX_REVERB, true); set_value(slot, "DECAY", 1.6f);

    preset = &pb.presets[2]; name_preset(preset, "LEAD");
    add_slot(preset, FX_GATE, true);
    slot = add_slot(preset, FX_COMP, true); set_value(slot, "SUSTAIN", 6);
    slot = add_slot(preset, FX_DIST, true); set_value(slot, "GAIN", 8);
    slot = add_slot(preset, FX_EQ, true); set_value(slot, "MID", 4);
    slot = add_slot(preset, FX_DELAY, true); set_value(slot, "SYNC", option_index(FX_DELAY, "SYNC", "1/8.")); set_value(slot, "FEEDBK", 40);
    add_slot(preset, FX_REVERB, true);

    preset = &pb.presets[3]; name_preset(preset, "AMBIENT");
    add_slot(preset, FX_COMP, true);
    add_slot(preset, FX_CHORUS, true);
    add_slot(preset, FX_TREM, false);
    slot = add_slot(preset, FX_DELAY, true); set_value(slot, "TIME", 650); set_value(slot, "FEEDBK", 60); set_value(slot, "MIX", 45); set_value(slot, "MOD", 30);
    slot = add_slot(preset, FX_REVERB, true); set_value(slot, "DECAY", 7.5f); set_value(slot, "MIX", 45); set_value(slot, "TYPE", option_index(FX_REVERB, "TYPE", "HALL"));

    preset = &pb.presets[4]; name_preset(preset, "FUZZ");
    add_slot(preset, FX_FUZZ, true);
    add_slot(preset, FX_PHASER, true);
    add_slot(preset, FX_DELAY, false);
    add_slot(preset, FX_REVERB, true);

    preset = &pb.presets[5]; name_preset(preset, "SURF");
    slot = add_slot(preset, FX_TREM, true); set_value(slot, "SYNC", option_index(FX_TREM, "SYNC", "1/8"));
    slot = add_slot(preset, FX_REVERB, true); set_value(slot, "TYPE", option_index(FX_REVERB, "TYPE", "SPRING")); set_value(slot, "DECAY", 3); set_value(slot, "MIX", 40);

    preset = &pb.presets[6]; name_preset(preset, "FUNK");
    slot = add_slot(preset, FX_COMP, true); set_value(slot, "ATTACK", 4);
    add_slot(preset, FX_FLANGE, false);
    add_slot(preset, FX_BOOST, false);
    slot = add_slot(preset, FX_DELAY, false); set_value(slot, "TIME", 120);

    preset = &pb.presets[7]; name_preset(preset, "INIT");
}

static void load_factory_settings(void)
{
    pb.settings[SETTING_BRIGHTNESS] = 80;
    pb.settings[SETTING_FOOTSWITCH] = FOOTSWITCH_STOMP;
    pb.settings[SETTING_BYPASS] = 0;
    pb.settings[SETTING_INPUT_TRIM] = 0;
    pb.settings[SETTING_OUTPUT_LEVEL] = 0;
    pb.settings[SETTING_TUNER_MUTE] = TUNER_MUTE_ON;
    pb.settings[SETTING_SCREEN_SAVER] = 0;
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

// INIT is the empty preset: no pedals, so the guitar passes straight through.
#define POWER_ON_PRESET 7

void pb_init(void)
{
    memset(&pb, 0, sizeof(pb));
    load_factory_presets();
    load_factory_settings();
    pb.screen = SCREEN_HOME;
    pb.tuner_return = SCREEN_HOME;
    pb.cursor.presets = POWER_ON_PRESET;
    pb.tempo.bpm = 120;
    pb.tempo.last_tap = (uint32_t)-1000000;     // long ago: no tap lamp at start-up
    pb.tuner.reference = 440;
    snprintf(pb.tuner.note, sizeof(pb.tuner.note), "A");
    pb.tuner.octave = 2;
    pb.tuner.string = 1;
    pb.looper.volume_percent = 100;
    pb.preset_index = POWER_ON_PRESET;
    memcpy(pb.board, pb.presets[POWER_ON_PRESET].slots, sizeof(pb.board));
    pb.board_count = pb.presets[POWER_ON_PRESET].count;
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

void pb_save_preset(int index)
{
    index = clamp_int(index, 0, PB_PRESET_COUNT - 1);
    char name[PB_NAME_LENGTH];
    snprintf(name, sizeof(name), "%s", pb.presets[pb.preset_index].name);   // the loaded preset's name goes with it
    preset_t *preset = &pb.presets[index];
    memset(preset, 0, sizeof(*preset));
    snprintf(preset->name, sizeof(preset->name), "%s", name);
    memcpy(preset->slots, pb.board, sizeof(pb.board));
    preset->count = (uint8_t)pb.board_count;
    pb.preset_index = index;
    pb.edited = false;
    char text[40];
    snprintf(text, sizeof(text), "SAVED TO %02d", index + 1);
    pb_toast(text, TOAST_MS);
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

// Which parameter of an effect follows the tempo, and its SYNC choice.
typedef struct { int param; int sync_param; } sync_link_t;
static bool sync_link(int type, sync_link_t *link)
{
    if (type == FX_DELAY) { link->param = 0; link->sync_param = 5; return true; }
    if (type == FX_TREM)  { link->param = 0; link->sync_param = 3; return true; }
    return false;
}

// Delay: beats per repeat. Tremolo: pulses per beat. By option text.
static float sync_factor(int type, const char *option)
{
    static const struct { const char *option; float delay_beats; float tremolo_pulses; } FACTORS[] = {
        { "1/4", 1.0f, 1.0f }, { "1/8.", 0.75f, 0.0f }, { "1/8", 0.5f, 2.0f }, { "1/8T", 1.0f / 3.0f, 3.0f }, { "1/16", 0.0f, 4.0f },
    };
    for (size_t index = 0; index < sizeof(FACTORS) / sizeof(FACTORS[0]); index++) {
        if (strcmp(FACTORS[index].option, option) == 0) { return type == FX_DELAY ? FACTORS[index].delay_beats : FACTORS[index].tremolo_pulses; }
    }
    return 0.0f;
}

float pb_synced_value(const slot_t *slot, int param_index)
{
    sync_link_t link;
    if (!slot || !sync_link(slot->type, &link) || link.param != param_index) { return -1.0f; }
    const fx_param_t *sync = &FX_LIBRARY[slot->type].params[link.sync_param];
    const char *option = sync->options[(int)slot->values[link.sync_param]];
    if (strcmp(option, "OFF") == 0) { return -1.0f; }
    const float beat_ms = 60000.0f / (float)pb.tempo.bpm;
    const float factor = sync_factor(slot->type, option);
    if (slot->type == FX_DELAY) { return roundf(beat_ms * factor); }
    return roundf(1000.0f / beat_ms * factor * 10.0f) / 10.0f;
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
        // Turning a tempo-synced time takes it off sync, starting from where it was.
        const float synced = pb_synced_value(slot, param_index);
        if (synced >= 0.0f) {
            sync_link_t link;
            sync_link(slot->type, &link);
            slot->values[param_index] = clamp_float(synced, param->minimum, param->maximum);
            slot->values[link.sync_param] = 0;
        }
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
// Tempo
// ============================================================================

void pb_tap(void)
{
    const uint32_t t = now();
    // Keep the taps of the last 2.5 s, at most 4.
    int kept = 0;
    uint32_t taps[4];
    for (int index = 0; index < pb.tempo.tap_count; index++) {
        if (t - pb.tempo.taps[index] < TAP_WINDOW_MS) { taps[kept++] = pb.tempo.taps[index]; }
    }
    if (kept == 4) { memmove(taps, taps + 1, sizeof(uint32_t) * 3); kept = 3; }
    taps[kept++] = t;
    memcpy(pb.tempo.taps, taps, sizeof(taps));
    pb.tempo.tap_count = kept;
    pb.tempo.last_tap = t;
    if (kept >= 2) {
        const float average_ms = (float)(taps[kept - 1] - taps[0]) / (float)(kept - 1);
        pb.tempo.bpm = clamp_int((int)lroundf(60000.0f / average_ms), 40, 240);
        pb.tempo.beat_origin = t;
        pb_audio_dirty = true;
        char text[40];
        snprintf(text, sizeof(text), "TAP  %d BPM", pb.tempo.bpm);
        pb_toast(text, 1200);
    }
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

void pb_change_reference(int dir) { pb.tuner.reference = clamp_int(pb.tuner.reference + dir, 430, 450); }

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
    // Nearest open string, by pitch distance.
    int best = 0;
    float best_distance = 1e9f;
    for (int index = 0; index < GUITAR_STRING_COUNT; index++) {
        const float distance = fabsf(log2f(hz / GUITAR_STRINGS[index].hz));
        if (distance < best_distance) { best_distance = distance; best = index; }
    }
    pb.tuner.string = best;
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
        pb.system.reset_armed_until = 0;
        pb_load_preset(0);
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
    pb.looper.wanted = action;
}

bool pb_looper_erase_is_armed(void) { return now() < pb.looper.erase_armed_until; }

void pb_looper_erase(void)
{
    if (pb.looper.loop_seconds <= 0.0f) { return; }
    if (pb_looper_erase_is_armed()) { pb_looper_do(LOOPER_ACTION_ERASE); }
    else                            { pb.looper.erase_armed_until = now() + ERASE_ARM_MS; }
}

void pb_change_looper_volume(int dir)
{
    pb.looper.volume_percent = clamp_int(pb.looper.volume_percent + dir * LOOPER_VOLUME_STEP, 0, 100);
}

void pb_set_looper(looper_state_t state, float position_seconds, float loop_seconds)
{
    pb.looper.state = state;
    pb.looper.position_seconds = position_seconds;
    pb.looper.loop_seconds = loop_seconds;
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
    case PB_EVENT_FOOTSWITCH_HOLD:
        if (pb.screen == SCREEN_TUNER) { pb_leave_tuner(); } else { pb_open_tuner(); }
        return true;
    case PB_EVENT_FOOTSWITCH:
        if (pb.screen == SCREEN_TUNER) { pb_leave_tuner(); return true; }
        if ((int)pb.settings[SETTING_FOOTSWITCH] == FOOTSWITCH_PRESET) { pb_next_preset(); }
        else { pb_toggle_pedal(pb.selected); }
        return true;
    case PB_EVENT_BUTTON1:
        pb_tap();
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
    const float synced = pb_synced_value(slot, param_index);
    format_fixed(out, size, synced >= 0.0f ? synced : slot->values[param_index], decimals_for_step(param->step), param->show_plus);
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
    const float synced = pb_synced_value(slot, param_index);
    const float value = synced >= 0.0f ? synced : slot->values[param_index];
    return clamp_float((value - param->minimum) / (param->maximum - param->minimum), 0.0f, 1.0f);
}

bool pb_value_is_synced(const slot_t *slot, int param_index) { return pb_synced_value(slot, param_index) >= 0.0f; }

int pb_pages(const slot_t *slot)
{
    if (!slot || slot->type < 0) { return 1; }
    return (FX_LIBRARY[slot->type].param_count + 3) / 4;
}

void pb_setting_text(int setting, char *out, size_t size)
{
    const setting_info_t *info = &SETTINGS[setting];
    if (info->options) {
        snprintf(out, size, "%s", info->options[clamp_int((int)pb.settings[setting], 0, info->option_count - 1)]);
        return;
    }
    char number[16];
    format_fixed(number, sizeof(number), pb.settings[setting], decimals_for_step(info->step), info->show_plus);
    if (info->unit && info->unit[0]) { snprintf(out, size, "%s %s", number, info->unit); }
    else { snprintf(out, size, "%s", number); }
}
