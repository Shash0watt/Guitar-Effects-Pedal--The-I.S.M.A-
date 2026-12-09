// Pedalboard menu: tweak the selected pedal's parameters (default Params mode)
// or toggle into Edit Chain mode to add, remove, swap, and reorder pedals.
//
// Params mode (default whenever the board has at least one pedal):
//   Knob 5 turn:       select which pedal on the board to edit (or + ADD)
//   Knobs 0-3 turn:    edit the selected pedal's parameters (2x2 quadrant)
//   Knob 0 (TL) press: toggle into Edit Chain mode
//   Knob 1 (TR) press: toggle the selected pedal ON/OFF
//   Knob 2 (BL) press: next parameter page (when the pedal has > 4 params)
//   Knob 3 (BR) press: done, back to the menu
//
// Edit Chain mode (also shown automatically when the board is empty):
//   Knob 5 or Knob 0 turn: move cursor along the board (last stop: + ADD)
//   Knob 0 (TL) press:     switch the pedal under the cursor ON/OFF
//   Knob 1 (TR) turn:      change the pedal in the slot (EMPTY + 13 effects)
//   Knob 2 (BL) turn:      move the pedal left/right in the chain
//   Knob 3 (BR) press:     back to Params mode (or Menu if board is empty)

#include <stdio.h>

#include "screens.h"
#include "../fonts.h"
#include "../gfx.h"
#include "../kit.h"
#include "../../pedalboard/pedalboard.h"

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize ("O2")
#endif

// What knob 1 steps through in Edit Chain mode: EMPTY, then every effect in library order.
#define LIBRARY_COUNT     (FX_TYPE_COUNT + 1)

// Params mode geometry (content y 32-284, soft keys y 284-320).
#define NAME_ROW_TOP      148
#define NAME_ROW_MID      162
#define NAME_DIVIDER_Y    178
#define QUAD_TOP          179
#define QUAD_MID_Y        231
#define QUAD_COL_WIDTH    240
#define DIAL_OFFSET_X     42
#define TEXT_OFFSET_X     78
#define DIAL_RADIUS       17
#define DIALS_PER_PAGE    4
#define TURN_HIGHLIGHT_MS 1500
#define PULSE_PERIOD_MS   1800

// Edit Chain detail panel geometry.
#define PANEL_LEFT        8
#define PANEL_TOP         152
#define PANEL_WIDTH       464
#define PANEL_HEIGHT      128
#define RIGHT_EDGE        448

#define ROW_NAME          160
#define ROW_KIND          184
#define ROW_SLOT          160
#define ROW_ON_OFF        176
#define ROW_LIBRARY       192
static const float ROW_LINES[2] = { 240, 256 };

#define NAME_X            42
#define CHIP_X            32
#define CHIP_Y            164
#define CHIP_WIDTH        7
#define CHIP_HEIGHT       34

static const float PARAM_COLUMNS[3] = { 32, 176, 320 };
#define PARAM_CELL_WIDTH  128
#define DIVIDER_Y         222

// After removing a pedal, pause briefly so spinning past EMPTY can't chew through the chain.
#define REMOVE_HOLD_MS    400
static uint32_t remove_hold_until = 0;

// False = Params mode (2x2 dials); True = Edit Chain mode (swap/add/move).
static bool edit_chain_mode = false;

static int clamp_int(int value, int minimum, int maximum)
{
    if (value < minimum) return minimum;
    if (value > maximum) return maximum;
    return value;
}

static bool in_edit_chain_mode(void)
{
    return edit_chain_mode || pb.board_count == 0;
}

// The cursor's last stop: the + ADD tile while there is room, else the last pedal.
static int last_cursor(void)
{
    int last = pb.board_count < PB_MAX_PEDALS ? pb.board_count : pb.board_count - 1;
    return last < 0 ? 0 : last;
}

static int clamped_cursor(void)
{
    return clamp_int(pb.cursor.board, 0, last_cursor());
}

static void move_cursor_to(int index)
{
    pb.cursor.board = clamp_int(index, 0, last_cursor());
    if (pb.cursor.board < pb.board_count) pb_select_pedal(pb.cursor.board);
}

static text_style_t small_right_style(rgb_t color)
{
    return TEXT_STYLE(font_small, color, .align = ALIGN_RIGHT, .baseline = BASELINE_TOP, .letter_spacing = 1);
}

static float small_right_width(const char *text)
{
    return gfx_measure(text, &font_small, 1);
}

// ---- signal pulse on the board strip ----------------------------------

static void draw_pulse(const board_layout_t *layout)
{
    if (pb.system.test_signal == TEST_SIGNAL_MUTE) return;
    if (layout->item_count < 2) return;
    const board_item_t *first = &layout->items[0];
    const board_item_t *last = &layout->items[layout->item_count - 1];
    float start = first->x + first->width;
    float end = last->x;
    float x = start + ((float)(kit_now() % PULSE_PERIOD_MS) / (float)PULSE_PERIOD_MS) * (end - start);
    float y = BOARD_CABLE_Y;
    for (int i = 0; i < layout->item_count; i++) {
        const board_item_t *item = &layout->items[i];
        if (item->kind != BOARD_ITEM_PEDAL || x < item->x - 3 || x > item->x + item->width + 3) continue;
        if (pb.board[item->index].on) return;
        y = BOARD_JUMPER_Y;
    }
    gfx_circle((float)(int)(x + 0.5f), y, 3, COLOR_AMBER);
}

// ---- Params mode drawing (chain + name row + 2x2 dials) ---------------

static void draw_params_on_off(bool on)
{
    if (on) {
        gfx_text("ON", 464, NAME_ROW_MID,
                 TEXT_STYLE(font_title, COLOR_ENGAGED, .align = ALIGN_RIGHT, .baseline = BASELINE_MIDDLE,
                            .letter_spacing = 1.5f));
    } else {
        gfx_round_rect(404, NAME_ROW_TOP + 2, 60, 24, 5, COLOR_BYPASS_RED);
        gfx_text("OFF", 434, NAME_ROW_MID,
                 TEXT_STYLE(font_mid, COLOR_WHITE, .align = ALIGN_CENTER, .baseline = BASELINE_MIDDLE,
                            .letter_spacing = 1.5f));
    }
}

static void draw_params_name_row(int cursor)
{
    const slot_t *slot = &pb.board[cursor];
    const fx_info_t *effect = &FX_LIBRARY[slot->type];

    gfx_rect(16, NAME_ROW_TOP + 3, 5, 22, effect->color);
    float name_w = gfx_text(effect->name, 28, NAME_ROW_MID,
                            TEXT_STYLE(font_title, COLOR_CREAM, .baseline = BASELINE_MIDDLE, .letter_spacing = 0.5f));

    int pages = pb_pages(slot);
    if (pages > 1) {
        char page_text[24];
        snprintf(page_text, sizeof page_text, "PAGE %d/%d", pb.page + 1, pages);
        gfx_text(page_text, 28 + name_w + 12, NAME_ROW_MID + 1,
                 TEXT_STYLE(font_mid, COLOR_AMBER, .baseline = BASELINE_MIDDLE, .letter_spacing = 0.8f));
    }

    char pos_text[16];
    snprintf(pos_text, sizeof pos_text, "%d / %d", cursor + 1, pb.board_count);
    gfx_text(pos_text, 392, NAME_ROW_MID + 1,
             TEXT_STYLE(font_mid, COLOR_MUTED, .align = ALIGN_RIGHT, .baseline = BASELINE_MIDDLE, .letter_spacing = 0.8f));

    draw_params_on_off(slot->on);
    gfx_rect(16, NAME_DIVIDER_Y, 448, 1, COLOR_HAIRLINE);
}

static void quad_origin(int knob, float *cell_x, float *cell_cy)
{
    const int col = knob & 1;
    const int row = (knob >> 1) & 1;
    *cell_x = (float)(col * QUAD_COL_WIDTH);
    *cell_cy = row == 0 ? 205.0f : 258.0f;
}

// Large dial tuned to fit the 52 px quadrant row with crisp compact ticks.
static void draw_quad_dial(float cx, float cy, float fraction, rgb_t pointer_color)
{
    static const float TICK_DIR[11][2] = {
        { -0.7071068f, +0.7071068f }, { -0.9510565f, +0.3090170f }, { -0.9876883f, -0.1564345f },
        { -0.8090170f, -0.5877853f }, { -0.4539905f, -0.8910065f }, { +0.0000000f, -1.0000000f },
        { +0.4539905f, -0.8910065f }, { +0.8090170f, -0.5877853f }, { +0.9876883f, -0.1564345f },
        { +0.9510565f, +0.3090170f }, { +0.7071068f, +0.7071068f },
    };
    const float r = DIAL_RADIUS;
    const float r0 = r + 2.5f, r1 = r + 5.5f;
    for (int tick = 0; tick <= 10; tick++) {
        const float ux = TICK_DIR[tick][0], uy = TICK_DIR[tick][1];
        gfx_line(cx + r0 * ux, cy + r0 * uy, cx + r1 * ux, cy + r1 * uy,
                 2.0f, tick == 0 || tick == 10 ? COLOR_TICK_END : COLOR_TICK);
    }
    gfx_circle(cx, cy, r, COLOR_DIAL_RIM);
    gfx_circle(cx, cy, r - 2.0f, COLOR_DIAL_SKIRT);
    gfx_circle(cx, cy, r - 7.5f, COLOR_DIAL_CAP);
    if (fraction < 0.0f) { return; }
    const float angle = kit_knob_angle(fraction);
    float x0, y0, x1, y1;
    kit_point_at(cx, cy, 4.5f, angle, &x0, &y0);
    kit_point_at(cx, cy, r - 2.5f, angle, &x1, &y1);
    gfx_line(x0, y0, x1, y1, 4.0f, pointer_color);
}

static void draw_unused_dial(float cell_x, float cell_cy)
{
    draw_quad_dial(cell_x + DIAL_OFFSET_X, cell_cy, -1.0f, COLOR_CREAM);
    gfx_text(GLYPH_EMDASH, cell_x + TEXT_OFFSET_X, cell_cy,
             TEXT_STYLE(font_title, COLOR_DIM, .align = ALIGN_LEFT, .baseline = BASELINE_MIDDLE));
}

static void draw_parameter_dial(const slot_t *slot, int knob)
{
    float cell_x, cell_cy;
    quad_origin(knob, &cell_x, &cell_cy);

    int param_index = pb.page * DIALS_PER_PAGE + knob;
    const fx_param_t *param = pb_param(slot, param_index);
    if (!param) {
        draw_unused_dial(cell_x, cell_cy);
        return;
    }

    bool turning = kit_recently_turned(knob, TURN_HIGHLIGHT_MS);
    const float dial_x = cell_x + DIAL_OFFSET_X;
    const float text_x = cell_x + TEXT_OFFSET_X;
    const float label_y = cell_cy - 22.0f;
    const float value_y = cell_cy + 20.0f;

    draw_quad_dial(dial_x, cell_cy, pb_value_fraction(slot, param_index),
                   turning ? COLOR_AMBER : COLOR_CREAM);
    gfx_text(param->label, text_x, label_y,
             TEXT_STYLE(font_mid, turning ? COLOR_AMBER : COLOR_LABEL,
                        .align = ALIGN_LEFT, .baseline = BASELINE_TOP, .letter_spacing = 0.8f));

    char value_text[16];
    const char *unit = pb_value_unit(slot, param_index);
    pb_value_text(slot, param_index, value_text, sizeof value_text);
    const float val_w = gfx_text(value_text, text_x, value_y,
                                 TEXT_STYLE(font_big, COLOR_CREAM, .align = ALIGN_LEFT));
    if (!param->options && unit && unit[0]) {
        gfx_text(unit, text_x + val_w + 5.0f, value_y,
                 TEXT_STYLE(font_mid, COLOR_MUTED, .letter_spacing = 0.4f));
    }
}

static void draw_params_view(int cursor)
{
    static const char *const crumbs[] = { "MENU", "PEDALBOARD" };
    kit_draw_header(crumbs, 2);

    board_layout_t layout = kit_draw_board((board_options_t){
        .focus = cursor, .caret = cursor, .cursor = -1, .add_slot = pb.board_count < PB_MAX_PEDALS,
    });
    draw_pulse(&layout);

    if (cursor < pb.board_count) {
        const slot_t *slot = &pb.board[cursor];
        const fx_info_t *info = &FX_LIBRARY[slot->type];
        draw_params_name_row(cursor);
        if (info->param_count == 0) {
            gfx_text(info->blurb, GFX_WIDTH / 2.0f, 218.0f,
                     TEXT_STYLE(font_mid, COLOR_CREAM, .align = ALIGN_CENTER, .baseline = BASELINE_MIDDLE));
            gfx_text("FIXED PRESET EFFECT - NO PARAMETERS", GFX_WIDTH / 2.0f, 246.0f,
                     TEXT_STYLE(font_small, COLOR_MUTED, .align = ALIGN_CENTER, .baseline = BASELINE_MIDDLE,
                                .letter_spacing = 0.8f));
        } else {
            gfx_rect(QUAD_COL_WIDTH, QUAD_TOP + 5, 1, 95, COLOR_HAIRLINE);
            gfx_rect(16, QUAD_MID_Y, GFX_WIDTH - 32, 1, COLOR_HAIRLINE);
            for (int knob = 0; knob < DIALS_PER_PAGE; knob++) draw_parameter_dial(slot, knob);
        }

        static const soft_key_t edit_key = { .press = "EDIT" };
        static const soft_key_t toggle_key = { .press = "ON/OFF" };
        static const soft_key_t page_key = { .press = "PAGE" };
        static const soft_key_t done_key = { .press = "DONE" };
        const soft_key_t *const keys[4] = {
            &edit_key,
            &toggle_key,
            pb_pages(slot) > 1 ? &page_key : NULL,
            &done_key,
        };
        kit_draw_soft_keys(keys);
    } else {
        // Cursor is on the "+ ADD" tile.
        gfx_round_rect(PANEL_LEFT, PANEL_TOP, PANEL_WIDTH, PANEL_HEIGHT, 8, COLOR_PANEL_EDGE);
        gfx_round_rect(PANEL_LEFT + 1, PANEL_TOP + 1, PANEL_WIDTH - 2, PANEL_HEIGHT - 2, 7, COLOR_PANEL);
        gfx_text("ADD A PEDAL TO THE CHAIN", GFX_WIDTH / 2.0f, 198.0f,
                 TEXT_STYLE(font_title, COLOR_CREAM, .align = ALIGN_CENTER, .baseline = BASELINE_MIDDLE,
                            .letter_spacing = 1.0f));
        gfx_text("PRESS TOP-LEFT KNOB TO CHOOSE AN EFFECT", GFX_WIDTH / 2.0f, 232.0f,
                 TEXT_STYLE(font_small, COLOR_LABEL, .align = ALIGN_CENTER, .baseline = BASELINE_MIDDLE,
                            .letter_spacing = 0.8f));

        static const soft_key_t add_key = { .press = "ADD" };
        static const soft_key_t done_key = { .press = "DONE" };
        const soft_key_t *const keys[4] = { &add_key, NULL, NULL, &done_key };
        kit_draw_soft_keys(keys);
    }
}

// ---- Edit Chain mode drawing ------------------------------------------

static void draw_slot_number(int index, const char *of_text)
{
    float x = RIGHT_EDGE;
    gfx_text(of_text, x, ROW_SLOT, small_right_style(COLOR_MUTED));
    x -= small_right_width(of_text) + 4;
    char digit[12];
    snprintf(digit, sizeof digit, "%d", index + 1);
    gfx_text(digit, x, ROW_SLOT, small_right_style(COLOR_CREAM));
    x -= small_right_width(digit) + 4;
    gfx_text("SLOT", x, ROW_SLOT, small_right_style(COLOR_MUTED));
}

static void draw_on_off(bool on)
{
    text_style_t text_style = small_right_style(on ? COLOR_CREAM : COLOR_MUTED);
    const char *text = on ? "ON" : "OFF";
    gfx_text(text, RIGHT_EDGE, ROW_ON_OFF, text_style);
    float led_x = RIGHT_EDGE - small_right_width(text) - 9;
    gfx_circle(led_x, ROW_ON_OFF + 7, 4, on ? COLOR_LED_ON : COLOR_LED_OFF);
}

static const char *library_neighbour_name(int library_index)
{
    return library_index == 0 ? "EMPTY" : FX_LIBRARY[library_index - 1].tile;
}

static void draw_arrow_right(float x, float arrow_y)
{
    const float points[3][2] = { { x - 5, arrow_y - 4 }, { x, arrow_y }, { x - 5, arrow_y + 4 } };
    gfx_polygon(points, 3, COLOR_MUTED);
}

static void draw_arrow_left(float x, float arrow_y)
{
    const float points[3][2] = { { x, arrow_y - 4 }, { x - 5, arrow_y }, { x, arrow_y + 4 } };
    gfx_polygon(points, 3, COLOR_MUTED);
}

static void draw_library_position(int type)
{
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

static void draw_params_summary(const slot_t *slot)
{
    const fx_info_t *info = &FX_LIBRARY[slot->type];
    if (info->param_count == 0) {
        gfx_text(info->blurb, PARAM_COLUMNS[0], ROW_LINES[0],
                 TEXT_STYLE(font_small, COLOR_CREAM, .baseline = BASELINE_TOP));
        gfx_text("FIXED EFFECT - NO ADJUSTABLE PARAMETERS", PARAM_COLUMNS[0], ROW_LINES[1],
                 TEXT_STYLE(font_small, COLOR_LABEL, .baseline = BASELINE_TOP));
        return;
    }
    for (int i = 0; i < info->param_count; i++) {
        if (i / 3 >= 2) return;
        float x = PARAM_COLUMNS[i % 3], y = ROW_LINES[i / 3];
        gfx_text(info->params[i].label, x, y, TEXT_STYLE(font_small, COLOR_LABEL, .baseline = BASELINE_TOP));
        char value[24];
        pb_value_text(slot, i, value, sizeof value);
        const char *unit = pb_value_unit(slot, i);
        char value_with_unit[40];
        if (unit && unit[0]) snprintf(value_with_unit, sizeof value_with_unit, "%s %s", value, unit);
        else snprintf(value_with_unit, sizeof value_with_unit, "%s", value);
        gfx_text(value_with_unit, x + PARAM_CELL_WIDTH, y,
                 TEXT_STYLE(font_small, COLOR_CREAM, .align = ALIGN_RIGHT, .baseline = BASELINE_TOP));
    }
}

static void draw_pedal_panel(int index, bool browsing)
{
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
        draw_params_summary(slot);
    }
}

static void draw_empty_panel(bool browsing)
{
    int free_slots = PB_MAX_PEDALS - pb.board_count;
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
    gfx_text("TURN TOP-RIGHT KNOB TO ADD A PEDAL", PARAM_COLUMNS[0], ROW_LINES[0],
             TEXT_STYLE(font_small, COLOR_CREAM, .baseline = BASELINE_TOP));
    gfx_text("IT GOES LAST, JUST BEFORE OUT", PARAM_COLUMNS[0], ROW_LINES[1],
             TEXT_STYLE(font_small, COLOR_LABEL, .baseline = BASELINE_TOP));
}

static void draw_edit_chain_view(int cursor)
{
    static const char *const crumbs[] = { "MENU", "PEDALBOARD", "EDIT" };
    kit_draw_header(crumbs, 3);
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
    const soft_key_t back_key = { .press = pb.board_count > 0 ? "PARAMS" : "DONE" };
    const soft_key_t *const keys[4] = { &slot_key, &pedal_key, &move_key, &back_key };
    kit_draw_soft_keys(keys);
}

void screen_board_draw(void)
{
    int cursor = clamped_cursor();
    if (in_edit_chain_mode()) draw_edit_chain_view(cursor);
    else draw_params_view(cursor);
}

// ---- input ------------------------------------------------------------

static void change_type(int dir)
{
    if (pb.time_ms < remove_hold_until) {
        remove_hold_until = pb.time_ms + REMOVE_HOLD_MS;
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
        char toast[40];
        snprintf(toast, sizeof toast, "REMOVED %s", FX_LIBRARY[old_type].tile);
        pb_toast(toast, 1500);
        remove_hold_until = pb.time_ms + REMOVE_HOLD_MS;
    }
    move_cursor_to(index);
}

void screen_board_input(const pb_event_t *event)
{
    pb.cursor.board = clamped_cursor();
    int index = pb.cursor.board;

    if (in_edit_chain_mode()) {
        if (event->type == PB_EVENT_TURN) {
            if (event->knob == 0 || event->knob == 4) move_cursor_to(index + event->dir);
            else if (event->knob == 1) change_type(event->dir);
            else if (event->knob == 2 && index < pb.board_count) move_cursor_to(pb_move_pedal(index, event->dir));
        } else if (event->type == PB_EVENT_PRESS) {
            if (event->knob == 0) pb_toggle_pedal(index);
            else if (event->knob == 3) {
                if (pb.board_count > 0) {
                    edit_chain_mode = false;
                    if (pb.cursor.board >= pb.board_count) move_cursor_to(pb.board_count - 1);
                } else {
                    edit_chain_mode = false;
                    pb_go(SCREEN_MENU);
                }
            }
        }
        return;
    }

    // Params mode
    if (event->type == PB_EVENT_TURN) {
        if (event->knob == 4) {
            move_cursor_to(index + event->dir);
        } else if (event->knob >= 0 && event->knob < DIALS_PER_PAGE && index < pb.board_count) {
            if (pb.selected != index) pb_select_pedal(index);
            pb_change_param(index, pb.page * DIALS_PER_PAGE + event->knob, event->dir);
        }
    } else if (event->type == PB_EVENT_PRESS) {
        if (event->knob == 0) {
            edit_chain_mode = true;
        } else if (event->knob == 1 && index < pb.board_count) {
            pb_toggle_pedal(index);
        } else if (event->knob == 2 && index < pb.board_count && pb_pages(&pb.board[index]) > 1) {
            if (pb.selected != index) pb_select_pedal(index);
            pb_next_page();
        } else if (event->knob == 3) {
            edit_chain_mode = false;
            pb_go(SCREEN_MENU);
        }
    }
}
