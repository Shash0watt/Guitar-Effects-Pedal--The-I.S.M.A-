// Shared screen pieces, ported from the prototype's core.js kit. Coordinates,
// colours and fonts match it exactly, so the screens look the same as in the
// prototype the layout was settled in.
#include "kit.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize ("O2")
#endif

const float KNOB_X[4] = { 60.0f, 180.0f, 300.0f, 420.0f };

static const kit_palette_t KIT_PALETTE_DARK = {
    .background       = 0x0b0d10,
    .panel            = 0x12171c,
    .panel_edge       = 0x1e252c,
    .board            = 0x0f1317,
    .rail             = 0x151a20,
    .rail_edge        = 0x1d242b,
    .shadow           = 0x040506,
    .cable            = 0x3a424a,
    .cable_core       = 0x4b545d,
    .plug             = 0x8c959e,
    .plug_boot        = 0x262c32,
    .socket_ring      = 0x59626b,
    .socket_hole      = 0x050607,
    .jack_box         = 0x1a1f25,
    .jack_box_edge    = 0x272e36,
    .cream            = 0xefe6d2,
    .label            = 0xb9ae97,
    .muted            = 0x77818c,
    .dim              = 0x3a424b,
    .hairline         = 0x1a2027,
    .amber            = 0xffb23e,
    .amber_dim        = 0xa8701f,
    .led_on           = 0xff3b30,
    .led_glow         = 0x6e1a14,
    .led_off          = 0x3a1613,
    .led_bezel        = 0x16191c,
    .green            = 0x8fd16a,
    .engaged          = 0x6fcf7f,
    .engaged_bg       = 0x132018,
    .bypass_red       = 0xd8322a,
    .warning_bg       = 0x3d1311,
    .warning_text     = 0xff6a5c,
    .segment_off      = 0x20262d,
    .tuner_center_off = 0x2b3f20,
    .tick             = 0x39414a,
    .tick_end         = 0x5a636c,
    .dial_rim         = 0x2b323a,
    .dial_skirt       = 0x171b20,
    .dial_cap         = 0x23292f,
    .toast_bg         = 0x2a2110,
};

static const kit_palette_t KIT_PALETTE_LIGHT = {
    .background       = 0xe9edf2,
    .panel            = 0xffffff,
    .panel_edge       = 0xbec7d1,
    .board            = 0xe0e6ec,
    .rail             = 0xd2dae2,
    .rail_edge        = 0xb8c2cd,
    .shadow           = 0xb0bac5,
    .cable            = 0x505a64,
    .cable_core       = 0x707b86,
    .plug             = 0x4b545e,
    .plug_boot        = 0x2c333a,
    .socket_ring      = 0x6e7882,
    .socket_hole      = 0x1e2328,
    .jack_box         = 0xf8fafc,
    .jack_box_edge    = 0xb0bac5,
    .cream            = 0x14181e,
    .label            = 0x3a434e,
    .muted            = 0x606b77,
    .dim              = 0xa4aeb8,
    .hairline         = 0xcad2db,
    .amber            = 0xc86400,
    .amber_dim        = 0xd98a2b,
    .led_on           = 0xd9261c,
    .led_glow         = 0xe86b64,
    .led_off          = 0x6b3a37,
    .led_bezel        = 0x3b424a,
    .green            = 0x1f8a3c,
    .engaged          = 0x198744,
    .engaged_bg       = 0xdff5e6,
    .bypass_red       = 0xd12820,
    .warning_bg       = 0xfde2e0,
    .warning_text     = 0xb81d13,
    .segment_off      = 0xcfd6de,
    .tuner_center_off = 0xb8e0c2,
    .tick             = 0x9aa4af,
    .tick_end         = 0x555f6a,
    .dial_rim         = 0x8c96a2,
    .dial_skirt       = 0xdce2e8,
    .dial_cap         = 0xffffff,
    .toast_bg         = 0xfff1d6,
};

const kit_palette_t *kit_colors = &KIT_PALETTE_DARK;

bool kit_update_theme(void)
{
    const bool light = (int)pb.settings[SETTING_LIGHT_MODE] == LIGHT_MODE_ON;
    const kit_palette_t *target = light ? &KIT_PALETTE_LIGHT : &KIT_PALETTE_DARK;
    if (kit_colors == target) { return false; }
    kit_colors = target;
    return true;
}

// Precomputed (sin, -cos) unit vectors for the 11 dial tick angles (-135..+135 deg).
static const float DIAL_TICK_DIR[11][2] = {
    { -0.7071068f, +0.7071068f },  // -135 deg
    { -0.9510565f, +0.3090170f },  // -108 deg
    { -0.9876883f, -0.1564345f },  // -81 deg
    { -0.8090170f, -0.5877853f },  // -54 deg
    { -0.4539905f, -0.8910065f },  // -27 deg
    { +0.0000000f, -1.0000000f },  // +0 deg
    { +0.4539905f, -0.8910065f },  // +27 deg
    { +0.8090170f, -0.5877853f },  // +54 deg
    { +0.9876883f, -0.1564345f },  // +81 deg
    { +0.9510565f, +0.3090170f },  // +108 deg
    { +0.7071068f, +0.7071068f },  // +135 deg
};

// The board strip's horizontal layout (the vertical numbers are in kit.h).
#define BOARD_LEFT      12.0f
#define BOARD_RIGHT     468.0f
#define BOARD_IN_WIDTH  44.0f
#define BOARD_OUT_WIDTH 64.0f
#define BOARD_MIN_TILE  52.0f
#define BOARD_MAX_TILE  100.0f
#define BOARD_MIN_GAP   14.0f

static int clamp_int(int value, int low, int high) { return value < low ? low : value > high ? high : value; }
static float clamp_float(float value, float low, float high) { return value < low ? low : value > high ? high : value; }


// ============================================================================
// Small helpers
// ============================================================================

uint32_t kit_now(void) { return pb.time_ms; }

bool kit_recently_turned(int knob, uint32_t within_ms)
{
    return pb.last_turn.valid && pb.last_turn.knob == knob && kit_now() - pb.last_turn.time_ms < within_ms;
}

rgb_t kit_shade(rgb_t color, float factor)
{
    rgb_t result = 0;
    for (int shift = 16; shift >= 0; shift -= 8) {
        const float channel = clamp_float(roundf((float)((color >> shift) & 0xFF) * factor), 0.0f, 255.0f);
        result |= (rgb_t)channel << shift;
    }
    return result;
}

bool kit_is_light(rgb_t color)
{
    const float red = (float)((color >> 16) & 0xFF), green = (float)((color >> 8) & 0xFF), blue = (float)(color & 0xFF);
    return (0.299f * red + 0.587f * green + 0.114f * blue) / 255.0f > 0.5f;
}

void kit_point_at(float cx, float cy, float radius, float degrees, float *x, float *y)
{
    const float radians = degrees * 3.14159265f / 180.0f;
    *x = cx + radius * sinf(radians);
    *y = cy - radius * cosf(radians);
}

float kit_knob_angle(float fraction) { return -135.0f + 270.0f * fraction; }

void kit_fit_text(const char *text, float max_width, const font_t *font, float letter_spacing, char *out, size_t size)
{
    snprintf(out, size, "%s", text);
    size_t length = strlen(out);
    while (length > 1 && gfx_measure(out, font, letter_spacing) > max_width) { out[--length] = '\0'; }
}

void kit_preset_label(int index, char out[4]) { snprintf(out, 4, "%02u", (unsigned)(index + 1) % 100u); }


// ============================================================================
// Header, toast, soft keys
// ============================================================================

void kit_draw_preset_tag(float x, text_align_t align)
{
    char text[24], number[4];
    kit_preset_label(pb.preset_index, number);
    snprintf(text, sizeof(text), "%s %s", number, pb.presets[pb.preset_index].name);
    const float width = gfx_measure(text, &font_mid, 0.5f);
    const float left = align == ALIGN_RIGHT ? x - width : x;
    gfx_text(text, left, 17, TEXT_STYLE(font_mid, COLOR_LABEL, .baseline = BASELINE_MIDDLE, .letter_spacing = 0.5f));
    if (pb.edited) { gfx_circle(left - 9, 17, 3, COLOR_AMBER); }
}

void kit_draw_toast(void)
{
    if (kit_now() >= pb.toast.until || !pb.toast.text[0]) { return; }
    const float width = fmaxf(160.0f, gfx_measure(pb.toast.text, &font_mid, 0.0f) + 28.0f);
    gfx_round_rect(GFX_WIDTH - 12 - width, 4, width, 24, 5, COLOR_TOAST_BG);
    gfx_text(pb.toast.text, GFX_WIDTH - 12 - width / 2, 17,
             TEXT_STYLE(font_mid, COLOR_AMBER, .align = ALIGN_CENTER, .baseline = BASELINE_MIDDLE, .letter_spacing = 1));
}

void kit_draw_header(const char *const *crumbs, int count)
{
    gfx_rect(0, 0, GFX_WIDTH, 32, COLOR_BACKGROUND);
    float x = 16;
    for (int index = 0; index < count; index++) {
        const bool is_last = index == count - 1;
        x += gfx_text(crumbs[index], x, 17, TEXT_STYLE(font_mid, is_last ? COLOR_CREAM : COLOR_MUTED,
                                                      .baseline = BASELINE_MIDDLE, .letter_spacing = 1.5f));
        if (!is_last) {
            const float arrow[3][2] = { { x + 7, 12 }, { x + 12, 17 }, { x + 7, 22 } };
            gfx_polygon(arrow, 3, COLOR_MUTED);
            x += 20;
        }
    }
    kit_draw_preset_tag(464, ALIGN_RIGHT);
    gfx_rect(0, 31, GFX_WIDTH, 1, COLOR_HAIRLINE);
    kit_draw_toast();
}

static float measure_soft_key_line(const char *text, float max_width, const font_t *font, float icon_w,
                                   float *out_spacing, char *fitted, size_t size)
{
    const float avail = max_width - icon_w;
    float spacing = font == &font_mid ? 0.6f : 0.8f;
    if (gfx_measure(text, font, spacing) > avail) { spacing = 0.0f; }
    kit_fit_text(text, avail, font, spacing, fitted, size);
    *out_spacing = spacing;
    return icon_w + gfx_measure(fitted, font, spacing);
}

static void draw_soft_key_line(float left, float y, bool is_turn, bool large, const font_t *font,
                               const char *fitted, float spacing, bool highlight)
{
    const float outer_r = large ? 5.8f : 4.8f;
    const float inner_r = large ? 3.5f : 2.9f;
    const float cx = left + outer_r + 0.4f;
    const float text_x = left + (large ? 16.0f : 14.0f);

    if (is_turn) {
        // gfx_ring angles run clockwise from 12 o'clock (0 deg). Sweep from 75 deg
        // (lower-right) around bottom and left to 355 deg (top), with the arrowhead
        // at 12 o'clock pointing clockwise into the open upper-right gap.
        gfx_ring(cx, y, outer_r, inner_r, 75.0f, 355.0f, COLOR_MUTED);
        const float mid_r = (outer_r + inner_r) * 0.5f;
        const float ah = large ? 3.0f : 2.5f;
        const float aw = large ? 4.4f : 3.7f;
        const float arrow[3][2] = {
            { cx - 0.6f, y - mid_r - ah },
            { cx - 0.6f + aw, y - mid_r },
            { cx - 0.6f, y - mid_r + ah },
        };
        gfx_polygon(arrow, 3, COLOR_MUTED);
    } else {
        gfx_circle(cx, y, outer_r - 0.2f, COLOR_MUTED);
        gfx_circle(cx, y, large ? 2.5f : 2.0f, COLOR_BACKGROUND);
    }
    gfx_text(fitted, text_x, y,
             (text_style_t){ .font = font, .color = highlight ? COLOR_AMBER : COLOR_LABEL,
                             .baseline = BASELINE_MIDDLE, .letter_spacing = spacing });
}

// Large 28x28 2x2 knob-quadrant badge (0=TL, 1=TR, 2=BL, 3=BR) so each
// 1x4 soft-key slot is unmistakable from standing height.
static void draw_quad_badge(float x, float y, int active_knob, bool active, bool highlight)
{
    const rgb_t edge = !active ? COLOR_HAIRLINE : (highlight ? COLOR_AMBER_DIM : COLOR_PANEL_EDGE);
    const rgb_t bg = active ? COLOR_PANEL : COLOR_BACKGROUND;
    gfx_round_rect(x, y, 28, 28, 6, edge);
    gfx_round_rect(x + 1, y + 1, 26, 26, 5, bg);

    for (int i = 0; i < 4; i++) {
        const float cx = x + ((i & 1) ? 20.0f : 8.0f);
        const float cy = y + (((i >> 1) & 1) ? 20.0f : 8.0f);
        if (i == active_knob) {
            gfx_circle(cx, cy, 4.6f, active ? COLOR_AMBER : COLOR_DIM);
        } else {
            gfx_circle(cx, cy, 3.6f, active ? COLOR_DIM : COLOR_HAIRLINE);
        }
    }
}

void kit_draw_soft_keys(const soft_key_t *const keys[4])
{
    gfx_rect(0, 284, GFX_WIDTH, 36, COLOR_BACKGROUND);
    gfx_rect(0, 284, GFX_WIDTH, 1, COLOR_HAIRLINE);
    for (int index = 0; index < 4; index++) {
        const soft_key_t *key = keys[index];
        const float cell_x = (float)index * 120.0f;
        if (index) { gfx_rect(cell_x, 288, 1, 28, COLOR_HAIRLINE); }

        // Quadrant badge occupies cell_x + 5 .. cell_x + 33; center the action block
        // in the remaining 87 px between the badge (cell_x + 33) and next cell (cell_x + 120).
        draw_quad_badge(cell_x + 5.0f, 288.0f, index, key != NULL, key && key->highlight);

        const float area_cx = cell_x + 76.5f;
        const float max_width = 81.0f;
        if (!key) {
            gfx_text(GLYPH_EMDASH, area_cx, 302.0f,
                     TEXT_STYLE(font_mid, COLOR_DIM, .align = ALIGN_CENTER, .baseline = BASELINE_MIDDLE));
            continue;
        }

        const int lines = (key->turn ? 1 : 0) + (key->press ? 1 : 0);
        // Single-line keys step up to font_mid (16 px) + larger 12 px icon whenever they fit.
        const bool try_large = (lines == 1);
        const char *single_text = key->turn ? key->turn : key->press;
        const bool use_large = try_large && (16.0f + gfx_measure(single_text, &font_mid, 0.0f) <= max_width);
        const font_t *font = use_large ? &font_mid : &font_small;
        const float icon_w = use_large ? 16.0f : 14.0f;

        char turn_fit[24], press_fit[24];
        float turn_spacing = 0.8f, press_spacing = 0.8f;
        const float turn_w = key->turn ? measure_soft_key_line(key->turn, max_width, font, icon_w, &turn_spacing, turn_fit, sizeof(turn_fit)) : 0.0f;
        const float press_w = key->press ? measure_soft_key_line(key->press, max_width, font, icon_w, &press_spacing, press_fit, sizeof(press_fit)) : 0.0f;
        const float block_w = fmaxf(turn_w, press_w);
        const float block_left = area_cx - block_w / 2.0f;

        int line = 0;
        if (key->turn)  { draw_soft_key_line(block_left, lines == 1 ? 302.0f : 293.5f + 17.0f * (float)line++, true, use_large, font, turn_fit, turn_spacing, key->highlight); }
        if (key->press) { draw_soft_key_line(block_left, lines == 1 ? 302.0f : 293.5f + 17.0f * (float)line++, false, use_large, font, press_fit, press_spacing, key->highlight); }
    }
}


// ============================================================================
// The pedalboard strip
// ============================================================================

board_layout_t kit_board_layout(int count, int focus, bool add_slot)
{
    board_layout_t layout;
    memset(&layout, 0, sizeof(layout));
    const int total = count + (add_slot ? 1 : 0);
    const float room = BOARD_RIGHT - BOARD_LEFT - BOARD_IN_WIDTH - BOARD_OUT_WIDTH;
    layout.items[layout.item_count++] = (board_item_t){ BOARD_ITEM_IN, -1, BOARD_LEFT, BOARD_IN_WIDTH };
    if (!total) {
        layout.items[layout.item_count++] = (board_item_t){ BOARD_ITEM_OUT, -1, BOARD_RIGHT - BOARD_OUT_WIDTH, BOARD_OUT_WIDTH };
        layout.empty = true;
        return layout;
    }
    const int fit = (int)floorf((room - BOARD_MIN_GAP) / (BOARD_MIN_TILE + BOARD_MIN_GAP));
    const int per_page = clamp_int(fit, 1, total);
    const int first = (clamp_int(focus, 0, total - 1) / per_page) * per_page;
    const int shown = per_page < total - first ? per_page : total - first;
    const float tile_width = floorf(fminf(BOARD_MAX_TILE, (room - (float)(shown + 1) * BOARD_MIN_GAP) / (float)shown));
    const float gap = (room - (float)shown * tile_width) / (float)(shown + 1);
    float x = BOARD_LEFT + BOARD_IN_WIDTH + gap;
    for (int n = 0; n < shown; n++) {
        const int index = first + n;
        layout.items[layout.item_count++] = (board_item_t){ index < count ? BOARD_ITEM_PEDAL : BOARD_ITEM_ADD, index, roundf(x), tile_width };
        x += tile_width + gap;
    }
    layout.items[layout.item_count++] = (board_item_t){ BOARD_ITEM_OUT, -1, BOARD_RIGHT - BOARD_OUT_WIDTH, BOARD_OUT_WIDTH };
    layout.hidden_before = first;
    layout.hidden_after = total - first - shown;
    return layout;
}

static void cable_points(float from_x, float to_x, float points[5][2])
{
    const float sag = fminf(9.0f, (to_x - from_x) * 0.18f);
    for (int n = 0; n <= 4; n++) {
        const float t = (float)n / 4.0f;
        points[n][0] = from_x + (to_x - from_x) * t;
        points[n][1] = BOARD_CABLE_Y + sag * 4.0f * t * (1.0f - t);
    }
}

void kit_draw_ladder(float x, float bottom, float width, int count, float segment_height, float level, bool clip)
{
    const int lit = (int)roundf(clamp_float(level, 0.0f, 1.0f) * (float)count);
    for (int n = 0; n < count; n++) {
        const float y = bottom - (float)(n + 1) * segment_height - (float)n * 2.0f;
        rgb_t color = COLOR_SEGMENT_OFF;
        if (n < lit) { color = n == count - 1 ? COLOR_LED_ON : n >= count - 3 ? COLOR_AMBER : COLOR_GREEN; }
        if (n == count - 1 && clip) { color = COLOR_LED_ON; }
        gfx_rect(x, y, width, segment_height, color);
    }
}

static void draw_jack_box(float x, float width)
{
    gfx_round_rect(x + 2, BOARD_TILE_TOP + 3, width, BOARD_TILE_HEIGHT, 6, COLOR_SHADOW);
    gfx_round_rect(x, BOARD_TILE_TOP, width, BOARD_TILE_HEIGHT, 6, COLOR_JACK_BOX_EDGE);
    gfx_round_rect(x + 2, BOARD_TILE_TOP + 2, width - 4, BOARD_TILE_HEIGHT - 4, 5, COLOR_JACK_BOX);
}

static void draw_socket(float cx)
{
    gfx_circle(cx, BOARD_CABLE_Y, 7, COLOR_SOCKET_RING);
    gfx_circle(cx, BOARD_CABLE_Y, 4, COLOR_SOCKET_HOLE);
}

static void draw_plug(float edge_x, int facing)
{
    const float tip_x = facing > 0 ? edge_x - 7 : edge_x - 1, boot_x = facing > 0 ? edge_x - 12 : edge_x + 6;
    gfx_rect(boot_x, BOARD_CABLE_Y - 3, 6, 6, COLOR_PLUG_BOOT);
    gfx_rect(tip_x, BOARD_CABLE_Y - 4, 8, 8, COLOR_PLUG);
}

void kit_draw_pedal_tile(const slot_t *slot, float x, float width)
{
    const fx_info_t *info = &FX_LIBRARY[slot->type];
    const rgb_t body = info->color;
    const float y = BOARD_TILE_TOP, height = BOARD_TILE_HEIGHT, cx = x + width / 2;
    const rgb_t ink = kit_is_light(body) ? 0x1d160a : 0xefe6d2;
    gfx_round_rect(x + 2, y + 3, width, height, 8, COLOR_SHADOW);
    gfx_round_rect(x, y, width, height, 8, kit_shade(body, 0.55f));
    gfx_round_rect(x + 2, y + 2, width - 4, height - 4, 7, body);
    gfx_circle(cx, y + 12, 6, slot->on ? COLOR_LED_GLOW : COLOR_LED_BEZEL);
    gfx_circle(cx, y + 12, 4, slot->on ? COLOR_LED_ON : COLOR_LED_OFF);

    // Mini knobs mirror the pedal's first four settings.
    const int knobs = info->param_count < 4 ? info->param_count : 4;
    const float spacing = fminf(18.0f, (width - 10) / (float)knobs);
    const float radius = fmaxf(3.0f, fminf(6.0f, floorf(spacing / 2) - 1));
    for (int n = 0; n < knobs; n++) {
        const float knob_x = cx + ((float)n - (float)(knobs - 1) / 2) * spacing, knob_y = y + 31;
        float pointer_x, pointer_y;
        gfx_circle(knob_x, knob_y, radius + 1, kit_shade(body, 0.45f));
        gfx_circle(knob_x, knob_y, radius, COLOR_MINI_KNOB);
        kit_point_at(knob_x, knob_y, radius - 1, kit_knob_angle(pb_value_fraction(slot, n)), &pointer_x, &pointer_y);
        gfx_line(knob_x, knob_y, pointer_x, pointer_y, 2, COLOR_MINI_KNOB_POINTER);
    }

    // Narrow tiles (five or more pedals on a page) drop to the small font rather than cut the name.
    const bool name_fits = gfx_measure(info->tile, &font_mid, 0) <= width - 6;
    const font_t *name_font = name_fits ? &font_mid : &font_small;
    char name[16];
    kit_fit_text(info->tile, width - 6, name_font, 0, name, sizeof(name));
    gfx_text(name, cx, y + (name_fits ? 43 : 45), (text_style_t){ .font = name_font, .color = ink, .align = ALIGN_CENTER, .baseline = BASELINE_TOP });

    gfx_circle(cx, y + 71, 12, kit_shade(body, 0.5f));
    gfx_circle(cx, y + 71, 10, COLOR_FOOTSWITCH);
    gfx_circle(cx, y + 70, 5, COLOR_FOOTSWITCH_HI);
}

static void draw_add_tile(float x, float width)
{
    const float y = BOARD_TILE_TOP, height = BOARD_TILE_HEIGHT;
    gfx_round_rect(x, y, width, height, 8, COLOR_JACK_BOX_EDGE);
    gfx_round_rect(x + 2, y + 2, width - 4, height - 4, 7, COLOR_BOARD);
    gfx_rect(x + width / 2 - 9, y + height / 2 - 2, 18, 4, COLOR_MUTED);
    gfx_rect(x + width / 2 - 2, y + height / 2 - 9, 4, 18, COLOR_MUTED);
    gfx_text("ADD", x + width / 2, y + height - 18,
             TEXT_STYLE(font_small, COLOR_MUTED, .align = ALIGN_CENTER, .baseline = BASELINE_TOP, .letter_spacing = 1));
}

static void draw_in_box(const board_item_t *item)
{
    draw_jack_box(item->x, item->width);
    draw_socket(item->x + 22);
    kit_draw_ladder(item->x + 12, 113, 20, 6, 4, pb.meters.in, false);
    gfx_text("IN", item->x + 22, 117, TEXT_STYLE(font_small, COLOR_LABEL, .align = ALIGN_CENTER, .baseline = BASELINE_TOP, .letter_spacing = 1));
}

static void draw_out_box(const board_item_t *item)
{
    const bool clip = kit_now() < pb.meters.clip_until;
    draw_jack_box(item->x, item->width);
    draw_socket(item->x + 15);
    kit_draw_ladder(item->x + 32, 126, 24, 10, 5, pb.meters.out, clip);
    gfx_circle(item->x + 15, 94, 6, COLOR_LED_BEZEL);
    gfx_circle(item->x + 15, 94, 4, clip ? COLOR_LED_ON : COLOR_LED_OFF);
    gfx_text(clip ? "CLIP" : "OUT", item->x + 15, 117,
             TEXT_STYLE(font_small, clip ? COLOR_LED_ON : COLOR_LABEL, .align = ALIGN_CENTER, .baseline = BASELINE_TOP, .letter_spacing = 1));
}

static const board_item_t *find_item(const board_layout_t *layout, int index)
{
    if (index < 0) { return NULL; }
    for (int n = 0; n < layout->item_count; n++) {
        const board_item_t *item = &layout->items[n];
        if ((item->kind == BOARD_ITEM_PEDAL || item->kind == BOARD_ITEM_ADD) && item->index == index) { return item; }
    }
    return NULL;
}

static void draw_caret(float cx)
{
    const float caret[3][2] = { { cx - 8, BOARD_CARET_Y + 8 }, { cx + 8, BOARD_CARET_Y + 8 }, { cx, BOARD_CARET_Y } };
    gfx_polygon(caret, 3, COLOR_AMBER);
}

board_layout_t kit_draw_board(board_options_t options)
{
    const board_layout_t layout = kit_board_layout(pb.board_count, options.focus, options.add_slot);
    const board_item_t *items = layout.items;
    const int count = layout.item_count;

    gfx_rect(0, BOARD_TOP, GFX_WIDTH, BOARD_BOTTOM - BOARD_TOP, COLOR_BOARD);
    static const float rail_tops[3] = { 46, 78, 110 };
    for (int n = 0; n < 3; n++) {
        gfx_rect(4, rail_tops[n], 472, 18, COLOR_RAIL);
        gfx_rect(4, rail_tops[n], 472, 2, COLOR_RAIL_EDGE);
    }
    for (int n = 0; n < count - 1; n++) {
        float points[5][2];
        cable_points(items[n].x + items[n].width, items[n + 1].x, points);
        for (int p = 1; p < 5; p++) {
            gfx_line(points[p - 1][0], points[p - 1][1], points[p][0], points[p][1], 5, COLOR_CABLE);
            gfx_line(points[p - 1][0], points[p - 1][1] - 1, points[p][0], points[p][1] - 1, 1, COLOR_CABLE_CORE);
        }
    }
    for (int n = 0; n < count; n++) {
        switch (items[n].kind) {
        case BOARD_ITEM_IN:    draw_in_box(&items[n]); break;
        case BOARD_ITEM_OUT:   draw_out_box(&items[n]); break;
        case BOARD_ITEM_ADD:   draw_add_tile(items[n].x, items[n].width); break;
        case BOARD_ITEM_PEDAL: kit_draw_pedal_tile(&pb.board[items[n].index], items[n].x, items[n].width); break;
        }
    }
    for (int n = 0; n < count - 1; n++) {
        draw_plug(items[n].x + items[n].width, -1);
        draw_plug(items[n + 1].x, 1);
    }
    // Pedals that are off: a jumper carries the signal over them. Grey like a
    // patch cable; amber only on the selected pedal, so it isn't mistaken for a cursor.
    for (int n = 0; n < count; n++) {
        if (items[n].kind != BOARD_ITEM_PEDAL || pb.board[items[n].index].on) { continue; }
        const float left = items[n].x - 3, right = items[n].x + items[n].width + 3;
        const rgb_t color = items[n].index == options.caret ? COLOR_AMBER : COLOR_PLUG;
        gfx_line(left, BOARD_CABLE_Y - 4, left, BOARD_JUMPER_Y, 3, color);
        gfx_line(left - 1.5f, BOARD_JUMPER_Y, right + 1.5f, BOARD_JUMPER_Y, 3, color);
        gfx_line(right, BOARD_JUMPER_Y, right, BOARD_CABLE_Y - 4, 3, color);
    }
    const text_style_t count_style = TEXT_STYLE(font_small, COLOR_MUTED, .align = ALIGN_CENTER);
    char hidden[8];
    if (layout.hidden_before) {
        snprintf(hidden, sizeof(hidden), "+%d", layout.hidden_before);
        gfx_text(hidden, (items[0].x + items[0].width + items[1].x) / 2, BOARD_CABLE_Y - 8, count_style);
    }
    if (layout.hidden_after) {
        snprintf(hidden, sizeof(hidden), "+%d", layout.hidden_after);
        gfx_text(hidden, (items[count - 2].x + items[count - 2].width + items[count - 1].x) / 2, BOARD_CABLE_Y - 8, count_style);
    }
    if (layout.empty) {
        gfx_text("NO PEDALS ON THE BOARD", 240, 104, TEXT_STYLE(font_mid, COLOR_MUTED, .align = ALIGN_CENTER, .letter_spacing = 1.5f));
    }
    const board_item_t *caret_item = find_item(&layout, options.caret);
    if (caret_item) { draw_caret(caret_item->x + caret_item->width / 2); }
    // Editor cursor: an amber bar under the tile plus the caret. A full frame
    // round the tile would repaint its whole outline on every move.
    const board_item_t *cursor_item = find_item(&layout, options.cursor);
    if (cursor_item) {
        gfx_rect(cursor_item->x, BOARD_CARET_Y - 1, cursor_item->width, 3, COLOR_AMBER);
        draw_caret(cursor_item->x + cursor_item->width / 2);
    }
    return layout;
}

void kit_draw_dial(float cx, float cy, float fraction, rgb_t pointer_color, float radius)
{
    const float r0 = radius + 4.0f, r1 = radius + 8.0f;
    for (int tick = 0; tick <= 10; tick++) {
        const float ux = DIAL_TICK_DIR[tick][0], uy = DIAL_TICK_DIR[tick][1];
        gfx_line(cx + r0 * ux, cy + r0 * uy, cx + r1 * ux, cy + r1 * uy,
                 2, tick == 0 || tick == 10 ? COLOR_TICK_END : COLOR_TICK);
    }
    gfx_circle(cx, cy, radius, COLOR_DIAL_RIM);
    gfx_circle(cx, cy, radius - 2, COLOR_DIAL_SKIRT);
    gfx_circle(cx, cy, radius - 9, COLOR_DIAL_CAP);
    if (fraction < 0.0f) { return; }
    const float angle = kit_knob_angle(fraction);
    float x0, y0, x1, y1;
    kit_point_at(cx, cy, 6, angle, &x0, &y0);
    kit_point_at(cx, cy, radius - 3, angle, &x1, &y1);
    gfx_line(x0, y0, x1, y1, 4, pointer_color);
}


// ============================================================================
// Confetti easter egg (triggered by pressing Encoder 5)
// ============================================================================

#define CONFETTI_COUNT      56
#define CONFETTI_DRAG       2.6f
#define CONFETTI_FADE_MS    260u

static uint32_t confetti_hash(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

static float confetti_unit(uint32_t h)
{
    return (float)(h & 0xFFFFu) * (1.0f / 65535.0f);
}

void kit_draw_confetti(void)
{
    if (!pb_confetti_active()) { return; }

    static const rgb_t COLORS[8] = {
        0xff3b5c,   // coral red
        0xffb800,   // gold
        0x00c2ff,   // electric cyan
        0x22d96c,   // emerald green
        0xff4fd8,   // vivid magenta
        0x9359ff,   // violet
        0xff7426,   // tangerine
        0x00d9b8,   // bright teal
    };

    const uint32_t now_ms = kit_now();
    const float elapsed_s = (float)(now_ms - pb.confetti.start_ms) * 0.001f;
    const uint32_t remaining_ms = pb.confetti.until - now_ms;
    const float end_scale = remaining_ms < CONFETTI_FADE_MS
                          ? (float)remaining_ms / (float)CONFETTI_FADE_MS
                          : 1.0f;
    if (end_scale <= 0.1f) { return; }

    const uint32_t base_seed = pb.confetti.seed;

    for (int i = 0; i < CONFETTI_COUNT; i++) {
        const uint32_t h0 = confetti_hash(base_seed ^ ((uint32_t)i * 0x9e3779b9u));
        const uint32_t h1 = confetti_hash(h0 + 0x85ebca6bu);
        const uint32_t h2 = confetti_hash(h1 + 0xc2b2ae35u);
        const uint32_t h3 = confetti_hash(h2 + 0x27d4eb2fu);

        const float delay = confetti_unit(h0) * 0.12f;
        const float t = elapsed_s + 0.045f - delay;
        if (t <= 0.0f) { continue; }

        const float u_vx     = confetti_unit(h0 >> 16);
        const float u_vy     = confetti_unit(h1);
        const float u_fall   = confetti_unit(h1 >> 16);
        const float u_sway   = confetti_unit(h2);
        const float u_spin   = confetti_unit(h2 >> 16);
        const float u_tumble = confetti_unit(h3);
        const float u_size   = confetti_unit(h3 >> 16);

        float x0, vx0, vy0;
        const int cannon = i % 3;
        if (cannon == 0) {
            // Bottom-left popper firing up and right across the screen.
            x0 = 18.0f + u_sway * 14.0f;
            vx0 = 140.0f + u_vx * 920.0f;
            vy0 = -(560.0f + u_vy * 540.0f);
        } else if (cannon == 1) {
            // Bottom-right popper firing up and left across the screen.
            x0 = (GFX_WIDTH - 18.0f) - u_sway * 14.0f;
            vx0 = -(140.0f + u_vx * 920.0f);
            vy0 = -(560.0f + u_vy * 540.0f);
        } else {
            // Center fountain filling the middle and upper arc.
            x0 = (GFX_WIDTH * 0.5f) + (u_sway - 0.5f) * 90.0f;
            vx0 = (u_vx - 0.5f) * 1160.0f;
            vy0 = -(620.0f + u_vy * 520.0f);
        }

        const float y0 = (float)GFX_HEIGHT - 4.0f;
        const float v_term = 148.0f + u_fall * 72.0f;
        const float e = expf(-CONFETTI_DRAG * t);
        const float drag_t = (1.0f - e) / CONFETTI_DRAG;

        const float sway_amp = 14.0f + u_sway * 22.0f;
        const float sway_freq = 4.5f + u_fall * 4.5f;
        const float sway_phase = u_spin * 6.2831853f;

        const float x = x0 + vx0 * drag_t + sway_amp * sinf(sway_freq * t + sway_phase) * (1.0f - e);
        const float y = y0 + (vy0 - v_term) * drag_t + v_term * t;

        if (x < -12.0f || x > (float)GFX_WIDTH + 12.0f || y < -12.0f || y > (float)GFX_HEIGHT + 12.0f) {
            continue;
        }

        const rgb_t base_color = COLORS[((uint32_t)i + (base_seed & 7u)) & 7u];
        if ((i & 3) == 0) {
            const float radius = (2.3f + u_size * 1.4f) * end_scale;
            gfx_circle(x, y, radius, base_color);
        } else {
            const float spin_dir = (h2 & 1u) ? 1.0f : -1.0f;
            const float spin_angle = u_spin * 6.2831853f + spin_dir * (4.0f + u_tumble * 7.0f) * t;
            const float tumble = fabsf(cosf(u_tumble * 6.2831853f + (6.0f + u_spin * 8.0f) * t));
            const float half_len = (3.8f + u_size * 2.2f) * end_scale;
            const float thickness = (1.5f + 3.5f * tumble) * end_scale;
            const float hx = half_len * cosf(spin_angle);
            const float hy = half_len * sinf(spin_angle);
            const rgb_t color = kit_shade(base_color, 0.78f + 0.32f * tumble);
            gfx_line(x - hx, y - hy, x + hx, y + hy, thickness, color);
        }
    }
}
