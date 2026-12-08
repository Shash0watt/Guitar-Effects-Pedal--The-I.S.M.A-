// The steps of main(), one function each. main.c explains what the LEDs mean.
#ifndef MAIN_HELPERS_H
#define MAIN_HELPERS_H

#include <stdbool.h>

// --- start-up ---
void init_board(void);        // clocks, pins and the debug UART. Call first.
void start_boot_beep(void);   // 1 kHz tone for 1 s; call after init_audio()

// --- every 1 ms ---
void wait_for_next_millisecond(void);
void handle_buttons(void);    // the looper's buttons; main.c lists them
void update_led_strip(void);  // WS2812B strip: instant knob feedback (transmits only on change)

// Call exactly once per millisecond. True on every 50th call: time to run the
// status functions below.
bool status_tick_is_due(void);

// --- every status tick (50 ms), in this order ---
void end_boot_beep_when_done(void);   // beep over -> passthrough
void update_meters(void);             // input bias + levels, for the LEDs, screen and debugger
void update_status_leds(void);        // LED1: looper or test mode. LED2: input bias / output signal

#endif /* MAIN_HELPERS_H */
