#ifndef GFX_H
#define GFX_H

// Drawing for the screen. A screen draws its whole frame with these calls
// every time; nothing is sent while it does. gfx_finish_frame() then paints the
// frame 16 rows at a time, compares each 16 x 16 tile with what the display
// already shows, and sends only the tiles that changed. So a screen never has
// to work out what changed, and an unchanged frame costs nothing on the bus.
//
// Coordinates are pixels with (0, 0) at the top-left of the 480 x 320 screen;
// they may be fractions (shapes are anti-aliased). Colours are 0xRRGGBB.
// Angles: 0 degrees = 12 o'clock, increasing clockwise.

#include <stdbool.h>
#include <stdint.h>

#include "fonts.h"
#include "../pedalboard/pedalboard.h"   // rgb_t

#define GFX_WIDTH  480
#define GFX_HEIGHT 320

typedef enum { ALIGN_LEFT, ALIGN_CENTER, ALIGN_RIGHT } text_align_t;
typedef enum { BASELINE_ALPHABETIC, BASELINE_TOP, BASELINE_MIDDLE } text_baseline_t;

typedef struct {
    const font_t *font;
    rgb_t color;
    text_align_t align;             // default ALIGN_LEFT
    text_baseline_t baseline;       // default BASELINE_ALPHABETIC
    float letter_spacing;           // extra pixels after each character
} text_style_t;

void gfx_begin_frame(void);
void gfx_rect(float x, float y, float width, float height, rgb_t color);
void gfx_round_rect(float x, float y, float width, float height, float radius, rgb_t color);
void gfx_circle(float cx, float cy, float radius, rgb_t color);
// A band of a ring between two radii, from one angle to another.
void gfx_ring(float cx, float cy, float outer_radius, float inner_radius,
              float from_degrees, float to_degrees, rgb_t color);
// A straight line `width` pixels thick with square ends.
void gfx_line(float x0, float y0, float x1, float y1, float width, rgb_t color);
// A filled polygon of up to 8 points, as {x, y} pairs.
void gfx_polygon(const float (*points)[2], int count, rgb_t color);
// Returns the text's width. Special characters: see GLYPH_* in fonts.h.
float gfx_text(const char *text, float x, float y, text_style_t style);
float gfx_measure(const char *text, const font_t *font, float letter_spacing);

// Paints and sends what changed. Returns the number of pixels sent.
uint32_t gfx_finish_frame(void);
// Forget what the display shows, so the next frame is sent in full.
void gfx_invalidate(void);

// Where finished pixels go: the display driver on the pedal.
void gfx_backend_begin_window(int x, int y, int width, int height);
void gfx_backend_send_pixels(const uint16_t *pixels, uint32_t count);
void gfx_backend_end_window(void);

#endif /* GFX_H */
