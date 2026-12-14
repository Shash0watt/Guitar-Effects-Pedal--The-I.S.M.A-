#ifndef KIT_H
#define KIT_H

// Pieces every screen shares, ported from the prototype's core.js kit:
// colours, the header, the soft-key strip above the encoders, the pedalboard
// strip, pedal tiles, dials and level ladders.
//
// Screen layout (480 x 320):
//   header      y 0-32     kit_draw_header(): where you are, the loaded preset
//   content     y 32-284   the screen's own drawing
//   soft keys   y 284-320  kit_draw_soft_keys(): what each encoder does here
// Home is the exception: its own header, and the full height for the board and dials.

#include <stdbool.h>
#include <stddef.h>

#include "gfx.h"
#include "../pedalboard/pedalboard.h"

// === Colours (same names as the prototype's COLOR, switched by LIGHT MODE) ===
typedef struct {
    rgb_t background;
    rgb_t panel;
    rgb_t panel_edge;
    rgb_t board;
    rgb_t rail;
    rgb_t rail_edge;
    rgb_t shadow;
    rgb_t cable;
    rgb_t cable_core;
    rgb_t plug;
    rgb_t plug_boot;
    rgb_t socket_ring;
    rgb_t socket_hole;
    rgb_t jack_box;
    rgb_t jack_box_edge;
    rgb_t cream;
    rgb_t label;
    rgb_t muted;
    rgb_t dim;
    rgb_t hairline;
    rgb_t amber;
    rgb_t amber_dim;
    rgb_t led_on;
    rgb_t led_glow;
    rgb_t led_off;
    rgb_t led_bezel;
    rgb_t green;
    rgb_t engaged;
    rgb_t engaged_bg;
    rgb_t bypass_red;
    rgb_t warning_bg;
    rgb_t warning_text;
    rgb_t segment_off;
    rgb_t tuner_center_off;
    rgb_t tick;
    rgb_t tick_end;
    rgb_t dial_rim;
    rgb_t dial_skirt;
    rgb_t dial_cap;
    rgb_t toast_bg;
} kit_palette_t;

extern const kit_palette_t *kit_colors;
bool kit_update_theme(void);   // switches dark/light palette from pb.settings; returns true if changed

#define COLOR_BACKGROUND        (kit_colors->background)
#define COLOR_PANEL             (kit_colors->panel)
#define COLOR_PANEL_EDGE        (kit_colors->panel_edge)
#define COLOR_BOARD             (kit_colors->board)
#define COLOR_RAIL              (kit_colors->rail)
#define COLOR_RAIL_EDGE         (kit_colors->rail_edge)
#define COLOR_SHADOW            (kit_colors->shadow)
#define COLOR_CABLE             (kit_colors->cable)
#define COLOR_CABLE_CORE        (kit_colors->cable_core)
#define COLOR_PLUG              (kit_colors->plug)
#define COLOR_PLUG_BOOT         (kit_colors->plug_boot)
#define COLOR_SOCKET_RING       (kit_colors->socket_ring)
#define COLOR_SOCKET_HOLE       (kit_colors->socket_hole)
#define COLOR_JACK_BOX          (kit_colors->jack_box)
#define COLOR_JACK_BOX_EDGE     (kit_colors->jack_box_edge)
#define COLOR_CREAM             (kit_colors->cream)
#define COLOR_LABEL             (kit_colors->label)
#define COLOR_MUTED             (kit_colors->muted)
#define COLOR_DIM               (kit_colors->dim)
#define COLOR_HAIRLINE          (kit_colors->hairline)
#define COLOR_AMBER             (kit_colors->amber)
#define COLOR_AMBER_DIM         (kit_colors->amber_dim)
#define COLOR_LED_ON            (kit_colors->led_on)
#define COLOR_LED_GLOW          (kit_colors->led_glow)
#define COLOR_LED_OFF           (kit_colors->led_off)
#define COLOR_LED_BEZEL         (kit_colors->led_bezel)
#define COLOR_GREEN             (kit_colors->green)
#define COLOR_ENGAGED           (kit_colors->engaged)
#define COLOR_ENGAGED_BG        (kit_colors->engaged_bg)
#define COLOR_BYPASS_RED        (kit_colors->bypass_red)
#define COLOR_WARNING_BG        (kit_colors->warning_bg)
#define COLOR_WARNING_TEXT      (kit_colors->warning_text)
#define COLOR_SEGMENT_OFF       (kit_colors->segment_off)
#define COLOR_TUNER_CENTER_OFF  (kit_colors->tuner_center_off)
#define COLOR_MINI_KNOB         0x141719
#define COLOR_MINI_KNOB_POINTER 0xefe6d2
#define COLOR_FOOTSWITCH        0xb4bbc2
#define COLOR_FOOTSWITCH_HI     0xdfe3e6
#define COLOR_TICK              (kit_colors->tick)
#define COLOR_TICK_END          (kit_colors->tick_end)
#define COLOR_DIAL_RIM          (kit_colors->dial_rim)
#define COLOR_DIAL_SKIRT        (kit_colors->dial_skirt)
#define COLOR_DIAL_CAP          (kit_colors->dial_cap)
#define COLOR_TOAST_BG          (kit_colors->toast_bg)
#define COLOR_WHITE             0xffffff

// Centres of the four encoders' columns.
extern const float KNOB_X[4];

// The pedalboard strip's geometry (same numbers as the prototype's BOARD).
#define BOARD_TOP          32
#define BOARD_BOTTOM       146
#define BOARD_TILE_TOP     44
#define BOARD_TILE_HEIGHT  88
#define BOARD_CABLE_Y      64
#define BOARD_JUMPER_Y     36
#define BOARD_CARET_Y      134

// Builds a text style: TEXT_STYLE(font_mid, COLOR_CREAM, .align = ALIGN_RIGHT, .letter_spacing = 1)
#define TEXT_STYLE(font_name, text_color, ...) \
    ((text_style_t){ .font = &(font_name), .color = (text_color), __VA_ARGS__ })

// === Header, toast, soft keys ===
// crumbs: e.g. {"MENU", "PRESETS"}; the last one is bright, arrows between.
void kit_draw_header(const char *const *crumbs, int count);
// "02 CRUNCH" with an amber dot when edited, at x (align left or right), y = 17.
void kit_draw_preset_tag(float x, text_align_t align);
void kit_draw_toast(void);
void kit_draw_confetti(void);

// What an encoder does on this screen. NULL turn/press = not shown.
typedef struct {
    const char *turn;
    const char *press;
    bool highlight;     // amber text, e.g. while a confirm is armed
} soft_key_t;
// keys[i] NULL = that encoder does nothing here.
void kit_draw_soft_keys(const soft_key_t *const keys[4]);

// === The pedalboard strip (y 32-146) ===
typedef enum { BOARD_ITEM_IN, BOARD_ITEM_PEDAL, BOARD_ITEM_ADD, BOARD_ITEM_OUT } board_item_kind_t;
typedef struct { board_item_kind_t kind; int index; float x, width; } board_item_t;
typedef struct {
    board_item_t items[PB_MAX_PEDALS + 3];
    int item_count;
    int hidden_before, hidden_after;    // pedals on other pages
    bool empty;
} board_layout_t;
typedef struct {
    int focus;          // index the page is chosen around (use pb.selected on home)
    int caret;          // index to mark with the amber pointer, or -1
    int cursor;         // index to mark as the editor cursor, or -1
    bool add_slot;      // show a "+ ADD" tile after the last pedal
} board_options_t;
board_layout_t kit_board_layout(int count, int focus, bool add_slot);
board_layout_t kit_draw_board(board_options_t options);
void kit_draw_pedal_tile(const slot_t *slot, float x, float width);
void kit_draw_ladder(float x, float bottom, float width, int count, float segment_height, float level, bool clip);
// A dial like the encoder under it; fraction < 0 draws no pointer.
void kit_draw_dial(float cx, float cy, float fraction, rgb_t pointer_color, float radius);

// === Small helpers ===
uint32_t kit_now(void);                                  // pb.time_ms
bool kit_recently_turned(int knob, uint32_t within_ms);  // the prototype's recentlyTurned (default 1500)
rgb_t kit_shade(rgb_t color, float factor);              // darker (< 1) or lighter (> 1)
bool kit_is_light(rgb_t color);
void kit_point_at(float cx, float cy, float radius, float degrees, float *x, float *y);
float kit_knob_angle(float fraction);                    // -135 .. +135 degrees
// Copies text into out, cut short (no ellipsis) until it fits max_width.
void kit_fit_text(const char *text, float max_width, const font_t *font, float letter_spacing, char *out, size_t size);
// "01".."08"
void kit_preset_label(int index, char out[4]);

#endif /* KIT_H */
