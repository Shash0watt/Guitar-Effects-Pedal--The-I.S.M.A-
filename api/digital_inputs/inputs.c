#include "../board.h"
#include <stdio.h>

// Prints when an encoder's button is pressed, for checking the wiring.
// is_pressed stays 1 the whole time the button is held, so this only prints on
// the 0 -> 1 change (otherwise it would print every 1 ms while held).
void print_encoder_presses(void)
{
    static uint8_t was_pressed[NUM_ENCODERS];
    for (int encoder_index = 0; encoder_index < NUM_ENCODERS; encoder_index++) {
        uint8_t pressed = encoder_is_pressed(encoder_index);
        if (pressed && !was_pressed[encoder_index]) {
            printf("encoder %d pressed\n", encoder_index);
        }
        was_pressed[encoder_index] = pressed;
    }
}

// Polls every input, once per millisecond. It runs in an interrupt
// (PendSV_Handler in main_helpers.c), so no printf in here or in anything it calls.
// No click or press is missed while the main loop draws a picture or waits for
// the SD card. This replaced a separate SysTick timer that read only the
// encoders, and only with I2S: one interrupt now does both, on either audio path.
void poll_inputs(void)
{
    poll_encoders();
    poll_buttons();
    poll_expression_pedal();
}
