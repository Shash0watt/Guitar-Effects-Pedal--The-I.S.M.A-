// Looper: four selectable loop slots, what the active slot is doing, how far
// through the recording or loop it is, and the loop's volume. The looper itself
// is api/looper; this screen only shows pb.looper and asks for menu actions
// (ui.c carries them out).
//
// Controls:
//   Footswitch 1: previous loop slot (back)
//   Footswitch 2: start recording / stop recording (or layer while playing)
//   Footswitch 3: turn loop on / off (while recording: end and play)
//   Footswitch 4: next loop slot
//
//   Knob 1 press: back to home
//   Knob 2 press: clear current loop (press again within 3 s to confirm)
//   Knob 3 press: clear all loops (press again within 3 s to confirm)
//   Knob 4 turn:  loop volume
//   Knob 4 press: back to the menu
//
// All footswitch presses are handled in main_helpers.c (urgent ones in PendSV
// so loop length and layering stay exact during SD card writes).
//
// Redraw budget: while it runs only the end of the bar and the time change.

#include <stdio.h>

#include "screens.h"
#include "../fonts.h"
#include "../gfx.h"
#include "../kit.h"

#define LEFT            16
#define RIGHT           464
#define WIDTH           (RIGHT - LEFT)
#define SLOT_TOP        42
#define SLOT_HEIGHT     26
#define SLOT_GAP        12
#define SLOT_WIDTH      ((WIDTH - (LOOPER_SLOT_COUNT - 1) * SLOT_GAP) / LOOPER_SLOT_COUNT)
#define STATE_Y         94
#define BAR_TOP         116
#define BAR_HEIGHT      28
#define CAPTION_Y       156
#define HINT_Y          186
#define LEGEND_Y        208
#define VOLUME_Y        246
#define VOLUME_BAR_LEFT 136
#define VOLUME_BAR_WIDTH 256

static bool has_loop(void) { return pb.looper.loop_seconds > 0.0f; }
static bool has_any_loop(void) { return pb.looper.occupied_mask != 0U || has_loop(); }
static bool is_running(void)
{
    return pb.looper.state == LOOPER_PLAYING || pb.looper.state == LOOPER_OVERDUBBING;
}

typedef struct {
    const char *name;
    const char *hint;
    rgb_t color;
} state_view_t;

static state_view_t state_view(void)
{
    switch (pb.looper.state) {
    case LOOPER_NO_CARD:
        return (state_view_t){ "NO SD CARD", "INSERT A FAT32 CARD, THEN PRESS FS2", COLOR_MUTED };
    case LOOPER_EMPTY:
        return (state_view_t){ "EMPTY", "PRESS FS2 TO START RECORDING", COLOR_MUTED };
    case LOOPER_STOPPED:
        return (state_view_t){ "STOPPED", "FS3 PLAY LOOP  -  FS2 NEW RECORDING", COLOR_CREAM };
    case LOOPER_RECORDING:
        return (state_view_t){ "RECORDING", "FS2 STOP REC AND PLAY", COLOR_LED_ON };
    case LOOPER_LOADING:
        return (state_view_t){ "LOADING", "FS3 STOP", COLOR_AMBER };
    case LOOPER_PLAYING:
        return (state_view_t){ "PLAYING", "FS3 STOP  -  FS2 LAYER OVERDUB", COLOR_GREEN };
    case LOOPER_OVERDUBBING:
        return (state_view_t){ "LAYERING", "FS2 END LAYER  -  FS3 STOP", COLOR_AMBER };
    case LOOPER_STOPPING:
        return (state_view_t){ "STOPPING", "", COLOR_MUTED };
    }
    return (state_view_t){ "", "", COLOR_MUTED };
}

static void draw_slots(void)
{
    for (int slot = 0; slot < (int)LOOPER_SLOT_COUNT; slot++) {
        const float x = (float)(LEFT + slot * (SLOT_WIDTH + SLOT_GAP));
        const float cy = SLOT_TOP + SLOT_HEIGHT / 2.0f;
        const bool selected = (slot == pb.looper.slot);
        const bool occupied = (pb.looper.occupied_mask & (1U << slot)) != 0U;
        const looper_state_t s = pb.looper.slot_states[slot];

        rgb_t border = selected ? COLOR_AMBER : COLOR_PANEL_EDGE;
        rgb_t fill = selected ? COLOR_PANEL : COLOR_BOARD;
        rgb_t dot = occupied ? COLOR_LABEL : COLOR_DIM;
        rgb_t text_color = selected ? COLOR_CREAM : (occupied ? COLOR_LABEL : COLOR_MUTED);
        const char *badge = NULL;
        rgb_t badge_color = COLOR_MUTED;

        if (s == LOOPER_RECORDING) {
            dot = COLOR_LED_ON;
            if (!selected) { border = COLOR_LED_ON; }
            badge = "REC";
            badge_color = COLOR_LED_ON;
        } else if (s == LOOPER_OVERDUBBING) {
            dot = COLOR_AMBER;
            if (!selected) { border = COLOR_AMBER_DIM; }
            badge = "OVD";
            badge_color = COLOR_AMBER;
        } else if (s == LOOPER_PLAYING || s == LOOPER_LOADING) {
            dot = COLOR_GREEN;
            if (!selected) { border = COLOR_GREEN; text_color = COLOR_CREAM; }
            badge = "ON";
            badge_color = COLOR_GREEN;
        }

        gfx_round_rect(x, SLOT_TOP, SLOT_WIDTH, SLOT_HEIGHT, 4, border);
        gfx_round_rect(x + 1, SLOT_TOP + 1, SLOT_WIDTH - 2, SLOT_HEIGHT - 2, 3, fill);
        gfx_circle(x + 12, cy, 3.5f, dot);

        char label[12];
        snprintf(label, sizeof label, "LOOP %d", slot + 1);
        gfx_text(label, x + 22, cy,
                 TEXT_STYLE(font_small, text_color, .baseline = BASELINE_MIDDLE, .letter_spacing = 0.5f));
        if (badge != NULL) {
            gfx_text(badge, x + SLOT_WIDTH - 7, cy,
                     TEXT_STYLE(font_small, badge_color, .align = ALIGN_RIGHT,
                                .baseline = BASELINE_MIDDLE, .letter_spacing = 0.5f));
        }
    }
}

// "4.2 s" while recording, "4.2 / 12.0 s" while playing, "12.0 s" when stopped.
static void time_text(char *out, size_t size)
{
    char position[12], length[12];
    format_fixed(position, sizeof position, pb.looper.position_seconds, 1, false);
    format_fixed(length, sizeof length, pb.looper.loop_seconds, 1, false);
    if (pb.looper.state == LOOPER_RECORDING) { snprintf(out, size, "%s s", position); }
    else if (is_running())                   { snprintf(out, size, "%s / %s s", position, length); }
    else if (has_loop())                     { snprintf(out, size, "%s s", length); }
    else                                     { out[0] = '\0'; }
}

static void draw_state(const state_view_t *view)
{
    const bool lamp_on = is_running() || pb.looper.state == LOOPER_RECORDING;
    gfx_circle(LEFT + 10, STATE_Y, 11, COLOR_LED_BEZEL);
    gfx_circle(LEFT + 10, STATE_Y, 8, lamp_on ? view->color : COLOR_SEGMENT_OFF);
    gfx_text(view->name, LEFT + 32, STATE_Y, TEXT_STYLE(font_big, view->color, .baseline = BASELINE_MIDDLE, .letter_spacing = 1));

    char text[28];
    time_text(text, sizeof text);
    gfx_text(text, RIGHT, STATE_Y, TEXT_STYLE(font_big, COLOR_CREAM, .align = ALIGN_RIGHT, .baseline = BASELINE_MIDDLE));
}

// Recording: how much of the longest loop is used. Otherwise: the place in the loop.
static float bar_fraction(void)
{
    float whole = pb.looper.state == LOOPER_RECORDING ? (float)LOOPER_MAX_SECONDS : pb.looper.loop_seconds;
    if (whole <= 0.0f) { return 0.0f; }
    float fraction = pb.looper.position_seconds / whole;
    return fraction < 0.0f ? 0.0f : fraction > 1.0f ? 1.0f : fraction;
}

static void draw_bar(float left, float top, float width, float height, float fraction, rgb_t color)
{
    gfx_rect(left, top, width, height, COLOR_SEGMENT_OFF);
    const float filled = (float)(int)(width * fraction + 0.5f);     // whole pixels: no redraw until it moves one
    if (filled > 0.0f) { gfx_rect(left, top, filled, height, color); }
}

static void draw_progress(const state_view_t *view)
{
    draw_bar(LEFT, BAR_TOP, WIDTH, BAR_HEIGHT, bar_fraction(), view->color);
    if (pb.looper.state != LOOPER_RECORDING) { return; }
    char longest[16];
    snprintf(longest, sizeof longest, "%u s MAX", (unsigned)LOOPER_MAX_SECONDS);
    gfx_text(longest, RIGHT, CAPTION_Y, TEXT_STYLE(font_small, COLOR_MUTED, .align = ALIGN_RIGHT, .baseline = BASELINE_MIDDLE));
}

static void draw_hint(const state_view_t *view)
{
    const bool clear_armed = pb_looper_erase_is_armed();
    const bool clear_all_armed = pb_looper_erase_all_is_armed();
    const char *text = view->hint;
    rgb_t color = COLOR_LABEL;
    if (clear_all_armed) {
        text = "PRESS KNOB 3 AGAIN TO CLEAR ALL LOOPS";
        color = COLOR_LED_ON;
    } else if (clear_armed) {
        text = "PRESS KNOB 2 AGAIN TO CLEAR THIS LOOP";
        color = COLOR_LED_ON;
    }
    gfx_text(text, GFX_WIDTH / 2, HINT_Y,
             TEXT_STYLE(font_mid, color, .align = ALIGN_CENTER,
                        .baseline = BASELINE_MIDDLE, .letter_spacing = 1));
    gfx_text("FS1 PREV   FS2 REC/STOP   FS3 PLAY   FS4 NEXT", GFX_WIDTH / 2, LEGEND_Y,
             TEXT_STYLE(font_small, COLOR_MUTED, .align = ALIGN_CENTER,
                        .baseline = BASELINE_MIDDLE, .letter_spacing = 1));
}

static void draw_volume(void)
{
    const bool turning = kit_recently_turned(3, 1500);
    char text[8];
    snprintf(text, sizeof text, "%d %%", pb.looper.volume_percent);
    gfx_text("LOOP VOLUME", LEFT, VOLUME_Y, TEXT_STYLE(font_mid, turning ? COLOR_AMBER : COLOR_LABEL,
                                                       .baseline = BASELINE_MIDDLE, .letter_spacing = 1));
    draw_bar(VOLUME_BAR_LEFT, VOLUME_Y - 5, VOLUME_BAR_WIDTH, 10, (float)pb.looper.volume_percent / 100.0f,
             turning ? COLOR_AMBER : COLOR_LABEL);
    gfx_text(text, RIGHT, VOLUME_Y, TEXT_STYLE(font_title, COLOR_CREAM, .align = ALIGN_RIGHT, .baseline = BASELINE_MIDDLE));
}

void screen_looper_draw(void)
{
    static const char *const crumbs[] = { "MENU", "LOOPER" };
    const state_view_t view = state_view();

    kit_draw_header(crumbs, 2);
    draw_slots();
    draw_state(&view);
    draw_progress(&view);
    draw_hint(&view);
    draw_volume();

    const soft_key_t home_key = { .press = "HOME" };
    const soft_key_t clear_key = { .press = pb_looper_erase_is_armed() ? "CONFIRM" : "CLEAR",
                                   .highlight = pb_looper_erase_is_armed() };
    const soft_key_t clear_all_key = { .press = pb_looper_erase_all_is_armed() ? "CONFIRM" : "CLEAR ALL",
                                       .highlight = pb_looper_erase_all_is_armed() };
    const soft_key_t volume_key = { .turn = "VOLUME", .press = "BACK", .highlight = kit_recently_turned(3, 1500) };
    const soft_key_t *const keys[4] = {
        &home_key,
        has_loop() ? &clear_key : NULL,
        has_any_loop() ? &clear_all_key : NULL,
        &volume_key,
    };
    kit_draw_soft_keys(keys);
}

void screen_looper_input(const pb_event_t *event)
{
    if (event->type == PB_EVENT_TURN && event->knob == 3) { pb_change_looper_volume(event->dir); }
    if (event->type != PB_EVENT_PRESS) { return; }
    switch (event->knob) {
    case 0: pb_go_home(); break;
    case 1: pb_looper_erase(); break;
    case 2: pb_looper_erase_all(); break;
    case 3: pb_go(SCREEN_MENU); break;
    default: break;
    }
}
