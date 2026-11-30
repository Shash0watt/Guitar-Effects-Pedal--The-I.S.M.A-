// The 13 effects the pedalboard offers, their settings and factory values.
// Same table as the prototype (ui-prototype/pedalboard/core.js LIB).
// The audio side (api/pedal) runs the ones it has DSP for; the others pass
// the sound through unchanged for now.
#include "pedalboard.h"

#define COUNT(array) ((uint8_t)(sizeof(array) / sizeof((array)[0])))
// A number setting:  NUMBER("DRIVE", "dB", 0, 40, 1, 20, true)
#define NUMBER(label_text, unit_text, low, high, step_size, start, plus) \
    { .label = label_text, .unit = unit_text, .minimum = low, .maximum = high, .step = step_size, \
      .default_value = start, .show_plus = plus, .options = NULL, .option_count = 0 }
// A choice:  CHOICE("TYPE", REVERB_TYPES, 1)
#define CHOICE(label_text, option_list, start) \
    { .label = label_text, .unit = "", .minimum = 0, .maximum = COUNT(option_list) - 1, .step = 1, \
      .default_value = start, .show_plus = false, .options = option_list, .option_count = COUNT(option_list) }

static const char *const PHASER_STAGES[] = { "4", "6", "8", "12" };
static const char *const TREMOLO_SHAPES[] = { "SINE", "TRI", "SQUARE" };
static const char *const TREMOLO_SYNC[] = { "OFF", "1/4", "1/8", "1/8T", "1/16" };
static const char *const DELAY_SYNC[] = { "OFF", "1/4", "1/8.", "1/8", "1/8T" };
static const char *const REVERB_TYPES[] = { "ROOM", "HALL", "PLATE", "SPRING" };

static const fx_param_t GATE_PARAMS[] = {
    NUMBER("THRESH", "dB", -80, -20, 1, -55, false), NUMBER("RELEASE", "ms", 10, 500, 10, 120, false),
};
static const fx_param_t COMP_PARAMS[] = {
    NUMBER("SUSTAIN", "", 0, 10, 0.5f, 5, false), NUMBER("ATTACK", "ms", 1, 50, 1, 12, false),
    NUMBER("LEVEL", "dB", -12, 12, 0.5f, 0, true), NUMBER("BLEND", "%", 0, 100, 5, 70, false),
};
static const fx_param_t BOOST_PARAMS[] = {
    NUMBER("GAIN", "dB", 0, 20, 0.5f, 6, true), NUMBER("TONE", "", 0, 10, 0.5f, 5, false),
};
static const fx_param_t DRIVE_PARAMS[] = {
    NUMBER("DRIVE", "dB", 0, 40, 1, 20, true), NUMBER("TONE", "", 0, 10, 0.5f, 5, false),
    NUMBER("LEVEL", "dB", -20, 0, 0.5f, -10, true),
};
static const fx_param_t DIST_PARAMS[] = {
    NUMBER("GAIN", "", 0, 10, 0.5f, 7, false), NUMBER("TONE", "", 0, 10, 0.5f, 6, false),
    NUMBER("LEVEL", "dB", -20, 0, 0.5f, -8, true),
};
static const fx_param_t FUZZ_PARAMS[] = {
    NUMBER("FUZZ", "", 0, 10, 0.5f, 8, false), NUMBER("TONE", "", 0, 10, 0.5f, 4, false),
    NUMBER("LEVEL", "dB", -20, 0, 0.5f, -6, true),
};
static const fx_param_t EQ_PARAMS[] = {
    NUMBER("BASS", "dB", -12, 12, 0.5f, 0, true), NUMBER("MID", "dB", -12, 12, 0.5f, 2, true),
    NUMBER("TREBLE", "dB", -12, 12, 0.5f, -1, true), NUMBER("LEVEL", "dB", -12, 12, 0.5f, 0, true),
};
static const fx_param_t CHORUS_PARAMS[] = {
    NUMBER("RATE", "Hz", 0.1f, 5, 0.1f, 0.8f, false), NUMBER("DEPTH", "%", 0, 100, 5, 45, false),
    NUMBER("MIX", "%", 0, 100, 5, 50, false), NUMBER("TONE", "", 0, 10, 0.5f, 6, false),
};
static const fx_param_t FLANGE_PARAMS[] = {
    NUMBER("RATE", "Hz", 0.05f, 3, 0.05f, 0.3f, false), NUMBER("DEPTH", "%", 0, 100, 5, 60, false),
    NUMBER("FEEDBK", "%", 0, 95, 5, 50, false), NUMBER("MIX", "%", 0, 100, 5, 50, false),
};
static const fx_param_t PHASER_PARAMS[] = {
    NUMBER("RATE", "Hz", 0.05f, 5, 0.05f, 0.6f, false), NUMBER("DEPTH", "%", 0, 100, 5, 70, false),
    NUMBER("FEEDBK", "%", 0, 95, 5, 30, false), CHOICE("STAGES", PHASER_STAGES, 0),
};
static const fx_param_t TREM_PARAMS[] = {
    NUMBER("RATE", "Hz", 0.5f, 12, 0.1f, 4.5f, false), NUMBER("DEPTH", "%", 0, 100, 5, 60, false),
    CHOICE("SHAPE", TREMOLO_SHAPES, 0), CHOICE("SYNC", TREMOLO_SYNC, 0),
};
static const fx_param_t DELAY_PARAMS[] = {
    NUMBER("TIME", "ms", 20, 2000, 10, 380, false), NUMBER("FEEDBK", "%", 0, 95, 5, 35, false),
    NUMBER("MIX", "%", 0, 100, 5, 30, false), NUMBER("TONE", "", 0, 10, 0.5f, 6, false),
    NUMBER("MOD", "%", 0, 100, 5, 10, false), CHOICE("SYNC", DELAY_SYNC, 0),
};
static const fx_param_t REVERB_PARAMS[] = {
    NUMBER("DECAY", "s", 0.2f, 10, 0.1f, 2.4f, false), NUMBER("MIX", "%", 0, 100, 5, 25, false),
    NUMBER("TONE", "", 0, 10, 0.5f, 5, false), NUMBER("PRE-DLY", "ms", 0, 200, 5, 20, false),
    CHOICE("TYPE", REVERB_TYPES, 1),
};

#define EFFECT(tile_name, full_name, kind_name, enclosure, blurb_text, param_list) \
    { .tile = tile_name, .name = full_name, .kind = kind_name, .blurb = blurb_text, .color = enclosure, \
      .params = param_list, .param_count = COUNT(param_list) }

const fx_info_t FX_LIBRARY[FX_TYPE_COUNT] = {
    [FX_GATE]   = EFFECT("GATE",   "NOISE GATE",  "DYNAMICS",   0x4a5058, "Cuts hiss and hum between notes.", GATE_PARAMS),
    [FX_COMP]   = EFFECT("COMP",   "COMPRESSOR",  "DYNAMICS",   0x2f62a8, "Evens out your picking and adds sustain.", COMP_PARAMS),
    [FX_BOOST]  = EFFECT("BOOST",  "CLEAN BOOST", "GAIN",       0xc9972e, "More level without more dirt.", BOOST_PARAMS),
    [FX_DRIVE]  = EFFECT("DRIVE",  "OVERDRIVE",   "GAIN",       0x2f7d4f, "Warm, amp-like breakup that cleans up with your guitar's volume.", DRIVE_PARAMS),
    [FX_DIST]   = EFFECT("DIST",   "DISTORTION",  "GAIN",       0xc4692a, "Tight, high-gain crunch for riffs and leads.", DIST_PARAMS),
    [FX_FUZZ]   = EFFECT("FUZZ",   "FUZZ",        "GAIN",       0x6f4aa0, "Thick, saturated, vintage silicon fuzz.", FUZZ_PARAMS),
    [FX_EQ]     = EFFECT("EQ",     "GRAPHIC EQ",  "TONE",       0x7d8791, "Shapes bass, mids and treble after the dirt.", EQ_PARAMS),
    [FX_CHORUS] = EFFECT("CHORUS", "CHORUS",      "MODULATION", 0x2a8a85, "Shimmer and width from a gently detuned copy.", CHORUS_PARAMS),
    [FX_FLANGE] = EFFECT("FLANGE", "FLANGER",     "MODULATION", 0x9a2f63, "Jet-plane sweep from a short, moving delay.", FLANGE_PARAMS),
    [FX_PHASER] = EFFECT("PHASER", "PHASER",      "MODULATION", 0xd07a26, "Swirling notches that sweep through the sound.", PHASER_PARAMS),
    [FX_TREM]   = EFFECT("TREM",   "TREMOLO",     "MODULATION", 0xa8402f, "Rhythmic volume pulsing, from gentle to choppy.", TREM_PARAMS),
    [FX_DELAY]  = EFFECT("DELAY",  "DELAY",       "TIME",       0xd9d2c1, "Echoes, from slapback to long ambient repeats.", DELAY_PARAMS),
    [FX_REVERB] = EFFECT("REVERB", "REVERB",      "TIME",       0x264a6b, "Room, hall, plate or spring space around every note.", REVERB_PARAMS),
};

// --- Settings and other lists ---

static const char *const FOOTSWITCH_MODES[] = { "STOMP", "PRESET" };
static const char *const BYPASS_TYPES[] = { "TRUE", "BUFFERED" };
static const char *const ON_OFF[] = { "ON", "OFF" };
static const char *const SCREEN_SAVER_TIMES[] = { "OFF", "5 MIN", "15 MIN" };

#define SETTING_NUMBER(label_text, low, high, step_size, unit_text, plus) \
    { .label = label_text, .options = NULL, .option_count = 0, .minimum = low, .maximum = high, .step = step_size, .unit = unit_text, .show_plus = plus }
#define SETTING_CHOICE(label_text, option_list) \
    { .label = label_text, .options = option_list, .option_count = COUNT(option_list), .minimum = 0, .maximum = COUNT(option_list) - 1, .step = 1, .unit = "", .show_plus = false }

const setting_info_t SETTINGS[SETTING_COUNT] = {
    [SETTING_BRIGHTNESS]   = SETTING_NUMBER("DISPLAY BRIGHTNESS", 10, 100, 10, "%", false),
    [SETTING_FOOTSWITCH]   = SETTING_CHOICE("FOOTSWITCH MODE", FOOTSWITCH_MODES),
    [SETTING_BYPASS]       = SETTING_CHOICE("BYPASS TYPE", BYPASS_TYPES),
    [SETTING_INPUT_TRIM]   = SETTING_NUMBER("INPUT TRIM", -12, 12, 0.5f, "dB", true),
    [SETTING_OUTPUT_LEVEL] = SETTING_NUMBER("OUTPUT LEVEL", -24, 6, 0.5f, "dB", true),
    [SETTING_TUNER_MUTE]   = SETTING_CHOICE("MUTE WHILE TUNING", ON_OFF),
    [SETTING_SCREEN_SAVER] = SETTING_CHOICE("SCREEN SAVER", SCREEN_SAVER_TIMES),
};

const char *const TEST_SIGNAL_NAMES[TEST_SIGNAL_COUNT] = { "OFF", "1 kHz TONE", "MUTE" };

const menu_item_t MENU_ITEMS[MENU_ITEM_COUNT] = {
    { SCREEN_PRESETS, "PRESETS" }, { SCREEN_BOARD, "PEDALBOARD" }, { SCREEN_TUNER, "TUNER" },
    { SCREEN_TEMPO, "TEMPO" }, { SCREEN_SETTINGS, "SETTINGS" }, { SCREEN_SYSTEM, "SYSTEM" },
};

const guitar_string_t GUITAR_STRINGS[GUITAR_STRING_COUNT] = {
    { "E", 2, 82.41f }, { "A", 2, 110.0f }, { "D", 3, 146.83f },
    { "G", 3, 196.0f }, { "B", 3, 246.94f }, { "E", 4, 329.63f },
};

const char *const SUBDIVISIONS[SUBDIVISION_COUNT] = { "1/4", "1/8.", "1/8", "1/8T" };
