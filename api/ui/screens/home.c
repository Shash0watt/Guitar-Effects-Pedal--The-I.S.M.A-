// Home: the stage/playing screen. Parameter-locked so bumping knobs while
// playing can't change your sound — use MENU > PEDALBOARD to tweak dials or
// edit the chain.
//
// Layout (480 x 320):
//   header      y 0-32     preset number and name (amber "EDITED" when changed)
//   stage board y 32-284   full-size stompbox chain with IN/OUT level ladders,
//                          bypass jumpers, animated signal pulse, and FS1-FS4 badges
//   soft keys   y 284-320  1x4 quadrant footer (top-left press = MENU)
//
// Controls:
//   Knobs 0-3 turn: locked (ignored while playing)
//   Knob 0 (top-left) press: open the menu
//   Footswitches 1-4 tap: toggle pedals 1-4 (or FS1 = next preset, see Settings)

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "screens.h"
#include "../fonts.h"
#include "../gfx.h"
#include "../kit.h"
#include "../../pedalboard/pedalboard.h"

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize ("O2")
#endif

#define STAGE_TOP         32.0f
#define STAGE_BOTTOM      284.0f
#define STAGE_LEFT        12.0f
#define STAGE_RIGHT       468.0f
#define STAGE_IN_WIDTH    44.0f
#define STAGE_OUT_WIDTH   64.0f
#define STAGE_MIN_GAP     14.0f
#define STAGE_MAX_TILE    96.0f

#define BOX_TOP           58.0f
#define BOX_HEIGHT        160.0f
#define TILE_TOP          62.0f
#define TILE_HEIGHT       152.0f
#define CABLE_Y           90.0f
#define JUMPER_Y          46.0f
#define FS_BADGE_TOP      223.0f
#define FS_BADGE_HEIGHT   28.0f

#define PULSE_PERIOD_MS   1800

// ---- header ----

static void draw_preset_box_and_name(void)
{
    char preset_label[4];
    kit_preset_label(pb.preset_index, preset_label);

    gfx_round_rect(12, 3, 38, 25, 4, COLOR_AMBER_DIM);
    gfx_round_rect(13, 4, 36, 23, 3, COLOR_BACKGROUND);
    gfx_text(preset_label, 31, 16,
             TEXT_STYLE(font_title, COLOR_AMBER, .align = ALIGN_CENTER, .baseline = BASELINE_MIDDLE));
    float name_width = gfx_text(pb.presets[pb.preset_index].name, 58, 16,
                                TEXT_STYLE(font_title, COLOR_CREAM, .baseline = BASELINE_MIDDLE, .letter_spacing = 1));
    if (pb.edited) {
        gfx_text("EDITED", 58 + name_width + 10, 17,
                 TEXT_STYLE(font_mid, COLOR_AMBER, .baseline = BASELINE_MIDDLE, .letter_spacing = 1.0f));
    }
}

static void draw_test_signal_badge(void)
{
    const char *text = NULL;
    if (pb.system.test_signal != TEST_SIGNAL_OFF) {
        text = pb.system.test_signal == TEST_SIGNAL_MUTE ? "OUTPUT MUTED" : "TEST TONE 1 kHz";
    } else if (pb_output_is_muted()) {
        text = "VOLUME MUTED";
    } else {
        return;
    }
    gfx_round_rect(336, 6, 128, 20, 4, COLOR_WARNING_BG);
    gfx_text(text, 400, 17,
             TEXT_STYLE(font_small, COLOR_WARNING_TEXT, .align = ALIGN_CENTER, .baseline = BASELINE_MIDDLE,
                        .letter_spacing = 1));
}

static void draw_home_header(void)
{
    gfx_rect(0, 0, GFX_WIDTH, 32, COLOR_BACKGROUND);
    draw_preset_box_and_name();
    draw_test_signal_badge();
    gfx_rect(0, 31, GFX_WIDTH, 1, COLOR_HAIRLINE);
    kit_draw_toast();
}

// ---- stage pedalboard pieces ----

static void stage_cable_points(float x0, float x1, float out[5][2])
{
    const float span = x1 - x0;
    const float sag = fminf(10.0f, span * 0.08f);
    for (int i = 0; i < 5; i++) {
        const float t = (float)i / 4.0f;
        out[i][0] = x0 + span * t;
        out[i][1] = CABLE_Y + 4.0f * sag * t * (1.0f - t);
    }
}

static void draw_stage_plug(float x, float direction)
{
    gfx_rect(direction > 0 ? x - 4 : x, CABLE_Y - 4, 4, 8, COLOR_PLUG);
    gfx_rect(direction > 0 ? x - 8 : x + 4, CABLE_Y - 3, 4, 6, COLOR_PLUG_BOOT);
}

static void draw_stage_jack_box(float x, float width)
{
    gfx_round_rect(x + 3, BOX_TOP + 4, width, BOX_HEIGHT, 7, COLOR_SHADOW);
    gfx_round_rect(x, BOX_TOP, width, BOX_HEIGHT, 7, COLOR_JACK_BOX_EDGE);
    gfx_round_rect(x + 1, BOX_TOP + 1, width - 2, BOX_HEIGHT - 2, 6, COLOR_JACK_BOX);
}

static void draw_stage_socket(float cx)
{
    gfx_circle(cx, CABLE_Y, 9, COLOR_SOCKET_RING);
    gfx_circle(cx, CABLE_Y, 4.5f, COLOR_SOCKET_HOLE);
}

static void draw_stage_in_box(float x, float width)
{
    draw_stage_jack_box(x, width);
    draw_stage_socket(x + 22);
    kit_draw_ladder(x + 11, BOX_TOP + BOX_HEIGHT - 30, 22, 10, 5, pb.meters.in, false);
    gfx_text("IN", x + 22, BOX_TOP + BOX_HEIGHT - 23,
             TEXT_STYLE(font_mid, COLOR_LABEL, .align = ALIGN_CENTER, .baseline = BASELINE_TOP, .letter_spacing = 0.5f));
}

static void draw_stage_out_box(float x, float width)
{
    const bool clip = kit_now() < pb.meters.clip_until;
    draw_stage_jack_box(x, width);
    draw_stage_socket(x + 16);
    kit_draw_ladder(x + 34, BOX_TOP + BOX_HEIGHT - 14, 22, 13, 6, pb.meters.out, clip);
    gfx_circle(x + 16, BOX_TOP + 94, 7.0f, COLOR_LED_BEZEL);
    gfx_circle(x + 16, BOX_TOP + 94, 4.8f, clip ? COLOR_LED_ON : COLOR_LED_OFF);
    gfx_text(clip ? "CLIP" : "OUT", x + 16, BOX_TOP + BOX_HEIGHT - 23,
             TEXT_STYLE(font_mid, clip ? COLOR_LED_ON : COLOR_LABEL, .align = ALIGN_CENTER,
                        .baseline = BASELINE_TOP, .letter_spacing = 0.5f));
}

static void draw_stage_pedal(const slot_t *slot, float x, float width)
{
    const fx_info_t *info = &FX_LIBRARY[slot->type];
    const float y = TILE_TOP, height = TILE_HEIGHT;
    const float cx = x + width / 2.0f;
    const rgb_t body = slot->on ? info->color : kit_shade(info->color, 0.28f);
    const rgb_t ink = slot->on ? (kit_is_light(info->color) ? 0x101317 : COLOR_WHITE) : 0x8c959e;

    gfx_round_rect(x + 4, y + 5, width, height, 10, COLOR_SHADOW);
    gfx_round_rect(x, y, width, height, 10, body);
    gfx_rect(x + 10, y + 2, width - 20, 3, kit_shade(body, 1.32f));

    // Status LED
    const float led_y = y + 18.0f;
    if (slot->on) { gfx_circle(cx, led_y, 13.0f, COLOR_LED_GLOW); }
    gfx_circle(cx, led_y, 8.0f, COLOR_LED_BEZEL);
    gfx_circle(cx, led_y, 5.2f, slot->on ? COLOR_LED_ON : COLOR_LED_OFF);

    // Mini knobs mirroring up to 4 parameters in a 2x2 layout (or 1 row if <= 2 params).
    const int knobs = info->param_count < 4 ? info->param_count : 4;
    const float radius = width >= 82.0f ? 8.5f : 7.5f;
    if (knobs <= 2) {
        const float dx = knobs == 2 ? (width * 0.25f) : 0.0f;
        for (int n = 0; n < knobs; n++) {
            const float kx = cx + (n == 0 ? -dx : dx);
            const float ky = y + 48.0f;
            float px, py;
            gfx_circle(kx, ky, radius + 1.2f, kit_shade(body, 0.45f));
            gfx_circle(kx, ky, radius, COLOR_MINI_KNOB);
            kit_point_at(kx, ky, radius - 1.2f, kit_knob_angle(pb_value_fraction(slot, n)), &px, &py);
            gfx_line(kx, ky, px, py, 2.2f, COLOR_MINI_KNOB_POINTER);
        }
    } else {
        const float dx = fminf(19.0f, width * 0.25f);
        const float row_y[2] = { y + 38.0f, y + 59.0f };
        for (int n = 0; n < knobs; n++) {
            const int col = n & 1;
            const int row = (n >> 1) & 1;
            const float kx = cx + (col == 0 ? -dx : dx);
            const float ky = row_y[row];
            float px, py;
            gfx_circle(kx, ky, radius + 1.0f, kit_shade(body, 0.45f));
            gfx_circle(kx, ky, radius, COLOR_MINI_KNOB);
            kit_point_at(kx, ky, radius - 1.2f, kit_knob_angle(pb_value_fraction(slot, n)), &px, &py);
            gfx_line(kx, ky, px, py, 2.2f, COLOR_MINI_KNOB_POINTER);
        }
    }

    // Pedal name (prefer 22 px font_title across all stompboxes)
    const bool title_fits = gfx_measure(info->tile, &font_title, 0.0f) <= width - 4.0f;
    const font_t *name_font = title_fits ? &font_title : &font_mid;
    char name[16];
    kit_fit_text(info->tile, width - 4.0f, name_font, 0.0f, name, sizeof(name));
    gfx_text(name, cx, y + (title_fits ? 76.0f : 80.0f),
             (text_style_t){ .font = name_font, .color = ink, .align = ALIGN_CENTER,
                             .baseline = BASELINE_TOP, .letter_spacing = 0.0f });

    // Metallic stomp footswitch
    const float sw_y = y + 126.0f;
    gfx_circle(cx, sw_y, 17.0f, kit_shade(body, 0.48f));
    gfx_circle(cx, sw_y, 14.5f, COLOR_FOOTSWITCH);
    gfx_circle(cx, sw_y - 1.0f, 7.5f, COLOR_FOOTSWITCH_HI);
}

static void draw_fs_badge(int index, float cx, bool on)
{
    const float w = 68.0f;
    const float x = cx - w / 2.0f;
    const bool is_preset_fs = (index == 0) && ((int)pb.settings[SETTING_FOOTSWITCH] == FOOTSWITCH_PRESET);
    const rgb_t edge = on ? COLOR_ENGAGED : COLOR_PANEL_EDGE;
    const rgb_t fill = on ? COLOR_ENGAGED_BG : COLOR_PANEL;
    const rgb_t label_col = on ? COLOR_CREAM : COLOR_MUTED;

    gfx_round_rect(x, FS_BADGE_TOP, w, FS_BADGE_HEIGHT, 6, is_preset_fs ? COLOR_AMBER_DIM : edge);
    gfx_round_rect(x + 1, FS_BADGE_TOP + 1, w - 2, FS_BADGE_HEIGHT - 2, 5, is_preset_fs ? COLOR_PANEL : fill);

    char label[12];
    if (is_preset_fs) {
        snprintf(label, sizeof(label), "FS1 NEXT");
    } else {
        snprintf(label, sizeof(label), "FS%d %s", index + 1, on ? "ON" : "OFF");
    }
    gfx_text(label, cx, FS_BADGE_TOP + FS_BADGE_HEIGHT / 2.0f,
             TEXT_STYLE(font_mid, is_preset_fs ? COLOR_AMBER : label_col,
                        .align = ALIGN_CENTER, .baseline = BASELINE_MIDDLE, .letter_spacing = 0.5f));
}

static void draw_stage_board(void)
{
    gfx_rect(0, STAGE_TOP, GFX_WIDTH, STAGE_BOTTOM - STAGE_TOP, COLOR_BOARD);

    // Pedalboard rails
    static const float rail_tops[4] = { 66.0f, 114.0f, 162.0f, 210.0f };
    for (int r = 0; r < 4; r++) {
        gfx_rect(4, rail_tops[r], GFX_WIDTH - 8, 22, COLOR_RAIL);
        gfx_rect(4, rail_tops[r], GFX_WIDTH - 8, 2, COLOR_RAIL_EDGE);
    }

    // Horizontal layout of IN + pedals + OUT
    typedef struct { bool is_pedal; int index; float x, width; } stage_item_t;
    stage_item_t items[PB_MAX_PEDALS + 2];
    int item_count = 0;

    const float in_x = STAGE_LEFT;
    const float out_x = STAGE_RIGHT - STAGE_OUT_WIDTH;
    const float room = out_x - (in_x + STAGE_IN_WIDTH);

    items[item_count++] = (stage_item_t){ false, -1, in_x, STAGE_IN_WIDTH };
    if (pb.board_count > 0) {
        const int n = pb.board_count;
        const float tile_w = fminf(STAGE_MAX_TILE, floorf((room - STAGE_MIN_GAP * (float)(n + 1)) / (float)n));
        const float gap = (room - tile_w * (float)n) / (float)(n + 1);
        float cursor_x = in_x + STAGE_IN_WIDTH + gap;
        for (int i = 0; i < n; i++) {
            items[item_count++] = (stage_item_t){ true, i, cursor_x, tile_w };
            cursor_x += tile_w + gap;
        }
    }
    items[item_count++] = (stage_item_t){ false, -1, out_x, STAGE_OUT_WIDTH };

    // Patch cables between boxes
    for (int i = 0; i < item_count - 1; i++) {
        float pts[5][2];
        stage_cable_points(items[i].x + items[i].width, items[i + 1].x, pts);
        for (int p = 1; p < 5; p++) {
            gfx_line(pts[p - 1][0], pts[p - 1][1], pts[p][0], pts[p][1], 5, COLOR_CABLE);
            gfx_line(pts[p - 1][0], pts[p - 1][1] - 1, pts[p][0], pts[p][1] - 1, 1, COLOR_CABLE_CORE);
        }
    }

    // Draw IN, pedals, OUT
    draw_stage_in_box(in_x, STAGE_IN_WIDTH);
    for (int i = 1; i < item_count - 1; i++) {
        draw_stage_pedal(&pb.board[items[i].index], items[i].x, items[i].width);
    }
    draw_stage_out_box(out_x, STAGE_OUT_WIDTH);

    // Plugs at cable ends
    for (int i = 0; i < item_count - 1; i++) {
        draw_stage_plug(items[i].x + items[i].width, -1);
        draw_stage_plug(items[i + 1].x, 1);
    }

    // Bypass jumpers over pedals that are OFF
    for (int i = 1; i < item_count - 1; i++) {
        if (pb.board[items[i].index].on) continue;
        const float left = items[i].x - 3.0f;
        const float right = items[i].x + items[i].width + 3.0f;
        gfx_line(left, CABLE_Y - 4, left, JUMPER_Y, 3, COLOR_PLUG);
        gfx_line(left - 1.5f, JUMPER_Y, right + 1.5f, JUMPER_Y, 3, COLOR_PLUG);
        gfx_line(right, JUMPER_Y, right, CABLE_Y - 4, 3, COLOR_PLUG);
    }

    // Animated signal pulse along the chain
    if (pb.system.test_signal != TEST_SIGNAL_MUTE) {
        const float start = in_x + STAGE_IN_WIDTH;
        const float end = out_x;
        const float x = start + ((float)(kit_now() % PULSE_PERIOD_MS) / (float)PULSE_PERIOD_MS) * (end - start);
        float y = CABLE_Y;
        bool hidden = false;
        for (int i = 1; i < item_count - 1; i++) {
            if (x >= items[i].x - 3.0f && x <= items[i].x + items[i].width + 3.0f) {
                if (pb.board[items[i].index].on) { hidden = true; break; }
                y = JUMPER_Y;
            }
        }
        if (!hidden) {
            gfx_circle((float)(int)(x + 0.5f), y, 3.5f, COLOR_AMBER);
        }
    }

    // Footswitch badges or empty-board prompt
    if (pb.board_count == 0) {
        gfx_text("NO PEDALS ON THE BOARD", GFX_WIDTH / 2.0f, 152.0f,
                 TEXT_STYLE(font_title, COLOR_MUTED, .align = ALIGN_CENTER, .baseline = BASELINE_MIDDLE,
                            .letter_spacing = 1.5f));
        gfx_text("PRESS TOP-LEFT KNOB FOR MENU  " GLYPH_MIDDOT "  OPEN PEDALBOARD TO ADD EFFECTS",
                 GFX_WIDTH / 2.0f, 184.0f,
                 TEXT_STYLE(font_small, COLOR_LABEL, .align = ALIGN_CENTER, .baseline = BASELINE_MIDDLE,
                            .letter_spacing = 0.8f));
    } else {
        for (int i = 1; i < item_count - 1; i++) {
            draw_fs_badge(items[i].index, items[i].x + items[i].width / 2.0f, pb.board[items[i].index].on);
        }
        gfx_text("PARAMETERS LOCKED WHILE PLAYING  " GLYPH_MIDDOT "  OPEN PEDALBOARD TO EDIT",
                 GFX_WIDTH / 2.0f, 267.0f,
                 TEXT_STYLE(font_small, COLOR_MUTED, .align = ALIGN_CENTER, .baseline = BASELINE_MIDDLE,
                            .letter_spacing = 0.8f));
    }
}

// ---- screen ----

void screen_home_draw(void)
{
    draw_home_header();
    draw_stage_board();

    static const soft_key_t menu_key = { .press = "MENU" };
    static const soft_key_t *const keys[4] = { &menu_key, NULL, NULL, NULL };
    kit_draw_soft_keys(keys);
}

void screen_home_input(const pb_event_t *event)
{
    // Parameter-locked on Home: ignore knob turns while playing.
    if (event->type == PB_EVENT_PRESS && event->knob == 0) pb_go(SCREEN_MENU);
}
