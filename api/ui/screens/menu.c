// Home menu: the MENU_ITEMS as a 3 x 2 grid of tiles, each with a drawn
// icon, its label and one line of live status. Knob 1 moves the amber frame and
// opens the item; knob 4 goes home. Port of ui-prototype/pedalboard/screens/menu.js.
//
// Redraw cost: moving the cursor only redraws two thin frames and two labels.
// The tiles are laid out so each label shares a 16 px row with the frame's top
// edge, which keeps the change to a few hundred real pixels.
//
// Controls (the prototype showed these in a side panel):
//   Knob 1 turn: move between the items
//   Knob 1 press: open the selected item
//   Knob 2, 3: nothing here
//   Knob 4 press: back to home

#include <stdio.h>

#include "screens.h"
#include "../fonts.h"
#include "../gfx.h"
#include "../kit.h"
#include "../../pedalboard/pedalboard.h"

#define COLUMNS     3
#define TILE_WIDTH  144
#define ROWS        2
#define TILE_HEIGHT 112
#define FRAME       2           // thickness of the selection frame
#define ICON_CENTER 61          // from the top of the tile
#define STATUS_FROM_BOTTOM 15    // the status line's middle
#define FRAME_INSET 3           // the frame's clipped corners

static const float TILE_LEFT[COLUMNS] = { 16, 168, 320 };   // outer tiles line up with 16 px redraw bands
static const float TILE_TOP[ROWS] = { 40, 160 };

typedef struct { float x, y, width, height; } tile_box_t;

static tile_box_t tile_box(int index)
{
    return (tile_box_t){ TILE_LEFT[index % COLUMNS], TILE_TOP[index / COLUMNS], TILE_WIDTH, TILE_HEIGHT };
}

// ---- icons: each drawn around (center_x, center_y) inside roughly 48 x 36 ----

// Three stacked cards with lines of text on the front one.
static void draw_presets_icon(float center_x, float center_y, rgb_t ink)
{
    gfx_round_rect(center_x - 12, center_y - 18, 32, 24, 3, COLOR_DIM);
    gfx_round_rect(center_x - 16, center_y - 13, 32, 24, 3, COLOR_MUTED);
    gfx_round_rect(center_x - 20, center_y - 8, 32, 24, 3, ink);
    gfx_rect(center_x - 15, center_y - 2, 18, 2, COLOR_PANEL);
    gfx_rect(center_x - 15, center_y + 3, 22, 2, COLOR_PANEL);
    gfx_rect(center_x - 15, center_y + 8, 12, 2, COLOR_PANEL);
}

// A little overdrive pedal: LED, two knobs and a footswitch.
static void draw_stompbox_icon(float center_x, float center_y)
{
    rgb_t body = FX_LIBRARY[FX_DRIVE].color;
    gfx_round_rect(center_x - 15, center_y - 18, 30, 36, 4, kit_shade(body, 0.55f));
    gfx_round_rect(center_x - 14, center_y - 17, 28, 34, 3, body);
    gfx_circle(center_x, center_y - 11, 2, COLOR_LED_ON);
    gfx_circle(center_x - 7, center_y - 3, 4, COLOR_MINI_KNOB);
    gfx_circle(center_x + 7, center_y - 3, 4, COLOR_MINI_KNOB);
    gfx_circle(center_x, center_y + 9, 6, COLOR_FOOTSWITCH);
    gfx_circle(center_x, center_y + 8, 3, COLOR_FOOTSWITCH_HI);
}

// A needle meter with a green "in tune" zone in the middle.
static void draw_tuner_icon(float center_x, float center_y, rgb_t ink)
{
    float pivot_y = center_y + 12;
    float needle_x, needle_y;
    gfx_ring(center_x, pivot_y, 26, 23, -60, 60, COLOR_MUTED);
    gfx_ring(center_x, pivot_y, 26, 23, -8, 8, COLOR_GREEN);
    kit_point_at(center_x, pivot_y, 24, 14, &needle_x, &needle_y);
    gfx_line(center_x, pivot_y, needle_x, needle_y, 2, ink);
    gfx_circle(center_x, pivot_y, 3, ink);
}

// A loop arrow around a record dot.
static void draw_looper_icon(float center_x, float center_y, rgb_t ink)
{
    float arrow[3][2];
    gfx_ring(center_x, center_y, 17, 13, 30, 325, ink);
    kit_point_at(center_x, center_y, 9, 322, &arrow[0][0], &arrow[0][1]);
    kit_point_at(center_x, center_y, 21, 322, &arrow[1][0], &arrow[1][1]);
    kit_point_at(center_x, center_y, 16, 358, &arrow[2][0], &arrow[2][1]);
    gfx_polygon((const float (*)[2])arrow, 3, ink);
    gfx_circle(center_x, center_y, 6, COLOR_LED_ON);
}

// A gear: eight teeth as thick spokes, a disc over them and a hole.
static void draw_gear_icon(float center_x, float center_y, rgb_t ink)
{
    for (int tooth = 0; tooth < 8; tooth++) {
        float inner_x, inner_y, outer_x, outer_y;
        kit_point_at(center_x, center_y, 10, tooth * 45, &inner_x, &inner_y);
        kit_point_at(center_x, center_y, 17, tooth * 45, &outer_x, &outer_y);
        gfx_line(inner_x, inner_y, outer_x, outer_y, 6, ink);
    }
    gfx_circle(center_x, center_y, 13, ink);
    gfx_circle(center_x, center_y, 5, COLOR_PANEL);
}

// A chip: three pins on each side, a die and a pin-1 dot.
static void draw_chip_icon(float center_x, float center_y, rgb_t ink)
{
    for (int pin = -1; pin <= 1; pin++) {
        float offset = pin * 7;
        gfx_rect(center_x + offset - 1.5f, center_y - 18, 3, 5, COLOR_MUTED);
        gfx_rect(center_x + offset - 1.5f, center_y + 13, 3, 5, COLOR_MUTED);
        gfx_rect(center_x - 18, center_y + offset - 1.5f, 5, 3, COLOR_MUTED);
        gfx_rect(center_x + 13, center_y + offset - 1.5f, 5, 3, COLOR_MUTED);
    }
    gfx_round_rect(center_x - 13, center_y - 13, 26, 26, 3, ink);
    gfx_round_rect(center_x - 7, center_y - 7, 14, 14, 2, COLOR_PANEL);
    gfx_circle(center_x - 9, center_y - 9, 1.5f, COLOR_PANEL);
}

// Four vertical EQ sliders with handles at varied heights.
static void draw_eq_icon(float center_x, float center_y, rgb_t ink)
{
    static const float offsets[4] = { -15, -5, 5, 15 };
    static const float thumb_y[4] = { -6, 5, -9, 2 };
    for (int i = 0; i < 4; i++) {
        float x = center_x + offsets[i];
        gfx_rect(x - 1, center_y - 16, 2, 32, COLOR_MUTED);
        gfx_round_rect(x - 4, center_y + thumb_y[i] - 3, 8, 6, 2, ink);
    }
}

static void draw_item_icon(screen_id_t screen, float center_x, float center_y, rgb_t ink)
{
    switch (screen) {
    case SCREEN_PRESETS:  draw_presets_icon(center_x, center_y, ink); break;
    case SCREEN_BOARD:    draw_stompbox_icon(center_x, center_y); break;   // keeps its own colours
    case SCREEN_EQ:       draw_eq_icon(center_x, center_y, ink); break;
    case SCREEN_TUNER:    draw_tuner_icon(center_x, center_y, ink); break;
    case SCREEN_LOOPER:   draw_looper_icon(center_x, center_y, ink); break;
    case SCREEN_SETTINGS: draw_gear_icon(center_x, center_y, ink); break;
    case SCREEN_SYSTEM:   draw_chip_icon(center_x, center_y, ink); break;
    default: break;
    }
}

// ---- one line of live status per item ----

typedef struct {
    char text[40];
    rgb_t color;
    bool dot;           // amber dot before the text: the preset was edited
} item_status_t;

static int pedals_switched_on(void)
{
    int on = 0;
    for (int i = 0; i < pb.board_count; i++) {
        if (pb.board[i].on) on++;
    }
    return on;
}

static item_status_t looper_status(void)
{
    item_status_t status = { .text = "", .color = COLOR_LABEL, .dot = false };
    char length[12];
    switch (pb.looper.state) {
    case LOOPER_NO_CARD:     snprintf(status.text, sizeof status.text, "NO SD CARD"); status.color = COLOR_MUTED; break;
    case LOOPER_EMPTY:       snprintf(status.text, sizeof status.text, "EMPTY");      status.color = COLOR_MUTED; break;
    case LOOPER_RECORDING:   snprintf(status.text, sizeof status.text, "RECORDING");  status.color = COLOR_LED_ON; break;
    case LOOPER_PLAYING:     snprintf(status.text, sizeof status.text, "PLAYING");    status.color = COLOR_GREEN; break;
    case LOOPER_OVERDUBBING: snprintf(status.text, sizeof status.text, "LAYERING");   status.color = COLOR_AMBER; break;
    default:
        format_fixed(length, sizeof length, pb.looper.loop_seconds, 1, false);
        snprintf(status.text, sizeof status.text, "%s s LOOP", length);
        break;
    }
    return status;
}

static item_status_t item_status(screen_id_t screen)
{
    item_status_t status = { .text = "", .color = COLOR_LABEL, .dot = false };
    switch (screen) {
    case SCREEN_PRESETS: {
        char preset_label[4];
        kit_preset_label(pb.preset_index, preset_label);
        snprintf(status.text, sizeof status.text, "%s %s", preset_label, pb.presets[pb.preset_index].name);
        status.dot = pb.edited;
        break;
    }
    case SCREEN_BOARD: {
        int total = pb.board_count;
        if (!total) {
            snprintf(status.text, sizeof status.text, "EMPTY BOARD");
            status.color = COLOR_MUTED;
            break;
        }
        snprintf(status.text, sizeof status.text, "%d PEDAL%s " GLYPH_MIDDOT " %d ON",
                 total, total == 1 ? "" : "S", pedals_switched_on());
        break;
    }
    case SCREEN_EQ: {
        bool any_moved = false;
        for (int i = 0; i < GLOBAL_EQ_BANDS; i++) {
            if (pb.global_eq.bands[i] != 0.0f) { any_moved = true; break; }
        }
        if (!pb.global_eq.on) {
            snprintf(status.text, sizeof status.text, "BYPASSED");
            status.color = COLOR_MUTED;
        } else if (any_moved) {
            snprintf(status.text, sizeof status.text, "ACTIVE");
            status.color = COLOR_ENGAGED;
        } else {
            snprintf(status.text, sizeof status.text, "FLAT");
        }
        break;
    }
    case SCREEN_TUNER:
        snprintf(status.text, sizeof status.text, "A = %d Hz", pb.tuner.reference);
        break;
    case SCREEN_LOOPER:
        return looper_status();
    case SCREEN_SETTINGS: {
        const setting_info_t *footswitch = &SETTINGS[SETTING_FOOTSWITCH];
        snprintf(status.text, sizeof status.text, "FOOTSWITCH: %s",
                 footswitch->options[(int)pb.settings[SETTING_FOOTSWITCH]]);
        break;
    }
    case SCREEN_SYSTEM:
        // A test signal replaces the guitar, so it outranks the firmware version.
        if (pb.system.test_signal == TEST_SIGNAL_OFF) {
            snprintf(status.text, sizeof status.text, "FIRMWARE 0.4");
        } else {
            snprintf(status.text, sizeof status.text, "TEST: %s", TEST_SIGNAL_NAMES[pb.system.test_signal]);
            status.color = COLOR_AMBER;
        }
        break;
    default:
        break;
    }
    return status;
}

// ---- tiles ----

static void draw_status_line(screen_id_t screen, tile_box_t box, float center_x)
{
    item_status_t status = item_status(screen);
    text_style_t status_style = TEXT_STYLE(font_small, status.color, .align = ALIGN_CENTER,
                                           .baseline = BASELINE_MIDDLE, .letter_spacing = 0.5f);
    char fitted[sizeof status.text];
    kit_fit_text(status.text, box.width - 24, status_style.font, status_style.letter_spacing, fitted, sizeof fitted);
    gfx_text(fitted, center_x, box.y + box.height - STATUS_FROM_BOTTOM, status_style);
    if (status.dot) {
        float text_width = gfx_measure(fitted, status_style.font, status_style.letter_spacing);
        gfx_circle(center_x - text_width / 2 - 7, box.y + box.height - STATUS_FROM_BOTTOM, 3, COLOR_AMBER);
    }
}

// Thin amber frame with clipped corners, drawn over the tile edge. Only the
// edge pixels change, so moving the cursor stays cheap.
static void draw_selection_frame(tile_box_t box)
{
    gfx_rect(box.x + FRAME_INSET, box.y, box.width - 2 * FRAME_INSET, FRAME, COLOR_AMBER);
    gfx_rect(box.x + FRAME_INSET, box.y + box.height - FRAME, box.width - 2 * FRAME_INSET, FRAME, COLOR_AMBER);
    gfx_rect(box.x, box.y + FRAME_INSET, FRAME, box.height - 2 * FRAME_INSET, COLOR_AMBER);
    gfx_rect(box.x + box.width - FRAME, box.y + FRAME_INSET, FRAME, box.height - 2 * FRAME_INSET, COLOR_AMBER);
    gfx_rect(box.x + 1, box.y + 1, FRAME, FRAME, COLOR_AMBER);
    gfx_rect(box.x + box.width - 1 - FRAME, box.y + 1, FRAME, FRAME, COLOR_AMBER);
    gfx_rect(box.x + 1, box.y + box.height - 1 - FRAME, FRAME, FRAME, COLOR_AMBER);
    gfx_rect(box.x + box.width - 1 - FRAME, box.y + box.height - 1 - FRAME, FRAME, FRAME, COLOR_AMBER);
}

static void draw_tile(int index, bool selected)
{
    const menu_item_t *item = &MENU_ITEMS[index];
    tile_box_t box = tile_box(index);
    float center_x = box.x + box.width / 2;
    gfx_round_rect(box.x, box.y, box.width, box.height, 4, COLOR_PANEL_EDGE);
    gfx_round_rect(box.x + 1, box.y + 1, box.width - 2, box.height - 2, 3, COLOR_PANEL);

    // Label in the top row, so it shares a redraw band with the frame's top edge.
    gfx_text(item->label, box.x + 10, box.y + 3,
             TEXT_STYLE(font_title, selected ? COLOR_AMBER : COLOR_CREAM, .baseline = BASELINE_TOP,
                        .letter_spacing = 0.6f));

    draw_item_icon(item->screen, center_x, box.y + ICON_CENTER, COLOR_LABEL);
    draw_status_line(item->screen, box, center_x);

    if (selected) draw_selection_frame(box);
}

// ---- screen ----

void screen_menu_draw(void)
{
    static const char *const crumbs[] = { "MENU" };
    static const soft_key_t select_and_open = { .turn = "SELECT", .press = "OPEN" };
    static const soft_key_t go_home = { .press = "HOME" };
    static const soft_key_t *const soft_keys[4] = { &select_and_open, NULL, NULL, &go_home };

    kit_draw_header(crumbs, 1);
    if (pb.cursor.menu >= MENU_ITEM_COUNT) pb.cursor.menu = MENU_ITEM_COUNT - 1;
    for (int index = 0; index < MENU_ITEM_COUNT; index++) draw_tile(index, index == pb.cursor.menu);
    kit_draw_soft_keys(soft_keys);
}

void screen_menu_input(const pb_event_t *event)
{
    if (event->knob == 0 && event->type == PB_EVENT_TURN) {
        int moved = pb.cursor.menu + event->dir;
        if (moved < 0) moved = 0;
        if (moved > MENU_ITEM_COUNT - 1) moved = MENU_ITEM_COUNT - 1;
        pb.cursor.menu = moved;
    } else if (event->knob == 0 && event->type == PB_EVENT_PRESS) {
        const menu_item_t *item = &MENU_ITEMS[pb.cursor.menu];
        // Tuner and Global EQ remember where they were opened from.
        if (item->screen == SCREEN_TUNER)   pb_open_tuner();
        else if (item->screen == SCREEN_EQ) pb_open_eq();
        else pb_go(item->screen);
    } else if (event->knob == 3 && event->type == PB_EVENT_PRESS) {
        pb_go_home();
    }
}
