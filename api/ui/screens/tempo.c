// Tempo: BPM big on the left with four beat lamps and the tap hint, the note
// value under it; on the right, the pedals that follow the tempo and the
// time or rate they end up with. Port of the prototype's screens/tempo.js.
//
// Controls:
//   Knob 1 turn: BPM (40-240)
//   Knob 2 turn: note value (1/4, 1/8., 1/8, 1/8T)
//   Knob 4 press: back to the menu
//   BUTTON1: tap tempo
//
// Redraw budget: the BPM is drawn one digit per fixed cell, so turning the
// knob by one only redraws the digit that changed. In the background only
// the beat lamps (two small circles per beat) and the tap lamp change.
#include "screens.h"
#include "../fonts.h"
#include "../gfx.h"
#include "../kit.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define LEFT_CENTRE     124     // centre of the left column
#define DIGIT_CELL      36      // width of one BPM digit cell
#define BPM_Y           100
#define TAP_FLASH_MS    250
#define LIST_LEFT       252
#define LIST_RIGHT      464
#define ROW_TOP         60
#define ROW_HEIGHT      34
#define MAX_ROWS        6

// How many beats each note value in SUBDIVISIONS lasts ("1/4", "1/8.", "1/8", "1/8T").
static const float SUBDIVISION_BEATS[SUBDIVISION_COUNT] = { 1.0f, 0.75f, 0.5f, 1.0f / 3.0f };

static float beat_ms(void)
{
    return 60000.0f / pb.tempo.bpm;
}

static bool knob_recently_turned(int knob)
{
    return kit_recently_turned(knob, 1500);
}

// 0..3: which beat of the bar of four is playing now. Whole-number maths on
// the elapsed time (64-bit so ms x BPM can't overflow), floored the same way
// as the prototype even if the beat origin is a little in the future.
static int current_beat(void)
{
    int64_t elapsed_ms = (int32_t)(kit_now() - pb.tempo.beat_origin);
    int64_t scaled = elapsed_ms * pb.tempo.bpm;
    int64_t beats = scaled >= 0 ? scaled / 60000 : -((-scaled + 59999) / 60000);
    return (int)(((beats % 4) + 4) % 4);
}

static void draw_bpm(void)
{
    char digits[8];
    int digit_count = snprintf(digits, sizeof digits, "%d", pb.tempo.bpm);
    float start = LEFT_CENTRE - (digit_count * DIGIT_CELL) / 2.0f;
    text_style_t digit_style = TEXT_STYLE(font_huge, COLOR_CREAM, .align = ALIGN_CENTER, .baseline = BASELINE_MIDDLE);
    for (int i = 0; i < digit_count; i++) {
        char digit[2] = { digits[i], '\0' };
        gfx_text(digit, start + i * DIGIT_CELL + DIGIT_CELL / 2.0f, BPM_Y, digit_style);
    }
    gfx_text("BPM", LEFT_CENTRE, 152,
             TEXT_STYLE(font_mid, knob_recently_turned(0) ? COLOR_AMBER : COLOR_LABEL, .align = ALIGN_CENTER,
                        .baseline = BASELINE_MIDDLE, .letter_spacing = 2));
}

// Four lamps for the bar; beat 1 lights red, the others amber.
static void draw_beat_lamps(void)
{
    int beat = current_beat();
    for (int i = 0; i < 4; i++) {
        float x = LEFT_CENTRE + (i - 1.5f) * 36;
        bool lit = i == beat;
        rgb_t lamp_color = lit ? (i == 0 ? COLOR_LED_ON : COLOR_AMBER) : COLOR_SEGMENT_OFF;
        gfx_circle(x, 184, 11, COLOR_LED_BEZEL);
        gfx_circle(x, 184, 8, lamp_color);
    }
}

static void draw_tap_hint(void)
{
    // Unsigned subtraction: a tap "in the future" wraps to a huge number and doesn't flash.
    bool flashing = kit_now() - pb.tempo.last_tap < TAP_FLASH_MS;
    text_style_t label = TEXT_STYLE(font_small, COLOR_LABEL, .baseline = BASELINE_MIDDLE, .letter_spacing = 1.5f);
    float width = gfx_measure("TAP BUTTON1", label.font, label.letter_spacing);
    float left = LEFT_CENTRE - (width + 14) / 2;
    gfx_circle(left + 4, 218, 4, flashing ? COLOR_AMBER : COLOR_SEGMENT_OFF);
    gfx_text("TAP BUTTON1", left + 14, 218, label);
}

// "NOTE 1/8. = 375 ms": the note value and how long it lasts at this tempo.
static void draw_subdivision(void)
{
    int subdivision = pb.tempo.subdivision;
    int note_ms = (int)(beat_ms() * SUBDIVISION_BEATS[subdivision] + 0.5f);
    char duration[16];
    snprintf(duration, sizeof duration, "= %d ms", note_ms);
    gfx_text("NOTE", 24, 254, TEXT_STYLE(font_small, COLOR_MUTED, .baseline = BASELINE_MIDDLE, .letter_spacing = 1.5f));
    gfx_text(SUBDIVISIONS[subdivision], 70, 254,
             TEXT_STYLE(font_title, knob_recently_turned(1) ? COLOR_AMBER : COLOR_CREAM, .baseline = BASELINE_MIDDLE));
    gfx_text(duration, 228, 254, TEXT_STYLE(font_mid, COLOR_LABEL, .align = ALIGN_RIGHT, .baseline = BASELINE_MIDDLE));
}

// The board indexes of the pedals whose first parameter follows the tempo.
static int find_synced_pedals(int indexes[PB_MAX_PEDALS])
{
    int count = 0;
    for (int i = 0; i < pb.board_count; i++)
        if (pb_value_is_synced(&pb.board[i], 0)) indexes[count++] = i;
    return count;
}

// The chosen option of the pedal's SYNC parameter ("1/8."), or "" if it has none.
static const char *sync_option_text(const slot_t *slot)
{
    const fx_info_t *info = &FX_LIBRARY[slot->type];
    for (int i = 0; i < info->param_count; i++) {
        const fx_param_t *param = &info->params[i];
        if (strcmp(param->label, "SYNC") == 0 && param->options) return param->options[(int)slot->values[i]];
    }
    return "";
}

// Shown on the right when nothing follows the tempo: how to make something do so.
static void draw_no_pedals_synced(void)
{
    const float centre = (LIST_LEFT + LIST_RIGHT) / 2.0f;
    gfx_text("NO PEDALS SYNCED", centre, 130,
             TEXT_STYLE(font_mid, COLOR_LABEL, .align = ALIGN_CENTER, .baseline = BASELINE_MIDDLE, .letter_spacing = 1.5f));
    text_style_t hint = TEXT_STYLE(font_small, COLOR_MUTED, .align = ALIGN_CENTER, .baseline = BASELINE_MIDDLE);
    gfx_text("SET SYNC ON A DELAY (PAGE 2)", centre, 158, hint);
    gfx_text("OR A TREMOLO TO FOLLOW THE TEMPO", centre, 176, hint);
}

// One row: colour swatch, "3 DELAY", "SYNC 1/8." and the time or rate it ends up with.
static void draw_synced_row(int board_index, int row)
{
    const slot_t *slot = &pb.board[board_index];
    const fx_info_t *info = &FX_LIBRARY[slot->type];
    float top = ROW_TOP + row * ROW_HEIGHT;
    rgb_t ink = slot->on ? COLOR_CREAM : COLOR_MUTED;
    char text[40];

    gfx_round_rect(LIST_LEFT, top + 5, 8, ROW_HEIGHT - 10, 2, info->color);
    snprintf(text, sizeof text, "%d %s", board_index + 1, info->tile);
    gfx_text(text, LIST_LEFT + 16, top + 11, TEXT_STYLE(font_mid, ink, .baseline = BASELINE_MIDDLE, .letter_spacing = 1));
    snprintf(text, sizeof text, "SYNC %s%s", sync_option_text(slot), slot->on ? "" : "  (OFF)");
    gfx_text(text, LIST_LEFT + 16, top + 26,
             TEXT_STYLE(font_small, COLOR_MUTED, .baseline = BASELINE_MIDDLE, .letter_spacing = 1));
    pb_value_text(slot, 0, text, sizeof text);
    gfx_text(text, LIST_RIGHT - 18, top + 17, TEXT_STYLE(font_title, ink, .align = ALIGN_RIGHT, .baseline = BASELINE_MIDDLE));
    gfx_text(pb_value_unit(slot, 0), LIST_RIGHT - 14, top + 19,
             TEXT_STYLE(font_small, COLOR_MUTED, .baseline = BASELINE_MIDDLE));
}

static void draw_synced_list(void)
{
    gfx_rect(240, 40, 1, 236, COLOR_HAIRLINE);
    gfx_text("FOLLOWING THE TEMPO", LIST_LEFT, 46,
             TEXT_STYLE(font_small, COLOR_MUTED, .baseline = BASELINE_MIDDLE, .letter_spacing = 1.5f));
    gfx_rect(LIST_LEFT, 55, LIST_RIGHT - LIST_LEFT, 1, COLOR_HAIRLINE);

    int synced[PB_MAX_PEDALS];
    int synced_count = find_synced_pedals(synced);
    if (synced_count == 0) {
        draw_no_pedals_synced();
        return;
    }
    // More than fit: the last row becomes "+N MORE" instead of a pedal.
    int shown_count = synced_count > MAX_ROWS ? MAX_ROWS - 1 : synced_count;
    for (int row = 0; row < shown_count; row++) draw_synced_row(synced[row], row);
    if (shown_count < synced_count) {
        char more[16];
        snprintf(more, sizeof more, "+%d MORE", synced_count - shown_count);
        gfx_text(more, LIST_LEFT + 16, ROW_TOP + shown_count * ROW_HEIGHT + 17,
                 TEXT_STYLE(font_small, COLOR_MUTED, .baseline = BASELINE_MIDDLE, .letter_spacing = 1));
    }
}

void screen_tempo_draw(void)
{
    static const char *const crumbs[] = { "MENU", "TEMPO" };
    kit_draw_header(crumbs, 2);
    draw_bpm();
    draw_beat_lamps();
    draw_tap_hint();
    draw_subdivision();
    draw_synced_list();

    const soft_key_t bpm_key = { .turn = "BPM", .highlight = knob_recently_turned(0) };
    const soft_key_t note_key = { .turn = "NOTE", .highlight = knob_recently_turned(1) };
    const soft_key_t back_key = { .press = "BACK" };
    const soft_key_t *const keys[4] = { &bpm_key, &note_key, NULL, &back_key };
    kit_draw_soft_keys(keys);
}

void screen_tempo_input(const pb_event_t *event)
{
    if (event->type == PB_EVENT_TURN && event->knob == 0) pb_change_bpm(event->dir);
    if (event->type == PB_EVENT_TURN && event->knob == 1) pb_change_subdivision(event->dir);
    if (event->type == PB_EVENT_PRESS && event->knob == 3) pb_go(SCREEN_MENU);
}
