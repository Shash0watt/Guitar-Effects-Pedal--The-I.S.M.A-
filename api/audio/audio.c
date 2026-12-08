// Audio sample engine: one interrupt per sample, input -> effect -> output.
//   AUDIO_USE_I2S 1: the I2S receive interrupt. PCM1808 in, PCM5102 out.
//   AUDIO_USE_I2S 0: SysTick at the sample rate. On-chip ADC in, DAC out.
// Both call process_sample(), which works on samples centered on 0.
// The looper (api/looper) taps in right after the effect.
#include "../board.h"
#include "../tuner/pitch.h"
#include "cybsp.h"
#include <math.h>

#define SINE_TABLE_LENGTH      48U
#define SINE_TEST_FREQUENCY_HZ 1000U
// The sine phase is a table index in 16.16 fixed point; it wraps after one cycle.
#define SINE_PHASE_WRAP ((uint32_t)SINE_TABLE_LENGTH << 16)

#if AUDIO_USE_I2S
// -20 dBFS: about 0.2 Vrms out of the PCM5102. Full scale (2.1 Vrms) would be
// painful in headphones.
#define SINE_TEST_AMPLITUDE (AUDIO_FULL_SCALE / 10)
#define TO_PITCH_SAMPLE(s)  ((s) >> 8)   // 24-bit (-8388608..8388607) -> 16-bit (-32768..32767)
#else
// About -6 dBFS: 0.54 V peak on P14.8.
#define SINE_TEST_AMPLITUDE 1000
#define TO_PITCH_SAMPLE(s)  ((s) << 4)   // 12-bit (-2048..2047) -> 16-bit (-32768..32752)
#endif

#define SAMPLES_PER_INPUT_POLL (AUDIO_SAMPLE_RATE_HZ / 1000U)   // 1 ms

#define DAC_MID_CODE 2048    // on-chip only: 12-bit unsigned codes, mid-scale = silence

// Watch these in the debugger (Live Watch) during bring-up. Both are centered
// on 0: audio_in_last stays near 0 on silence and swings with music.
volatile int32_t audio_in_last;
volatile int32_t audio_out_last;
volatile int32_t dbg_i2s_left_last;
volatile int32_t dbg_i2s_right_last;

static volatile uint32_t sample_count;
static volatile int64_t input_sum;                          // for audio_in_mean()
static volatile uint32_t input_count;
static volatile uint32_t output_peak;                       // for audio_out_peak()
static volatile uint32_t input_peak;                        // for audio_in_peak()
static volatile uint32_t busy_cycles;                       // for audio_cpu_load_percent()
static volatile audio_effect_t current_effect;              // NULL = passthrough
static volatile audio_test_mode_t test_mode = AUDIO_TEST_NONE;
static uint32_t sine_phase_step;                            // table entries per sample, 16.16
static int32_t sine_table[SINE_TABLE_LENGTH];               // one cycle, centered on 0

static void fill_sine_table(void)
{
    for (uint32_t index = 0; index < SINE_TABLE_LENGTH; index++)
    {
        float angle = 6.2831853f * (float)index / (float)SINE_TABLE_LENGTH;
        sine_table[index] = (int32_t)lrintf((float)SINE_TEST_AMPLITUDE * sinf(angle));
    }
}

// The Cortex-M4 cycle counter (DWT), for measuring the interrupt's CPU use.
static void start_cycle_counter(void)
{
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}

void init_audio(uint32_t sample_rate_hz)
{
    start_cycle_counter();
    fill_sine_table();
    // Table entries to advance per sample for a 1 kHz tone (~1.02 at 46.875 kHz).
    sine_phase_step = (uint32_t)(((uint64_t)SINE_TABLE_LENGTH * SINE_TEST_FREQUENCY_HZ << 16)
                                 / sample_rate_hz);

    // Runs poll_inputs(): below every other interrupt, above the main loop.
    NVIC_SetPriority(PendSV_IRQn, (1UL << __NVIC_PRIO_BITS) - 1UL);

#if AUDIO_USE_I2S
    init_i2s();                          // its interrupt is the sample clock
#else
    init_dac();
    // SysTick counts core clocks: 144 MHz / 96 kHz = 1500 per sample.
    SysTick_Config(SystemCoreClock / sample_rate_hz);
    NVIC_SetPriority(SysTick_IRQn, 0);   // highest: nothing delays a sample
#endif
}

void audio_set_effect(audio_effect_t effect)     { current_effect = effect; }
void audio_set_test_mode(audio_test_mode_t mode) { test_mode = mode; }
audio_test_mode_t audio_test_mode(void)          { return test_mode; }
uint32_t audio_sample_count(void)                { return sample_count; }

// The two meter reads below turn interrupts off for a few cycles so the sample
// interrupt cannot change a meter between reading it and clearing it.
int32_t audio_in_mean(void)
{
    __disable_irq();
    int64_t sum = input_sum;
    uint32_t count = input_count;
    input_sum = 0; input_count = 0;
    __enable_irq();
    return count ? (int32_t)(sum / (int64_t)count) : 0;
}

uint32_t audio_out_peak(void)
{
    __disable_irq();
    uint32_t peak = output_peak;
    output_peak = 0;
    __enable_irq();
    return peak;
}

// Interrupt cycles since the last call, as a share of all the cycles that passed.
int audio_cpu_load_percent(void)
{
    static uint32_t last_cycle_count;
    const uint32_t now = DWT->CYCCNT;
    __disable_irq();
    const uint32_t busy = busy_cycles;
    busy_cycles = 0;
    __enable_irq();
    const uint32_t elapsed = now - last_cycle_count;
    last_cycle_count = now;
    if (elapsed == 0) { return 0; }
    const uint32_t percent = (uint32_t)(((uint64_t)busy * 100u + elapsed / 2u) / elapsed);
    return percent > 100u ? 100 : (int)percent;
}

uint32_t audio_in_peak(void)
{
    __disable_irq();
    uint32_t peak = input_peak;
    input_peak = 0;
    __enable_irq();
    return peak;
}

// --- Steps of the sample interrupt ---
// __STATIC_FORCEINLINE (CMSIS) is `static inline` that the compiler must obey.
// The Debug build (-Og) leaves plain `static inline` as real calls, which
// would cost cycles on every sample.

__STATIC_FORCEINLINE int32_t next_test_sine_sample(void)
{
    static uint32_t phase;
    int32_t sample = sine_table[phase >> 16];
    phase += sine_phase_step;
    if (phase >= SINE_PHASE_WRAP) { phase -= SINE_PHASE_WRAP; }
    return sample;
}

__STATIC_FORCEINLINE int32_t clip(int32_t sample)
{
    if (sample < -AUDIO_FULL_SCALE)     { sample = -AUDIO_FULL_SCALE; }
    if (sample > AUDIO_FULL_SCALE - 1)  { sample = AUDIO_FULL_SCALE - 1; }
    return sample;
}

// Peaks = largest distance from 0. Mean = input sum / input count.
// The sum needs 64 bits: 256 full-scale 24-bit samples already overflow 32,
// and the main loop can be late when it is waiting for the SD card.
__STATIC_FORCEINLINE void update_meters(int32_t input, int32_t output)
{
    uint32_t magnitude = (uint32_t)((output < 0) ? -output : output);
    if (magnitude > output_peak) { output_peak = magnitude; }
    uint32_t input_magnitude = (uint32_t)((input < 0) ? -input : input);
    if (input_magnitude > input_peak) { input_peak = input_magnitude; }
    input_sum += input; input_count++;

    audio_in_last  = input;
    audio_out_last = output;
    sample_count++;
}

// Sets off PendSV (which calls poll_inputs) once per millisecond.
__STATIC_FORCEINLINE void trigger_input_poll(void)
{
    static uint32_t samples_since_poll;
    if (++samples_since_poll < SAMPLES_PER_INPUT_POLL) { return; }
    samples_since_poll = 0;
    SCB->ICSR = SCB_ICSR_PENDSVSET_Msk;
}

// One sample: centered input in, centered output out (already clipped).
// The looper hears everything, including the test tone, so it never loses its
// place when the test mode changes; the silence test is still silent.
__STATIC_FORCEINLINE int32_t process_sample(int32_t input)
{
    const uint32_t start_cycle = DWT->CYCCNT;
    pitch_capture_sample(TO_PITCH_SAMPLE(input));   // the tuner listens to the dry input (16-bit)
    int32_t output;
    if (test_mode == AUDIO_TEST_MIDSCALE)      { output = 0; }
    else if (test_mode == AUDIO_TEST_SINE_1K)  { output = next_test_sine_sample(); }
    else
    {
        audio_effect_t effect = current_effect;
        output = clip(effect ? effect(input) : input);
    }

    output = clip(looper_process(output));
    if (test_mode == AUDIO_TEST_MIDSCALE)      { output = 0; }

    update_meters(input, output);
    trigger_input_poll();
    busy_cycles += DWT->CYCCNT - start_cycle;
    return output;
}

#if AUDIO_USE_I2S

// Runs when the receive FIFO holds a whole frame. It loops in case a frame
// arrived while it was running. AUDIO_I2S_INPUT_MODE selects left, right, or
// averaged input; the same mono output sample goes to both sides coming out.
// The frame written now plays a few frames later (the transmit FIFO was primed
// with silence).
void USIC2_0_IRQHandler(void)   // USIC2 ch1 receive FIFO, see api/i2s/i2s.c
{
    int32_t left, right;
    while (i2s_read_frame(&left, &right))
    {
        dbg_i2s_left_last  = left;
        dbg_i2s_right_last = right;
#if AUDIO_I2S_INPUT_MODE == 0
        int32_t input = left;
#elif AUDIO_I2S_INPUT_MODE == 1
        int32_t input = right;
#else
        int32_t input = (left + right) / 2;
#endif
        int32_t output = process_sample(input);
        i2s_write_frame(output, output);
    }
}

#else

void SysTick_Handler(void)
{
    // This reads the conversion started on the previous tick (finished ~4 us
    // after it). Starting the next one first thing keeps the sample instant fixed.
    int32_t input = (int32_t)adc_read() - DAC_MID_CODE;
    adc_start_conversion();

    dac_write((uint16_t)(process_sample(input) + DAC_MID_CODE));
}

#endif
