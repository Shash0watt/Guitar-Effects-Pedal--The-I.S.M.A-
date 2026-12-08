// Tuner: the note big in the middle, a row of cents segments under it, the
// six strings along the bottom. Opened from the menu.
// Port of the prototype's screens/tuner.js.
//
// Controls:
//   Knob 1 turn: reference pitch (A = 430-450 Hz)
//   Knob 4 press: exit the tuner
//   Any footswitch: exit the tuner
//
// Redraw budget: every 50 ms only small things change (two meter segments,
// the Hz and cents numbers, sometimes a flat/sharp arrow). The big note letter
// and the string guide only change when the player moves to another string.
#include "screens.h"
#include "../fonts.h"
#include "../gfx.h"
#include "../kit.h"

#include <math.h>
#include <stdbool.h>
#include <stdio.h>

#define SEGMENTS_PER_SIDE   10      // 10 flat + centre + 10 sharp = 21 segments
#define SEGMENT_WIDTH       16
#define SEGMENT_GAP         3
#define SEGMENT_PITCH       (SEGMENT_WIDTH + SEGMENT_GAP)
#define METER_LEFT          (240 - SEGMENT_WIDTH / 2 - SEGMENTS_PER_SIDE * SEGMENT_PITCH)
#define IN_TUNE_CENTS       1.5f    // centre segment lights green within this
#define CLOSE_CENTS         10.0f   // amber up to here, red beyond
#define NOTE_X              240     // centre of the big note letter
#define NOTE_Y              96

// Stands for "no segment lit" (no signal): never equal to a real segment.
#define NO_SEGMENT          (SEGMENTS_PER_SIDE + 1)

// Non-linear scale: finer (~2-3 cent) steps close to 0 cents for precise
// fine-tuning, wider steps out toward +-50 cents.
static const float SEGMENT_EDGES[SEGMENTS_PER_SIDE] = {
    3.5f, 6.0f, 9.0f, 12.5f, 16.5f, 21.5f, 27.5f, 34.5f, 42.0f, 50.0f
};

// Which segment the reading falls on: 0 = centre, -10..-1 flat, 1..10 sharp.
static int segment_for_cents(float cents)
{
    float distance = fabsf(cents);
    if (distance <= IN_TUNE_CENTS) return 0;
    int steps = SEGMENTS_PER_SIDE;
    for (int i = 0; i < SEGMENTS_PER_SIDE; i++) {
        if (distance <= SEGMENT_EDGES[i]) { steps = i + 1; break; }
    }
    return cents > 0 ? steps : -steps;
}

static bool is_in_tune(float cents)
{
    return fabsf(cents) <= IN_TUNE_CENTS;
}

static rgb_t reading_color(float cents)
{
    if (is_in_tune(cents)) return COLOR_GREEN;
    return fabsf(cents) <= CLOSE_CENTS ? COLOR_AMBER : COLOR_LED_ON;
}

static bool reference_recently_turned(void)
{
    return kit_recently_turned(0, 1500) || kit_recently_turned(3, 1500);
}

static void draw_reference(void)
{
    char text[16];
    snprintf(text, sizeof text, "A = %d Hz", pb.tuner.reference);
    rgb_t color = reference_recently_turned() ? COLOR_AMBER : COLOR_LABEL;
    gfx_text(text, 16, 47, TEXT_STYLE(font_mid, color, .baseline = BASELINE_MIDDLE, .letter_spacing = 1));
}

static void draw_muted_badge(void)
{
    if ((int)pb.settings[SETTING_TUNER_MUTE] != TUNER_MUTE_ON) return;
    text_style_t label = TEXT_STYLE(font_small, COLOR_LED_ON, .align = ALIGN_RIGHT,
                                    .baseline = BASELINE_MIDDLE, .letter_spacing = 1);
    float width = gfx_measure("OUTPUT MUTED", label.font, label.letter_spacing);
    gfx_circle(464 - width - 10, 47, 4, COLOR_LED_ON);
    gfx_text("OUTPUT MUTED", 464, 47, label);
}

// The note letter with its octave small beside it, or a prompt when there's no signal.
// The octave goes right of the measured note, so a sharp ("A#", 79 px wide, the
// widest) pushes it out too; it still ends left of the sharp arrow (tip at x 298).
static void draw_note(void)
{
    if (!pb.tuner.signal) {
        gfx_text("PLAY A STRING", NOTE_X, NOTE_Y, TEXT_STYLE(font_mid, COLOR_MUTED, .align = ALIGN_CENTER,
                                                              .baseline = BASELINE_MIDDLE, .letter_spacing = 1));
        return;
    }
    text_style_t note_style = TEXT_STYLE(font_huge, COLOR_CREAM, .align = ALIGN_CENTER, .baseline = BASELINE_MIDDLE);
    gfx_text(pb.tuner.note, NOTE_X, NOTE_Y, note_style);
    float octave_x = NOTE_X + gfx_measure(pb.tuner.note, note_style.font, note_style.letter_spacing) / 2 + 4;
    char octave[8];
    snprintf(octave, sizeof octave, "%d", pb.tuner.octave);
    // Raised beside the letter, clear of the FLAT/SHARP captions underneath.
    gfx_text(octave, octave_x, NOTE_Y - 16, TEXT_STYLE(font_title, COLOR_LABEL, .baseline = BASELINE_MIDDLE));
}

// Arrows either side of the note, pointing towards it: the left one lights
// when flat (tune up), the right one when sharp (tune down), both green in tune.
static void draw_flat_sharp_markers(void)
{
    bool signal = pb.tuner.signal;
    float cents = pb.tuner.cents;
    bool in_tune = signal && is_in_tune(cents);
    rgb_t lit = signal ? reading_color(cents) : COLOR_SEGMENT_OFF;
    rgb_t flat_color = in_tune ? COLOR_GREEN : signal && cents < 0 ? lit : COLOR_SEGMENT_OFF;
    rgb_t sharp_color = in_tune ? COLOR_GREEN : signal && cents > 0 ? lit : COLOR_SEGMENT_OFF;

    const float flat_arrow[3][2] = { { 160, NOTE_Y - 14 }, { 182, NOTE_Y }, { 160, NOTE_Y + 14 } };
    const float sharp_arrow[3][2] = { { 320, NOTE_Y - 14 }, { 298, NOTE_Y }, { 320, NOTE_Y + 14 } };
    gfx_polygon(flat_arrow, 3, flat_color);
    gfx_polygon(sharp_arrow, 3, sharp_color);

    text_style_t caption = TEXT_STYLE(font_small, COLOR_MUTED, .align = ALIGN_CENTER,
                                      .baseline = BASELINE_MIDDLE, .letter_spacing = 1);
    gfx_text("FLAT", 170, NOTE_Y + 28, caption);
    gfx_text("SHARP", 310, NOTE_Y + 28, caption);
}

// 21 segments from -50 to +50 cents; only the one under the reading is lit.
static void draw_cents_meter(void)
{
    int lit_segment = pb.tuner.signal ? segment_for_cents(pb.tuner.cents) : NO_SEGMENT;
    rgb_t lit_color = pb.tuner.signal ? reading_color(pb.tuner.cents) : COLOR_SEGMENT_OFF;
    rgb_t centre_off = kit_shade(COLOR_GREEN, 0.3f);
    for (int segment = -SEGMENTS_PER_SIDE; segment <= SEGMENTS_PER_SIDE; segment++) {
        float x = METER_LEFT + (segment + SEGMENTS_PER_SIDE) * SEGMENT_PITCH;
        bool is_centre = segment == 0;
        rgb_t color = segment == lit_segment ? lit_color : is_centre ? centre_off : COLOR_SEGMENT_OFF;
        // The centre segment is taller so "in tune" reads at a glance.
        if (is_centre) gfx_rect(x, 140, SEGMENT_WIDTH, 40, color);
        else gfx_rect(x, 146, SEGMENT_WIDTH, 28, color);
    }
    text_style_t scale = TEXT_STYLE(font_small, COLOR_MUTED, .align = ALIGN_CENTER, .baseline = BASELINE_MIDDLE);
    gfx_text("-50", METER_LEFT + SEGMENT_WIDTH / 2, 189, scale);
    gfx_text("0", 240, 189, scale);
    gfx_text("+50", METER_LEFT + 2 * SEGMENTS_PER_SIDE * SEGMENT_PITCH + SEGMENT_WIDTH / 2, 189, scale);
}

// "110.23 Hz   +12.4 CENTS": numbers and units drawn apart so only the numbers redraw.
static void draw_readout(void)
{
    rgb_t number_color = pb.tuner.signal ? COLOR_CREAM : COLOR_DIM;
    text_style_t number = TEXT_STYLE(font_mid, number_color, .align = ALIGN_RIGHT, .baseline = BASELINE_MIDDLE);
    text_style_t unit = TEXT_STYLE(font_small, COLOR_MUTED, .baseline = BASELINE_MIDDLE, .letter_spacing = 1);
    char hz[16] = "---";
    char cents[16] = "--";
    if (pb.tuner.signal) {
        format_fixed(hz, sizeof hz, pb.tuner.hz, 2, false);
        format_fixed(cents, sizeof cents, pb.tuner.cents, 1, true);
    }
    gfx_text(hz, 214, 212, number);
    gfx_text("Hz", 218, 212, unit);
    gfx_text(cents, 292, 212, number);
    gfx_text("CENTS", 296, 212, unit);
}

// The six open strings, low E to high E. The one being tuned gets amber text
// and an amber bar (small changes, rather than re-framing the whole box).
static void draw_string_guide(void)
{
    const float box_width = 58, gap = 8, top = 228, height = 30;
    const float left = 240 - (GUITAR_STRING_COUNT * box_width + (GUITAR_STRING_COUNT - 1) * gap) / 2;
    for (int i = 0; i < GUITAR_STRING_COUNT; i++) {
        const guitar_string_t *guitar_string = &GUITAR_STRINGS[i];
        float x = left + i * (box_width + gap);
        bool current = i == pb.tuner.string;
        gfx_round_rect(x, top, box_width, height, 5, COLOR_PANEL_EDGE);
        gfx_round_rect(x + 2, top + 2, box_width - 4, height - 4, 4, COLOR_PANEL);
        char name[8];
        snprintf(name, sizeof name, "%s%d", guitar_string->note, guitar_string->octave);
        gfx_text(name, x + box_width / 2, top + 14,
                 TEXT_STYLE(font_mid, current ? COLOR_AMBER : COLOR_LABEL, .align = ALIGN_CENTER,
                            .baseline = BASELINE_MIDDLE, .letter_spacing = 1));
        if (current) gfx_rect(x + 12, top + height - 6, box_width - 24, 3, COLOR_AMBER);
    }
}

void screen_tuner_draw(void)
{
    static const char *const crumbs[] = { "TUNER" };
    kit_draw_header(crumbs, 1);
    draw_reference();
    draw_muted_badge();
    draw_note();
    draw_flat_sharp_markers();
    draw_cents_meter();
    draw_readout();
    draw_string_guide();
    gfx_text("TAP A FOOTSWITCH TO EXIT", 240, 272,
             TEXT_STYLE(font_small, COLOR_MUTED, .align = ALIGN_CENTER, .baseline = BASELINE_MIDDLE, .letter_spacing = 1));

    char reference[16];
    snprintf(reference, sizeof reference, "A = %d", pb.tuner.reference);
    const soft_key_t reference_key = { .turn = reference, .highlight = reference_recently_turned() };
    const soft_key_t exit_key = { .turn = reference, .press = "EXIT", .highlight = kit_recently_turned(3, 1500) };
    const soft_key_t *const keys[4] = { &reference_key, NULL, NULL, &exit_key };
    kit_draw_soft_keys(keys);
}

void screen_tuner_input(const pb_event_t *event)
{
    if (event->type == PB_EVENT_TURN && (event->knob == 0 || event->knob == 3)) pb_change_reference(event->dir);
    if (event->type == PB_EVENT_PRESS && event->knob == 3) pb_leave_tuner();
}
