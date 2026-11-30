// The drawing engine: a list of shapes per frame, painted 16 rows at a time,
// and only the 16 x 16 tiles that differ from what the display shows get sent.
//
// Why this way:
//   - The display is fed at about 1.84 M pixels/s and refreshes itself every
//     ~14 ms, so anything that changes more than ~25,000 pixels at once shows
//     as a sweep. Sending only changed tiles keeps a knob turn to a few
//     thousand pixels without each screen having to track what changed.
//   - A whole 480 x 320 frame would need 300 KB of RAM, so frames are painted
//     16 rows at a time (30 KB). And painting is the expensive part, so only
//     tiles whose shapes changed get painted at all: every tile keeps a
//     fingerprint of the shapes that touch it, and a tile whose fingerprint
//     matches last frame's is left alone.
//
// Shapes are anti-aliased: each pixel gets the fraction of it the shape
// covers, mixed over what is below, like the browser draws the prototype.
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

// One thing to paint. Every byte is set (the struct is zeroed first), so two
// identical shapes have identical bytes and a band's fingerprint is stable.
typedef struct {
    uint8_t kind;
    uint8_t point_count;            // polygon
    uint16_t first_point;           // polygon: index into polygon_points
    rgb_t color;
    int16_t left, top, right, bottom;   // pixels it may touch: left <= x < right
    float numbers[7];               // the shape's own measurements, see each gfx_* function
    const uint8_t *coverage;        // glyph: 4-bit coverage map
} shape_t;

static shape_t shapes[MAX_SHAPES];
static int shape_count;
static float polygon_points[MAX_POLYGON_POINTS][2];
static int polygon_point_count;

static uint32_t band_pixels[GFX_WIDTH * BAND_ROWS];       // 0x00RRGGBB
static uint16_t line_pixels[GFX_WIDTH];                  // one row, as RGB565, for sending
static uint32_t shape_fingerprints[MAX_SHAPES];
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
static int min_int(int a, int b) { return a < b ? a : b; }
static int max_int(int a, int b) { return a > b ? a : b; }

static uint32_t fnv1a(uint32_t hash, const void *bytes, size_t length)
{
    const uint8_t *data = bytes;
    for (size_t index = 0; index < length; index++) { hash = (hash ^ data[index]) * 16777619u; }
    return hash;
}

static inline uint32_t mix_in(uint32_t hash, uint32_t word) { return (hash ^ word) * 16777619u; }

static uint16_t to_rgb565(uint32_t rgb)
{
    return (uint16_t)(((rgb >> 8) & 0xF800) | ((rgb >> 5) & 0x07E0) | ((rgb >> 3) & 0x001F));
}

// Mixes `color` over `under` by coverage 0..255.
static uint32_t mix(uint32_t under, uint32_t color, uint32_t coverage)
{
    if (coverage >= 255) { return color; }
    // Red and blue are mixed together in one multiply (they sit 16 bits apart),
    // green on its own; >> 8 stands in for / 255, close enough for 8-bit colour.
    const uint32_t amount = coverage + (coverage >> 7);      // 0..256
    const uint32_t keep = 256 - amount;
    const uint32_t red_blue = (((color & 0xFF00FF) * amount + (under & 0xFF00FF) * keep) >> 8) & 0xFF00FF;
    const uint32_t green = (((color & 0x00FF00) * amount + (under & 0x00FF00) * keep) >> 8) & 0x00FF00;
    return red_blue | green;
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
    shape->color = color & 0xFFFFFF;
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

// numbers: centre x, centre y, outer radius, inner radius, from degrees, sweep degrees
void gfx_ring(float cx, float cy, float outer_radius, float inner_radius, float from_degrees, float to_degrees, rgb_t color)
{
    if (to_degrees <= from_degrees || outer_radius <= inner_radius) { return; }
    shape_t *shape = add_shape(SHAPE_RING, color, cx - outer_radius, cy - outer_radius, cx + outer_radius, cy + outer_radius);
    if (!shape) { return; }
    float from = fmodf(from_degrees, 360.0f);
    if (from < 0.0f) { from += 360.0f; }
    shape->numbers[0] = cx; shape->numbers[1] = cy;
    shape->numbers[2] = outer_radius; shape->numbers[3] = max_float(inner_radius, 0.0f);
    shape->numbers[4] = from; shape->numbers[5] = min_float(to_degrees - from_degrees, 360.0f);
}

// numbers: start x, start y, end x, end y, width
void gfx_line(float x0, float y0, float x1, float y1, float width, rgb_t color)
{
    if (width <= 0.0f || (x0 == x1 && y0 == y1)) { return; }
    const float half = width / 2.0f;
    shape_t *shape = add_shape(SHAPE_LINE, color, min_float(x0, x1) - half, min_float(y0, y1) - half,
                               max_float(x0, x1) + half, max_float(y0, y1) + half);
    if (!shape) { return; }
    shape->numbers[0] = x0; shape->numbers[1] = y0; shape->numbers[2] = x1; shape->numbers[3] = y1;
    shape->numbers[4] = width;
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
        shape->numbers[index % 7] += points[index][0] * (float)(index + 1) + points[index][1] * (float)(index + 7);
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
                shape->color = style.color & 0xFFFFFF;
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
// Painting: how much of each pixel a shape covers
// ============================================================================

// Pixel centres are at (column + 0.5, row + 0.5).

static float rect_coverage(const shape_t *shape, float px, float py)
{
    const float *n = shape->numbers;
    const float across = clamp01(min_float(px + 0.5f, n[0] + n[2]) - max_float(px - 0.5f, n[0]));
    const float down = clamp01(min_float(py + 0.5f, n[1] + n[3]) - max_float(py - 0.5f, n[1]));
    return across * down;
}

static float round_rect_coverage(const shape_t *shape, float px, float py)
{
    const float *n = shape->numbers;
    const float radius = n[4];
    const float qx = fabsf(px - n[0]) - (n[2] - radius), qy = fabsf(py - n[1]) - (n[3] - radius);
    const float outside = square_root(max_float(qx, 0.0f) * max_float(qx, 0.0f) + max_float(qy, 0.0f) * max_float(qy, 0.0f));
    const float distance = outside + min_float(max_float(qx, qy), 0.0f) - radius;
    return clamp01(0.5f - distance);
}

static float circle_coverage(const shape_t *shape, float px, float py)
{
    const float *n = shape->numbers;
    const float dx = px - n[0], dy = py - n[1];
    return clamp01(n[2] + 0.5f - square_root(dx * dx + dy * dy));
}

static float ring_coverage(const shape_t *shape, float px, float py)
{
    const float *n = shape->numbers;
    const float dx = px - n[0], dy = py - n[1];
    const float distance = square_root(dx * dx + dy * dy);
    const float radial = clamp01(n[2] + 0.5f - distance) * clamp01(distance - n[3] + 0.5f);
    if (radial <= 0.0f || n[5] >= 360.0f) { return radial; }
    // Angle from 12 o'clock, clockwise, in degrees.
    float angle = atan2f(dx, -dy) * (180.0f / 3.14159265f);
    if (angle < 0.0f) { angle += 360.0f; }
    float into = angle - n[4];
    if (into < 0.0f) { into += 360.0f; }
    return into <= n[5] ? radial : 0.0f;
}

static float line_coverage(const shape_t *shape, float px, float py)
{
    const float *n = shape->numbers;
    const float dx = n[2] - n[0], dy = n[3] - n[1];
    const float length = square_root(dx * dx + dy * dy);
    const float ux = dx / length, uy = dy / length;
    const float along = (px - n[0]) * ux + (py - n[1]) * uy;
    const float across = fabsf((px - n[0]) * uy - (py - n[1]) * ux);
    const float side = clamp01(n[4] / 2.0f + 0.5f - across);
    const float ends = clamp01(along + 0.5f) * clamp01(length - along + 0.5f);
    return side * ends;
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

static float polygon_coverage(const shape_t *shape, float px, float py)
{
    int hits = 0;
    hits += inside_polygon(shape, px - 0.25f, py - 0.25f);
    hits += inside_polygon(shape, px + 0.25f, py - 0.25f);
    hits += inside_polygon(shape, px - 0.25f, py + 0.25f);
    hits += inside_polygon(shape, px + 0.25f, py + 0.25f);
    return (float)hits / 4.0f;
}

static float shape_coverage(const shape_t *shape, float px, float py)
{
    switch (shape->kind) {
    case SHAPE_RECT:       return rect_coverage(shape, px, py);
    case SHAPE_ROUND_RECT: return round_rect_coverage(shape, px, py);
    case SHAPE_CIRCLE:     return circle_coverage(shape, px, py);
    case SHAPE_RING:       return ring_coverage(shape, px, py);
    case SHAPE_LINE:       return line_coverage(shape, px, py);
    case SHAPE_POLYGON:    return polygon_coverage(shape, px, py);
    default:               return 0.0f;
    }
}

// Paints the rows of `shape` that fall inside the band starting at band_top.
// A rectangle whose edges sit on whole pixels covers its pixels fully: a plain fill.
static bool rect_is_pixel_aligned(const shape_t *shape)
{
    const float *n = shape->numbers;
    return n[0] == floorf(n[0]) && n[1] == floorf(n[1]) && n[2] == floorf(n[2]) && n[3] == floorf(n[3]);
}

static void fill_rows(int band_top, int top, int bottom, int left, int right, rgb_t color)
{
    for (int row = top; row < bottom; row++) {
        uint32_t *pixel = &band_pixels[(row - band_top) * GFX_WIDTH + left];
        for (int column = left; column < right; column++) { *pixel++ = color; }
    }
}

static void paint_glyph(const shape_t *shape, int band_top, int top, int bottom, int left, int right)
{
    const int glyph_width = shape->right - shape->left;
    for (int row = top; row < bottom; row++) {
        uint32_t *pixel = &band_pixels[(row - band_top) * GFX_WIDTH + left];
        uint32_t index = (uint32_t)(row - shape->top) * (uint32_t)glyph_width + (uint32_t)(left - shape->left);
        for (int column = left; column < right; column++, index++, pixel++) {
            const uint8_t two = shape->coverage[index / 2];
            const uint32_t amount = (index & 1u) ? (two & 0x0Fu) : (two >> 4);
            if (amount) { *pixel = mix(*pixel, shape->color, amount * 17u); }
        }
    }
}

// Circles: pixels well inside are filled outright; only the rim needs the square root.
static void paint_circle(const shape_t *shape, int band_top, int top, int bottom, int left, int right)
{
    const float cx = shape->numbers[0], cy = shape->numbers[1], radius = shape->numbers[2];
    const float inside = radius > 0.5f ? (radius - 0.5f) * (radius - 0.5f) : 0.0f;
    const float outside = (radius + 0.5f) * (radius + 0.5f);
    for (int row = top; row < bottom; row++) {
        uint32_t *row_pixels = &band_pixels[(row - band_top) * GFX_WIDTH];
        const float dy = (float)row + 0.5f - cy;
        // Columns whose centres are inside radius - 0.5 are fully covered.
        int full_from = right, full_to = right;
        if (inside > dy * dy) {
            const float half_chord = square_root(inside - dy * dy);
            full_from = max_int(left, (int)ceilf(cx - half_chord - 0.5f));
            full_to = min_int(right, (int)floorf(cx + half_chord - 0.5f) + 1);
            for (int column = full_from; column < full_to; column++) { row_pixels[column] = shape->color; }
        }
        for (int column = left; column < right; column++) {
            if (column == full_from && full_to > full_from) { column = full_to - 1; continue; }
            uint32_t *pixel = &row_pixels[column];
            const float dx = (float)column + 0.5f - cx;
            const float distance_squared = dx * dx + dy * dy;
            if (distance_squared >= outside) { continue; }
            if (distance_squared <= inside) { *pixel = shape->color; continue; }
            const float coverage = clamp01(radius + 0.5f - square_root(distance_squared));
            *pixel = mix(*pixel, shape->color, (uint32_t)(coverage * 255.0f + 0.5f));
        }
    }
}

// Rounded rectangles: away from the corners only the straight edges matter.
static void paint_round_rect(const shape_t *shape, int band_top, int top, int bottom, int left, int right)
{
    const float *n = shape->numbers;
    const float cx = n[0], cy = n[1], half_width = n[2], half_height = n[3], radius = n[4];
    for (int row = top; row < bottom; row++) {
        uint32_t *row_pixels = &band_pixels[(row - band_top) * GFX_WIDTH];
        const float py = (float)row + 0.5f;
        const float distance_from_centre = py > cy ? py - cy : cy - py;
        const float qy = distance_from_centre - (half_height - radius);
        // A row clear of the corners and at least half a pixel inside the top
        // and bottom edges is fully covered between the side edges.
        int full_from = right, full_to = right;
        if (qy <= 0.0f && half_height - distance_from_centre >= 0.5f) {
            const float inner_half_width = half_width - 0.5f;
            full_from = max_int(left, (int)ceilf(cx - inner_half_width - 0.5f));
            full_to = min_int(right, (int)floorf(cx + inner_half_width - 0.5f) + 1);
            for (int column = full_from; column < full_to; column++) { row_pixels[column] = shape->color; }
        }
        for (int column = left; column < right; column++) {
            if (column == full_from && full_to > full_from) { column = full_to - 1; continue; }
            uint32_t *pixel = &row_pixels[column];
            const float px = (float)column + 0.5f;
            const float qx = (px > cx ? px - cx : cx - px) - (half_width - radius);
            float coverage;
            if (qx <= 0.0f && qy <= 0.0f) {
                // Between the corners: distance to the nearer straight edge.
                coverage = clamp01(0.5f - max_float(qx, qy) + radius);
            } else {
                coverage = round_rect_coverage(shape, px, py);
            }
            if (coverage >= 1.0f) { *pixel = shape->color; }
            else if (coverage > 0.0f) { *pixel = mix(*pixel, shape->color, (uint32_t)(coverage * 255.0f + 0.5f)); }
        }
    }
}

static void paint_by_coverage(const shape_t *shape, int band_top, int top, int bottom, int left, int right)
{
    for (int row = top; row < bottom; row++) {
        uint32_t *pixel = &band_pixels[(row - band_top) * GFX_WIDTH + left];
        const float py = (float)row + 0.5f;
        for (int column = left; column < right; column++, pixel++) {
            const float coverage = shape_coverage(shape, (float)column + 0.5f, py);
            if (coverage >= 1.0f) { *pixel = shape->color; }
            else if (coverage > 0.0f) { *pixel = mix(*pixel, shape->color, (uint32_t)(coverage * 255.0f + 0.5f)); }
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
    case SHAPE_GLYPH:  paint_glyph(shape, band_top, top, bottom, left, right); return;
    case SHAPE_CIRCLE: paint_circle(shape, band_top, top, bottom, left, right); return;
    case SHAPE_ROUND_RECT: paint_round_rect(shape, band_top, top, bottom, left, right); return;
    case SHAPE_RECT:
        if (rect_is_pixel_aligned(shape)) {
            // The box was grown by a pixel for anti-aliasing; an aligned rect doesn't need it.
            const float *n = shape->numbers;
            top = max_int(top, (int)n[1]); bottom = min_int(bottom, (int)(n[1] + n[3]));
            left = max_int(left, (int)n[0]); right = min_int(right, (int)(n[0] + n[2]));
            if (top < bottom && left < right) { fill_rows(band_top, top, bottom, left, right, shape->color); }
            return;
        }
        paint_by_coverage(shape, band_top, top, bottom, left, right);
        return;
    default:
        paint_by_coverage(shape, band_top, top, bottom, left, right);
        return;
    }
}


// ============================================================================
// Finishing a frame: paint the bands that changed, send the tiles that changed
// ============================================================================

// A shape's fingerprint: everything that decides its pixels. (A polygon's
// index into the point pool is left out; its points go in instead.)
static uint32_t shape_fingerprint(const shape_t *shape)
{
    uint32_t hash = mix_in(2166136261u, (uint32_t)shape->kind | ((uint32_t)shape->point_count << 8));
    hash = fnv1a(hash, &shape->color, sizeof(*shape) - offsetof(shape_t, color));
    if (shape->kind == SHAPE_POLYGON) {
        hash = fnv1a(hash, &polygon_points[shape->first_point], sizeof(float) * 2 * shape->point_count);
    }
    return hash;
}

// For every tile, a fingerprint of the shapes that touch it, in drawing order.
static void fingerprint_tiles(void)
{
    for (int band = 0; band < BAND_COUNT; band++) {
        for (int column = 0; column < TILE_COLUMNS; column++) { tile_shapes_now[band][column] = 2166136261u; }
    }
    for (int index = 0; index < shape_count; index++) {
        const shape_t *shape = &shapes[index];
        const uint32_t fingerprint = shape_fingerprint(shape);
        shape_fingerprints[index] = fingerprint;
        for (int band = shape->top / BAND_ROWS; band <= (shape->bottom - 1) / BAND_ROWS; band++) {
            for (int column = shape->left / TILE_SIZE; column <= (shape->right - 1) / TILE_SIZE; column++) {
                tile_shapes_now[band][column] = mix_in(tile_shapes_now[band][column], fingerprint);
            }
        }
    }
}

static uint32_t tile_pixel_fingerprint(int column)
{
    uint32_t hash = 2166136261u;
    for (int row = 0; row < BAND_ROWS; row++) {
        const uint32_t *pixel = &band_pixels[row * GFX_WIDTH + column * TILE_SIZE];
        for (int index = 0; index < TILE_SIZE; index++) { hash = mix_in(hash, pixel[index]); }
    }
    return hash;
}

// Sends tiles first..last-1 of the band as one window, row by row.
static uint32_t send_tiles(int band, int first_tile, int last_tile)
{
    const int x = first_tile * TILE_SIZE, width = (last_tile - first_tile) * TILE_SIZE;
    gfx_backend_begin_window(x, band * BAND_ROWS, width, BAND_ROWS);
    for (int row = 0; row < BAND_ROWS; row++) {
        const uint32_t *source = &band_pixels[row * GFX_WIDTH + x];
        for (int column = 0; column < width; column++) { line_pixels[column] = to_rgb565(source[column]); }
        gfx_backend_send_pixels(line_pixels, (uint32_t)width);
    }
    gfx_backend_end_window();
    return (uint32_t)(width * BAND_ROWS);
}

// Paints tiles first..last-1 of the band, then sends the ones whose pixels
// really differ from what the display holds.
static uint32_t paint_and_send(int band, int first_tile, int last_tile)
{
    const int band_top = band * BAND_ROWS, from_x = first_tile * TILE_SIZE, to_x = last_tile * TILE_SIZE;
    // No clearing first: every frame starts with a full-screen background
    // rectangle (ui_render_frame), which paints over whatever was here.
    for (int index = 0; index < shape_count; index++) { paint_shape(&shapes[index], band_top, from_x, to_x); }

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
    for (int band = 0; band < BAND_COUNT; band++) {
        // Paint each run of tiles whose shapes changed.
        int run_start = -1;
        for (int column = 0; column <= TILE_COLUMNS; column++) {
            const bool changed = column < TILE_COLUMNS &&
                                 (display_is_unknown || tile_shapes_now[band][column] != tile_shapes_shown[band][column]);
            if (changed) { tiles_painted++; }
            if (changed && run_start < 0) { run_start = column; }
            if (!changed && run_start >= 0) { pixels_sent += paint_and_send(band, run_start, column); run_start = -1; }
        }
    }
    display_is_unknown = false;
    dbg_gfx_shapes = (uint32_t)shape_count;
    dbg_gfx_tiles_painted = tiles_painted;
    dbg_gfx_pixels_sent = pixels_sent;
    return pixels_sent;
}

void gfx_invalidate(void)
{
    display_is_unknown = true;
}
