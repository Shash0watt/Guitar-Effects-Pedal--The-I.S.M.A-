// System: five read-only info rows, then two rows you can select: the test
// signal (which replaces the guitar, so it turns red when on) and factory reset
// (press knob 2 twice within 3 s). One line of help for the selected row sits
// under the list. Knob 1 moves the amber marker, knob 4 goes back to the menu.
// Port of ui-prototype/pedalboard/screens/system.js.
//
// Controls:
//   Knob 1 turn: select TEST SIGNAL or FACTORY RESET
//   Knob 2 turn (test signal): OFF / 1 kHz TONE / MUTE
//   Knob 2 press (factory reset): arm, then press again within 3 s to reset
//   Knob 4 press: back to the menu
//
// Redraw cost: moving the cursor changes the marker, two label colours, the
// help line and knob 2's soft key; changing the test signal changes which
// option is lit. The reset countdown is a thin bar under the warning text.

#include <math.h>
#include <stdio.h>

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
#define RESET_ARM_MS 3000   // how long pb_factory_reset waits for the second press
#define INFO_ROWS    5      // rows 0-4 are read-only; the selectable rows follow

// The rows knob 1 can select, in order (pb.cursor.system indexes these).
typedef enum { ROW_TEST_SIGNAL, ROW_FACTORY_RESET, SELECTABLE_ROW_COUNT } selectable_row_t;

// CPU load at which the bar turns amber, then red.
#define CPU_LOAD_WARNING_PERCENT 60
#define CPU_LOAD_DANGER_PERCENT  85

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

static bool reset_is_armed(void) {
    return pb.system.reset_armed_until > kit_now();
}

static bool test_signal_is_on(void) {
    return pb.system.test_signal != TEST_SIGNAL_OFF;
}

static selectable_row_t selected_row(void) {
    return (selectable_row_t)clamp_int(pb.cursor.system, 0, SELECTABLE_ROW_COUNT - 1);
}

static void draw_selection_marker(float center_y) {
    const float points[3][2] = {
        { MARKER_X, center_y - 6 }, { MARKER_X + 6, center_y }, { MARKER_X, center_y + 6 },
    };
    gfx_polygon(points, 3, COLOR_AMBER);
}

static void draw_row_divider(int index, rgb_t color) {
    gfx_rect(LABEL_X, ROW_TOP + (index + 1) * ROW_HEIGHT, VALUE_RIGHT - LABEL_X, 1, color);
}

static void draw_info_row(int index, const char *label, const char *value) {
    const float center_y = row_center(index);
    gfx_text(label, LABEL_X, center_y, TEXT_STYLE(font_mid, COLOR_MUTED, .baseline = BASELINE_MIDDLE, .letter_spacing = 1));
    gfx_text(value, VALUE_RIGHT, center_y,
             TEXT_STYLE(font_mid, COLOR_CREAM, .align = ALIGN_RIGHT, .baseline = BASELINE_MIDDLE, .letter_spacing = 0.5f));
}

// CPU load: the percentage plus a bar that turns amber, then red, as it fills.
// The firmware measures the load; the prototype only simulated it.
static void draw_cpu_row(int index) {
    const float center_y = row_center(index);
    const int load = pb.system.cpu_load_percent;
    const rgb_t fill_color = load >= CPU_LOAD_DANGER_PERCENT ? COLOR_LED_ON
                           : load >= CPU_LOAD_WARNING_PERCENT ? COLOR_AMBER : COLOR_GREEN;
    char load_text[8];
    snprintf(load_text, sizeof load_text, "%d%%", load);
    draw_info_row(index, "CPU LOAD", load_text);
    gfx_rect(BAR_LEFT, center_y - 2, BAR_WIDTH, 4, COLOR_SEGMENT_OFF);
    gfx_rect(BAR_LEFT, center_y - 2, round_pixel(BAR_WIDTH * clamp_int(load, 0, 100) / 100.0f), 4, fill_color);
}

static void draw_pedal_count_row(int index) {
    char pedals_text[24];
    snprintf(pedals_text, sizeof pedals_text, "%d OF %d SLOTS", pb.board_count, PB_MAX_PEDALS);
    draw_info_row(index, "PEDALS", pedals_text);
}

// Test signal: all options right-aligned; the current one is red unless OFF,
// and a red LED beside the label says the guitar is not getting through.
static void draw_test_signal_row(int index, bool selected) {
    const float center_y = row_center(index);
    const int current = pb.system.test_signal;
    const bool active = test_signal_is_on();

    if (selected) draw_selection_marker(center_y);
    const float label_width = gfx_text("TEST SIGNAL", LABEL_X, center_y,
        TEXT_STYLE(font_mid, selected ? COLOR_CREAM : COLOR_LABEL, .baseline = BASELINE_MIDDLE, .letter_spacing = 1));
    if (active) {
        gfx_circle(LABEL_X + label_width + 10, center_y, 5, COLOR_LED_GLOW);
        gfx_circle(LABEL_X + label_width + 10, center_y, 3, COLOR_LED_ON);
    }

    float right = VALUE_RIGHT;
    for (int option_index = TEST_SIGNAL_COUNT - 1; option_index >= 0; option_index--) {
        const char *option = TEST_SIGNAL_NAMES[option_index];
        const bool is_current = option_index == current;
        const rgb_t color = !is_current ? COLOR_MUTED : active ? COLOR_LED_ON : COLOR_CREAM;
        const text_style_t option_style = TEXT_STYLE(font_mid, color, .align = ALIGN_RIGHT,
                                                     .baseline = BASELINE_MIDDLE, .letter_spacing = 1);
        const float width = gfx_measure(option, option_style.font, option_style.letter_spacing);
        gfx_text(option, right, center_y, option_style);
        if (is_current) gfx_rect(round_pixel(right - width), center_y + 10, round_pixel(width), 2,
                                 active ? COLOR_BYPASS_RED : COLOR_AMBER_DIM);
        right -= width + OPTION_GAP;
    }
}

// Factory reset: idle it says how; armed it warns in red, with a bar that
// shrinks over the 3 s the second press is accepted.
static void draw_reset_row(int index, bool selected) {
    const float center_y = row_center(index);
    const bool armed = reset_is_armed();

    if (selected) draw_selection_marker(center_y);
    gfx_text("FACTORY RESET", LABEL_X, center_y,
             TEXT_STYLE(font_mid, armed ? COLOR_LED_ON : selected ? COLOR_CREAM : COLOR_LABEL,
                        .baseline = BASELINE_MIDDLE, .letter_spacing = 1));
    const char *text = armed ? "PRESS AGAIN TO RESET" : "PRESS KNOB 2 TWICE";
    const text_style_t value_style = TEXT_STYLE(font_mid, armed ? COLOR_LED_ON : COLOR_MUTED, .align = ALIGN_RIGHT,
                                                .baseline = BASELINE_MIDDLE, .letter_spacing = 1);
    const float width = gfx_measure(text, value_style.font, value_style.letter_spacing);
    gfx_text(text, VALUE_RIGHT, center_y, value_style);
    if (armed) {
        // Armed means reset_armed_until is still ahead of now, so the unsigned subtraction can't wrap.
        const float remaining = clamp_float((float)(pb.system.reset_armed_until - kit_now()) / RESET_ARM_MS, 0, 1);
        const float bar_width = round_pixel(width * remaining);
        if (bar_width > 0) gfx_rect(VALUE_RIGHT - bar_width, center_y + 10, bar_width, 2, COLOR_BYPASS_RED);
    }
}

// The help line under the list: what the selected row does, or a red warning
// while the test signal is on or the reset is armed.
static void draw_help_line(selectable_row_t row) {
    const char *text;
    rgb_t color;
    if (row == ROW_TEST_SIGNAL) {
        if (!test_signal_is_on()) {
            text = "Replaces the guitar at the output: a 1 kHz tone for levels, or silence.";
            color = COLOR_LABEL;
        } else {
            text = "Your guitar is not reaching the output. Turn knob 2 back to OFF.";
            color = COLOR_LED_ON;
        }
    } else if (reset_is_armed()) {
        text = "All presets and settings will be erased. Press knob 2 again.";
        color = COLOR_LED_ON;
    } else {
        text = "Restores the factory presets and settings. Press knob 2 twice.";
        color = COLOR_LABEL;
    }

    char fitted[96];
    gfx_rect(HELP_LEFT, HELP_Y - 8, HELP_WIDTH, 1, COLOR_PANEL_EDGE);
    kit_fit_text(text, HELP_WIDTH, &font_small, 0, fitted, sizeof fitted);
    gfx_text(fitted, HELP_LEFT, HELP_Y, TEXT_STYLE(font_small, color, .baseline = BASELINE_TOP));
}

void screen_system_draw(void) {
    static const char *const crumbs[] = { "MENU", "SETTINGS", "SYSTEM" };
    static const soft_key_t select_key = { .turn = "SELECT" };
    static const soft_key_t change_key = { .turn = "CHANGE" };
    static const soft_key_t settings_key = { .press = "SETTINGS" };
    static const soft_key_t back_key = { .press = "BACK" };
    const selectable_row_t row = selected_row();

    kit_draw_header(crumbs, 3);
    draw_info_row(0, "FIRMWARE", "0.4 DISPLAY");
    draw_info_row(1, "AUDIO", "I2S " GLYPH_MIDDOT " 46.9 kHz " GLYPH_MIDDOT " 24-BIT");
    draw_info_row(2, "DISPLAY", "HX8357-D " GLYPH_MIDDOT " SPI 36 MHz");
    draw_cpu_row(3);
    draw_pedal_count_row(4);
    // A stronger line separates the read-only rows from the selectable ones.
    for (int index = 0; index < INFO_ROWS + SELECTABLE_ROW_COUNT - 1; index++) {
        draw_row_divider(index, index == INFO_ROWS - 1 ? COLOR_PANEL_EDGE : COLOR_HAIRLINE);
    }
    draw_test_signal_row(INFO_ROWS, row == ROW_TEST_SIGNAL);
    draw_reset_row(INFO_ROWS + 1, row == ROW_FACTORY_RESET);

    draw_help_line(row);

    // Knob 1 changes the test signal, or arms and confirms the reset (amber while armed).
    const soft_key_t reset_key = { .press = "RESET", .highlight = reset_is_armed() };
    const soft_key_t *const soft_keys[4] = {
        &select_key, row == ROW_TEST_SIGNAL ? &change_key : &reset_key, &settings_key, &back_key,
    };
    kit_draw_soft_keys(soft_keys);
}

void screen_system_input(const pb_event_t *event) {
    const selectable_row_t row = selected_row();
    if (event->type == PB_EVENT_TURN && event->knob == 0) {
        pb.cursor.system = clamp_int(pb.cursor.system + event->dir, 0, SELECTABLE_ROW_COUNT - 1);
    } else if (event->type == PB_EVENT_TURN && event->knob == 1 && row == ROW_TEST_SIGNAL) {
        pb_change_test_signal(event->dir);
    } else if (event->type == PB_EVENT_PRESS && event->knob == 1 && row == ROW_FACTORY_RESET) {
        pb_factory_reset();
    } else if (event->type == PB_EVENT_PRESS && event->knob == 2) {
        pb_go(SCREEN_SETTINGS);
    } else if (event->type == PB_EVENT_PRESS && event->knob == 3) {
        pb_go(SCREEN_MENU);
    }
}
