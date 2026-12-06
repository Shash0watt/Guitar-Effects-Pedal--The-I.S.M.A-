#include "hx8357_helpers.h"

#include <stdbool.h>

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
// SPI sends and receives at the same time: this returns the byte that came
// back on MISO while `byte` went out.
//
// The receive side has two buffer stages and pixel streaming never reads them,
// so they are full of old bytes by the time a read comes along; a full buffer
// keeps the old bytes and drops the new one. Emptying it first makes the byte
// read back the one that answers this transfer.
static void empty_receive_buffer(void)
{
    for (int stage = 0; stage < 2; stage++) { (void)CYBSP_DISPLAY_SPI_HW->RBUF; }
}

uint8_t spi_transfer_byte(uint8_t byte)
{
    const uint32_t receive_flags = XMC_SPI_CH_STATUS_FLAG_RECEIVE_INDICATION |
                                   XMC_SPI_CH_STATUS_FLAG_ALTERNATIVE_RECEIVE_INDICATION;

    empty_receive_buffer();
    XMC_SPI_CH_Transmit(CYBSP_DISPLAY_SPI_HW, byte, XMC_SPI_CH_MODE_STANDARD);
    while ((XMC_SPI_CH_GetStatusFlag(CYBSP_DISPLAY_SPI_HW) & receive_flags) == 0U) { }
    XMC_SPI_CH_ClearStatusFlag(CYBSP_DISPLAY_SPI_HW, receive_flags);
    return (uint8_t)XMC_SPI_CH_GetReceivedData(CYBSP_DISPLAY_SPI_HW);
}

void spi_write_byte(uint8_t byte)
{
    (void)spi_transfer_byte(byte);
}

// Reading from the display needs a much slower clock than writing to it.
// These are the divider settings the debugger reads were checked with
// (about 1 MHz). The write clock is saved and put back afterwards.
#define READ_CLOCK_FIELDS (USIC_CH_BRG_PDIV_Msk | USIC_CH_BRG_PCTQ_Msk | USIC_CH_BRG_DCTQ_Msk)
#define READ_CLOCK_VALUES ((72UL << USIC_CH_BRG_PDIV_Pos) | (1UL << USIC_CH_BRG_PCTQ_Pos) | (1UL << USIC_CH_BRG_DCTQ_Pos))
static uint32_t write_clock_settings;

void use_read_spi_clock(void)
{
    write_clock_settings = CYBSP_DISPLAY_SPI_HW->BRG;
    CYBSP_DISPLAY_SPI_HW->BRG = (write_clock_settings & ~READ_CLOCK_FIELDS) | READ_CLOCK_VALUES;
}

void restore_write_spi_clock(void)
{
    CYBSP_DISPLAY_SPI_HW->BRG = write_clock_settings;
}

// Set-up commands go out slowly. The datasheet's serial write cycle is 66 ns
// at the shortest (about 15 MHz); 36 MHz works for pixels, but a command byte
// that arrives garbled during set-up can leave the panel unconfigured and
// stuck on white, and there is no second chance until the next check.
// 144 MHz / ((PDIV 5 + 1) * 2) = 12 MHz.
void use_setup_spi_clock(void)
{
    XMC_USIC_CH_SetBaudrateDivider(CYBSP_DISPLAY_SPI_HW, XMC_USIC_CH_BRG_CLOCK_SOURCE_DIVIDER,
                                   false, 5U, XMC_USIC_CH_BRG_CTQSEL_PDIV, 0U, 1U);
}

// The board config asks for 24 MHz, the most its tool will set. Pixels read
// back correctly at 36 MHz, so the display runs there:
// 144 MHz / (2 * (PDIV 1 + 1)) = 36 MHz. If the picture ever shows wrong
// pixels or noise, go back to the board config's rate by deleting the call.
void use_36_mhz_spi_clock(void)
{
    XMC_USIC_CH_SetBaudrateDivider(CYBSP_DISPLAY_SPI_HW, XMC_USIC_CH_BRG_CLOCK_SOURCE_DIVIDER,
                                   false, 1U, XMC_USIC_CH_BRG_CTQSEL_PDIV, 0U, 1U);
}

// Pixels go out as one 16-bit word each, queued ahead in the transmit FIFO
// while earlier ones are still shifting out, so the bus never sits idle. Commands stay
// 8-bit and use spi_write_byte() above.
void use_16_bit_words(void)
{
    XMC_SPI_CH_SetWordLength(CYBSP_DISPLAY_SPI_HW, 16U);
}

void use_8_bit_words(void)
{
    XMC_SPI_CH_SetWordLength(CYBSP_DISPLAY_SPI_HW, 8U);
}

// A 32-word queue in front of the SPI, so pixels keep flowing while the audio
// interrupt has the CPU. USIC2's queue memory (64 words) is shared with the
// I2S on channel 1, which uses words 0..31; the display takes 32..63.
#define DISPLAY_FIFO_START 32U

void use_transmit_fifo(void)
{
    XMC_USIC_CH_TXFIFO_Configure(CYBSP_DISPLAY_SPI_HW, DISPLAY_FIFO_START,
                                 XMC_USIC_CH_FIFO_SIZE_32WORDS, 1U);
}

// Watch in the debugger: times the queue had already run dry on arrival here.
// Each is a time the old version of this wait could have hung (see below).
volatile uint32_t dbg_display_queue_ran_dry;

// Longer than the last word takes to move through the transmit buffer and the
// shift register (two words of 16 bits: 0.9 us at 36 MHz, 1.4 us at 24 MHz).
#define LAST_WORD_MICROSECONDS 2U

static bool nothing_is_queued(void)
{
    return XMC_USIC_CH_TXFIFO_IsEmpty(CYBSP_DISPLAY_SPI_HW) &&
           !(CYBSP_DISPLAY_SPI_HW->TCSR & USIC_CH_TCSR_TDV_Msk);
}

// Waits until the last queued word has fully gone out: until nothing is queued,
// then for as long as the last word can take.
//
// This used to clear the receive flags and wait for the last word to set one.
// If an interrupt came just before that and lasted until every word had gone,
// there was no word left to set it, and the main loop waited forever.
void spi_wait_until_sent(void)
{
    const uint32_t receive_flags = XMC_SPI_CH_STATUS_FLAG_RECEIVE_INDICATION |
                                   XMC_SPI_CH_STATUS_FLAG_ALTERNATIVE_RECEIVE_INDICATION;
    if (nothing_is_queued()) { dbg_display_queue_ran_dry++; }
    while (!nothing_is_queued()) { }
    XMC_DelayUs(LAST_WORD_MICROSECONDS);
    XMC_SPI_CH_ClearStatusFlag(CYBSP_DISPLAY_SPI_HW, receive_flags);   // spi_transfer_byte() waits on these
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

// Landscape, 480 x 320, origin at the top-left corner. Bit 5 (0x20) swaps
// rows and columns; bits 6 and 7 mirror them. If the picture comes out upside
// down in the enclosure, use 0x60 instead. (0xC0 is portrait.)
void set_orientation(void)
{
    static const uint8_t memory_access_settings[] = { 0xA0 };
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
// display_start_pixels() in hx8357.c does the streaming.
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
