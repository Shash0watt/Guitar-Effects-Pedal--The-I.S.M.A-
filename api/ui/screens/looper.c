// Looper: what it is doing, how far through the recording or the loop it is,
// and the loop's volume. The looper itself is api/looper; this screen only
// shows pb.looper and asks for actions (ui.c carries them out).
//
// Controls:
//   Knob 1 press: record; with a loop, start or end a layer
//   Knob 2 press: play or stop; while recording, end it and play
//   Knob 3 press: erase the loop (press again within 3 s to confirm)
//   Knob 4 turn:  loop volume
//   Knob 4 press: back to the menu
//
//   Footswitch 2: the same as knob 1
//   Footswitch 3: the same as knob 2
//   Footswitches 1 and 4: pedals 1 and 4, as on every screen
//
// The presses that set the loop's length or start a layer are handled in the
// input interrupt while the looper runs (main_helpers.c), so they are on time.
// The rest come here.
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
#define STATE_Y         68
#define BAR_TOP         100
#define BAR_HEIGHT      28
#define CAPTION_Y       142
#define HINT_Y          178
#define VOLUME_Y        224
#define VOLUME_BAR_LEFT 136
#define VOLUME_BAR_WIDTH 256

static bool has_loop(void) { return pb.looper.loop_seconds > 0.0f; }
static bool is_running(void)
{
    return pb.looper.state == LOOPER_PLAYING || pb.looper.state == LOOPER_OVERDUBBING;
}

typedef struct {
    const char *name;
    const char *hint;
    const char *record_key;     // what knob 1 and knob 2 do now; NULL = nothing
    const char *play_key;
    rgb_t color;
} state_view_t;

static state_view_t state_view(void)
{
    switch (pb.looper.state) {
    case LOOPER_NO_CARD:
        return (state_view_t){ "NO SD CARD", "INSERT A FAT32 CARD, THEN PRESS KNOB 1", "TRY AGAIN", NULL, COLOR_MUTED };
    case LOOPER_EMPTY:
        return (state_view_t){ "EMPTY", "PRESS KNOB 1 TO RECORD A LOOP", "RECORD", NULL, COLOR_MUTED };
    case LOOPER_STOPPED:
        return (state_view_t){ "STOPPED", "KNOB 1 PLAYS AND ADDS A LAYER", "LAYER", "PLAY", COLOR_CREAM };
    case LOOPER_RECORDING:
        return (state_view_t){ "RECORDING", "KNOB 1 ENDS IT, KNOB 2 ENDS IT AND PLAYS", "END", "END + PLAY", COLOR_LED_ON };
    case LOOPER_LOADING:
        return (state_view_t){ "LOADING", "", NULL, "STOP", COLOR_AMBER };
    case LOOPER_PLAYING:
        return (state_view_t){ "PLAYING", "KNOB 1 ADDS A LAYER", "LAYER", "STOP", COLOR_GREEN };
    case LOOPER_OVERDUBBING:
        return (state_view_t){ "LAYERING", "KNOB 1 ENDS THE LAYER", "END LAYER", "STOP", COLOR_AMBER };
    case LOOPER_STOPPING:
        return (state_view_t){ "STOPPING", "", NULL, NULL, COLOR_MUTED };
    }
    return (state_view_t){ "", "", NULL, NULL, COLOR_MUTED };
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
    const bool armed = pb_looper_erase_is_armed();
    gfx_text(armed ? "PRESS KNOB 3 AGAIN TO ERASE THE LOOP" : view->hint, GFX_WIDTH / 2, HINT_Y,
             TEXT_STYLE(font_mid, armed ? COLOR_LED_ON : COLOR_LABEL, .align = ALIGN_CENTER,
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
    draw_state(&view);
    draw_progress(&view);
    draw_hint(&view);
    draw_volume();

    const soft_key_t record_key = { .press = view.record_key };
    const soft_key_t play_key = { .press = view.play_key };
    const soft_key_t erase_key = { .press = pb_looper_erase_is_armed() ? "CONFIRM" : "ERASE",
                                   .highlight = pb_looper_erase_is_armed() };
    const soft_key_t volume_key = { .turn = "VOLUME", .press = "BACK", .highlight = kit_recently_turned(3, 1500) };
    const soft_key_t *const keys[4] = {
        view.record_key ? &record_key : NULL, view.play_key ? &play_key : NULL,
        has_loop() ? &erase_key : NULL, &volume_key,
    };
    kit_draw_soft_keys(keys);
}

void screen_looper_input(const pb_event_t *event)
{
    if (event->type == PB_EVENT_TURN && event->knob == 3) { pb_change_looper_volume(event->dir); }
    if (event->type != PB_EVENT_PRESS) { return; }
    switch (event->knob) {
    case 0: pb_looper_do(LOOPER_ACTION_RECORD_OR_LAYER); break;
    case 1: pb_looper_do(LOOPER_ACTION_TOGGLE_PLAY); break;
    case 2: pb_looper_erase(); break;
    case 3: pb_go(SCREEN_MENU); break;
    default: break;
    }
}
