// The steps of main(): board start-up, the 1 ms loop timing, the boot beep,
// and the LEDs and meters. main.c explains what the LEDs mean. The buttons
// belong to the screen now (api/ui/ui.c).
#include "main_helpers.h"
#include "cybsp.h"
#include "cy_utils.h"
#include "xmc_gpio.h"
#include "api/board.h"
#include <stdio.h>

#define BOOT_BEEP_MS            1000U
#define STATUS_TICK_MS          50U       // LED / meter update period
#define SIGNAL_THRESHOLD        (AUDIO_FULL_SCALE / 32)  // -30 dBFS (64 counts on the 12-bit DAC)
// Input mean further than this from 0 means the bias is wrong. On the on-chip
// path that's 2048 +/- 341 counts (1.65 V +/- 0.27 V). The PCM1808 removes DC
// itself, so on I2S it shouldn't trip.
#define BIAS_TOLERANCE          (AUDIO_FULL_SCALE / 6)
#define SAMPLES_PER_MILLISECOND (AUDIO_SAMPLE_RATE_HZ / 1000U)

// Watch these in the debugger (Live Watch).
volatile int32_t dbg_in_mean;       // ~0 when the input bias is healthy
volatile uint32_t dbg_out_peak;

static uint32_t boot_beep_ticks_left;       // status ticks until the boot beep ends; 0 = no beep
static uint32_t next_wake_sample = SAMPLES_PER_MILLISECOND;
static uint32_t milliseconds_elapsed;
static uint32_t status_ticks;               // counts 50 ms ticks; times the LED blinking
static int32_t input_mean;                  // latest meter readings
static uint32_t input_peak;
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
    audio_set_test_mode(AUDIO_TEST_SINE_1K);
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
        audio_set_test_mode(AUDIO_TEST_NONE);
    }
}

// Reading a meter clears it, so each one is read once per tick and kept here
// for the LEDs.
void update_meters(void)
{
    input_mean  = audio_in_mean();
    input_peak  = audio_in_peak();
    output_peak = audio_out_peak();
    dbg_in_mean  = input_mean;
    dbg_out_peak = output_peak;
    ui_show_levels(input_peak, output_peak);
}

void update_status_leds(void)
{
    bool test_mode_led_on;
    switch (audio_test_mode())
    {
        case AUDIO_TEST_NONE:    test_mode_led_on = blink_is_on(10); break;    // 1 Hz
        case AUDIO_TEST_SINE_1K: test_mode_led_on = blink_is_on(2);  break;    // 5 Hz
        default:                 test_mode_led_on = true;            break;    // silence: solid
    }
    set_led(TEST_MODE_LED_PIN, test_mode_led_on);

    bool signal_led_on = input_bias_is_out_of_range() ? blink_is_on(1)       // 10 Hz
                                                      : (output_peak > SIGNAL_THRESHOLD);
    set_led(SIGNAL_LED_PIN, signal_led_on);
}
