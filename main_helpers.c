// The steps of main(): board start-up, the 1 ms loop timing, and the on-board
// buttons, LEDs and meters. main.c explains what the buttons and LEDs mean.
#include "main_helpers.h"
#include "cybsp.h"
#include "cy_utils.h"
#include "xmc_gpio.h"
#include "api/board.h"
#include <stdio.h>

typedef enum { MODE_PASSTHROUGH = 0, MODE_SINE, MODE_SILENCE, MODE_COUNT } bringup_mode_t;

#define BOOT_BEEP_MS            1000U
#define LOOP_FLASH_SECONDS      0.2f      // LED1 at the start of every pass of the loop
#define STATUS_TICK_MS          50U       // LED / button / meter update period
#define SIGNAL_THRESHOLD        (AUDIO_FULL_SCALE / 32)  // -30 dBFS (64 counts on the 12-bit DAC)
// Input mean further than this from 0 means the bias is wrong. On the on-chip
// path that's 2048 +/- 341 counts (1.65 V +/- 0.27 V). The PCM1808 removes DC
// itself, so on I2S it shouldn't trip.
#define BIAS_TOLERANCE          (AUDIO_FULL_SCALE / 6)
#define SAMPLES_PER_MILLISECOND (AUDIO_SAMPLE_RATE_HZ / 1000U)

// Watch these in the debugger (Live Watch).
volatile bringup_mode_t dbg_mode;
volatile int32_t dbg_in_mean;       // ~0 when the input bias is healthy
volatile uint32_t dbg_out_peak;

static bringup_mode_t current_mode;
static uint32_t boot_beep_ticks_left;       // status ticks until the boot beep ends; 0 = no beep
static uint32_t next_wake_sample = SAMPLES_PER_MILLISECOND;
static uint32_t milliseconds_elapsed;
static uint32_t status_ticks;               // counts 50 ms ticks; times the LED blinking
static int32_t input_mean;                  // latest meter readings
static uint32_t output_peak;


// printf goes to the debug UART: the C library sends all its output through _write().
int _write(int file, char *text, int length)
{
    (void)file;
    for (int index = 0; index < length; index++)
    {
        if (text[index] == '\n')
        {
            XMC_UART_CH_Transmit(CYBSP_DEBUG_UART_HW, '\r');    // terminals want \r\n
        }
        XMC_UART_CH_Transmit(CYBSP_DEBUG_UART_HW, text[index]);
    }
    return length;
}


// --- small private helpers ---

static void set_mode(bringup_mode_t mode)
{
    static const audio_test_mode_t audio_test_modes[MODE_COUNT] = {
        [MODE_PASSTHROUGH] = AUDIO_TEST_NONE,
        [MODE_SINE]        = AUDIO_TEST_SINE_1K,
        [MODE_SILENCE]     = AUDIO_TEST_MIDSCALE,
    };
    audio_set_test_mode(audio_test_modes[mode]);
    current_mode = mode;
    dbg_mode = mode;
}

static void set_led(XMC_GPIO_PORT_t *port, uint8_t pin, bool on)
{
    if (on) { XMC_GPIO_SetOutputHigh(port, pin); }
    else    { XMC_GPIO_SetOutputLow(port, pin); }
}

// Blink pattern: flips every `ticks_per_flip` status ticks (50 ms each),
// so 10 -> 1 Hz, 2 -> 5 Hz, 1 -> 10 Hz.
static bool blink_is_on(uint32_t ticks_per_flip)
{
    return (status_ticks / ticks_per_flip) & 1U;
}

static bool input_bias_is_out_of_range(void)
{
    return (input_mean < -BIAS_TOLERANCE) || (input_mean > BIAS_TOLERANCE);
}


// --- start-up ---

void init_board(void)
{
    cy_rslt_t result = cybsp_init();
    if (result != CY_RSLT_SUCCESS)
    {
        CY_ASSERT(0);
    }
}

// If you hear the beep, the DAC, the output circuit and the headphones all work.
void start_boot_beep(void)
{
    boot_beep_ticks_left = BOOT_BEEP_MS / STATUS_TICK_MS;
    set_mode(MODE_SINE);
}


// --- every 1 ms ---

// Time is counted in audio samples, so it follows the audio clock. With I2S a
// "millisecond" is 46 samples = 0.98 ms, close enough for buttons and LEDs.
// The subtraction is compared as a signed number so this keeps working when
// the sample counter wraps around.
void wait_for_next_millisecond(void)
{
    while ((int32_t)(audio_sample_count() - next_wake_sample) < 0) { }
    next_wake_sample += SAMPLES_PER_MILLISECOND;
}

static void next_test_mode(void)
{
    boot_beep_ticks_left = 0;                   // the button cancels the boot beep
    set_mode((bringup_mode_t)((current_mode + 1) % MODE_COUNT));
}

// --- buttons ---
// The only place that decides what a button does. A footswitch goes here too:
// swap its name in for these.
#define RECORD_BUTTON   BUTTON_ONBOARD_2
#define PLAY_BUTTON     BUTTON_ONBOARD_1

// The presses that have to happen on time: ending a recording, which sets the
// length of the loop, and starting or ending a layer. They can't wait for the
// main loop, which may be busy with the SD card. Everything else can.
static void handle_urgent_buttons(void)
{
    switch (looper_get_state())
    {
        case LOOPER_RECORDING:
            if (button_was_pressed(RECORD_BUTTON)) { looper_finish_recording(); }
            if (button_was_pressed(PLAY_BUTTON))   { looper_finish_and_play(); }
            break;
        case LOOPER_PLAYING:
        case LOOPER_OVERDUBBING:
            if (button_was_pressed(RECORD_BUTTON)) { looper_toggle_overdub(); }
            break;
        default:
            break;
    }
}

// The lowest-priority interrupt. The audio engine sets it off every millisecond
// (trigger_input_poll in audio.c). It can interrupt the main loop, which may be
// waiting for the SD card, but nothing else. No printf in here.
void PendSV_Handler(void)
{
    poll_inputs();
    handle_urgent_buttons();
}

void handle_buttons(void)
{
    if (button_was_pressed(RECORD_BUTTON)) { looper_record_or_layer(); }
    if (button_was_pressed(PLAY_BUTTON))   { looper_toggle_play(); }
    if (button_was_held(PLAY_BUTTON))      { looper_clear(); }

    if (button_was_pressed(BUTTON_0)) { pedal_next_effect(); }
    if (button_was_pressed(BUTTON_1)) { next_test_mode(); }
    if (button_was_pressed(BUTTON_2)) { looper_toggle_overdub(); }
}

bool status_tick_is_due(void)
{
    milliseconds_elapsed++;
    if (milliseconds_elapsed % STATUS_TICK_MS != 0) { return false; }
    status_ticks++;
    return true;
}


// --- every status tick (50 ms) ---

void end_boot_beep_when_done(void)
{
    if (boot_beep_ticks_left == 0) { return; }      // no beep playing

    boot_beep_ticks_left--;
    if (boot_beep_ticks_left == 0)
    {
        set_mode(MODE_PASSTHROUGH);
    }
}

// Reading a meter clears it, so each one is read once per tick and kept here
// for the LEDs.
void update_meters(void)
{
    input_mean  = audio_in_mean();
    output_peak = audio_out_peak();
    dbg_in_mean  = input_mean;
    dbg_out_peak = output_peak;
}

static bool test_mode_led_is_on(void)
{
    switch (current_mode)
    {
        case MODE_PASSTHROUGH: return blink_is_on(10);    // 1 Hz
        case MODE_SINE:        return blink_is_on(2);     // 5 Hz
        default:               return true;               // silence: solid
    }
}

static bool loop_has_just_started(void)
{
    return looper_get_position() * looper_get_length_seconds() < LOOP_FLASH_SECONDS;
}

// LED1 belongs to the looper while it is doing something.
static bool led1_is_on(void)
{
    switch (looper_get_state())
    {
        case LOOPER_RECORDING:
        case LOOPER_OVERDUBBING:  return true;
        case LOOPER_LOADING:      return blink_is_on(1);  // 10 Hz
        case LOOPER_PLAYING:      return loop_has_just_started();
        default:                  return test_mode_led_is_on();
    }
}

void update_status_leds(void)
{
    set_led(TEST_MODE_LED_PIN, led1_is_on());

    bool signal_led_on = input_bias_is_out_of_range() ? blink_is_on(1)       // 10 Hz
                                                      : (output_peak > SIGNAL_THRESHOLD);
    set_led(SIGNAL_LED_PIN, signal_led_on);
}
