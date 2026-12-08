// The drawing engine: a list of shapes per frame, painted 16 rows at a time
// directly into a 16-bit RGB565 band buffer, sending only the 16 x 16 tiles
// that differ from what the display holds.
//
// Why this way:
//   - The display is fed at ~1.84–2.25 M pixels/s and refreshes itself every
//     ~14 ms, so anything that changes more than ~25,000 pixels at once shows
//     as a sweep. Sending only changed tiles keeps a knob turn to a few
//     thousand pixels without each screen having to track what changed.
//   - Painting directly into RGB565 (15 KB per 16-row band) halves memory
//     traffic, eliminates RGB888->RGB565 conversion, and doubles pixel
//     fingerprint throughput (32-bit word pairs).
//   - On a full-screen redraw (display_is_unknown or all bands dirty), the
//     entire 480 x 320 frame streams through a single display window instead of
//     20 separate window-setup stalls.
#include "gfx.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

// The whole file is optimised even in the firmware's Debug build: painting
// runs for every pixel of every changed tile. (Other compilers, like the Mac
// render check, ignore the pragma.)
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize ("O2")
#endif

#define MAX_SHAPES          768
#define MAX_POLYGON_POINTS  512
#define BAND_ROWS           16
#define TILE_SIZE           16
#define TILE_COLUMNS        (GFX_WIDTH / TILE_SIZE)     // 30
#define BAND_COUNT          (GFX_HEIGHT / BAND_ROWS)    // 20

typedef enum {
    SHAPE_RECT, SHAPE_ROUND_RECT, SHAPE_CIRCLE, SHAPE_RING, SHAPE_LINE, SHAPE_POLYGON, SHAPE_GLYPH,
} shape_kind_t;

// Ring arc classification stored in shape->point_count.
enum {
    RING_FULL   = 0,    // >= 360 deg
    RING_SMALL  = 1,    // <= 180 deg: inside iff c_start >= 0 && c_end <= 0
    RING_LARGE  = 2,    // >  180 deg: inside iff c_start >= 0 || c_end <= 0
};

// One thing to paint. Every byte is set (the struct is zeroed first), so two
// identical shapes have identical bytes and a band's fingerprint is stable.
typedef struct {
    uint8_t kind;
    uint8_t point_count;            // polygon vertex count, or RING_* mode for SHAPE_RING
    uint16_t first_point;           // polygon: index into polygon_points
    uint16_t color565;              // pre-converted RGB565
    uint16_t _pad;
    int16_t left, top, right, bottom;   // pixels it may touch: left <= x < right
    float numbers[8];               // the shape's own precomputed measurements
    const uint8_t *coverage;        // glyph: 4-bit coverage map
} shape_t;

static shape_t shapes[MAX_SHAPES];
static int shape_count;
static float polygon_points[MAX_POLYGON_POINTS][2];
static int polygon_point_count;

// Aligned to 4 bytes so tile_pixel_fingerprint() can hash 2 pixels per uint32_t load.
static uint16_t band_pixels[GFX_WIDTH * BAND_ROWS] __attribute__((aligned(4)));
static uint32_t tile_shapes_now[BAND_COUNT][TILE_COLUMNS];     // fingerprint of the shapes touching each tile
static uint32_t tile_shapes_shown[BAND_COUNT][TILE_COLUMNS];   // ... as of the last frame painted
static uint32_t tile_pixels_shown[BAND_COUNT][TILE_COLUMNS];   // fingerprint of the pixels the display holds
static bool display_is_unknown = true;

// Watch in the debugger: the last frame's work.
volatile uint32_t dbg_gfx_shapes;
volatile uint32_t dbg_gfx_tiles_painted;
volatile uint32_t dbg_gfx_pixels_sent;


// ============================================================================
// Small helpers
// ============================================================================

static inline float clamp01(float value) { return value < 0.0f ? 0.0f : value > 1.0f ? 1.0f : value; }

// fminf/fmaxf/sqrtf from the C library are full function calls on the M4
// (with NaN and errno handling); these compile to one or two FPU instructions.
static inline float min_float(float a, float b) { return a < b ? a : b; }
static inline float max_float(float a, float b) { return a > b ? a : b; }

static inline float square_root(float value)
{
#if defined(__ARM_ARCH_7EM__) && defined(__ARM_FP)    // the Cortex-M4F
    float result;
    __asm__("vsqrt.f32 %0, %1" : "=t"(result) : "t"(value));
    return result;
#else
    return sqrtf(value);
#endif
}

static inline int min_int(int a, int b) { return a < b ? a : b; }
static inline int max_int(int a, int b) { return a > b ? a : b; }

static uint32_t fnv1a(uint32_t hash, const void *bytes, size_t length)
{
    const uint8_t *data = bytes;
    for (size_t index = 0; index < length; index++) { hash = (hash ^ data[index]) * 16777619u; }
    return hash;
}

static inline uint32_t mix_in(uint32_t hash, uint32_t word) { return (hash ^ word) * 16777619u; }

static inline uint16_t to_rgb565(uint32_t rgb)
{
    return (uint16_t)(((rgb >> 8) & 0xF800u) | ((rgb >> 5) & 0x07E0u) | ((rgb >> 3) & 0x001Fu));
}

// Mixes RGB565 `color` over `under` by coverage 0..255 in 2 multiplies via
// SWAR channel spreading: 00000gggggg00000rrrrr000000bbbbb (0x07E0F81F).
// Additive form (fg*a + bg*(32-a)) guarantees zero cross-channel borrow/overflow.
static inline uint16_t mix565(uint16_t under, uint16_t color, uint32_t coverage)
{
    const uint32_t alpha = (coverage + 4u) >> 3;    // 0..32
    if (alpha == 0u)  { return under; }
    if (alpha >= 32u) { return color; }
    const uint32_t inv = 32u - alpha;
    const uint32_t bg = ((uint32_t)under | ((uint32_t)under << 16)) & 0x07E0F81Fu;
    const uint32_t fg = ((uint32_t)color | ((uint32_t)color << 16)) & 0x07E0F81Fu;
    const uint32_t res = ((fg * alpha + bg * inv) >> 5) & 0x07E0F81Fu;
    return (uint16_t)(res | (res >> 16));
}

// Fast 4-bit glyph alpha blend (amount 1..15 -> alpha 2..30 in 0..32 scale).
static inline uint16_t mix565_4bit(uint16_t under, uint16_t color, uint32_t amount)
{
    if (amount >= 15u) { return color; }
    const uint32_t alpha = (amount * 2u) + (amount >> 3);   // 2..31
    const uint32_t inv = 32u - alpha;
    const uint32_t bg = ((uint32_t)under | ((uint32_t)under << 16)) & 0x07E0F81Fu;
    const uint32_t fg = ((uint32_t)color | ((uint32_t)color << 16)) & 0x07E0F81Fu;
    const uint32_t res = ((fg * alpha + bg * inv) >> 5) & 0x07E0F81Fu;
    return (uint16_t)(res | (res >> 16));
}

// Adds a shape covering the box (x0, y0)-(x1, y1), grown by a pixel for the
// anti-aliased edge. Returns NULL when it falls fully off screen or the list is full.
static shape_t *add_shape(shape_kind_t kind, rgb_t color, float x0, float y0, float x1, float y1)
{
    const int left = max_int(0, (int)floorf(x0) - 1), top = max_int(0, (int)floorf(y0) - 1);
    const int right = min_int(GFX_WIDTH, (int)ceilf(x1) + 1), bottom = min_int(GFX_HEIGHT, (int)ceilf(y1) + 1);
    if (left >= right || top >= bottom || shape_count == MAX_SHAPES) { return NULL; }
    shape_t *shape = &shapes[shape_count++];
    memset(shape, 0, sizeof(*shape));
    shape->kind = (uint8_t)kind;
    shape->color565 = to_rgb565(color & 0xFFFFFFu);
    shape->left = (int16_t)left; shape->top = (int16_t)top;
    shape->right = (int16_t)right; shape->bottom = (int16_t)bottom;
    return shape;
}


// ============================================================================
// Describing a frame
// ============================================================================

void gfx_begin_frame(void)
{
    shape_count = 0;
    polygon_point_count = 0;
}

// numbers: x, y, width, height
void gfx_rect(float x, float y, float width, float height, rgb_t color)
{
    if (width <= 0.0f || height <= 0.0f) { return; }
    shape_t *shape = add_shape(SHAPE_RECT, color, x, y, x + width, y + height);
    if (!shape) { return; }
    shape->numbers[0] = x; shape->numbers[1] = y; shape->numbers[2] = width; shape->numbers[3] = height;
}

// numbers: centre x, centre y, half width, half height, corner radius
void gfx_round_rect(float x, float y, float width, float height, float radius, rgb_t color)
{
    if (width <= 0.0f || height <= 0.0f) { return; }
    shape_t *shape = add_shape(SHAPE_ROUND_RECT, color, x, y, x + width, y + height);
    if (!shape) { return; }
    const float largest_radius = min_float(width, height) / 2.0f;
    shape->numbers[0] = x + width / 2.0f; shape->numbers[1] = y + height / 2.0f;
    shape->numbers[2] = width / 2.0f; shape->numbers[3] = height / 2.0f;
    shape->numbers[4] = min_float(max_float(radius, 0.0f), largest_radius);
}

// numbers: centre x, centre y, radius
void gfx_circle(float cx, float cy, float radius, rgb_t color)
{
    if (radius <= 0.0f) { return; }
    shape_t *shape = add_shape(SHAPE_CIRCLE, color, cx - radius, cy - radius, cx + radius, cy + radius);
    if (!shape) { return; }
    shape->numbers[0] = cx; shape->numbers[1] = cy; shape->numbers[2] = radius;
}

// numbers: cx, cy, outer_r, inner_r, start_dx, start_dy, end_dx, end_dy
// point_count holds RING_FULL / RING_SMALL / RING_LARGE so painting needs no atan2f().
void gfx_ring(float cx, float cy, float outer_radius, float inner_radius, float from_degrees, float to_degrees, rgb_t color)
{
    if (to_degrees <= from_degrees || outer_radius <= inner_radius) { return; }
    shape_t *shape = add_shape(SHAPE_RING, color, cx - outer_radius, cy - outer_radius, cx + outer_radius, cy + outer_radius);
    if (!shape) { return; }
    const float sweep = min_float(to_degrees - from_degrees, 360.0f);
    shape->numbers[0] = cx; shape->numbers[1] = cy;
    shape->numbers[2] = outer_radius; shape->numbers[3] = max_float(inner_radius, 0.0f);
    if (sweep >= 360.0f) {
        shape->point_count = RING_FULL;
    } else {
        const float deg_to_rad = 3.14159265f / 180.0f;
        const float a0 = from_degrees * deg_to_rad;
        const float a1 = (from_degrees + sweep) * deg_to_rad;
        // 12 o'clock clockwise ray direction: (sin(a), -cos(a)).
        shape->numbers[4] = sinf(a0); shape->numbers[5] = -cosf(a0);
        shape->numbers[6] = sinf(a1); shape->numbers[7] = -cosf(a1);
        shape->point_count = (sweep > 180.0f) ? RING_LARGE : RING_SMALL;
    }
}

// numbers: x0, y0, ux, uy, length, half_width_plus_half (precomputed once, zero sqrt/div per pixel)
void gfx_line(float x0, float y0, float x1, float y1, float width, rgb_t color)
{
    if (width <= 0.0f || (x0 == x1 && y0 == y1)) { return; }
    const float half = width / 2.0f;
    shape_t *shape = add_shape(SHAPE_LINE, color, min_float(x0, x1) - half, min_float(y0, y1) - half,
                               max_float(x0, x1) + half, max_float(y0, y1) + half);
    if (!shape) { return; }
    const float dx = x1 - x0, dy = y1 - y0;
    const float length = square_root(dx * dx + dy * dy);
    const float inv_len = 1.0f / length;
    shape->numbers[0] = x0; shape->numbers[1] = y0;
    shape->numbers[2] = dx * inv_len; shape->numbers[3] = dy * inv_len;
    shape->numbers[4] = length; shape->numbers[5] = half + 0.5f;
}

void gfx_polygon(const float (*points)[2], int count, rgb_t color)
{
    if (count < 3 || count > 8 || polygon_point_count + count > MAX_POLYGON_POINTS) { return; }
    float x0 = points[0][0], y0 = points[0][1], x1 = x0, y1 = y0;
    for (int index = 1; index < count; index++) {
        x0 = min_float(x0, points[index][0]); x1 = max_float(x1, points[index][0]);
        y0 = min_float(y0, points[index][1]); y1 = max_float(y1, points[index][1]);
    }
    shape_t *shape = add_shape(SHAPE_POLYGON, color, x0, y0, x1, y1);
    if (!shape) { return; }
    shape->first_point = (uint16_t)polygon_point_count;
    shape->point_count = (uint8_t)count;
    // The points themselves go into the fingerprint through the numbers below
    // (a polygon's bytes would otherwise only hold an index into the pool).
    for (int index = 0; index < count; index++) {
        polygon_points[polygon_point_count + index][0] = points[index][0];
        polygon_points[polygon_point_count + index][1] = points[index][1];
        shape->numbers[index & 7] += points[index][0] * (float)(index + 1) + points[index][1] * (float)(index + 7);
    }
    polygon_point_count += count;
}

static const font_glyph_t *find_glyph(const font_t *font, unsigned char character)
{
    if (character < font->first_character || character > font->last_character) { return NULL; }
    const font_glyph_t *glyph = &font->glyphs[character - font->first_character];
    return glyph->advance_16ths ? glyph : NULL;
}

float gfx_measure(const char *text, const font_t *font, float letter_spacing)
{
    float width = 0.0f;
    for (const unsigned char *character = (const unsigned char *)text; *character; character++) {
        const font_glyph_t *glyph = find_glyph(font, *character);
        if (glyph) { width += (float)glyph->advance_16ths / 16.0f + letter_spacing; }
    }
    return width;
}

float gfx_text(const char *text, float x, float y, text_style_t style)
{
    const font_t *font = style.font;
    if (!font || !text) { return 0.0f; }
    const float width = gfx_measure(text, font, style.letter_spacing);
    float pen = x;
    if (style.align == ALIGN_CENTER) { pen -= width / 2.0f; }
    if (style.align == ALIGN_RIGHT)  { pen -= width; }
    float baseline = y;
    if (style.baseline == BASELINE_TOP)    { baseline += font->em_ascent; }
    if (style.baseline == BASELINE_MIDDLE) { baseline += font->em_middle; }
    const int baseline_row = (int)lroundf(baseline);
    const uint16_t color565 = to_rgb565(style.color & 0xFFFFFFu);

    for (const unsigned char *character = (const unsigned char *)text; *character; character++) {
        const font_glyph_t *glyph = find_glyph(font, *character);
        if (!glyph) { continue; }
        if (glyph->width && glyph->height) {
            const int glyph_left = (int)lroundf(pen) + glyph->left;
            const int glyph_top = baseline_row + glyph->top;
            // Glyph boxes are placed exactly, so no extra anti-alias margin.
            if (shape_count < MAX_SHAPES && glyph_left < GFX_WIDTH && glyph_top < GFX_HEIGHT &&
                glyph_left + glyph->width > 0 && glyph_top + glyph->height > 0) {
                shape_t *shape = &shapes[shape_count++];
                memset(shape, 0, sizeof(*shape));
                shape->kind = SHAPE_GLYPH;
                shape->color565 = color565;
                shape->left = (int16_t)glyph_left; shape->top = (int16_t)glyph_top;
                shape->right = (int16_t)(glyph_left + glyph->width); shape->bottom = (int16_t)(glyph_top + glyph->height);
                shape->coverage = &font->bitmaps[glyph->bitmap_offset];
            }
        }
        pen += (float)glyph->advance_16ths / 16.0f + style.letter_spacing;
    }
    return width;
}


// ============================================================================
// Painting: fast paths for every shape into RGB565 band_pixels
// ============================================================================

// Pixel centres are at (column + 0.5, row + 0.5).

static float rect_coverage(const shape_t *shape, float px, float py)
{
    const float *n = shape->numbers;
    const float across = clamp01(min_float(px + 0.5f, n[0] + n[2]) - max_float(px - 0.5f, n[0]));
    const float down = clamp01(min_float(py + 0.5f, n[1] + n[3]) - max_float(py - 0.5f, n[1]));
    return across * down;
}

static void paint_ring(const shape_t *shape, int band_top, int top, int bottom, int left, int right)
{
    const float *n = shape->numbers;
    const float cx = n[0], cy = n[1], outer_r = n[2], inner_r = n[3];
    const float outer_lim = outer_r + 0.5f;
    const float inner_lim = inner_r > 0.5f ? inner_r - 0.5f : 0.0f;
    const float outer_lim2 = outer_lim * outer_lim;
    const float inner_lim2 = inner_lim * inner_lim;
    const float sx = n[4], sy = n[5], ex = n[6], ey = n[7];
    const uint8_t mode = shape->point_count;
    const uint16_t color = shape->color565;

    for (int row = top; row < bottom; row++) {
        uint16_t *pixel = &band_pixels[(row - band_top) * GFX_WIDTH + left];
        const float dy = (float)row + 0.5f - cy;
        const float dy2 = dy * dy;
        for (int column = left; column < right; column++, pixel++) {
            const float dx = (float)column + 0.5f - cx;
            const float d2 = dx * dx + dy2;
            if (d2 >= outer_lim2 || d2 <= inner_lim2) { continue; }
            if (mode != RING_FULL) {
                const float c_start = sx * dy - sy * dx;
                const float c_end = ex * dy - ey * dx;
                const bool inside = (mode == RING_SMALL) ? (c_start >= 0.0f && c_end <= 0.0f)
                                                         : (c_start >= 0.0f || c_end <= 0.0f);
                if (!inside) { continue; }
            }
            const float dist = square_root(d2);
            const float radial = clamp01(outer_lim - dist) * clamp01(dist - inner_r + 0.5f);
            if (radial >= 1.0f) { *pixel = color; }
            else if (radial > 0.0f) { *pixel = mix565(*pixel, color, (uint32_t)(radial * 255.0f + 0.5f)); }
        }
    }
}

static void paint_line(const shape_t *shape, int band_top, int top, int bottom, int left, int right)
{
    const float *n = shape->numbers;
    const float x0 = n[0], y0 = n[1], ux = n[2], uy = n[3], length = n[4], side_lim = n[5];
    const uint16_t color = shape->color565;

    for (int row = top; row < bottom; row++) {
        uint16_t *pixel = &band_pixels[(row - band_top) * GFX_WIDTH + left];
        const float dy = (float)row + 0.5f - y0;
        const float along_y = dy * uy;
        const float across_y = -dy * ux;
        for (int column = left; column < right; column++, pixel++) {
            const float dx = (float)column + 0.5f - x0;
            const float across = fabsf(dx * uy + across_y);
            if (across >= side_lim) { continue; }
            const float along = dx * ux + along_y;
            if (along <= -0.5f || along >= length + 0.5f) { continue; }
            const float side = clamp01(side_lim - across);
            const float ends = clamp01(along + 0.5f) * clamp01(length - along + 0.5f);
            const float coverage = side * ends;
            if (coverage >= 1.0f) { *pixel = color; }
            else if (coverage > 0.0f) { *pixel = mix565(*pixel, color, (uint32_t)(coverage * 255.0f + 0.5f)); }
        }
    }
}

// Crossing-number test at four points inside the pixel.
static bool inside_polygon(const shape_t *shape, float x, float y)
{
    const float (*points)[2] = &polygon_points[shape->first_point];
    bool inside = false;
    for (int a = 0, b = shape->point_count - 1; a < shape->point_count; b = a++) {
        const float ax = points[a][0], ay = points[a][1], bx = points[b][0], by = points[b][1];
        if ((ay > y) != (by > y) && x < (bx - ax) * (y - ay) / (by - ay) + ax) { inside = !inside; }
    }
    return inside;
}

static void paint_polygon(const shape_t *shape, int band_top, int top, int bottom, int left, int right)
{
    const uint16_t color = shape->color565;
    for (int row = top; row < bottom; row++) {
        uint16_t *pixel = &band_pixels[(row - band_top) * GFX_WIDTH + left];
        const float py = (float)row + 0.5f;
        for (int column = left; column < right; column++, pixel++) {
            const float px = (float)column + 0.5f;
            int hits = inside_polygon(shape, px - 0.25f, py - 0.25f)
                     + inside_polygon(shape, px + 0.25f, py - 0.25f)
                     + inside_polygon(shape, px - 0.25f, py + 0.25f)
                     + inside_polygon(shape, px + 0.25f, py + 0.25f);
            if (hits == 4) { *pixel = color; }
            else if (hits > 0) { *pixel = mix565(*pixel, color, (uint32_t)(hits * 64)); }
        }
    }
}

// A rectangle whose edges sit on whole pixels covers its pixels fully: a plain fill.
static bool rect_is_pixel_aligned(const shape_t *shape)
{
    const float *n = shape->numbers;
    return n[0] == floorf(n[0]) && n[1] == floorf(n[1]) && n[2] == floorf(n[2]) && n[3] == floorf(n[3]);
}

static void fill_rows(int band_top, int top, int bottom, int left, int right, uint16_t color)
{
    const uint32_t pair = (uint32_t)color | ((uint32_t)color << 16);
    for (int row = top; row < bottom; row++) {
        uint16_t *pixel = &band_pixels[(row - band_top) * GFX_WIDTH + left];
        int count = right - left;
        if (count > 0 && ((uintptr_t)pixel & 2u)) { *pixel++ = color; count--; }
        uint32_t *words = (uint32_t *)pixel;
        while (count >= 2) { *words++ = pair; count -= 2; }
        if (count) { *(uint16_t *)words = color; }
    }
}

static void paint_glyph(const shape_t *shape, int band_top, int top, int bottom, int left, int right)
{
    const int glyph_width = shape->right - shape->left;
    const uint16_t color = shape->color565;
    for (int row = top; row < bottom; row++) {
        uint16_t *pixel = &band_pixels[(row - band_top) * GFX_WIDTH + left];
        uint32_t index = (uint32_t)(row - shape->top) * (uint32_t)glyph_width + (uint32_t)(left - shape->left);
        for (int column = left; column < right; column++, index++, pixel++) {
            const uint8_t two = shape->coverage[index >> 1];
            const uint32_t amount = (index & 1u) ? (two & 0x0Fu) : (two >> 4);
            if (amount) { *pixel = mix565_4bit(*pixel, color, amount); }
        }
    }
}

// Circles: pixels well inside are filled outright; only the rim needs the square root.
static void paint_circle(const shape_t *shape, int band_top, int top, int bottom, int left, int right)
{
    const float cx = shape->numbers[0], cy = shape->numbers[1], radius = shape->numbers[2];
    const float inside = radius > 0.5f ? (radius - 0.5f) * (radius - 0.5f) : 0.0f;
    const float outside = (radius + 0.5f) * (radius + 0.5f);
    const uint16_t color = shape->color565;

    for (int row = top; row < bottom; row++) {
        uint16_t *row_pixels = &band_pixels[(row - band_top) * GFX_WIDTH];
        const float dy = (float)row + 0.5f - cy;
        const float dy2 = dy * dy;
        int full_from = right, full_to = right;
        if (inside > dy2) {
            const float half_chord = square_root(inside - dy2);
            full_from = max_int(left, (int)ceilf(cx - half_chord - 0.5f));
            full_to = min_int(right, (int)floorf(cx + half_chord - 0.5f) + 1);
            for (int column = full_from; column < full_to; column++) { row_pixels[column] = color; }
        }
        for (int column = left; column < right; column++) {
            if (column == full_from && full_to > full_from) { column = full_to - 1; continue; }
            const float dx = (float)column + 0.5f - cx;
            const float distance_squared = dx * dx + dy2;
            if (distance_squared >= outside) { continue; }
            if (distance_squared <= inside) { row_pixels[column] = color; continue; }
            const float coverage = clamp01(radius + 0.5f - square_root(distance_squared));
            row_pixels[column] = mix565(row_pixels[column], color, (uint32_t)(coverage * 255.0f + 0.5f));
        }
    }
}

// Rounded rectangles: fill every solid horizontal interior span outright (including
// between the top/bottom rounded corners!), and only compute sqrtf inside the tiny
// corner squares (qx > 0 && qy > 0).
static void paint_round_rect(const shape_t *shape, int band_top, int top, int bottom, int left, int right)
{
    const float *n = shape->numbers;
    const float cx = n[0], cy = n[1], half_width = n[2], half_height = n[3], radius = n[4];
    const float inner_hw = half_width - radius;
    const float inner_hh = half_height - radius;
    const float r_in = radius > 0.5f ? radius - 0.5f : 0.0f;
    const float r_in2 = r_in * r_in;
    const float r_out = radius + 0.5f;
    const float r_out2 = r_out * r_out;
    const uint16_t color = shape->color565;

    for (int row = top; row < bottom; row++) {
        uint16_t *row_pixels = &band_pixels[(row - band_top) * GFX_WIDTH];
        const float py = (float)row + 0.5f;
        const float dist_y = py > cy ? py - cy : cy - py;
        const float qy = dist_y - inner_hh;

        // Compute the solid interior horizontal span for this row.
        int full_from = right, full_to = right;
        if (qy <= 0.0f && half_height - dist_y >= 0.5f) {
            const float span = half_width - 0.5f;
            full_from = max_int(left, (int)ceilf(cx - span - 0.5f));
            full_to = min_int(right, (int)floorf(cx + span - 0.5f) + 1);
        } else if (qy > 0.0f && qy <= r_in) {
            const float chord = square_root(r_in2 - qy * qy);
            const float span = inner_hw + chord;
            full_from = max_int(left, (int)ceilf(cx - span - 0.5f));
            full_to = min_int(right, (int)floorf(cx + span - 0.5f) + 1);
        }
        for (int column = full_from; column < full_to; column++) { row_pixels[column] = color; }

        // Only the remaining edge/corner pixels need coverage math.
        const float qy2 = qy > 0.0f ? qy * qy : 0.0f;
        for (int column = left; column < right; column++) {
            if (column == full_from && full_to > full_from) { column = full_to - 1; continue; }
            const float px = (float)column + 0.5f;
            const float qx = (px > cx ? px - cx : cx - px) - inner_hw;
            float coverage;
            if (qx > 0.0f && qy > 0.0f) {
                const float d2 = qx * qx + qy2;
                if (d2 >= r_out2) { continue; }
                if (d2 <= r_in2) { row_pixels[column] = color; continue; }
                coverage = clamp01(r_out - square_root(d2));
            } else {
                // Straight edge (top, bottom, left, or right): zero sqrtf needed.
                coverage = clamp01(0.5f - max_float(qx, qy) + radius);
            }
            if (coverage >= 1.0f) { row_pixels[column] = color; }
            else if (coverage > 0.0f) { row_pixels[column] = mix565(row_pixels[column], color, (uint32_t)(coverage * 255.0f + 0.5f)); }
        }
    }
}

static void paint_rect_aa(const shape_t *shape, int band_top, int top, int bottom, int left, int right)
{
    const uint16_t color = shape->color565;
    for (int row = top; row < bottom; row++) {
        uint16_t *pixel = &band_pixels[(row - band_top) * GFX_WIDTH + left];
        const float py = (float)row + 0.5f;
        for (int column = left; column < right; column++, pixel++) {
            const float coverage = rect_coverage(shape, (float)column + 0.5f, py);
            if (coverage >= 1.0f) { *pixel = color; }
            else if (coverage > 0.0f) { *pixel = mix565(*pixel, color, (uint32_t)(coverage * 255.0f + 0.5f)); }
        }
    }
}

// Paints the part of `shape` inside the band starting at band_top and the
// columns from_x .. to_x - 1.
static void paint_shape(const shape_t *shape, int band_top, int from_x, int to_x)
{
    int top = max_int(shape->top, band_top), bottom = min_int(shape->bottom, band_top + BAND_ROWS);
    int left = max_int(shape->left, from_x), right = min_int(shape->right, to_x);
    if (top >= bottom || left >= right) { return; }

    switch (shape->kind) {
    case SHAPE_GLYPH:      paint_glyph(shape, band_top, top, bottom, left, right); return;
    case SHAPE_CIRCLE:     paint_circle(shape, band_top, top, bottom, left, right); return;
    case SHAPE_ROUND_RECT: paint_round_rect(shape, band_top, top, bottom, left, right); return;
    case SHAPE_LINE:       paint_line(shape, band_top, top, bottom, left, right); return;
    case SHAPE_RING:       paint_ring(shape, band_top, top, bottom, left, right); return;
    case SHAPE_POLYGON:    paint_polygon(shape, band_top, top, bottom, left, right); return;
    case SHAPE_RECT:
        if (rect_is_pixel_aligned(shape)) {
            const float *n = shape->numbers;
            top = max_int(top, (int)n[1]); bottom = min_int(bottom, (int)(n[1] + n[3]));
            left = max_int(left, (int)n[0]); right = min_int(right, (int)(n[0] + n[2]));
            if (top < bottom && left < right) { fill_rows(band_top, top, bottom, left, right, shape->color565); }
            return;
        }
        paint_rect_aa(shape, band_top, top, bottom, left, right);
        return;
    default:
        return;
    }
}


// ============================================================================
// Finishing a frame: paint the bands that changed, send the tiles that changed
// ============================================================================

static uint32_t shape_fingerprint(const shape_t *shape)
{
    uint32_t hash = mix_in(2166136261u, (uint32_t)shape->kind | ((uint32_t)shape->point_count << 8));
    hash = fnv1a(hash, &shape->color565, sizeof(*shape) - offsetof(shape_t, color565));
    if (shape->kind == SHAPE_POLYGON) {
        hash = fnv1a(hash, &polygon_points[shape->first_point], sizeof(float) * 2 * shape->point_count);
    }
    return hash;
}

static void fingerprint_tiles(void)
{
    for (int band = 0; band < BAND_COUNT; band++) {
        for (int column = 0; column < TILE_COLUMNS; column++) { tile_shapes_now[band][column] = 2166136261u; }
    }
    for (int index = 0; index < shape_count; index++) {
        const shape_t *shape = &shapes[index];
        const uint32_t fingerprint = shape_fingerprint(shape);
        const int b0 = shape->top / BAND_ROWS, b1 = (shape->bottom - 1) / BAND_ROWS;
        const int c0 = shape->left / TILE_SIZE, c1 = (shape->right - 1) / TILE_SIZE;
        for (int band = b0; band <= b1; band++) {
            for (int column = c0; column <= c1; column++) {
                tile_shapes_now[band][column] = mix_in(tile_shapes_now[band][column], fingerprint);
            }
        }
    }
}

// Hashes two RGB565 pixels per uint32_t load (128 multiplies per tile instead of 256).
static uint32_t tile_pixel_fingerprint(int column)
{
    uint32_t hash = 2166136261u;
    const int x = column * TILE_SIZE;
    for (int row = 0; row < BAND_ROWS; row++) {
        const uint32_t *words = (const uint32_t *)&band_pixels[row * GFX_WIDTH + x];
        for (int i = 0; i < TILE_SIZE / 2; i++) { hash = mix_in(hash, words[i]); }
    }
    return hash;
}

// Sends tiles first..last-1 of the band directly from RGB565 band_pixels.
static uint32_t send_tiles(int band, int first_tile, int last_tile)
{
    const int x = first_tile * TILE_SIZE, width = (last_tile - first_tile) * TILE_SIZE;
    gfx_backend_begin_window(x, band * BAND_ROWS, width, BAND_ROWS);
    if (width == GFX_WIDTH) {
        gfx_backend_send_pixels(band_pixels, (uint32_t)(GFX_WIDTH * BAND_ROWS));
    } else {
        for (int row = 0; row < BAND_ROWS; row++) {
            gfx_backend_send_pixels(&band_pixels[row * GFX_WIDTH + x], (uint32_t)width);
        }
    }
    gfx_backend_end_window();
    return (uint32_t)(width * BAND_ROWS);
}

static void paint_band_span(int band_top, int from_x, int to_x)
{
    const int band_bottom = band_top + BAND_ROWS;
    for (int index = 0; index < shape_count; index++) {
        const shape_t *shape = &shapes[index];
        if (shape->bottom <= band_top || shape->top >= band_bottom) { continue; }
        if (shape->right <= from_x || shape->left >= to_x) { continue; }
        paint_shape(shape, band_top, from_x, to_x);
    }
}

static uint32_t paint_and_send(int band, int first_tile, int last_tile)
{
    const int band_top = band * BAND_ROWS, from_x = first_tile * TILE_SIZE, to_x = last_tile * TILE_SIZE;
    paint_band_span(band_top, from_x, to_x);

    uint32_t pixels_sent = 0;
    int run_start = -1;
    for (int column = first_tile; column <= last_tile; column++) {
        bool differs = false;
        if (column < last_tile) {
            const uint32_t pixels = tile_pixel_fingerprint(column);
            differs = display_is_unknown || pixels != tile_pixels_shown[band][column];
            tile_pixels_shown[band][column] = pixels;
            tile_shapes_shown[band][column] = tile_shapes_now[band][column];
        }
        if (differs && run_start < 0) { run_start = column; }
        if (!differs && run_start >= 0) { pixels_sent += send_tiles(band, run_start, column); run_start = -1; }
    }
    return pixels_sent;
}

uint32_t gfx_finish_frame(void)
{
    fingerprint_tiles();
    uint32_t pixels_sent = 0, tiles_painted = 0;

    // Full-screen fast path: when every band is invalidated, open ONE 480x320
    // display window and stream each 16-row band contiguously (saves 19 window
    // setup stalls and skips per-tile diff checks while still recording hashes).
    if (display_is_unknown) {
        gfx_backend_begin_window(0, 0, GFX_WIDTH, GFX_HEIGHT);
        for (int band = 0; band < BAND_COUNT; band++) {
            paint_band_span(band * BAND_ROWS, 0, GFX_WIDTH);
            for (int column = 0; column < TILE_COLUMNS; column++) {
                tile_pixels_shown[band][column] = tile_pixel_fingerprint(column);
                tile_shapes_shown[band][column] = tile_shapes_now[band][column];
            }
            gfx_backend_send_pixels(band_pixels, (uint32_t)(GFX_WIDTH * BAND_ROWS));
            tiles_painted += TILE_COLUMNS;
            pixels_sent += (uint32_t)(GFX_WIDTH * BAND_ROWS);
        }
        gfx_backend_end_window();
        display_is_unknown = false;
        dbg_gfx_shapes = (uint32_t)shape_count;
        dbg_gfx_tiles_painted = tiles_painted;
        dbg_gfx_pixels_sent = pixels_sent;
        return pixels_sent;
    }

    for (int band = 0; band < BAND_COUNT; band++) {
        int run_start = -1;
        for (int column = 0; column <= TILE_COLUMNS; column++) {
            const bool changed = column < TILE_COLUMNS &&
                                 tile_shapes_now[band][column] != tile_shapes_shown[band][column];
            if (changed) { tiles_painted++; }
            if (changed && run_start < 0) { run_start = column; }
            if (!changed && run_start >= 0) { pixels_sent += paint_and_send(band, run_start, column); run_start = -1; }
        }
    }
    dbg_gfx_shapes = (uint32_t)shape_count;
    dbg_gfx_tiles_painted = tiles_painted;
    dbg_gfx_pixels_sent = pixels_sent;
    return pixels_sent;
}

void gfx_invalidate(void)
{
    display_is_unknown = true;
}
