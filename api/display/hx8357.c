#include "hx8357.h"

#include <stdbool.h>

#include "hx8357_helpers.h"
#include "xmc_common.h"

// Times display_init() has had to repeat its set-up because the display
// still said it was asleep afterwards. Watch it in the debugger.
volatile uint32_t dbg_display_setup_retries;

#define DISPLAY_SETUP_ATTEMPTS 3

static void set_up_display_once(void)
{
    use_setup_spi_clock();
    use_8_bit_words();

    // Start from a known bus: chip select released and D/C on command, so any
    // clock edges the display saw while the pins were still floating at boot
    // are dropped when chip select goes high.
    chip_select_end();
    select_command_mode();

    display_reset();
    display_reset();   // a second time, in case the first went in before the display was ready
    enable_extended_commands();

    configure_interface_pins();
    configure_panel_voltages();
    configure_panel_timing();
    set_gamma_curve();

    set_pixel_format_16_bit();
    set_orientation();
    configure_tearing_effect_output();

    exit_sleep_mode();
    use_36_mhz_spi_clock();                     // set-up done: pixels go fast
    display_fill_screen(DISPLAY_COLOR_BLACK);   // pixel memory starts out random
    turn_display_on();
}

void display_init(void)
{
    use_transmit_fifo();
    XMC_Delay(HX8357_POWER_ON_DELAY_MILLISECONDS);

    // If the display still says it's asleep, the set-up didn't take: do it again.
    for (int attempt = 0; attempt < DISPLAY_SETUP_ATTEMPTS; attempt++)
    {
        if (attempt > 0) { dbg_display_setup_retries++; }
        set_up_display_once();
        if (!display_needs_setup()) { break; }
    }
}

void display_fill_rectangle(uint16_t x, uint16_t y,
                            uint16_t width, uint16_t height,
                            uint16_t color)
{
    const bool is_off_screen = (x >= DISPLAY_WIDTH_PIXELS) || (y >= DISPLAY_HEIGHT_PIXELS);
    const bool is_empty = (width == 0) || (height == 0);
    if (is_off_screen || is_empty)
    {
        return;
    }

    // Clip the part that hangs over the right or bottom edge.
    if (width > DISPLAY_WIDTH_PIXELS - x)
    {
        width = DISPLAY_WIDTH_PIXELS - x;
    }
    if (height > DISPLAY_HEIGHT_PIXELS - y)
    {
        height = DISPLAY_HEIGHT_PIXELS - y;
    }

    const uint32_t num_pixels = (uint32_t)width * height;
    display_start_pixels(x, y, width, height);
    for (uint32_t pixel_index = 0; pixel_index < num_pixels; pixel_index++)
    {
        display_send_pixel(color);
    }
    display_finish_pixels();
}

void display_fill_screen(uint16_t color)
{
    display_fill_rectangle(0, 0, DISPLAY_WIDTH_PIXELS, DISPLAY_HEIGHT_PIXELS, color);
}

void display_start_pixels(uint16_t x, uint16_t y, uint16_t width, uint16_t height)
{
    set_drawing_window(x, y, width, height);
    display_write_command(HX8357_MEMORY_WRITE);  // everything from here on is pixels
    use_16_bit_words();
    select_data_mode();
    chip_select_begin();
}

// RGB565 in one 16-bit word, sent high byte first.
void display_send_pixel(uint16_t color)
{
    spi_queue_word(color);
}

// Optimised even in the Debug build: this loop decides how fast the screen
// fills, and at -Og it can't keep the 36 MHz bus busy.
__attribute__((optimize("O2")))
void display_send_pixels(const uint16_t *colors, uint32_t num_pixels)
{
    for (uint32_t pixel_index = 0; pixel_index < num_pixels; pixel_index++)
    {
        spi_queue_word(colors[pixel_index]);
    }
}

void display_finish_pixels(void)
{
    spi_wait_until_sent();
    chip_select_end();
    use_8_bit_words();
}

void display_write_command(uint8_t command)
{
    select_command_mode();
    chip_select_begin();
    spi_write_byte(command);
    chip_select_end();
}

void display_write_data(const uint8_t *bytes, uint32_t num_bytes)
{
    select_data_mode();
    chip_select_begin();
    for (uint32_t byte_index = 0; byte_index < num_bytes; byte_index++)
    {
        spi_write_byte(bytes[byte_index]);
    }
    chip_select_end();
}

void display_reset(void)
{
    display_write_command(HX8357_SOFTWARE_RESET);
    XMC_Delay(HX8357_RESET_DELAY_MILLISECONDS);
}

// Power mode bits (datasheet, RDDPM): bit 4 = out of sleep, bit 2 = display on.
#define POWER_MODE_AWAKE_AND_SHOWING 0x14u

// Watch in the debugger: the last power mode the display reported (0x9C = awake and showing).
volatile uint8_t dbg_display_power_mode;

bool display_needs_setup(void)
{
    use_read_spi_clock();
    select_command_mode();
    chip_select_begin();
    spi_write_byte(HX8357_READ_POWER_MODE);
    select_data_mode();
    (void)spi_transfer_byte(0x00);                 // the display sends a dummy byte first
    const uint8_t power_mode = spi_transfer_byte(0x00);
    chip_select_end();
    restore_write_spi_clock();
    dbg_display_power_mode = power_mode;

    // All zeros or all ones: nobody answered, so there's nothing to go on.
    const bool display_answered = power_mode != 0x00 && power_mode != 0xFF;
    const bool is_awake = (power_mode & POWER_MODE_AWAKE_AND_SHOWING) == POWER_MODE_AWAKE_AND_SHOWING;
    return display_answered && !is_awake;
}
