// Global 4-band Graphic EQ screen. Opened from the Menu; turning Knob 5 here
// adjusts the Global Noise Filter (hum filter + input sidechain gate).
//
// Controls:
//   Knobs 1-4 turn:  100 Hz, 400 Hz, 1.6 kHz, 4.5 kHz (-12 .. +12 dB)
//   Knob 1 press:    toggle Global EQ on / bypass
//   Knob 2 press:    reset all 4 bands flat (0 dB)
//   Knob 4 press:    back to previous screen
//   Knob 5 turn:     global noise filter level (0 = OFF, 1..10)
#include "screens.h"
#include "../fonts.h"
#include "../gfx.h"
#include "../kit.h"

#include <stdio.h>

#define TRACK_TOP         98.0f
#define TRACK_BOTTOM      214.0f
#define TRACK_HEIGHT      (TRACK_BOTTOM - TRACK_TOP)
#define TRACK_MID         (TRACK_TOP + TRACK_HEIGHT * 0.5f)
#define TURN_HIGHLIGHT_MS 1500U

static const char *const BAND_LABELS[GLOBAL_EQ_BANDS] = {
    "100 Hz", "400 Hz", "1.6 kHz", "4.5 kHz"
};

static void draw_status_strip(void)
{
    bool turning_nf = kit_recently_turned(4, TURN_HIGHLIGHT_MS);
    char nf_text[36];
    rgb_t nf_color;

    if (pb.noise_filter <= 0) {
        snprintf(nf_text, sizeof nf_text, "NOISE FILTER: OFF");
        nf_color = turning_nf ? COLOR_AMBER : COLOR_MUTED;
    } else {
        snprintf(nf_text, sizeof nf_text, "NOISE FILTER: %d (%d dB)",
                 pb.noise_filter, (int)pb_noise_filter_threshold_db(pb.noise_filter));
        nf_color = turning_nf ? COLOR_AMBER : COLOR_LABEL;
    }
    gfx_text(nf_text, 16, 51,
             TEXT_STYLE(font_mid, nf_color, .baseline = BASELINE_MIDDLE, .letter_spacing = 0.5f));

    // Mini 10-step level bar beside the text when active.
    const float bar_x = 278.0f;
    const float bar_y = 46.0f;
    for (int step = 1; step <= NOISE_FILTER_MAX; step++) {
        rgb_t seg = (step <= pb.noise_filter)
                  ? (turning_nf ? COLOR_AMBER : COLOR_ENGAGED)
                  : COLOR_SEGMENT_OFF;
        gfx_rect(bar_x + (float)(step - 1) * 9.0f, bar_y, 6.0f, 10.0f, seg);
    }

    if (pb.global_eq.on) {
        gfx_text("EQ ON", 464, 51,
                 TEXT_STYLE(font_mid, COLOR_ENGAGED, .align = ALIGN_RIGHT,
                            .baseline = BASELINE_MIDDLE, .letter_spacing = 1.5f));
    } else {
        gfx_round_rect(384, 39, 80, 24, 4, COLOR_BYPASS_RED);
        gfx_text("BYPASS", 424, 51,
                 TEXT_STYLE(font_small, COLOR_WHITE, .align = ALIGN_CENTER,
                            .baseline = BASELINE_MIDDLE, .letter_spacing = 1.5f));
    }

    gfx_rect(16, 68, 448, 1, COLOR_HAIRLINE);
}

static void draw_grid(void)
{
    const float quarter = TRACK_HEIGHT * 0.25f;
    gfx_rect(36, TRACK_TOP,           428, 1, COLOR_HAIRLINE);
    gfx_rect(36, TRACK_TOP + quarter, 428, 1, COLOR_HAIRLINE);
    gfx_rect(36, TRACK_MID,           428, 1, COLOR_TICK_END);   // 0 dB reference
    gfx_rect(36, TRACK_MID + quarter, 428, 1, COLOR_HAIRLINE);
    gfx_rect(36, TRACK_BOTTOM,        428, 1, COLOR_HAIRLINE);

    text_style_t tick = TEXT_STYLE(font_small, COLOR_MUTED, .align = ALIGN_RIGHT, .baseline = BASELINE_MIDDLE);
    gfx_text("+12", 32, TRACK_TOP,    tick);
    gfx_text("0",   32, TRACK_MID,    tick);
    gfx_text("-12", 32, TRACK_BOTTOM, tick);
}

static void draw_band_fader(int band)
{
    const float cx = KNOB_X[band];
    const float db = pb.global_eq.bands[band];
    const bool on = pb.global_eq.on;
    const bool turning = kit_recently_turned(band, TURN_HIGHLIGHT_MS);

    // Frequency label above the track.
    rgb_t label_color = turning ? COLOR_AMBER : on ? COLOR_CREAM : COLOR_MUTED;
    gfx_text(BAND_LABELS[band], cx, 82,
             TEXT_STYLE(font_mid, label_color, .align = ALIGN_CENTER,
                        .baseline = BASELINE_MIDDLE, .letter_spacing = 0.5f));

    // Recessed vertical fader slot.
    gfx_round_rect(cx - 5.0f, TRACK_TOP, 10.0f, TRACK_HEIGHT, 4.0f, COLOR_PANEL_EDGE);
    gfx_round_rect(cx - 4.0f, TRACK_TOP + 1.0f, 8.0f, TRACK_HEIGHT - 2.0f, 3.0f, COLOR_PANEL);

    // Compute thumb y from dB (-12 bottom .. +12 top).
    float fraction = (db - GLOBAL_EQ_MIN_DB) / (GLOBAL_EQ_MAX_DB - GLOBAL_EQ_MIN_DB);
    if (fraction < 0.0f) fraction = 0.0f;
    if (fraction > 1.0f) fraction = 1.0f;
    const float thumb_y = TRACK_BOTTOM - fraction * TRACK_HEIGHT;

    // Illuminated boost/cut fill between 0 dB and thumb.
    rgb_t fill_color = !on ? COLOR_DIM : turning ? COLOR_AMBER : COLOR_ENGAGED;
    if (thumb_y < TRACK_MID - 0.5f) {
        gfx_rect(cx - 3.0f, thumb_y, 6.0f, TRACK_MID - thumb_y, fill_color);
    } else if (thumb_y > TRACK_MID + 0.5f) {
        gfx_rect(cx - 3.0f, TRACK_MID, 6.0f, thumb_y - TRACK_MID, fill_color);
    }

    // Fader thumb cap.
    rgb_t rim = turning ? COLOR_AMBER : COLOR_DIAL_RIM;
    rgb_t grip = !on ? COLOR_MUTED : turning ? COLOR_AMBER : COLOR_CREAM;
    gfx_round_rect(cx - 14.0f, thumb_y - 6.0f, 28.0f, 12.0f, 3.0f, rim);
    gfx_round_rect(cx - 13.0f, thumb_y - 5.0f, 26.0f, 10.0f, 2.0f, COLOR_DIAL_CAP);
    gfx_rect(cx - 8.0f, thumb_y - 1.0f, 16.0f, 2.0f, grip);

    // Value readout below the track.
    char num[12];
    char full[18];
    format_fixed(num, sizeof num, db, 1, true);
    snprintf(full, sizeof full, "%s dB", num);
    gfx_text(full, cx, 236,
             TEXT_STYLE(font_mid, label_color, .align = ALIGN_CENTER, .baseline = BASELINE_MIDDLE));
}

void screen_eq_draw(void)
{
    static const char *const crumbs[] = { "GLOBAL EQ" };
    kit_draw_header(crumbs, 1);
    draw_status_strip();
    draw_grid();
    for (int band = 0; band < GLOBAL_EQ_BANDS; band++) {
        draw_band_fader(band);
    }

    gfx_text("KNOB 5: TURN TO ADJUST GLOBAL NOISE FILTER", 240, 266,
             TEXT_STYLE(font_small, COLOR_MUTED, .align = ALIGN_CENTER,
                        .baseline = BASELINE_MIDDLE, .letter_spacing = 0.8f));

    const soft_key_t k0 = { .turn = "100 Hz",  .press = pb.global_eq.on ? "BYPASS" : "ENABLE",
                            .highlight = kit_recently_turned(0, TURN_HIGHLIGHT_MS) };
    const soft_key_t k1 = { .turn = "400 Hz",  .press = "FLAT",
                            .highlight = kit_recently_turned(1, TURN_HIGHLIGHT_MS) };
    const soft_key_t k2 = { .turn = "1.6 kHz",
                            .highlight = kit_recently_turned(2, TURN_HIGHLIGHT_MS) };
    const soft_key_t k3 = { .turn = "4.5 kHz", .press = "BACK",
                            .highlight = kit_recently_turned(3, TURN_HIGHLIGHT_MS) };
    const soft_key_t *const keys[4] = { &k0, &k1, &k2, &k3 };
    kit_draw_soft_keys(keys);
}

void screen_eq_input(const pb_event_t *event)
{
    if (event->type == PB_EVENT_TURN) {
        if (event->knob >= 0 && event->knob < GLOBAL_EQ_BANDS) {
            pb_change_global_eq_band(event->knob, event->dir);
        } else if (event->knob == 4) {
            pb_change_noise_filter(event->dir);
        }
    } else if (event->type == PB_EVENT_PRESS) {
        if (event->knob == 0)      { pb_toggle_global_eq(); }
        else if (event->knob == 1) { pb_reset_global_eq(); }
        else if (event->knob == 3) { pb_leave_eq(); }
    }
}
