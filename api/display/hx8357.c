#include "hx8357.h"

#include <stdbool.h>

#include "hx8357_helpers.h"
#include "xmc_common.h"

void display_init(void)
{
    display_reset();
    enable_extended_commands();

    configure_interface_pins();
    configure_panel_voltages();
    configure_panel_timing();
    set_gamma_curve();

    set_pixel_format_16_bit();
    set_orientation();
    configure_tearing_effect_output();

    exit_sleep_mode();
    turn_display_on();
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

    set_drawing_window(x, y, width, height);
    begin_pixel_write();
    write_repeated_color(color, (uint32_t)width * height);
}

void display_fill_screen(uint16_t color)
{
    display_fill_rectangle(0, 0, DISPLAY_WIDTH_PIXELS, DISPLAY_HEIGHT_PIXELS, color);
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
