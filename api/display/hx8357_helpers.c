#include "hx8357_helpers.h"

#include "cybsp.h"
#include "hx8357.h"
#include "xmc_gpio.h"
#include "xmc_spi.h"

// ============================================================================
// Bus helpers: the SPI byte and the two control pins
// ============================================================================

// Sends one byte and blocks until it has been fully clocked out.
// The USIC raises exactly one of the two receive flags per word (which one
// depends on whether it counts the word as the first of a frame), and it does
// so on the last sampling edge, so either flag means "byte finished".
void spi_write_byte(uint8_t byte)
{
    const uint32_t receive_flags = XMC_SPI_CH_STATUS_FLAG_RECEIVE_INDICATION |
                                   XMC_SPI_CH_STATUS_FLAG_ALTERNATIVE_RECEIVE_INDICATION;

    XMC_SPI_CH_Transmit(CYBSP_DISPLAY_SPI_HW, byte, XMC_SPI_CH_MODE_STANDARD);
    while ((XMC_SPI_CH_GetStatusFlag(CYBSP_DISPLAY_SPI_HW) & receive_flags) == 0U) { }
    XMC_SPI_CH_ClearStatusFlag(CYBSP_DISPLAY_SPI_HW, receive_flags);
    (void)XMC_SPI_CH_GetReceivedData(CYBSP_DISPLAY_SPI_HW);
}

void chip_select_begin(void)
{
    XMC_GPIO_SetOutputLow(CYBSP_DISPLAY_CS_PORT, CYBSP_DISPLAY_CS_PIN);
}

void chip_select_end(void)
{
    XMC_GPIO_SetOutputHigh(CYBSP_DISPLAY_CS_PORT, CYBSP_DISPLAY_CS_PIN);
}

// D/C (data/command) is a separate pin that tells the display how to interpret
// the byte arriving over SPI. The SPI bytes themselves carry no such marker.
//   D/C low  -> the byte is a command (e.g. 0x2A "set column range")
//   D/C high -> the byte is data: a parameter for the last command, or pixels
// It must be set before the byte is sent and held until the byte is finished.
void select_command_mode(void)
{
    XMC_GPIO_SetOutputLow(CYBSP_DISPLAY_DC_PORT, CYBSP_DISPLAY_DC_PIN);
}

void select_data_mode(void)
{
    XMC_GPIO_SetOutputHigh(CYBSP_DISPLAY_DC_PORT, CYBSP_DISPLAY_DC_PIN);
}

// ============================================================================
// Command helper
// ============================================================================

void write_command_with_parameters(uint8_t command,
                                   const uint8_t *parameters,
                                   uint32_t num_parameters)
{
    display_write_command(command);
    display_write_data(parameters, num_parameters);
}

// ============================================================================
// Init sequence
//
// The register values below come from the HX8357-D init table in Adafruit's
// HX8357 library, which is tuned for the panel on this breakout board:
//   https://github.com/adafruit/Adafruit_HX8357_Library
//   Written by Limor Fried/Ladyada for Adafruit Industries, with contributions
//   from the open source community. BSD license.
// ============================================================================

// --- Stage A: unlock ---

// A fixed password that unlocks the manufacturer commands (0xB0 and above).
// Without it the panel setup below is ignored.
void enable_extended_commands(void)
{
    static const uint8_t unlock_password[] = { 0xFF, 0x83, 0x57 };
    write_command_with_parameters(HX8357_ENABLE_EXTENDED_COMMANDS,
                                  unlock_password, sizeof(unlock_password));
    XMC_Delay(HX8357_EXTENDED_COMMANDS_DELAY_MILLISECONDS);
}

// --- Stage B: panel electrical setup (values are specific to this glass) ---

void configure_interface_pins(void)
{
    // First byte 0x80 enables the SDO (MISO) pin so registers can be read back.
    static const uint8_t rgb_interface_settings[] = { 0x80, 0x00, 0x06, 0x06 };
    write_command_with_parameters(HX8357_SET_RGB_INTERFACE,
                                  rgb_interface_settings, sizeof(rgb_interface_settings));
}

void configure_panel_voltages(void)
{
    static const uint8_t vcom_voltage[] = { 0x25 };  // -1.52 V
    write_command_with_parameters(HX8357_SET_VCOM_VOLTAGE,
                                  vcom_voltage, sizeof(vcom_voltage));

    static const uint8_t power_settings[] = {
        0x00,  // not deep standby
        0x15,  // booster configuration
        0x1C,  // positive source voltage
        0x1C,  // negative source voltage
        0x83,  // amplifier current
        0xAA,  // booster frequency
    };
    write_command_with_parameters(HX8357_SET_POWER,
                                  power_settings, sizeof(power_settings));
}

void configure_panel_timing(void)
{
    static const uint8_t oscillator_settings[] = { 0x68 };  // 70 Hz normal, 55 Hz idle
    write_command_with_parameters(HX8357_SET_OSCILLATOR,
                                  oscillator_settings, sizeof(oscillator_settings));

    static const uint8_t panel_settings[] = { 0x05 };  // BGR glass, gate direction swapped
    write_command_with_parameters(HX8357_SET_PANEL,
                                  panel_settings, sizeof(panel_settings));

    static const uint8_t source_option_settings[] = { 0x50, 0x50, 0x01, 0x3C, 0x1E, 0x08 };
    write_command_with_parameters(HX8357_SET_SOURCE_OPTION,
                                  source_option_settings, sizeof(source_option_settings));

    static const uint8_t display_cycle_settings[] = { 0x02, 0x40, 0x00, 0x2A, 0x2A, 0x0D, 0x78 };
    write_command_with_parameters(HX8357_SET_DISPLAY_CYCLE,
                                  display_cycle_settings, sizeof(display_cycle_settings));
}

// Maps pixel values to panel voltages so brightness steps look even.
void set_gamma_curve(void)
{
    static const uint8_t gamma_curve[] = {
        // positive polarity
        0x02, 0x0A, 0x11, 0x1D, 0x23, 0x35, 0x41, 0x4B,
        0x4B, 0x42, 0x3A, 0x27, 0x1B, 0x08, 0x09, 0x03,
        // negative polarity
        0x02, 0x0A, 0x11, 0x1D, 0x23, 0x35, 0x41, 0x4B,
        0x4B, 0x42, 0x3A, 0x27, 0x1B, 0x08, 0x09, 0x03,
        // curve selection
        0x00, 0x01,
    };
    write_command_with_parameters(HX8357_SET_GAMMA_CURVE,
                                  gamma_curve, sizeof(gamma_curve));
}

// --- Stage C: how we talk to it ---

// 16 bits per pixel (RGB565): every pixel is sent as 2 bytes, high byte first.
void set_pixel_format_16_bit(void)
{
    static const uint8_t pixel_format[] = { 0x55 };
    write_command_with_parameters(HX8357_INTERFACE_PIXEL_FORMAT,
                                  pixel_format, sizeof(pixel_format));
}

// Portrait, origin at the top-left corner. Bit 3 (0x08) swaps red and blue;
// bits 5-7 mirror and rotate the image.
void set_orientation(void)
{
    static const uint8_t memory_access_settings[] = { 0xC0 };
    write_command_with_parameters(HX8357_MEMORY_ACCESS_CONTROL,
                                  memory_access_settings, sizeof(memory_access_settings));
}

// The tearing-effect pin pulses once per frame so drawing can be synchronised
// to the refresh. The pin is not wired; enabling it is harmless.
void configure_tearing_effect_output(void)
{
    static const uint8_t tearing_effect_mode[] = { 0x00 };
    write_command_with_parameters(HX8357_TEARING_EFFECT_ON,
                                  tearing_effect_mode, sizeof(tearing_effect_mode));

    static const uint8_t tear_scan_line[] = { 0x00, 0x02 };
    write_command_with_parameters(HX8357_SET_TEAR_SCAN_LINE,
                                  tear_scan_line, sizeof(tear_scan_line));
}

// --- Stage D: wake up ---

// Starts the internal voltage generators.
void exit_sleep_mode(void)
{
    display_write_command(HX8357_SLEEP_OUT);
    XMC_Delay(HX8357_SLEEP_OUT_DELAY_MILLISECONDS);
}

// Starts showing whatever is in pixel memory.
void turn_display_on(void)
{
    display_write_command(HX8357_DISPLAY_ON);
    XMC_Delay(HX8357_DISPLAY_ON_DELAY_MILLISECONDS);
}

// ============================================================================
// Drawing
//
// The display keeps its own pixel memory. To draw, we tell it which rectangle
// we are about to write (the "window"), then stream colors; it fills the
// window left to right, top to bottom, wrapping to the next row by itself.
// ============================================================================

// Coordinates are 16 bits and go out high byte first.
static uint8_t high_byte(uint16_t value)
{
    return (uint8_t)(value >> 8);
}

static uint8_t low_byte(uint16_t value)
{
    return (uint8_t)(value & 0xFF);
}

// The display wants the first and last column/row, both inclusive, so a
// 10-pixel-wide window starting at x = 20 ends at x = 29.
void set_drawing_window(uint16_t x, uint16_t y, uint16_t width, uint16_t height)
{
    const uint16_t last_column = x + width - 1;
    const uint16_t last_row = y + height - 1;

    const uint8_t column_range[] = {
        high_byte(x), low_byte(x),
        high_byte(last_column), low_byte(last_column),
    };
    write_command_with_parameters(HX8357_COLUMN_ADDRESS_SET,
                                  column_range, sizeof(column_range));

    const uint8_t row_range[] = {
        high_byte(y), low_byte(y),
        high_byte(last_row), low_byte(last_row),
    };
    write_command_with_parameters(HX8357_PAGE_ADDRESS_SET,
                                  row_range, sizeof(row_range));
}

// After this command every data byte is a pixel, until the next command.
void begin_pixel_write(void)
{
    display_write_command(HX8357_MEMORY_WRITE);
}

// Sends the same color num_pixels times. Each pixel is 2 bytes, high byte
// first. Chip select stays low for the whole run instead of toggling per pixel.
void write_repeated_color(uint16_t color, uint32_t num_pixels)
{
    const uint8_t color_high_byte = high_byte(color);
    const uint8_t color_low_byte = low_byte(color);

    select_data_mode();
    chip_select_begin();
    for (uint32_t pixel_index = 0; pixel_index < num_pixels; pixel_index++)
    {
        spi_write_byte(color_high_byte);
        spi_write_byte(color_low_byte);
    }
    chip_select_end();
}
