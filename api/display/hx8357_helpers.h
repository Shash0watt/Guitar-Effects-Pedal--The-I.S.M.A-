#ifndef HX8357_HELPERS_H
#define HX8357_HELPERS_H

// Internal building blocks for the HX8357 driver. Only hx8357.c should include
// this; the rest of the firmware uses the public functions in hx8357.h.

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// === Bus helpers ===
void spi_write_byte(uint8_t byte);
void chip_select_begin(void);
void chip_select_end(void);
void select_command_mode(void);
void select_data_mode(void);

// === Command helper ===
void write_command_with_parameters(uint8_t command,
                                   const uint8_t *parameters,
                                   uint32_t num_parameters);

// === Init steps, in the order display_init() calls them ===
void enable_extended_commands(void);
void configure_interface_pins(void);
void configure_panel_voltages(void);
void configure_panel_timing(void);
void set_gamma_curve(void);
void set_pixel_format_16_bit(void);
void set_orientation(void);
void configure_tearing_effect_output(void);
void exit_sleep_mode(void);
void turn_display_on(void);

// === Drawing steps, in the order display_fill_rectangle() calls them ===
void set_drawing_window(uint16_t x, uint16_t y, uint16_t width, uint16_t height);
void begin_pixel_write(void);
void write_repeated_color(uint16_t color, uint32_t num_pixels);

#ifdef __cplusplus
}
#endif

#endif /* HX8357_HELPERS_H */
