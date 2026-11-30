#include "../board.h"
#include <stdio.h>

// Prints when an encoder's button is pressed, for checking the wiring.
// is_pressed stays 1 the whole time the button is held, so this only prints on
// the 0 -> 1 change (otherwise it would print every 1 ms while held).
static void print_encoder_presses(void)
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

// Polls the buttons. main() calls this once per millisecond from its loop.
// It is not an interrupt, so printf is safe in here.
void poll_inputs(void)
{
#if !AUDIO_USE_I2S
    poll_encoders();    // SysTick is the audio clock on this path, so the loop reads them
#endif
    poll_buttons();
    print_encoder_presses();
}

#if AUDIO_USE_I2S
// With I2S the audio has its own interrupt and SysTick is free. Reading the
// encoders from it every 1 ms means no click is missed, even while the main
// loop is busy sending a picture to the screen (up to 25 ms at a time).
#define ENCODER_TIMER_PRIORITY 2    // below the audio interrupt (0)

void SysTick_Handler(void)
{
    poll_encoders();
}
#endif

void init_inputs(void)
{
#if AUDIO_USE_I2S
    SysTick_Config(SystemCoreClock / 1000U);
    NVIC_SetPriority(SysTick_IRQn, ENCODER_TIMER_PRIORITY);
#endif
}
