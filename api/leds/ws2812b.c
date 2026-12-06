#include "api/leds/ws2812b.h"
#include "api/pedalboard/pedalboard.h"

#include "cybsp.h"
#include "xmc_device.h"
#include "xmc_gpio.h"
#include "xmc_scu.h"
#include "xmc_spi.h"

// WS2812B 800 kHz single-wire driver.
//
// On LED_DATA_PIN (P6.6), P6.6 is USIC2 channel 0's MOSI output (U2C0_DOUT0),
// the same SPI channel the display uses from the main loop. While Display CS
// is high, we borrow that channel at 2.4 MHz (3 SPI bits per WS2812B bit,
// 12-bit words) and stream the whole strip through its 32-word hardware TX
// FIFO (160 us buffered). That runs with ALL interrupts enabled: zero audio
// dropouts and zero mid-frame WS2812B latches even under heavy 4-effect DSP.
// Any other GPIO pin falls back to DWT bit-banging.

#define DIALS_PER_PAGE      4
#define KNOB4_INDEX         3
#define RAINBOW_FRAME_MS    16U     // ~60 fps animation on Looper
#define RAINBOW_HUE_STEP    3U      // hue units per frame (~1.35 s per full cycle)
#define RAINBOW_HUE_SPAN    112U    // ~157 deg across strip -> contrasting edges + smooth gradient

typedef enum {
    BAR_MODE_SOLID = 0,
    BAR_MODE_RAINBOW = 1,
} bar_mode_t;

static XMC_GPIO_PORT_t *last_port = NULL;
static uint8_t last_pin_num = 0xFFU;
static int32_t last_lit_count = -1;
static bar_mode_t last_mode = BAR_MODE_SOLID;
static uint8_t last_r = 0U;
static uint8_t last_g = 0U;
static uint8_t last_b = 0U;
static uint8_t rainbow_phase = 0U;
static uint32_t last_rainbow_ms = 0U;

static void enable_cycle_counter(void)
{
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}

static void wait_cycles(uint32_t start, uint32_t cycles)
{
    while ((DWT->CYCCNT - start) < cycles) { }
}

static void send_byte(XMC_GPIO_PORT_t *port,
                      uint32_t set_mask,
                      uint32_t reset_mask,
                      uint8_t byte,
                      uint32_t t0h_cycles,
                      uint32_t t1h_cycles,
                      uint32_t bit_cycles)
{
    for (uint8_t mask = 0x80U; mask != 0U; mask >>= 1U)
    {
        uint32_t high_cycles = (byte & mask) ? t1h_cycles : t0h_cycles;
        uint32_t bit_start = DWT->CYCCNT;

        port->OMR = set_mask;
        wait_cycles(bit_start, high_cycles);

        port->OMR = reset_mask;
        wait_cycles(bit_start, bit_cycles);
    }
}

static uint8_t scale_channel(uint8_t channel, uint8_t brightness)
{
    return (uint8_t)(((uint32_t)channel * (uint32_t)brightness) / 255U);
}

// Simple 0..255 hue color wheel for rainbow mode.
static void rainbow_wheel(uint8_t pos, uint8_t brightness, uint8_t *r, uint8_t *g, uint8_t *b)
{
    uint8_t rv, gv, bv;
    if (pos < 85U)
    {
        rv = (uint8_t)(255U - pos * 3U);
        gv = (uint8_t)(pos * 3U);
        bv = 0U;
    }
    else if (pos < 170U)
    {
        uint8_t p = (uint8_t)(pos - 85U);
        rv = 0U;
        gv = (uint8_t)(255U - p * 3U);
        bv = (uint8_t)(p * 3U);
    }
    else
    {
        uint8_t p = (uint8_t)(pos - 170U);
        rv = (uint8_t)(p * 3U);
        gv = 0U;
        bv = (uint8_t)(255U - p * 3U);
    }
    *r = scale_channel(rv, brightness);
    *g = scale_channel(gv, brightness);
    *b = scale_channel(bv, brightness);
}

// Encodes a 4-bit nibble into 12 SPI bits at 2.4 MHz (416.7 ns/bit):
//   WS2812B '0' -> 100 (417 ns high, 833 ns low)
//   WS2812B '1' -> 110 (833 ns high, 417 ns low)
static const uint16_t ws2812_nibble_lut[16] = {
    0x924U, 0x926U, 0x934U, 0x936U, 0x9A4U, 0x9A6U, 0x9B4U, 0x9B6U,
    0xD24U, 0xD26U, 0xD34U, 0xD36U, 0xDA4U, 0xDA6U, 0xDB4U, 0xDB6U,
};

static bool spi_tx_idle(XMC_USIC_CH_t *spi)
{
    return XMC_USIC_CH_TXFIFO_IsEmpty(spi) &&
           !(spi->TCSR & USIC_CH_TCSR_TDV_Msk);
}

static inline void spi_put_word(XMC_USIC_CH_t *spi, uint16_t word)
{
    while (spi->TRBSR & USIC_CH_TRBSR_TFULL_Msk) { }
    spi->IN[XMC_SPI_CH_MODE_STANDARD] = word;
}

static inline void spi_put_ws2812_byte(XMC_USIC_CH_t *spi, uint8_t byte)
{
    spi_put_word(spi, ws2812_nibble_lut[byte >> 4]);
    spi_put_word(spi, ws2812_nibble_lut[byte & 0x0FU]);
}

// Drives P6.6 via USIC2_CH0 (U2C0_DOUT0) at 2.4 MHz using its 32-word TX FIFO.
// Runs with all interrupts enabled so the audio ISR never drops frames and the
// hardware FIFO prevents any mid-frame gaps/latches even under heavy DSP load.
static void transmit_via_spi(pin_t pin,
                             const uint8_t *buf_g,
                             const uint8_t *buf_r,
                             const uint8_t *buf_b,
                             uint32_t n,
                             uint32_t cycles_per_us,
                             uint32_t reset_cycles)
{
    XMC_USIC_CH_t *const spi = CYBSP_DISPLAY_SPI_HW;

    // Keep the display deselected while we borrow its SPI channel.
    XMC_GPIO_SetOutputHigh(CYBSP_DISPLAY_CS_PORT, CYBSP_DISPLAY_CS_PIN);
    while (!spi_tx_idle(spi)) { }
    wait_cycles(DWT->CYCCNT, cycles_per_us * 2U);

    const uint32_t saved_brg  = spi->BRG;
    const uint32_t saved_sctr = spi->SCTR;
    const uint32_t saved_pcr  = spi->PCR_SSCMode;

    // 2.4 MHz SPI clock -> 416.7 ns/bit, 3 bits = 1.25 us (800 kHz WS2812B).
    // At 144 MHz fPERIPH: PDIV = 29 -> 144 MHz / ((29 + 1) * 2) = 2.400 MHz.
    const uint32_t fperiph = XMC_SCU_CLOCK_GetPeripheralClockFrequency();
    const uint32_t pdiv = ((fperiph + 2400000U) / (2U * 2400000U)) - 1U;
    XMC_USIC_CH_SetBaudrateDivider(spi, XMC_USIC_CH_BRG_CLOCK_SOURCE_DIVIDER,
                                   false, pdiv, XMC_USIC_CH_BRG_CTQSEL_PDIV, 0U, 1U);

    // Passive data level LOW (PDL = 0), MSB first, 12-bit words (4 LED bits),
    // unlimited frame length (FLE = 63, FEM = 0) so words stream back-to-back.
    spi->SCTR = (saved_sctr & ~(USIC_CH_SCTR_PDL_Msk | USIC_CH_SCTR_WLE_Msk | USIC_CH_SCTR_FLE_Msk)) |
                USIC_CH_SCTR_SDIR_Msk |
                (11UL << USIC_CH_SCTR_WLE_Pos) |
                (63UL << USIC_CH_SCTR_FLE_Pos);
    spi->PCR_SSCMode = saved_pcr & ~USIC_CH_PCR_SSCMode_FEM_Msk;

    // Clock one all-zero word while P6.6 is still GPIO low so DOUT0 is
    // guaranteed low before we mux P6.6 onto U2C0_DOUT0.
    spi_put_word(spi, 0x000U);
    while (!spi_tx_idle(spi)) { }
    wait_cycles(DWT->CYCCNT, cycles_per_us * 8U);

    const XMC_GPIO_CONFIG_t spi_pin_cfg = {
        .mode = XMC_GPIO_MODE_OUTPUT_PUSH_PULL_ALT1,
        .output_level = XMC_GPIO_OUTPUT_LEVEL_LOW,
        .output_strength = XMC_GPIO_OUTPUT_STRENGTH_STRONG_MEDIUM_EDGE,
    };
    XMC_GPIO_Init(pin.port, pin.number, &spi_pin_cfg);

    // Hold low so the strip is guaranteed to be in reset before LED 0.
    wait_cycles(DWT->CYCCNT, reset_cycles);

    // Leading low word absorbs MSLS start delay cleanly; trailing low word
    // ensures the line settles low before switching P6.6 back to GPIO.
    spi_put_word(spi, 0x000U);
    for (uint32_t i = 0; i < n; i++)
    {
        spi_put_ws2812_byte(spi, buf_g[i]);
        spi_put_ws2812_byte(spi, buf_r[i]);
        spi_put_ws2812_byte(spi, buf_b[i]);
    }
    spi_put_word(spi, 0x000U);

    while (!spi_tx_idle(spi)) { }
    // One 12-bit word still shifting out at 2.4 MHz takes 5 us; wait 12 us.
    wait_cycles(DWT->CYCCNT, cycles_per_us * 12U);

    // Disconnect P6.6 from U2C0_DOUT0 BEFORE restoring display SPI so 36 MHz
    // display pixels never appear on the LED strip's data line.
    const XMC_GPIO_CONFIG_t gpio_low_cfg = {
        .mode = XMC_GPIO_MODE_OUTPUT_PUSH_PULL,
        .output_level = XMC_GPIO_OUTPUT_LEVEL_LOW,
        .output_strength = XMC_GPIO_OUTPUT_STRENGTH_STRONG_MEDIUM_EDGE,
    };
    XMC_GPIO_Init(pin.port, pin.number, &gpio_low_cfg);

    // Restore display SPI state and clear receive flags/buffers.
    spi->SCTR = saved_sctr;
    spi->BRG = saved_brg;
    spi->PCR_SSCMode = saved_pcr;
    for (int stage = 0; stage < 2; stage++) { (void)spi->RBUF; }
    XMC_SPI_CH_ClearStatusFlag(spi, XMC_SPI_CH_STATUS_FLAG_RECEIVE_INDICATION |
                                    XMC_SPI_CH_STATUS_FLAG_ALTERNATIVE_RECEIVE_INDICATION);

    // Latch the new frame (>280 us low).
    wait_cycles(DWT->CYCCNT, reset_cycles);
}

static void transmit_bar(pin_t pin, uint32_t count, bar_mode_t mode, uint8_t r, uint8_t g, uint8_t b)
{
    if (count == 0U)
    {
        mode = BAR_MODE_SOLID;
        r = 0U;
        g = 0U;
        b = 0U;
    }

    if (pin.port == last_port &&
        pin.number == last_pin_num &&
        (int32_t)count == last_lit_count &&
        mode == last_mode &&
        r == last_r && g == last_g && b == last_b)
    {
        return;
    }

    const XMC_GPIO_CONFIG_t out_cfg = {
        .mode = XMC_GPIO_MODE_OUTPUT_PUSH_PULL,
        .output_level = XMC_GPIO_OUTPUT_LEVEL_LOW,
        .output_strength = XMC_GPIO_OUTPUT_STRENGTH_STRONG_MEDIUM_EDGE,
    };
    XMC_GPIO_Init(pin.port, pin.number, &out_cfg);
    enable_cycle_counter();

    // WS2812B timing at SystemCoreClock (144 MHz -> 1 cycle = 6.94 ns):
    //   1.25 us period (~180 cycles)
    //   0-bit high: 0.38 us (~55 cycles), low: ~0.87 us
    //   1-bit high: 0.80 us (~115 cycles), low: ~0.45 us
    //   Reset/latch: 300 us low (compatible with both WS2812B and WS2812B-V5)
    const uint32_t cycles_per_us = SystemCoreClock / 1000000U;
    const uint32_t bit_cycles    = (SystemCoreClock + 400000U) / 800000U;
    const uint32_t t0h_cycles    = (cycles_per_us * 38U) / 100U;
    const uint32_t t1h_cycles    = (cycles_per_us * 80U) / 100U;
    const uint32_t reset_cycles  = cycles_per_us * 300U;

    const uint32_t set_mask   = 1UL << pin.number;
    const uint32_t reset_mask = 1UL << (pin.number + 16U);
    const uint32_t total      = (count > LED_STRIP_COUNT) ? count : LED_STRIP_COUNT;

    // Precompute per-LED colors before transmitting.
    uint8_t buf_g[64];
    uint8_t buf_r[64];
    uint8_t buf_b[64];
    const uint32_t n = (total <= 64U) ? total : 64U;
    const uint32_t first_lit = n - ((count <= n) ? count : n);

    for (uint32_t i = 0; i < n; i++)
    {
        if (i < first_lit)
        {
            buf_r[i] = 0U;
            buf_g[i] = 0U;
            buf_b[i] = 0U;
        }
        else if (mode == BAR_MODE_RAINBOW)
        {
            // Span RAINBOW_HUE_SPAN (~157 deg) from the furthest LED (n-1) back
            // to LED 0 so the two edges are always contrasting colors with a
            // smooth shifting rainbow gradient between them.
            uint32_t step = (n - 1U) - i;
            uint8_t hue = (uint8_t)(((step * RAINBOW_HUE_SPAN) / ((n > 1U) ? (n - 1U) : 1U)) + g);
            rainbow_wheel(hue, r, &buf_r[i], &buf_g[i], &buf_b[i]);
        }
        else
        {
            buf_r[i] = r;
            buf_g[i] = g;
            buf_b[i] = b;
        }
    }

    // Use hardware SPI (U2C0_DOUT0 + 32-word TX FIFO) on P6.6 once display_init()
    // has configured the FIFO: zero interrupt masking and zero mid-frame gaps.
    if (pin.port == XMC_GPIO_PORT6 &&
        pin.number == 6U &&
        (CYBSP_DISPLAY_SPI_HW->TBCTR & USIC_CH_TBCTR_SIZE_Msk) != 0U)
    {
        transmit_via_spi(pin, buf_g, buf_r, buf_b, n, cycles_per_us, reset_cycles);
    }
    else
    {
        // Fallback bit-bang for non-P6.6 pins.
        pin.port->OMR = reset_mask;
        wait_cycles(DWT->CYCCNT, reset_cycles);

        const uint32_t old_basepri = __get_BASEPRI();
        __set_BASEPRI(1UL << (8U - __NVIC_PRIO_BITS));
        const uint32_t primask = __get_PRIMASK();

        for (uint32_t i = 0; i < n; i++)
        {
            __disable_irq();
            send_byte(pin.port, set_mask, reset_mask, buf_g[i], t0h_cycles, t1h_cycles, bit_cycles);
            send_byte(pin.port, set_mask, reset_mask, buf_r[i], t0h_cycles, t1h_cycles, bit_cycles);
            send_byte(pin.port, set_mask, reset_mask, buf_b[i], t0h_cycles, t1h_cycles, bit_cycles);
            if (primask == 0U)
            {
                __enable_irq();
                __ISB();
            }
        }

        __set_BASEPRI(old_basepri);
        wait_cycles(DWT->CYCCNT, reset_cycles);
    }

    last_port = pin.port;
    last_pin_num = pin.number;
    last_lit_count = (int32_t)count;
    last_mode = mode;
    last_r = r;
    last_g = g;
    last_b = b;
}

static uint32_t fraction_to_count(float fraction)
{
    if (fraction < 0.0f) { fraction = 0.0f; }
    if (fraction > 1.0f) { fraction = 1.0f; }

    uint32_t lit = (uint32_t)(fraction * (float)LED_STRIP_COUNT + 0.5f);
    if (lit > LED_STRIP_COUNT) { lit = LED_STRIP_COUNT; }
    return lit;
}

void leds_set_bar(pin_t pin, uint32_t count, uint8_t r, uint8_t g, uint8_t b)
{
    transmit_bar(pin, count, BAR_MODE_SOLID, r, g, b);
}

void leds_set_white(pin_t pin, uint32_t count, uint8_t brightness)
{
    transmit_bar(pin, count, BAR_MODE_SOLID, brightness, brightness, brightness);
}

void leds_show_level(pin_t pin, float fraction, uint8_t r, uint8_t g, uint8_t b)
{
    transmit_bar(pin, fraction_to_count(fraction), BAR_MODE_SOLID, r, g, b);
}

void leds_update_for_pedalboard(pin_t pin, uint8_t brightness)
{
    switch (pb.screen)
    {
        case SCREEN_HOME:
        {
            if (pb.board_count <= 0 || pb.selected < 0 || pb.selected >= pb.board_count)
            {
                leds_set_bar(pin, 0U, 0U, 0U, 0U);
                return;
            }

            const slot_t *slot = &pb.board[pb.selected];
            const int param_index = pb.page * DIALS_PER_PAGE + KNOB4_INDEX;
            if (slot->type < 0 || slot->type >= FX_TYPE_COUNT ||
                param_index >= FX_LIBRARY[slot->type].param_count)
            {
                // Selected pedal has no 4th parameter on this page -> knob 4 is idle.
                leds_set_bar(pin, 0U, 0U, 0U, 0U);
                return;
            }

            const fx_param_t *p = &FX_LIBRARY[slot->type].params[param_index];
            float span = p->maximum - p->minimum;
            float fraction = (span > 0.0f) ? ((slot->values[param_index] - p->minimum) / span) : 0.0f;

            // Warm white for normal parameter editing on Home.
            leds_show_level(pin, fraction,
                            scale_channel(255U, brightness),
                            scale_channel(175U, brightness),
                            scale_channel(85U,  brightness));
            return;
        }

        case SCREEN_LOOPER:
        {
            // Knob 4 controls loop volume (0..100%) -> ~60 fps shifting rainbow gradient.
            float fraction = (float)pb.looper.volume_percent / 100.0f;
            uint32_t lit = fraction_to_count(fraction);
            if (lit > 0U && (pb.time_ms - last_rainbow_ms) >= RAINBOW_FRAME_MS)
            {
                last_rainbow_ms = pb.time_ms;
                rainbow_phase = (uint8_t)(rainbow_phase + RAINBOW_HUE_STEP);
            }
            transmit_bar(pin, lit, BAR_MODE_RAINBOW, brightness, rainbow_phase, 0U);
            return;
        }

        case SCREEN_SETTINGS:
        {
            // Knob 4 adjusts the selected setting's value, with distinct colors
            // per setting and per choice option.
            int cursor = pb.cursor.settings;
            if (cursor < 0)              { cursor = 0; }
            if (cursor >= SETTING_COUNT) { cursor = SETTING_COUNT - 1; }

            const setting_info_t *item = &SETTINGS[cursor];
            float value = pb.settings[cursor];
            int option = (int)value;
            float fraction;
            if (item->options != NULL)
            {
                fraction = (item->option_count > 0U)
                         ? ((value + 1.0f) / (float)item->option_count)
                         : 0.0f;
            }
            else
            {
                float span = item->maximum - item->minimum;
                fraction = (span > 0.0f) ? ((value - item->minimum) / span) : 0.0f;
            }

            uint8_t r = 255U, g = 95U, b = 0U;
            switch (cursor)
            {
                case SETTING_BRIGHTNESS:
                    r = 255U; g = 180U; b = 20U;    // Warm gold
                    break;
                case SETTING_FOOTSWITCH:
                    if (option == FOOTSWITCH_STOMP) { r = 255U; g = 95U;  b = 0U;   } // Orange
                    else                            { r = 160U; g = 40U;  b = 255U; } // Purple
                    break;
                case SETTING_BYPASS:
                    if (option == 0)                { r = 30U;  g = 230U; b = 80U;  } // Green (True)
                    else                            { r = 0U;   g = 200U; b = 220U; } // Cyan (Buffered)
                    break;
                case SETTING_INPUT_TRIM:
                    r = 150U; g = 255U; b = 20U;    // Lime
                    break;
                case SETTING_OUTPUT_LEVEL:
                    r = 255U; g = 70U;  b = 10U;    // Orange-red
                    break;
                case SETTING_TUNER_MUTE:
                    if (option == TUNER_MUTE_ON)    { r = 255U; g = 30U;  b = 30U;  } // Red (Muted)
                    else                            { r = 30U;  g = 230U; b = 80U;  } // Green (Unmuted)
                    break;
                case SETTING_SCREEN_SAVER:
                    if (option == 0)                { r = 160U; g = 200U; b = 255U; } // Ice blue (Off)
                    else if (option == 1)           { r = 30U;  g = 120U; b = 255U; } // Blue (5 min)
                    else                            { r = 110U; g = 40U;  b = 255U; } // Indigo (15 min)
                    break;
                default:
                    break;
            }

            leds_show_level(pin, fraction,
                            scale_channel(r, brightness),
                            scale_channel(g, brightness),
                            scale_channel(b, brightness));
            return;
        }

        case SCREEN_TUNER:
        {
            // Knob 4 adjusts reference pitch (A = 430..450 Hz) -> Blue bar.
            float span = (float)(TUNER_REFERENCE_MAX - TUNER_REFERENCE_MIN);
            float fraction = (float)(pb.tuner.reference - TUNER_REFERENCE_MIN) / span;

            leds_show_level(pin, fraction,
                            scale_channel(25U,  brightness),
                            scale_channel(120U, brightness),
                            scale_channel(255U, brightness));
            return;
        }

        default:
            // Menu, Presets, Pedalboard editor, System:
            // Knob 4 turn does nothing on these pages -> keep LEDs off.
            leds_set_bar(pin, 0U, 0U, 0U, 0U);
            return;
    }
}
