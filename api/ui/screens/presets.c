// Presets screen: the 8 stored presets, load one or save the working board into one.
// Port of ui-prototype/pedalboard/screens/presets.js.
//
// Controls:
//   Knob 1 turn: move the cursor through the presets
//   Knob 1 press: load the preset under the cursor
//   Knob 2 press: save the working board into the cursor's slot (press again within 3 s to confirm)
//   Knob 4 press: back to the menu
//
// Layout (content y 32-284):
//   left   the preset list, one row per preset: number, name, LOADED / EDITED tags,
//          and a mini chain (one square per pedal in its enclosure colour, dim when off)
//   right  the chain of the preset under the cursor, pedal names in order
//
// Redraw budget: rows have a fixed panel background; the cursor is only an amber
// bar at the row's left edge plus amber number/name text, so a cursor move
// repaints two rows' text and the side panel's names, never a filled area.

#include "screens.h"
#include "../fonts.h"
#include "../gfx.h"
#include "../kit.h"
#include "../../pedalboard/pedalboard.h"

// The preset list on the left.
#define LIST_LEFT         10
#define LIST_WIDTH        322
#define LIST_TOP          38
#define LIST_ROW_HEIGHT   30
#define LIST_ROW_GAP      3
#define LIST_VISIBLE_ROWS 8
#define NAME_LEFT         40
#define NAME_WIDTH        122     // fits PASSTHROUGH

// One square per pedal in a row's mini chain.
#define CHAIN_SQUARE 10
#define CHAIN_GAP    3

// The chain panel on the right.
#define PANEL_LEFT        342
#define PANEL_RIGHT       470
#define PANEL_TOP         38
#define PANEL_NAMES_TOP   64
#define PANEL_LINE_HEIGHT 16

#define SAVE_CONFIRM_MS 3000

// How much darker a pedal that is off looks.
#define OFF_SHADE 0.35f

// Save needs two presses: the first arms it for this slot until this time.
static uint32_t save_armed_until = 0;
static int save_armed_slot = -1;

static rgb_t enclosure_color(int type) {
    return FX_LIBRARY[type].color;
}

// A pedal's colour, dimmed when it is off.
static rgb_t pedal_color(const slot_t *slot) {
    rgb_t color = enclosure_color(slot->type);
    return slot->on ? color : kit_shade(color, OFF_SHADE);
}

static bool is_save_armed(void) {
    return pb.time_ms < save_armed_until && save_armed_slot == pb.cursor.presets;
}

static bool can_save_here(void) {
    return pb.cursor.presets != PB_PASSTHROUGH_PRESET;
}

static void disarm_save(void) {
    save_armed_until = 0;
    save_armed_slot = -1;
}

static int clamp_int(int value, int minimum, int maximum) {
    if (value < minimum) return minimum;
    if (value > maximum) return maximum;
    return value;
}

// First row shown, so the cursor always stays inside the visible window.
static int first_visible_row(void) {
    int last_first = PB_PRESET_COUNT - LIST_VISIBLE_ROWS;
    if (last_first < 0) last_first = 0;
    return clamp_int(pb.cursor.presets - LIST_VISIBLE_ROWS + 1, 0, last_first);
}

// ---- drawing ----------------------------------------------------------

static void draw_mini_chain(const preset_t *preset, float right_edge, float center_y) {
    if (preset->count == 0) {
        gfx_text("EMPTY", right_edge, center_y,
                 TEXT_STYLE(font_small, COLOR_MUTED, .align = ALIGN_RIGHT, .baseline = BASELINE_MIDDLE, .letter_spacing = 1));
        return;
    }
    float chain_width = preset->count * CHAIN_SQUARE + (preset->count - 1) * CHAIN_GAP;
    float x = right_edge - chain_width;
    for (int i = 0; i < preset->count; i++) {
        gfx_rect(x, center_y - CHAIN_SQUARE / 2.0f, CHAIN_SQUARE, CHAIN_SQUARE, pedal_color(&preset->slots[i]));
        x += CHAIN_SQUARE + CHAIN_GAP;
    }
}

// "LOADED", with "EDITED" under it when the working board differs from the preset.
static void draw_loaded_tags(float center_y) {
    const float tag_x = LIST_LEFT + NAME_LEFT + NAME_WIDTH + 4;
    if (pb.edited) {
        gfx_text("LOADED", tag_x, center_y - 6,
                 TEXT_STYLE(font_small, COLOR_ENGAGED, .baseline = BASELINE_MIDDLE, .letter_spacing = 1));
        gfx_text("EDITED", tag_x, center_y + 7,
                 TEXT_STYLE(font_small, COLOR_AMBER, .baseline = BASELINE_MIDDLE, .letter_spacing = 1));
    } else {
        gfx_text("LOADED", tag_x, center_y,
                 TEXT_STYLE(font_small, COLOR_ENGAGED, .baseline = BASELINE_MIDDLE, .letter_spacing = 1));
    }
}

static void draw_preset_row(int preset_index, float row_top) {
    const preset_t *preset = &pb.presets[preset_index];
    bool is_cursor = preset_index == pb.cursor.presets;
    bool is_loaded = preset_index == pb.preset_index;
    float height = LIST_ROW_HEIGHT - LIST_ROW_GAP;
    float center_y = row_top + height / 2;
    float right = LIST_LEFT + LIST_WIDTH;

    gfx_round_rect(LIST_LEFT, row_top, LIST_WIDTH, height, 4, COLOR_PANEL);
    if (is_cursor) gfx_rect(LIST_LEFT, row_top + 3, 4, height - 6, COLOR_AMBER);

    char label[4];
    kit_preset_label(preset_index, label);
    gfx_text(label, LIST_LEFT + 14, center_y,
             TEXT_STYLE(font_mid, is_cursor ? COLOR_AMBER : COLOR_MUTED, .baseline = BASELINE_MIDDLE, .letter_spacing = 0.5f));

    text_style_t name_style = TEXT_STYLE(font_title, is_cursor ? COLOR_AMBER : COLOR_CREAM,
                                         .baseline = BASELINE_MIDDLE, .letter_spacing = 0.5f);
    char name[PB_NAME_LENGTH];
    kit_fit_text(preset->name, NAME_WIDTH, name_style.font, name_style.letter_spacing, name, sizeof name);
    gfx_text(name, LIST_LEFT + NAME_LEFT, center_y, name_style);

    if (is_loaded) draw_loaded_tags(center_y);

    draw_mini_chain(preset, right - 10, center_y);
}

// The chain of the preset under the cursor, one pedal name per line.
// Lines sit on the 16 px grid so each name repaints one strip, not two.
static void draw_chain_panel(void) {
    const preset_t *preset = &pb.presets[pb.cursor.presets];
    gfx_text("CHAIN", PANEL_LEFT, PANEL_TOP + 8,
             TEXT_STYLE(font_small, COLOR_LABEL, .baseline = BASELINE_MIDDLE, .letter_spacing = 1.5f));
    gfx_rect(PANEL_LEFT, PANEL_TOP + 18, PANEL_RIGHT - PANEL_LEFT, 1, COLOR_HAIRLINE);
    if (preset->count == 0) {
        gfx_text("NO PEDALS", PANEL_LEFT, PANEL_NAMES_TOP,
                 TEXT_STYLE(font_small, COLOR_MUTED, .baseline = BASELINE_TOP, .letter_spacing = 1));
        return;
    }
    for (int i = 0; i < preset->count; i++) {
        const slot_t *slot = &preset->slots[i];
        float line_top = PANEL_NAMES_TOP + i * PANEL_LINE_HEIGHT;
        gfx_rect(PANEL_LEFT, line_top + 3, 8, 8, pedal_color(slot));
        gfx_text(FX_LIBRARY[slot->type].name, PANEL_LEFT + 14, line_top,
                 TEXT_STYLE(font_small, slot->on ? COLOR_CREAM : COLOR_MUTED, .baseline = BASELINE_TOP, .letter_spacing = 0.5f));
    }
}

void screen_presets_draw(void) {
    static const char *const crumbs[] = { "MENU", "PRESETS" };
    kit_draw_header(crumbs, 2);

    int first = first_visible_row();
    int last = first + LIST_VISIBLE_ROWS;
    if (last > PB_PRESET_COUNT) last = PB_PRESET_COUNT;
    for (int preset_index = first; preset_index < last; preset_index++) {
        draw_preset_row(preset_index, LIST_TOP + (preset_index - first) * LIST_ROW_HEIGHT);
    }

    draw_chain_panel();

    static const soft_key_t select_key = { .turn = "SELECT", .press = "LOAD" };
    static const soft_key_t save_key = { .press = "SAVE" };
    static const soft_key_t confirm_save_key = { .press = "CONFIRM SAVE", .highlight = true };
    static const soft_key_t back_key = { .press = "BACK" };
    const soft_key_t *const keys[4] = {
        &select_key, !can_save_here() ? NULL : is_save_armed() ? &confirm_save_key : &save_key, NULL, &back_key,
    };
    kit_draw_soft_keys(keys);
}

// ---- input ------------------------------------------------------------

// First press arms the save for the cursor's slot; a second press within 3 s saves.
static void press_save(void) {
    if (!can_save_here()) {
        pb_save_preset(pb.cursor.presets);      // says why not
        return;
    }
    if (is_save_armed()) {
        disarm_save();
        pb_save_preset(pb.cursor.presets);
    } else {
        save_armed_until = pb.time_ms + SAVE_CONFIRM_MS;
        save_armed_slot = pb.cursor.presets;
    }
}

void screen_presets_input(const pb_event_t *event) {
    if (event->type == PB_EVENT_TURN && event->knob == 0) {
        int next = clamp_int(pb.cursor.presets + event->dir, 0, PB_PRESET_COUNT - 1);
        if (next != pb.cursor.presets) disarm_save();   // an armed save belongs to its slot
        pb.cursor.presets = next;
        return;
    }
    if (event->type != PB_EVENT_PRESS) return;
    if (event->knob == 0) {
        disarm_save();
        pb_load_preset(pb.cursor.presets);
    } else if (event->knob == 1) {
        press_save();
    } else if (event->knob == 3) {
        disarm_save();
        pb_go(SCREEN_MENU);
    }
}
