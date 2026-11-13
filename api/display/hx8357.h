#ifndef HX8357_H
#define HX8357_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// === HX8357-D command codes (datasheet section 6.2) ===
// Standard commands
#define HX8357_SOFTWARE_RESET           0x01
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
#define HX8357_RESET_DELAY_MILLISECONDS             100
#define HX8357_EXTENDED_COMMANDS_DELAY_MILLISECONDS 300
#define HX8357_SLEEP_OUT_DELAY_MILLISECONDS         150  // Adafruit's value; datasheet minimum is 5 (p.133)
#define HX8357_DISPLAY_ON_DELAY_MILLISECONDS        50

// === Screen size in the default (portrait) orientation ===
#define DISPLAY_WIDTH_PIXELS  320
#define DISPLAY_HEIGHT_PIXELS 480

// === Colours (RGB565: 5 bits red, 6 bits green, 5 bits blue) ===
#define DISPLAY_COLOR_BLACK 0x0000
#define DISPLAY_COLOR_WHITE 0xFFFF
#define DISPLAY_COLOR_RED   0xF800
#define DISPLAY_COLOR_GREEN 0x07E0
#define DISPLAY_COLOR_BLUE  0x001F

// Resets the display, configures it for this panel and turns it on.
// Call once after cybsp_init(). Takes about 600 ms because of the waits.
void display_init(void);

// Fills a rectangle with one colour. (x, y) is the top-left corner, with
// (0, 0) at the top-left of the screen. Parts that fall off the screen are
// clipped.
void display_fill_rectangle(uint16_t x, uint16_t y,
                            uint16_t width, uint16_t height,
                            uint16_t color);

// Fills the whole screen with one colour.
void display_fill_screen(uint16_t color);

// Sends one command byte (D/C low).
void display_write_command(uint8_t command);

// Sends parameter or pixel bytes for the previous command (D/C high).
void display_write_data(const uint8_t *bytes, uint32_t num_bytes);

// Software reset. RST is not wired, so this is the only reset we have.
void display_reset(void);

#ifdef __cplusplus
}
#endif

#endif /* HX8357_H */
