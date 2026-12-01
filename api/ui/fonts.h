#ifndef FONTS_H
#define FONTS_H

// Bitmap fonts for the screen, made from Barlow Condensed by
// tools/make_display_fonts.py (which also explains the bitmap format).

#include <stdint.h>

// Characters past plain ASCII, written as these escapes in C strings:
//   "5 PEDALS " GLYPH_MIDDOT " 4 ON"
#define GLYPH_MIDDOT "\x80"     // ·
#define GLYPH_EMDASH "\x81"     // —

typedef struct {
    uint32_t bitmap_offset;     // where this glyph's coverage starts in the font's bitmaps
    uint16_t advance_16ths;     // pen advance in 1/16 pixels; 0 = not in this font
    uint8_t width, height;      // the inked box
    int8_t left;                // box left edge from the pen position
    int8_t top;                 // box top edge from the baseline (negative = above)
} font_glyph_t;

typedef struct {
    const uint8_t *bitmaps;     // 4-bit coverage, two pixels a byte, high nibble first
    const font_glyph_t *glyphs; // one per character, first_character..last_character
    uint8_t first_character;
    uint8_t last_character;
    uint8_t size;               // pixel size it was made at
    uint8_t em_ascent;          // baseline to the top of the em box: what "top" alignment uses
    uint8_t em_middle;          // baseline to the middle of the em box: what "middle" alignment uses
} font_t;

extern const font_t font_huge;   // 72 px Bold, digits, A-G, # and space: tuner note, BPM
extern const font_t font_big;    // 32 px Bold: names and values
extern const font_t font_title;  // 22 px Bold: list rows, preset name
extern const font_t font_mid;    // 16 px Bold: labels, header
extern const font_t font_small;  // 13 px SemiBold: captions, units

#endif /* FONTS_H */
