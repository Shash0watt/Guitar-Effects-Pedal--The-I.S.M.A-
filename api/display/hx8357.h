#ifndef HX8357_H
#define HX8357_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// === HX8357-D command codes (datasheet section 6.2) ===
// Standard commands
#define HX8357_SOFTWARE_RESET           0x01
#define HX8357_READ_POWER_MODE          0x0A
#define HX8357_SLEEP_OUT                0x11
#define HX8357_DISPLAY_ON               0x29
#define HX8357_COLUMN_ADDRESS_SET       0x2A
#define HX8357_PAGE_ADDRESS_SET         0x2B
#define HX8357_MEMORY_WRITE             0x2C
#define HX8357_TEARING_EFFECT_ON        0x35
#define HX8357_MEMORY_ACCESS_CONTROL    0x36
#define HX8357_INTERFACE_PIXEL_FORMAT   0x3A
#define HX8357_SET_TEAR_SCAN_LINE       0x44
// Manufacturer commands (only accepted after HX8357_ENABLE_EXTENDED_COMMANDS)
#define HX8357_SET_OSCILLATOR           0xB0
#define HX8357_SET_POWER                0xB1
#define HX8357_SET_RGB_INTERFACE        0xB3
#define HX8357_SET_DISPLAY_CYCLE        0xB4
#define HX8357_SET_VCOM_VOLTAGE         0xB6
#define HX8357_ENABLE_EXTENDED_COMMANDS 0xB9
#define HX8357_SET_SOURCE_OPTION        0xC0
#define HX8357_SET_PANEL                0xCC
#define HX8357_SET_GAMMA_CURVE          0xE0

// === Waits the display needs before it accepts the next command ===
// The display and the board power up together from USB, and the display's
// controller ignores commands for up to 120 ms after its power comes on, so
// start-up waits this long before the first one. (Without it a cold start
// left the screen white; a reset with the display already on worked.)
#define HX8357_POWER_ON_DELAY_MILLISECONDS          150
#define HX8357_RESET_DELAY_MILLISECONDS             150  // datasheet: 120 ms after a software reset
#define HX8357_EXTENDED_COMMANDS_DELAY_MILLISECONDS 300
#define HX8357_SLEEP_OUT_DELAY_MILLISECONDS         150  // Adafruit's value; datasheet minimum is 5 (p.133)
#define HX8357_DISPLAY_ON_DELAY_MILLISECONDS        50

// === Screen size, landscape (see set_orientation() in hx8357_helpers.c) ===
#define DISPLAY_WIDTH_PIXELS  480
#define DISPLAY_HEIGHT_PIXELS 320

// === Colours (RGB565: 5 bits red, 6 bits green, 5 bits blue) ===
#define DISPLAY_COLOR_BLACK 0x0000
#define DISPLAY_COLOR_WHITE 0xFFFF
#define DISPLAY_COLOR_RED   0xF800
#define DISPLAY_COLOR_GREEN 0x07E0
#define DISPLAY_COLOR_BLUE  0x001F

// Resets the display, configures it for this panel, clears it to black and
// turns it on. Call once after cybsp_init(), before init_audio(): it blocks
// for about 1 s. Set-up commands go out at 12 MHz and pixels at 36 MHz. If
// the display still says it's asleep afterwards, set-up is repeated, up to
// 3 times in all.
void display_init(void);

// Fills a rectangle with one colour. (x, y) is the top-left corner, with
// (0, 0) at the top-left of the screen. Parts that fall off the screen are
// clipped.
void display_fill_rectangle(uint16_t x, uint16_t y,
                            uint16_t width, uint16_t height,
                            uint16_t color);

// Fills the whole screen with one colour.
void display_fill_screen(uint16_t color);

// Sends a rectangle's pixels a few at a time, so a big drawing can be spread
// over many passes of the main loop (see api/ui/draw_queue.c):
//   display_start_pixels(x, y, width, height);
//   display_send_pixel(color);   // width * height times, left to right, top to bottom
//                                // (or display_send_pixels() for many at once)
//   display_finish_pixels();
// Chip select stays low from start to finish, so nothing else may be sent to
// the display in between.
void display_start_pixels(uint16_t x, uint16_t y, uint16_t width, uint16_t height);
void display_send_pixel(uint16_t color);
void display_send_pixels(const uint16_t *colors, uint32_t num_pixels);
void display_finish_pixels(void);

// Sends one command byte (D/C low).
void display_write_command(uint8_t command);

// Sends parameter or pixel bytes for the previous command (D/C high).
void display_write_data(const uint8_t *bytes, uint32_t num_bytes);

// Software reset. RST is not wired, so this is the only reset we have.
void display_reset(void);

// Asks the display whether it has restarted (its power was cut and came back,
// or it missed its set-up at power-on) and so needs display_init() again.
// Only says yes when the display actually answers that it is asleep: with no
// answer at all (MISO not connected, or no power) it says no, because setting
// up a display that can't answer would only flash the screen white over and
// over. Takes about 30 us; don't call it while pixels are being sent.
bool display_needs_setup(void);

#ifdef __cplusplus
}
#endif

#endif /* HX8357_H */
