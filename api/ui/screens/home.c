// Home: the screen you play from. Port of ui-prototype/pedalboard/screens/home.js.
//   header      preset number and name (amber "EDITED" when changed), tempo with a beat lamp
//   board       the whole chain as stompboxes; LEDs show which pedals are on, a
//               jumper carries the signal over the ones that are off, and the
//               amber caret marks the selected pedal
//   name row    the selected pedal's full name and whether it is on
//   dials       the selected pedal's parameters, one dial per encoder below
//
// Controls (the prototype showed these in a side panel):
//   Knobs 1-4 turn: the selected pedal's parameters, left to right
//   Knob 1 press: open the menu
//   Knob 4 press: next page of parameters (pedals with more than 4, like DELAY and REVERB)
//   BUTTON2: select the next pedal on the board
//   Footswitch tap: turn the selected pedal on or off (or next preset, see Settings)
//   Footswitch hold: tuner
//   BUTTON1: tap tempo

#include <stdio.h>

#include "screens.h"
#include "../fonts.h"
#include "../gfx.h"
#include "../kit.h"
#include "../../pedalboard/pedalboard.h"

#define DIAL_Y          246
#define LABEL_TOP       192
#define VALUE_BASELINE  314
#define NAME_TOP        150
#define DIAL_RADIUS     23      // the prototype's default dial size
#define PULSE_PERIOD_MS 1800
#define TURN_HIGHLIGHT_MS 1500  // the prototype's recentlyTurned default
#define DIALS_PER_PAGE  4

// The red warning badge shown while the test signal replaces the guitar.
#define COLOR_WARNING_BG   0x3d1311
#define COLOR_WARNING_TEXT 0xff6a5c

// The pedal the dials edit, or NULL when the board is empty.
static const slot_t *selected_slot(void)
{
    if (pb.selected < 0 || pb.selected >= pb.board_count) return NULL;
    return &pb.board[pb.selected];
}

// ---- header ----

static void draw_preset_box_and_name(void)
{
    char preset_label[4];
    kit_preset_label(pb.preset_index, preset_label);

    // Preset number in an outlined box (an amber box with the background inside), then its name.
    gfx_round_rect(12, 5, 34, 22, 4, COLOR_AMBER_DIM);
    gfx_round_rect(13, 6, 32, 20, 3, COLOR_BACKGROUND);
    gfx_text(preset_label, 29, 17,
             TEXT_STYLE(font_mid, COLOR_AMBER, .align = ALIGN_CENTER, .baseline = BASELINE_MIDDLE));
    float name_width = gfx_text(pb.presets[pb.preset_index].name, 54, 17,
                                TEXT_STYLE(font_title, COLOR_CREAM, .baseline = BASELINE_MIDDLE, .letter_spacing = 1));
    if (pb.edited) {
        gfx_text("EDITED", 54 + name_width + 10, 18,
                 TEXT_STYLE(font_small, COLOR_AMBER, .baseline = BASELINE_MIDDLE, .letter_spacing = 1.5f));
    }
}

// While a test signal is on the guitar is not heard, so say so loudly.
static void draw_test_signal_badge(void)
{
    if (pb.system.test_signal == TEST_SIGNAL_OFF) return;
    const char *text = pb.system.test_signal == TEST_SIGNAL_MUTE ? "OUTPUT MUTED" : "TEST TONE 1 kHz";
    gfx_round_rect(236, 6, 128, 20, 4, COLOR_WARNING_BG);
    gfx_text(text, 300, 17,
             TEXT_STYLE(font_small, COLOR_WARNING_TEXT, .align = ALIGN_CENTER, .baseline = BASELINE_MIDDLE,
                        .letter_spacing = 1));
}

// Tempo, with a lamp to its left that flashes on every beat.
static void draw_tempo_with_beat_lamp(void)
{
    char bpm_text[16];
    snprintf(bpm_text, sizeof bpm_text, "%d BPM", pb.tempo.bpm);
    float bpm_width = gfx_text(bpm_text, 464, 17,
                               TEXT_STYLE(font_mid, COLOR_LABEL, .align = ALIGN_RIGHT, .baseline = BASELINE_MIDDLE,
                                          .letter_spacing = 1));
    gfx_circle(464 - bpm_width - 10, 17, 5, kit_beat_lit() ? COLOR_AMBER : COLOR_DIM);
}

static void draw_home_header(void)
{
    gfx_rect(0, 0, GFX_WIDTH, 32, COLOR_BACKGROUND);
    draw_preset_box_and_name();
    draw_test_signal_badge();
    draw_tempo_with_beat_lamp();
    kit_draw_toast();
}

// ---- signal pulse on the board ----

// A small dot running along the cables, over the jumper of any pedal that is off.
static void draw_pulse(const board_layout_t *layout)
{
    if (pb.system.test_signal == TEST_SIGNAL_MUTE) return;   // no signal to show
    if (layout->item_count < 2) return;                      // always IN and OUT; guards the indexing
    const board_item_t *first = &layout->items[0];
    const board_item_t *last = &layout->items[layout->item_count - 1];
    float start = first->x + first->width;
    float end = last->x;
    float x = start + ((float)(kit_now() % PULSE_PERIOD_MS) / PULSE_PERIOD_MS) * (end - start);
    float y = BOARD_CABLE_Y;
    for (int i = 0; i < layout->item_count; i++) {
        const board_item_t *item = &layout->items[i];
        if (item->kind != BOARD_ITEM_PEDAL || x < item->x - 3 || x > item->x + item->width + 3) continue;
        if (pb.board[item->index].on) return;   // inside a pedal that is on: hidden
        y = BOARD_JUMPER_Y;
    }
    // x is never negative, so adding a half and truncating is the prototype's Math.round.
    gfx_circle((float)(int)(x + 0.5f), y, 3, COLOR_AMBER);
}

// ---- name row ----

static void draw_on_off_state(bool on)
{
    if (on) {
        gfx_text("ON", 464, NAME_TOP + 18,
                 TEXT_STYLE(font_big, COLOR_ENGAGED, .align = ALIGN_RIGHT, .baseline = BASELINE_MIDDLE,
                            .letter_spacing = 2));
    } else {
        // Off is the state you must not miss on stage: a solid red block.
        gfx_round_rect(340, NAME_TOP, 124, 36, 6, COLOR_BYPASS_RED);
        gfx_text("OFF", 402, NAME_TOP + 18,
                 TEXT_STYLE(font_big, COLOR_WHITE, .align = ALIGN_CENTER, .baseline = BASELINE_MIDDLE,
                            .letter_spacing = 2));
    }
}

static void draw_name_row(void)
{
    const slot_t *slot = selected_slot();
    if (!slot) {
        gfx_text("EMPTY BOARD", 24, NAME_TOP, TEXT_STYLE(font_big, COLOR_MUTED, .baseline = BASELINE_TOP));
        gfx_rect(16, 189, 448, 1, COLOR_HAIRLINE);
        return;
    }
    const fx_info_t *effect = &FX_LIBRARY[slot->type];
    gfx_rect(16, NAME_TOP + 4, 6, 28, effect->color);
    float name_width = gfx_text(effect->name, 32, NAME_TOP, TEXT_STYLE(font_big, COLOR_CREAM, .baseline = BASELINE_TOP));

    int pages = pb_pages(slot);
    if (pages > 1) {
        char page_text[32];
        snprintf(page_text, sizeof page_text, "PAGE %d/%d", pb.page + 1, pages);
        gfx_text(page_text, 32 + name_width + 14, NAME_TOP + 21,
                 TEXT_STYLE(font_small, COLOR_MUTED, .baseline = BASELINE_MIDDLE, .letter_spacing = 1.5f));
    }

    char position_text[16];
    snprintf(position_text, sizeof position_text, "%d/%d", pb.selected + 1, pb.board_count);
    gfx_text(position_text, 322, NAME_TOP + 21,
             TEXT_STYLE(font_small, COLOR_MUTED, .align = ALIGN_RIGHT, .baseline = BASELINE_MIDDLE, .letter_spacing = 1));

    draw_on_off_state(slot->on);
    gfx_rect(16, 189, 448, 1, COLOR_HAIRLINE);
}

// ---- dials ----

static text_style_t dial_label_style(rgb_t color)
{
    return TEXT_STYLE(font_small, color, .align = ALIGN_CENTER, .baseline = BASELINE_TOP, .letter_spacing = 2);
}

// A dial column past the pedal's last parameter: an empty dial and a dash.
static void draw_unused_dial(float center_x)
{
    kit_draw_dial(center_x, DIAL_Y, -1, COLOR_CREAM, DIAL_RADIUS);
    gfx_text(GLYPH_EMDASH, center_x, LABEL_TOP, dial_label_style(COLOR_DIM));
}

// Options read best centred; numbers sit right-aligned against their unit.
static void draw_dial_value(const slot_t *slot, int param_index, const fx_param_t *param, float center_x)
{
    char value_text[16];
    const char *unit = pb_value_unit(slot, param_index);
    pb_value_text(slot, param_index, value_text, sizeof value_text);
    if (param->options) {
        gfx_text(value_text, center_x, VALUE_BASELINE, TEXT_STYLE(font_big, COLOR_CREAM, .align = ALIGN_CENTER));
    } else {
        gfx_text(value_text, center_x + 12, VALUE_BASELINE, TEXT_STYLE(font_big, COLOR_CREAM, .align = ALIGN_RIGHT));
        if (unit && unit[0]) {
            gfx_text(unit, center_x + 16, VALUE_BASELINE, TEXT_STYLE(font_small, COLOR_MUTED, .letter_spacing = 0.5f));
        }
    }
}

static void draw_parameter_dial(const slot_t *slot, int knob)
{
    float center_x = KNOB_X[knob];
    int param_index = pb.page * DIALS_PER_PAGE + knob;
    const fx_param_t *param = pb_param(slot, param_index);
    if (!param) {
        draw_unused_dial(center_x);
        return;
    }
    // The parameter being turned lights amber so you can see what you changed.
    bool turning = kit_recently_turned(knob, TURN_HIGHLIGHT_MS);
    bool synced = pb_value_is_synced(slot, param_index);
    gfx_text(param->label, center_x, LABEL_TOP, dial_label_style(turning ? COLOR_AMBER : COLOR_LABEL));
    kit_draw_dial(center_x, DIAL_Y, pb_value_fraction(slot, param_index), turning ? COLOR_AMBER : COLOR_CREAM,
                  DIAL_RADIUS);
    draw_dial_value(slot, param_index, param, center_x);
    // A synced time follows the tempo: say so beside the dial.
    if (synced) {
        gfx_text("SYNC", center_x + 36, DIAL_Y - 22,
                 TEXT_STYLE(font_small, COLOR_AMBER, .align = ALIGN_CENTER, .baseline = BASELINE_MIDDLE,
                            .letter_spacing = 1));
    }
}

static void draw_dials(void)
{
    static const float divider_x[] = { 120, 240, 360 };
    const slot_t *slot = selected_slot();
    for (int i = 0; i < 3; i++) gfx_rect(divider_x[i], 200, 1, 108, COLOR_HAIRLINE);
    if (!slot) {
        gfx_text("PRESS KNOB 1 FOR THE MENU, THEN PEDALBOARD TO ADD PEDALS", 240, 262,
                 TEXT_STYLE(font_small, COLOR_MUTED, .align = ALIGN_CENTER, .letter_spacing = 1));
        return;
    }
    for (int knob = 0; knob < DIALS_PER_PAGE; knob++) draw_parameter_dial(slot, knob);
}

// ---- screen ----

void screen_home_draw(void)
{
    draw_home_header();
    board_options_t board_options = { .focus = pb.selected, .caret = pb.selected, .cursor = -1, .add_slot = false };
    board_layout_t layout = kit_draw_board(board_options);
    draw_pulse(&layout);
    draw_name_row();
    draw_dials();
}

void screen_home_input(const pb_event_t *event)
{
    if (event->type == PB_EVENT_TURN) pb_change_param(pb.selected, pb.page * DIALS_PER_PAGE + event->knob, event->dir);
    if (event->type == PB_EVENT_PRESS && event->knob == 0) pb_go(SCREEN_MENU);
    if (event->type == PB_EVENT_PRESS && event->knob == 3) pb_next_page();
    // pedalboard.h lists BUTTON2 among the global controls; handled here too as in the
    // prototype, where the global code only takes BUTTON2 away from screens other than home.
    if (event->type == PB_EVENT_BUTTON2) pb_next_pedal();
}
