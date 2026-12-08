// Settings: one row per SETTINGS item, label left and value right, with one
// line of help for the selected setting under the list. Knob 1 moves the amber
// marker, knob 2 changes the selected value, knob 4 goes back to the menu.
// Port of ui-prototype/pedalboard/screens/settings.js.
//
// Controls:
//   Knob 1 turn: select a setting
//   Knob 2 turn: change its value
//   Knob 4 press: back to the menu
//
// Redraw cost: moving the cursor changes the marker, two label colours and the
// help line; changing a value changes the value text and its bar (or which
// option is lit). Rows never get a filled highlight.

#include <math.h>
#include <stddef.h>

#include "screens.h"
#include "../fonts.h"
#include "../gfx.h"
#include "../kit.h"

#define ROW_TOP      34
#define ROW_HEIGHT   30
#define MARKER_X     8
#define LABEL_X      22
#define VALUE_RIGHT  464
#define BAR_LEFT     236
#define BAR_WIDTH    128
#define OPTION_GAP   14
#define HELP_Y       256    // top of the help line: the whole line sits in one 16 px band
#define HELP_LEFT    16
#define HELP_WIDTH   448

#define VALUE_TURN_HIGHLIGHT_MS 1500   // the prototype's recentlyTurned default

// One line per setting, short enough to fit the 448 px help line.
static const char *const SETTING_HELP[SETTING_COUNT] = {
    [SETTING_BRIGHTNESS]   = "Screen backlight. Lower it on dark stages, raise it in daylight.",
    [SETTING_FOOTSWITCH]   = "Footswitch 1. STOMP: toggles pedal 1. PRESET: steps to the next preset.",
    [SETTING_BYPASS]       = "TRUE: a relay joins in and out. BUFFERED: keeps treble on long cables.",
    [SETTING_INPUT_TRIM]   = "Matches your pickups: up for single coils, down for hot humbuckers.",
    [SETTING_OUTPUT_LEVEL] = "Master level to the amp, after every pedal. 0 dB is unity.",
    [SETTING_TUNER_MUTE]   = "ON: the output is silent while the tuner is open. OFF: you hear it.",
    [SETTING_SCREEN_SAVER] = "Dims the screen after this long without touching a knob or switch.",
};

static int clamp_int(int value, int low, int high) {
    return value < low ? low : value > high ? high : value;
}

static float clamp_float(float value, float low, float high) {
    return value < low ? low : value > high ? high : value;
}

// Same as JavaScript's Math.round, so pixel edges land where the prototype puts them.
static float round_pixel(float value) {
    return floorf(value + 0.5f);
}

static float row_center(int index) {
    return ROW_TOP + index * ROW_HEIGHT + ROW_HEIGHT / 2.0f;
}

static float range_fraction(const setting_info_t *item, float value) {
    return clamp_float((value - item->minimum) / (item->maximum - item->minimum), 0, 1);
}

// The prototype marks the settings that go either side of zero as "signed";
// in C that is show_plus (the same flag that gives "+6 dB"). Their bar fills
// from zero rather than from the left end.
static bool is_signed_setting(const setting_info_t *item) {
    return item->show_plus;
}

static void draw_selection_marker(float center_y) {
    const float points[3][2] = {
        { MARKER_X, center_y - 6 }, { MARKER_X + 6, center_y }, { MARKER_X, center_y + 6 },
    };
    gfx_polygon(points, 3, COLOR_AMBER);
}

// Track, fill (from zero for signed settings) and a cream thumb at the value.
static void draw_range_bar(const setting_info_t *item, float value, float center_y) {
    const float origin = is_signed_setting(item) ? range_fraction(item, 0) : 0;
    const float position = range_fraction(item, value);
    const float fill_left = round_pixel(BAR_LEFT + fminf(origin, position) * BAR_WIDTH);
    const float fill_right = round_pixel(BAR_LEFT + fmaxf(origin, position) * BAR_WIDTH);
    gfx_rect(BAR_LEFT, center_y - 2, BAR_WIDTH, 4, COLOR_SEGMENT_OFF);
    if (fill_right > fill_left) gfx_rect(fill_left, center_y - 2, fill_right - fill_left, 4, COLOR_AMBER_DIM);
    if (is_signed_setting(item)) gfx_rect(round_pixel(BAR_LEFT + origin * BAR_WIDTH) - 1, center_y - 6, 2, 12, COLOR_MUTED);
    gfx_rect(round_pixel(BAR_LEFT + position * BAR_WIDTH) - 1, center_y - 5, 3, 10, COLOR_CREAM);
}

// All options right-aligned, the current one bright and underlined.
static void draw_options(const setting_info_t *item, int current_option, float center_y, rgb_t value_color) {
    float right = VALUE_RIGHT;
    for (int option_index = item->option_count - 1; option_index >= 0; option_index--) {
        const char *option = item->options[option_index];
        const bool is_current = option_index == current_option;
        const text_style_t option_style = TEXT_STYLE(font_mid, is_current ? value_color : COLOR_MUTED,
                                                     .align = ALIGN_RIGHT, .baseline = BASELINE_MIDDLE, .letter_spacing = 1);
        const float width = gfx_measure(option, option_style.font, option_style.letter_spacing);
        gfx_text(option, right, center_y, option_style);
        if (is_current) gfx_rect(round_pixel(right - width), center_y + 10, round_pixel(width), 2, COLOR_AMBER_DIM);
        right -= width + OPTION_GAP;
    }
}

static void draw_row(int index, bool selected) {
    const setting_info_t *item = &SETTINGS[index];
    const float value = pb.settings[index];
    const float center_y = row_center(index);
    // The value lights amber while knob 2 or knob 4 is being turned, so you see what moves.
    const bool value_turning = kit_recently_turned(1, VALUE_TURN_HIGHLIGHT_MS) ||
                               kit_recently_turned(3, VALUE_TURN_HIGHLIGHT_MS);
    const rgb_t value_color = selected && value_turning ? COLOR_AMBER : COLOR_CREAM;

    if (selected) draw_selection_marker(center_y);
    gfx_text(item->label, LABEL_X, center_y,
             TEXT_STYLE(font_mid, selected ? COLOR_CREAM : COLOR_LABEL, .baseline = BASELINE_MIDDLE, .letter_spacing = 1));
    if (item->options) {
        draw_options(item, (int)value, center_y, value_color);
    } else {
        char value_text[24];
        draw_range_bar(item, value, center_y);
        pb_setting_text(index, value_text, sizeof value_text);
        gfx_text(value_text, VALUE_RIGHT, center_y,
                 TEXT_STYLE(font_mid, value_color, .align = ALIGN_RIGHT, .baseline = BASELINE_MIDDLE, .letter_spacing = 0.5f));
    }
    if (index < SETTING_COUNT - 1) gfx_rect(LABEL_X, ROW_TOP + (index + 1) * ROW_HEIGHT, VALUE_RIGHT - LABEL_X, 1, COLOR_HAIRLINE);
}

static void draw_help_line(int cursor) {
    const char *help = SETTING_HELP[cursor] ? SETTING_HELP[cursor] : "";
    char fitted[96];
    gfx_rect(HELP_LEFT, HELP_Y - 8, HELP_WIDTH, 1, COLOR_PANEL_EDGE);
    kit_fit_text(help, HELP_WIDTH, &font_small, 0, fitted, sizeof fitted);
    gfx_text(fitted, HELP_LEFT, HELP_Y, TEXT_STYLE(font_small, COLOR_LABEL, .baseline = BASELINE_TOP));
}

void screen_settings_draw(void) {
    static const char *const crumbs[] = { "MENU", "SETTINGS" };
    static const soft_key_t select_key = { .turn = "SELECT" };
    static const soft_key_t value_key = { .turn = "VALUE" };
    static const soft_key_t system_key = { .press = "SYSTEM" };
    static const soft_key_t back_key = { .turn = "VALUE", .press = "BACK" };
    static const soft_key_t *const soft_keys[4] = { &select_key, &value_key, &system_key, &back_key };
    const int cursor = clamp_int(pb.cursor.settings, 0, SETTING_COUNT - 1);

    kit_draw_header(crumbs, 2);
    for (int index = 0; index < SETTING_COUNT; index++) draw_row(index, index == cursor);
    draw_help_line(cursor);
    kit_draw_soft_keys(soft_keys);
}

void screen_settings_input(const pb_event_t *event) {
    if (event->type == PB_EVENT_TURN && event->knob == 0) {
        pb.cursor.settings = clamp_int(pb.cursor.settings + event->dir, 0, SETTING_COUNT - 1);
    } else if (event->type == PB_EVENT_TURN && (event->knob == 1 || event->knob == 3)) {
        pb_change_setting(pb.cursor.settings, event->dir);
    } else if (event->type == PB_EVENT_PRESS && event->knob == 2) {
        pb_go(SCREEN_SYSTEM);
    } else if (event->type == PB_EVENT_PRESS && event->knob == 3) {
        pb_go(SCREEN_MENU);
    }
}
