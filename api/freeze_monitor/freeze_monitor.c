// Freeze monitor: notices when the main loop stops and records where it was.
//
// A 1 ms timer (SysTick) runs apart from the main loop and the audio. If the
// main loop hasn't come round for FREEZE_AFTER_MS, the timer records the step it
// was in and the exact instruction, and blinks both LEDs in turn. A crash
// (HardFault) is recorded the same way, with both LEDs solid.
//
// The record is in memory that a reset doesn't clear, so the next start-up
// prints it. Unplugging the power does lose it: use the RESET button.
// To turn an address into a line of code:
//   arm-none-eabi-addr2line -f -e build/APP_KIT_XMC47_RELAX_V1/Debug/*.elf <address>
//
// It can't see a freeze with interrupts off, or an audio interrupt that takes
// all of the CPU: the timer doesn't get to run in either.
#include "../board.h"
#include "cybsp.h"
#include <stdio.h>

#define FREEZE_AFTER_MS     3000U        // longer than any normal wait for the screen or the SD card
#define LED_FLIP_MS         125U
#define RECORD_IS_VALID     0x465A4D31UL // anything else: leftover power-on noise, or already reported

typedef enum { FREEZE_STUCK, FREEZE_RECOVERED, FREEZE_CRASHED } freeze_kind_t;

typedef struct {
    uint32_t valid;
    uint32_t kind;                  // freeze_kind_t
    uint32_t step;                  // loop_step_t
    uint32_t program_counter;
    uint32_t return_address;
    uint32_t audio_was_running;     // stuck: 1 = the audio went on without the main loop
    uint32_t fault_status;          // crashed: the CPU's CFSR register
    uint32_t seconds_running;
} freeze_record_t;

// 32 bytes; the linker script has room for 44 here.
static volatile freeze_record_t record __attribute__((section(".no_init")));

static volatile loop_step_t current_step = LOOP_STEP_START_UP;
static volatile uint32_t ms_since_loop_ran;
static volatile bool is_frozen;
static uint32_t ms_running;

static const char *step_name(uint32_t step)
{
    static const char *const names[LOOP_STEP_COUNT] = {
        [LOOP_STEP_START_UP] = "start-up", [LOOP_STEP_WAITING] = "waiting for the audio clock",
        [LOOP_STEP_BUTTONS]  = "buttons",  [LOOP_STEP_SCREEN]  = "screen",
        [LOOP_STEP_LOOPER]   = "looper / SD card", [LOOP_STEP_STATUS] = "meters and LEDs",
    };
    return step < LOOP_STEP_COUNT ? names[step] : "?";
}

void freeze_monitor_report(void)
{
    if (record.valid != RECORD_IS_VALID) { return; }
    record.valid = 0;

    static const char *const kinds[] = { "FROZE", "stalled, then recovered", "CRASHED" };
    printf("freeze monitor: last run %s after %lu s, in: %s\n",
           record.kind <= FREEZE_CRASHED ? kinds[record.kind] : "?",
           (unsigned long)record.seconds_running, step_name(record.step));
    printf("  at 0x%08lx, called from 0x%08lx, audio %s, fault status 0x%08lx\n",
           (unsigned long)record.program_counter, (unsigned long)record.return_address,
           record.audio_was_running ? "running" : "stopped", (unsigned long)record.fault_status);
}

void freeze_monitor_step(loop_step_t step)
{
    current_step = step;
}

void freeze_monitor_loop_ran(void)
{
    ms_since_loop_ran = 0;
    if (!is_frozen) { return; }
    is_frozen = false;
    record.kind = FREEZE_RECOVERED;
    printf("freeze monitor: the main loop stalled for over %u ms\n", FREEZE_AFTER_MS);
}

// `frame` is what the CPU saved when the exception interrupted the code:
// r0-r3, r12, lr, pc, psr.
static void write_record(freeze_kind_t kind, const uint32_t *frame)
{
    record.kind            = kind;
    record.step            = current_step;
    record.return_address  = frame[5];
    record.program_counter = frame[6];
    record.fault_status    = SCB->CFSR;
    record.seconds_running = ms_running / 1000U;
    record.valid           = RECORD_IS_VALID;
}

static void set_leds(bool test_mode_led_on, bool signal_led_on)
{
    XMC_GPIO_SetOutputLevel(TEST_MODE_LED_PIN, test_mode_led_on ? XMC_GPIO_OUTPUT_LEVEL_HIGH : XMC_GPIO_OUTPUT_LEVEL_LOW);
    XMC_GPIO_SetOutputLevel(SIGNAL_LED_PIN,    signal_led_on    ? XMC_GPIO_OUTPUT_LEVEL_HIGH : XMC_GPIO_OUTPUT_LEVEL_LOW);
}


// --- the two exceptions -------------------------------------------------------
// Each hands the saved registers to a C function. Naked: the compiler must not
// move the stack pointer before it is read.

__attribute__((used)) static void crashed(const uint32_t *frame)
{
    record.audio_was_running = 0;
    write_record(FREEZE_CRASHED, frame);
    set_leds(true, true);
    for (;;) { }                       // nothing can be trusted after a crash
}

__attribute__((naked)) void HardFault_Handler(void)
{
    __asm volatile("mrs r0, msp \n b crashed \n");
}

#if AUDIO_USE_I2S       // on the on-chip path SysTick is the audio clock, so there is no monitor

__attribute__((used)) static void monitor_tick(const uint32_t *frame)
{
    static uint32_t last_sample_count;
    static uint32_t ms_since_last_sample;

    ms_running++;
    const uint32_t samples = audio_sample_count();
    ms_since_last_sample = (samples == last_sample_count) ? ms_since_last_sample + 1U : 0U;
    last_sample_count = samples;

    ms_since_loop_ran++;
    if (ms_since_loop_ran < FREEZE_AFTER_MS) { return; }
    if (!is_frozen)
    {
        is_frozen = true;
        record.audio_was_running = ms_since_last_sample < 10U;
        write_record(FREEZE_STUCK, frame);
    }
    const bool flip = (ms_since_loop_ran / LED_FLIP_MS) & 1U;
    set_leds(flip, !flip);
}

__attribute__((naked)) void SysTick_Handler(void)
{
    __asm volatile("mrs r0, msp \n b monitor_tick \n");
}

#endif

void freeze_monitor_start(void)
{
#if AUDIO_USE_I2S
    SysTick_Config(SystemCoreClock / 1000U);
    // The lowest priority, the same as PendSV: the code it interrupts is then
    // always the main loop, never another interrupt.
    NVIC_SetPriority(SysTick_IRQn, (1UL << __NVIC_PRIO_BITS) - 1UL);
#endif
}
