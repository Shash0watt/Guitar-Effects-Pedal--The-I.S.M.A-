// Pedalboard editor: build the chain (add, remove, swap and reorder pedals).
// Port of ui-prototype/pedalboard/screens/board.js.
//
// Controls:
//   Knob 1 turn: move the cursor along the board (last stop: the + ADD tile)
//   Knob 1 press: switch the pedal under the cursor on/off
//   Knob 2 turn: change the pedal in the slot (EMPTY, then the 13 effects in order); EMPTY removes it, on + ADD it appends one
//   Knob 3 turn: move the pedal under the cursor left/right in the chain
//   Knob 4 press: done, back to the menu
//
// Layout (content y 32-284):
//   board strip   y 32-146   kit_draw_board() with the amber frame on the slot under the
//                            cursor and a "+ ADD" tile after the last pedal when there is room
//   detail panel  y 152-280  the slot under the cursor:
//                   left   enclosure-colour chip, full name, kind under it
//                   right  SLOT n OF m, ON/OFF, and while knob 2 is turning the
//                          library position ("DRIVE < 5 / 13 > FUZZ")
//                   bottom its parameters and values; while knob 2 is turning,
//                          the pedal's blurb instead (its values are just defaults then)
//
// Redraw budget: the amber frame moving costs ~10k pixels (~15k with the wide tiles of
// a short board) and a recoloured tile ~9-12k, which leaves little for the panel. So:
//   - the name is TITLE, not BIG: with BIG a third of all type changes went over budget
//   - every SMALL line sits inside one 16 px row of tiles (tops on multiples of 16)
//   - "SLOT n OF m" is three texts, so a cursor move repaints only the digit
//   - the blurb takes the parameter rows instead of adding a line
// Adding or removing a pedal, or the cursor crossing a page of the board (more than
// 5 pedals), re-lays out the whole strip: a full strip redraw, accepted.

#include <stdio.h>

#include "screens.h"
#include "../fonts.h"
#include "../gfx.h"
#include "../kit.h"
#include "../../pedalboard/pedalboard.h"

// What knob 2 steps through: EMPTY, then every effect in library order. A
// type's position in it is type + 1, since FX_EMPTY is -1.
#define LIBRARY_COUNT (FX_TYPE_COUNT + 1)

// The detail panel.
#define PANEL_LEFT   8
#define PANEL_TOP    152
#define PANEL_WIDTH  464
#define PANEL_HEIGHT 128
#define RIGHT_EDGE   448    // text edges sit on 16 px tile boundaries

// Text tops. SMALL lines start on multiples of 16 so each touches one row of tiles;
// the kind sits just under the name, inside tiles the name already repaints.
#define ROW_NAME    160
#define ROW_KIND    184
#define ROW_SLOT    160
#define ROW_ON_OFF  176
#define ROW_LIBRARY 192
static const float ROW_LINES[2] = { 240, 256 };

// The chip shares its 16 px column with the start of the name, so it costs no extra tiles.
#define NAME_X      42
#define CHIP_X      32
#define CHIP_Y      164
#define CHIP_WIDTH  7
#define CHIP_HEIGHT 34

// Label at the left of each cell, value right-aligned on a tile edge.
static const float PARAM_COLUMNS[3] = { 32, 176, 320 };
#define PARAM_CELL_WIDTH 128
#define DIVIDER_Y 222

// After knob 2 removes a pedal, the knob has to rest this long before it changes
// the next one, so spinning past EMPTY can't chew through the chain.
#define REMOVE_HOLD_MS 400
static uint32_t knob2_hold_until = 0;

static int clamp_int(int value, int minimum, int maximum) {
    if (value < minimum) return minimum;
    if (value > maximum) return maximum;
    return value;
}

// The cursor's last stop: the + ADD tile while there is room, else the last pedal.
static int last_cursor(void) {
    int last = pb.board_count < PB_MAX_PEDALS ? pb.board_count : pb.board_count - 1;
    return last < 0 ? 0 : last;
}

static int clamped_cursor(void) {
    return clamp_int(pb.cursor.board, 0, last_cursor());
}

static void move_cursor_to(int index) {
    pb.cursor.board = index;
    pb.cursor.board = clamped_cursor();
    if (pb.cursor.board < pb.board_count) pb_select_pedal(pb.cursor.board);   // footswitch acts on it too
}

static text_style_t small_right_style(rgb_t color) {
    return TEXT_STYLE(font_small, color, .align = ALIGN_RIGHT, .baseline = BASELINE_TOP, .letter_spacing = 1);
}

static float small_right_width(const char *text) {
    return gfx_measure(text, &font_small, 1);
}

// ---- drawing ----------------------------------------------------------

// "SLOT 3 OF 5" as three texts, so a cursor move repaints only the digit.
static void draw_slot_number(int index, const char *of_text) {
    float x = RIGHT_EDGE;
    gfx_text(of_text, x, ROW_SLOT, small_right_style(COLOR_MUTED));
    x -= small_right_width(of_text) + 4;
    char digit[12];
    snprintf(digit, sizeof digit, "%d", index + 1);
    gfx_text(digit, x, ROW_SLOT, small_right_style(COLOR_CREAM));
    x -= small_right_width(digit) + 4;
    gfx_text("SLOT", x, ROW_SLOT, small_right_style(COLOR_MUTED));
}

static void draw_on_off(bool on) {
    text_style_t text_style = small_right_style(on ? COLOR_CREAM : COLOR_MUTED);
    const char *text = on ? "ON" : "OFF";
    gfx_text(text, RIGHT_EDGE, ROW_ON_OFF, text_style);
    float led_x = RIGHT_EDGE - small_right_width(text) - 9;
    gfx_circle(led_x, ROW_ON_OFF + 7, 4, on ? COLOR_LED_ON : COLOR_LED_OFF);
}

// The tile name of the library entry at a knob-2 position.
static const char *library_neighbour_name(int library_index) {
    return library_index == 0 ? "EMPTY" : FX_LIBRARY[library_index - 1].tile;
}

// Small arrowheads beside the library position; x is the tip's side.
static void draw_arrow_right(float x, float arrow_y) {
    const float points[3][2] = { { x - 5, arrow_y - 4 }, { x, arrow_y }, { x - 5, arrow_y + 4 } };
    gfx_polygon(points, 3, COLOR_MUTED);
}

static void draw_arrow_left(float x, float arrow_y) {
    const float points[3][2] = { { x, arrow_y - 4 }, { x - 5, arrow_y }, { x, arrow_y + 4 } };
    gfx_polygon(points, 3, COLOR_MUTED);
}

// "DRIVE < 5 / 13 > FUZZ", right-aligned: where knob 2 is in the library.
static void draw_library_position(int type) {
    int library_index = type + 1;
    float arrow_y = ROW_LIBRARY + 7;
    float x = RIGHT_EDGE;
    if (library_index < LIBRARY_COUNT - 1) {
        const char *next = library_neighbour_name(library_index + 1);
        gfx_text(next, x, ROW_LIBRARY, small_right_style(COLOR_MUTED));
        x -= small_right_width(next) + 6;
        draw_arrow_right(x, arrow_y);
        x -= 11;
    }
    char position[32];
    if (type == FX_EMPTY) snprintf(position, sizeof position, GLYPH_EMDASH " / %d", FX_TYPE_COUNT);
    else snprintf(position, sizeof position, "%d / %d", library_index, FX_TYPE_COUNT);
    gfx_text(position, x, ROW_LIBRARY, small_right_style(COLOR_AMBER));
    x -= small_right_width(position) + 6;
    if (library_index > 0) {
        draw_arrow_left(x, arrow_y);
        x -= 11;
        gfx_text(library_neighbour_name(library_index - 1), x, ROW_LIBRARY, small_right_style(COLOR_MUTED));
    }
}

// Up to six parameters, three to a line: label, then value and unit.
static void draw_params(const slot_t *slot) {
    const fx_info_t *info = &FX_LIBRARY[slot->type];
    for (int i = 0; i < info->param_count; i++) {
        if (i / 3 >= 2) return;   // only two lines of parameters fit
        float x = PARAM_COLUMNS[i % 3], y = ROW_LINES[i / 3];
        gfx_text(info->params[i].label, x, y, TEXT_STYLE(font_small, COLOR_LABEL, .baseline = BASELINE_TOP));
        char value[24];
        pb_value_text(slot, i, value, sizeof value);
        const char *unit = pb_value_unit(slot, i);
        char value_with_unit[40];
        if (unit && unit[0]) snprintf(value_with_unit, sizeof value_with_unit, "%s %s", value, unit);
        else snprintf(value_with_unit, sizeof value_with_unit, "%s", value);
        rgb_t color = pb_value_is_synced(slot, i) ? COLOR_GREEN : COLOR_CREAM;   // green: following the tempo
        gfx_text(value_with_unit, x + PARAM_CELL_WIDTH, y,
                 TEXT_STYLE(font_small, color, .align = ALIGN_RIGHT, .baseline = BASELINE_TOP));
    }
}

static void draw_pedal_panel(int index, bool browsing) {
    const slot_t *slot = &pb.board[index];
    const fx_info_t *info = &FX_LIBRARY[slot->type];
    gfx_rect(CHIP_X, CHIP_Y, CHIP_WIDTH, CHIP_HEIGHT, info->color);
    text_style_t name_style = TEXT_STYLE(font_title, COLOR_CREAM, .baseline = BASELINE_TOP);
    char name[32];
    kit_fit_text(info->name, 260, name_style.font, name_style.letter_spacing, name, sizeof name);
    gfx_text(name, NAME_X, ROW_NAME, name_style);
    gfx_text(info->kind, NAME_X + 1, ROW_KIND,
             TEXT_STYLE(font_small, COLOR_LABEL, .baseline = BASELINE_TOP, .letter_spacing = 0.5f));
    char of_text[12];
    snprintf(of_text, sizeof of_text, "OF %d", pb.board_count);
    draw_slot_number(index, of_text);
    draw_on_off(slot->on);
    if (browsing) {
        draw_library_position(slot->type);
        gfx_text(info->blurb, PARAM_COLUMNS[0], ROW_LINES[0], TEXT_STYLE(font_small, COLOR_LABEL, .baseline = BASELINE_TOP));
    } else {
        draw_params(slot);
    }
}

// The "+ ADD" tile: kept to the same few short lines as a pedal's panel so
// moving onto it stays cheap.
static void draw_empty_panel(bool browsing) {
    int free_slots = PB_MAX_PEDALS - pb.board_count;
    // The chip as a dim outline: no pedal, no colour.
    gfx_rect(CHIP_X, CHIP_Y, CHIP_WIDTH, 2, COLOR_DIM);
    gfx_rect(CHIP_X, CHIP_Y + CHIP_HEIGHT - 2, CHIP_WIDTH, 2, COLOR_DIM);
    gfx_rect(CHIP_X, CHIP_Y, 2, CHIP_HEIGHT, COLOR_DIM);
    gfx_rect(CHIP_X + CHIP_WIDTH - 2, CHIP_Y, 2, CHIP_HEIGHT, COLOR_DIM);
    gfx_text("EMPTY SLOT", NAME_X, ROW_NAME, TEXT_STYLE(font_title, COLOR_CREAM, .baseline = BASELINE_TOP));
    char free_text[24];
    snprintf(free_text, sizeof free_text, "%d OF %d FREE", free_slots, PB_MAX_PEDALS);
    gfx_text(free_text, NAME_X + 1, ROW_KIND,
             TEXT_STYLE(font_small, COLOR_LABEL, .baseline = BASELINE_TOP, .letter_spacing = 0.5f));
    draw_slot_number(pb.board_count, "NEW");
    if (browsing) draw_library_position(FX_EMPTY);
    gfx_text("TURN KNOB 2 TO ADD A PEDAL", PARAM_COLUMNS[0], ROW_LINES[0],
             TEXT_STYLE(font_small, COLOR_CREAM, .baseline = BASELINE_TOP));
    gfx_text("IT GOES LAST, JUST BEFORE OUT", PARAM_COLUMNS[0], ROW_LINES[1],
             TEXT_STYLE(font_small, COLOR_LABEL, .baseline = BASELINE_TOP));
}

void screen_board_draw(void) {
    int cursor = clamped_cursor();
    static const char *const crumbs[] = { "MENU", "PEDALBOARD" };
    kit_draw_header(crumbs, 2);
    kit_draw_board((board_options_t){
        .focus = cursor, .cursor = cursor, .caret = -1, .add_slot = pb.board_count < PB_MAX_PEDALS,
    });
    gfx_round_rect(PANEL_LEFT, PANEL_TOP, PANEL_WIDTH, PANEL_HEIGHT, 8, COLOR_PANEL_EDGE);
    gfx_round_rect(PANEL_LEFT + 1, PANEL_TOP + 1, PANEL_WIDTH - 2, PANEL_HEIGHT - 2, 7, COLOR_PANEL);
    gfx_rect(PARAM_COLUMNS[0], DIVIDER_Y, RIGHT_EDGE - PARAM_COLUMNS[0], 1, COLOR_PANEL_EDGE);
    bool browsing = kit_recently_turned(1, 1500);
    if (cursor < pb.board_count) draw_pedal_panel(cursor, browsing);
    else draw_empty_panel(browsing);

    static const soft_key_t slot_key = { .turn = "SLOT", .press = "ON/OFF" };
    static const soft_key_t pedal_key = { .turn = "PEDAL" };
    static const soft_key_t move_key = { .turn = "MOVE" };
    static const soft_key_t done_key = { .press = "DONE" };
    const soft_key_t *const keys[4] = { &slot_key, &pedal_key, &move_key, &done_key };
    kit_draw_soft_keys(keys);
}

// ---- input ------------------------------------------------------------

// Knob 2: step the slot under the cursor through EMPTY and the library.
static void change_type(int dir) {
    // Still resting after a removal: every click restarts the rest.
    if (pb.time_ms < knob2_hold_until) {
        knob2_hold_until = pb.time_ms + REMOVE_HOLD_MS;
        return;
    }
    int index = pb.cursor.board;
    bool has_pedal = index < pb.board_count;
    int old_type = has_pedal ? pb.board[index].type : FX_EMPTY;
    int from = old_type + 1;
    int to = clamp_int(from + dir, 0, LIBRARY_COUNT - 1);
    if (to == from) return;
    int new_type = to - 1;
    pb_set_pedal_type(index, new_type);
    if (new_type == FX_EMPTY) {
        // old_type is read before the removal, since the slot is gone afterwards.
        char toast[40];
        snprintf(toast, sizeof toast, "REMOVED %s", FX_LIBRARY[old_type].tile);
        pb_toast(toast, 1500);
        knob2_hold_until = pb.time_ms + REMOVE_HOLD_MS;
    }
    move_cursor_to(index);
}

void screen_board_input(const pb_event_t *event) {
    pb.cursor.board = clamped_cursor();
    int index = pb.cursor.board;
    if (event->type == PB_EVENT_TURN) {
        if (event->knob == 0) move_cursor_to(index + event->dir);
        else if (event->knob == 1) change_type(event->dir);
        else if (event->knob == 2 && index < pb.board_count) move_cursor_to(pb_move_pedal(index, event->dir));
    } else if (event->type == PB_EVENT_PRESS) {
        if (event->knob == 0) pb_toggle_pedal(index);
        else if (event->knob == 3) pb_go(SCREEN_MENU);
    }
}
