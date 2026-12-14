#ifndef HX8357_HELPERS_H
#define HX8357_HELPERS_H

// Internal building blocks for the HX8357 driver. Only hx8357.c should include
// this; the rest of the firmware uses the public functions in hx8357.h.

#include <stdint.h>

#include "cybsp.h"
#include "xmc_spi.h"

#ifdef __cplusplus
extern "C" {
#endif

// === Bus helpers ===
void spi_write_byte(uint8_t byte);
uint8_t spi_transfer_byte(uint8_t byte);
void use_read_spi_clock(void);
void restore_write_spi_clock(void);
void use_setup_spi_clock(void);
void use_36_mhz_spi_clock(void);
void use_16_bit_words(void);
void use_8_bit_words(void);
void use_transmit_fifo(void);
void spi_wait_until_sent(void);

// Puts a word in the transmit FIFO as soon as there is room; doesn't wait for
// it to go out. Inline: it runs once per pixel.
static inline __attribute__((always_inline)) void spi_queue_word(uint16_t word)
{
    while (CYBSP_DISPLAY_SPI_HW->TRBSR & USIC_CH_TRBSR_TFULL_Msk) { }
    CYBSP_DISPLAY_SPI_HW->IN[XMC_SPI_CH_MODE_STANDARD] = word;
}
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

// === Drawing ===
void set_drawing_window(uint16_t x, uint16_t y, uint16_t width, uint16_t height);

#ifdef __cplusplus
}
#endif

#endif /* HX8357_HELPERS_H */
