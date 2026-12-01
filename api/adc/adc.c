// ADC: two inputs, each on a converter (VADC group) of its own.
//   audio             group 0, channel 0, which is AUDIO_INPUT_PIN
//   expression pedal  group 1, channel 2, which is EXPRESSION_PEDAL_PIN
// Both store their result in the result register of the same number as the channel.
//
// Oversampling: each start queues ADC_OVERSAMPLE back-to-back conversions
// (~1 us each). The result register adds them up in hardware and the read
// returns the average. Averaging 4 halves the random noise (+6 dB).
#include "../board.h"
#include "xmc_vadc.h"

#if ADC_OVERSAMPLE != 1 && ADC_OVERSAMPLE != 2 && ADC_OVERSAMPLE != 4
#error "ADC_OVERSAMPLE must be 1, 2 or 4"
#endif

#define AUDIO_GROUP                 VADC_G0
#define AUDIO_CHANNEL               0U
#define EXPRESSION_PEDAL_GROUP      VADC_G1
#define EXPRESSION_PEDAL_CHANNEL    2U

// Ungate the VADC clock, release its reset, then switch the module on.
static void enable_adc_module(void)
{
    XMC_VADC_GLOBAL_EnableModule();
    VADC->CLC = 0;
}

// Converter clock fADCI = 144 MHz / (DIVA + 1) = 28.8 MHz. Must be <= 30 MHz.
// DIVWC lets the DIVA write take effect.
static void set_converter_clock(void)
{
    VADC->GLOBCFG = (4UL << VADC_GLOBCFG_DIVA_Pos) | VADC_GLOBCFG_DIVWC_Msk;
}

// ANONC = 3: the group's converter stays powered (normal operation).
static void power_on_converter(VADC_G_TypeDef *group)
{
    group->ARBCFG = (3UL << VADC_G_ARBCFG_ANONC_Pos);
}

static void wait_for_calibration(const VADC_G_TypeDef *group)
{
    while (group->ARBCFG & VADC_G_ARBCFG_CAL_Msk) { }
}

// Calibrates every converter that is powered on.
static void run_startup_calibration(void)
{
    VADC->GLOBCFG |= VADC_GLOBCFG_SUCAL_Msk;
    wait_for_calibration(AUDIO_GROUP);
    wait_for_calibration(EXPRESSION_PEDAL_GROUP);
}

// Input class 0: 12-bit (CMS = 0), sample time = (2 + STCS) converter clocks
// = 12 / 28.8 MHz = 417 ns. The channel uses that class.
static void configure_channel(VADC_G_TypeDef *group, uint32_t channel)
{
    group->ICLASS[0] = (10UL << VADC_G_ICLASS_STCS_Pos);
    group->CHCTR[channel] = (0UL << VADC_G_CHCTR_ICLSEL_Pos) |
                            (channel << VADC_G_CHCTR_RESREG_Pos);
}

// DRCTR = N - 1: the result adds up N conversions, and its valid flag sets
// after the last one.
static void configure_result_averaging(VADC_G_TypeDef *group, uint32_t channel)
{
    group->RCR[channel] = ((uint32_t)(ADC_OVERSAMPLE - 1) << VADC_G_RCR_DRCTR_Pos);
}

// Queue source 0: ENGT = 1 converts entries as soon as they are queued,
// ASEN0 gives the queue its arbiter slot.
static void enable_conversion_queue(VADC_G_TypeDef *group)
{
    group->QMR0   = (1UL << VADC_G_QMR0_ENGT_Pos);
    group->ARBPR |= VADC_G_ARBPR_ASEN0_Msk;
}

static void init_input(VADC_G_TypeDef *group, uint32_t channel)
{
    configure_channel(group, channel);
    configure_result_averaging(group, channel);
    enable_conversion_queue(group);
}

// The pins are analog only: turn off their digital input buffers.
static void disable_pin_digital_inputs(void)
{
    XMC_GPIO_DisableDigitalInput(AUDIO_INPUT_PIN);
    XMC_GPIO_DisableDigitalInput(EXPRESSION_PEDAL_PIN);
}

// Queues N entries of the channel with no refill: exactly N conversions, back
// to back, all starting right at the call.
__STATIC_FORCEINLINE void queue_conversions(VADC_G_TypeDef *group, uint32_t channel)
{
    for (uint32_t conversion = 0; conversion < ADC_OVERSAMPLE; conversion++)
    {
        group->QINR0 = (channel << VADC_G_QINR0_REQCHNR_Pos);
    }
}

// The result holds the sum of N 12-bit conversions; return the rounded average.
__STATIC_FORCEINLINE uint16_t read_average(VADC_G_TypeDef *group, uint32_t channel)
{
    uint32_t sum = group->RES[channel] & 0xFFFFU;
    return (uint16_t)((sum + ADC_OVERSAMPLE / 2) / ADC_OVERSAMPLE);
}

void init_adc(void)
{
    enable_adc_module();
    set_converter_clock();
    power_on_converter(AUDIO_GROUP);
    power_on_converter(EXPRESSION_PEDAL_GROUP);
    run_startup_calibration();
    init_input(AUDIO_GROUP, AUDIO_CHANNEL);
    init_input(EXPRESSION_PEDAL_GROUP, EXPRESSION_PEDAL_CHANNEL);
    disable_pin_digital_inputs();

    adc_start_conversion();                 // so the first reads are valid
    adc_start_expression_pedal_conversion();
}

void adc_start_conversion(void) { queue_conversions(AUDIO_GROUP, AUDIO_CHANNEL); }
uint16_t adc_read(void)         { return read_average(AUDIO_GROUP, AUDIO_CHANNEL); }

void adc_start_expression_pedal_conversion(void) { queue_conversions(EXPRESSION_PEDAL_GROUP, EXPRESSION_PEDAL_CHANNEL); }
uint16_t adc_read_expression_pedal(void)         { return read_average(EXPRESSION_PEDAL_GROUP, EXPRESSION_PEDAL_CHANNEL); }
