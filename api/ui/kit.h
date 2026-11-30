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

// === Colours (same names as the prototype's COLOR) ===
#define COLOR_BACKGROUND    0x0b0d10
#define COLOR_PANEL         0x12171c
#define COLOR_PANEL_EDGE    0x1e252c
#define COLOR_BOARD         0x0f1317
#define COLOR_RAIL          0x151a20
#define COLOR_RAIL_EDGE     0x1d242b
#define COLOR_SHADOW        0x040506
#define COLOR_CABLE         0x3a424a
#define COLOR_CABLE_CORE    0x4b545d
#define COLOR_PLUG          0x8c959e
#define COLOR_PLUG_BOOT     0x262c32
#define COLOR_SOCKET_RING   0x59626b
#define COLOR_SOCKET_HOLE   0x050607
#define COLOR_JACK_BOX      0x1a1f25
#define COLOR_JACK_BOX_EDGE 0x272e36
#define COLOR_CREAM         0xefe6d2
#define COLOR_LABEL         0xb9ae97
#define COLOR_MUTED         0x77818c
#define COLOR_DIM           0x3a424b
#define COLOR_HAIRLINE      0x1a2027
#define COLOR_AMBER         0xffb23e
#define COLOR_AMBER_DIM     0xa8701f
#define COLOR_LED_ON        0xff3b30
#define COLOR_LED_GLOW      0x6e1a14
#define COLOR_LED_OFF       0x3a1613
#define COLOR_LED_BEZEL     0x16191c
#define COLOR_GREEN         0x8fd16a
#define COLOR_ENGAGED       0x6fcf7f
#define COLOR_BYPASS_RED    0xd8322a
#define COLOR_SEGMENT_OFF   0x20262d
#define COLOR_MINI_KNOB     0x141719
#define COLOR_FOOTSWITCH    0xb4bbc2
#define COLOR_FOOTSWITCH_HI 0xdfe3e6
#define COLOR_TICK          0x39414a
#define COLOR_TICK_END      0x5a636c
#define COLOR_DIAL_RIM      0x2b323a
#define COLOR_DIAL_SKIRT    0x171b20
#define COLOR_DIAL_CAP      0x23292f
#define COLOR_TOAST_BG      0x2a2110
#define COLOR_WHITE         0xffffff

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
bool kit_beat_lit(void);                                 // true for the first 90 ms of each beat
rgb_t kit_shade(rgb_t color, float factor);              // darker (< 1) or lighter (> 1)
bool kit_is_light(rgb_t color);
void kit_point_at(float cx, float cy, float radius, float degrees, float *x, float *y);
float kit_knob_angle(float fraction);                    // -135 .. +135 degrees
// Copies text into out, cut short (no ellipsis) until it fits max_width.
void kit_fit_text(const char *text, float max_width, const font_t *font, float letter_spacing, char *out, size_t size);
// "01".."08"
void kit_preset_label(int index, char out[4]);

#endif /* KIT_H */
