#ifndef WS2812B_H
#define WS2812B_H

#include "api/board.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Sets the first `count` WS2812B LEDs on `pin` to RGB (r, g, b) and turns off
// any remaining LEDs up to LED_STRIP_COUNT. Only transmits when the state changes.
void leds_set_bar(pin_t pin, uint32_t count, uint8_t r, uint8_t g, uint8_t b);

// Convenience wrapper: sets the first `count` LEDs to white at `brightness` (0..255).
void leds_set_white(pin_t pin, uint32_t count, uint8_t brightness);

// Maps a normalized level (0.0 = off .. 1.0 = all LED_STRIP_COUNT LEDs lit)
// onto the strip on `pin` in color (r, g, b).
void leds_show_level(pin_t pin, float fraction, uint8_t r, uint8_t g, uint8_t b);

// Updates the strip on `pin` to reflect whatever the 4th rotary encoder
// controls on the current screen, using page-appropriate colors (warm white on
// Home, state color on Looper, off when the 4th knob is unused).
void leds_update_for_pedalboard(pin_t pin, uint8_t brightness);

#ifdef __cplusplus
}
#endif

#endif /* WS2812B_H */
