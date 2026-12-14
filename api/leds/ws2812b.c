#include "api/leds/ws2812b.h"
#include "api/pedalboard/pedalboard.h"

#include <math.h>
#include <string.h>

#include "cybsp.h"
#include "xmc_device.h"
#include "xmc_gpio.h"
#include "xmc_scu.h"
#include "xmc_spi.h"

// WS2812B 800 kHz single-wire driver.
//
// On LED_DATA_PIN (P6.6), P6.6 is USIC2 channel 0's MOSI output (U2C0_DOUT0),
// the same SPI channel the display uses from the main loop. While Display CS
// is high, we borrow that channel at 3.27 MHz (4 SPI bits per WS2812B bit,
// 16-bit words) and stream the whole strip through its 32-word hardware TX
// FIFO (~156 us buffered). That runs with ALL interrupts enabled: zero audio
// dropouts and zero mid-frame WS2812B latches even under heavy 4-effect DSP.
// Any other GPIO pin falls back to DWT bit-banging.

#define MAX_STRIP_LEDS          64U
#define LED_RING_OFFSET         6U      // logical 0 starts at physical index 6 and wraps mod 16
#define KNOB5_INDEX             4
#define KNOB5_RECENT_MS         1500U
#define RAINBOW_HUE_SPAN        210U    // static rainbow across strip (red -> green -> blue -> violet)
#define TUNER_CENTER_LED        9U      // 10th pixel in the chain (0-based index 9 of 0..15)
#define TUNER_SIDE_LEDS         6U      // symmetric +/-6 LEDs: flat 8..3, sharp 10..15
#define TUNER_IN_TUNE_CENTS     1.5f
#define TUNER_CLOSE_CENTS       10.0f

typedef enum {
    BAR_MODE_SOLID = 0,
    BAR_MODE_RAINBOW = 1,
} bar_mode_t;

static XMC_GPIO_PORT_t *last_port = NULL;
static uint8_t last_pin_num = 0xFFU;
static uint32_t last_n = 0U;
static uint8_t last_r[MAX_STRIP_LEDS];
static uint8_t last_g[MAX_STRIP_LEDS];
static uint8_t last_b[MAX_STRIP_LEDS];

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

// Encodes a 4-bit nibble into 16 SPI bits at 3.273 MHz (305.6 ns/bit):
//   WS2812B '0' -> 1000 (306 ns high, 917 ns low)
//   WS2812B '1' -> 1110 (917 ns high, 306 ns low)
// 306 ns T0H sits in the center of both WS2812B (250..550 ns) and WS2812B-V5
// (220..380 ns) specs, avoiding '0' bits being misread as '1' bits.
static const uint16_t ws2812_nibble_lut[16] = {
    0x8888U, 0x888EU, 0x88E8U, 0x88EEU, 0x8E88U, 0x8E8EU, 0x8EE8U, 0x8EEEU,
    0xE888U, 0xE88EU, 0xE8E8U, 0xE8EEU, 0xEE88U, 0xEE8EU, 0xEEE8U, 0xEEEEU,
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

// Drives P6.6 via USIC2_CH0 (U2C0_DOUT0) at 3.273 MHz using its 32-word TX FIFO.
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

    // 3.273 MHz SPI clock -> 305.6 ns/bit, 4 bits = 1.222 us (~818 kHz WS2812B).
    // At 144 MHz fPERIPH: PDIV = 21 -> 144 MHz / ((21 + 1) * 2) = 3.273 MHz.
    const uint32_t fperiph = XMC_SCU_CLOCK_GetPeripheralClockFrequency();
    const uint32_t pdiv = ((fperiph + 3272727U) / (2U * 3272727U)) - 1U;
    XMC_USIC_CH_SetBaudrateDivider(spi, XMC_USIC_CH_BRG_CLOCK_SOURCE_DIVIDER,
                                   false, pdiv, XMC_USIC_CH_BRG_CTQSEL_PDIV, 0U, 1U);

    // Passive data level LOW (PDL = 0), MSB first, 16-bit words (4 LED bits),
    // unlimited frame length (FLE = 63, FEM = 0) so words stream back-to-back.
    spi->SCTR = (saved_sctr & ~(USIC_CH_SCTR_PDL_Msk | USIC_CH_SCTR_WLE_Msk | USIC_CH_SCTR_FLE_Msk)) |
                USIC_CH_SCTR_SDIR_Msk |
                (15UL << USIC_CH_SCTR_WLE_Pos) |
                (63UL << USIC_CH_SCTR_FLE_Pos);
    spi->PCR_SSCMode = saved_pcr & ~USIC_CH_PCR_SSCMode_FEM_Msk;

    // Clock one all-zero word while P6.6 is still GPIO low so DOUT0 is
    // guaranteed low before we mux P6.6 onto U2C0_DOUT0.
    spi_put_word(spi, 0x0000U);
    while (!spi_tx_idle(spi)) { }
    wait_cycles(DWT->CYCCNT, cycles_per_us * 12U);

    const XMC_GPIO_CONFIG_t spi_pin_cfg = {
        .mode = XMC_GPIO_MODE_OUTPUT_PUSH_PULL_ALT1,
        .output_level = XMC_GPIO_OUTPUT_LEVEL_LOW,
        .output_strength = XMC_GPIO_OUTPUT_STRENGTH_STRONG_SLOW_EDGE,
    };
    XMC_GPIO_Init(pin.port, pin.number, &spi_pin_cfg);

    // Hold low so the strip is guaranteed to be in reset before LED 0.
    wait_cycles(DWT->CYCCNT, reset_cycles);

    // Leading low word absorbs MSLS start delay cleanly; trailing low word
    // ensures the line settles low before latching.
    spi_put_word(spi, 0x0000U);
    for (uint32_t i = 0; i < n; i++)
    {
        spi_put_ws2812_byte(spi, buf_g[i]);
        spi_put_ws2812_byte(spi, buf_r[i]);
        spi_put_ws2812_byte(spi, buf_b[i]);
    }
    spi_put_word(spi, 0x0000U);

    while (!spi_tx_idle(spi)) { }
    // One 16-bit word still shifting out at 3.273 MHz takes ~4.9 us; wait 12 us
    // plus the >280 us latch period while U2C0_DOUT0 holds the line solidly low,
    // before XMC_GPIO_Init() briefly tri-states P6.6 when switching back to GPIO.
    wait_cycles(DWT->CYCCNT, cycles_per_us * 12U + reset_cycles);

    // Disconnect P6.6 from U2C0_DOUT0 BEFORE restoring display SPI so 36 MHz
    // display pixels never appear on the LED strip's data line.
    const XMC_GPIO_CONFIG_t gpio_low_cfg = {
        .mode = XMC_GPIO_MODE_OUTPUT_PUSH_PULL,
        .output_level = XMC_GPIO_OUTPUT_LEVEL_LOW,
        .output_strength = XMC_GPIO_OUTPUT_STRENGTH_STRONG_SLOW_EDGE,
    };
    XMC_GPIO_Init(pin.port, pin.number, &gpio_low_cfg);

    // Restore display SPI state and clear receive flags/buffers.
    spi->SCTR = saved_sctr;
    spi->BRG = saved_brg;
    spi->PCR_SSCMode = saved_pcr;
    for (int stage = 0; stage < 2; stage++) { (void)spi->RBUF; }
    XMC_SPI_CH_ClearStatusFlag(spi, XMC_SPI_CH_STATUS_FLAG_RECEIVE_INDICATION |
                                    XMC_SPI_CH_STATUS_FLAG_ALTERNATIVE_RECEIVE_INDICATION);
}

static void transmit_pixels(pin_t pin,
                            const uint8_t *buf_r,
                            const uint8_t *buf_g,
                            const uint8_t *buf_b,
                            uint32_t n)
{
    if (n > MAX_STRIP_LEDS) { n = MAX_STRIP_LEDS; }
    if (n == 0U) { return; }

    if (pin.port == last_port &&
        pin.number == last_pin_num &&
        n == last_n &&
        memcmp(buf_r, last_r, n) == 0 &&
        memcmp(buf_g, last_g, n) == 0 &&
        memcmp(buf_b, last_b, n) == 0)
    {
        return;
    }

    const XMC_GPIO_CONFIG_t out_cfg = {
        .mode = XMC_GPIO_MODE_OUTPUT_PUSH_PULL,
        .output_level = XMC_GPIO_OUTPUT_LEVEL_LOW,
        .output_strength = XMC_GPIO_OUTPUT_STRENGTH_STRONG_SLOW_EDGE,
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
    last_n = n;
    memcpy(last_r, buf_r, n);
    memcpy(last_g, buf_g, n);
    memcpy(last_b, buf_b, n);
}

static inline uint32_t ring_index(uint32_t logical)
{
    return (logical + LED_RING_OFFSET) % LED_STRIP_COUNT;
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

    const uint32_t total = (count > LED_STRIP_COUNT) ? count : LED_STRIP_COUNT;
    const uint32_t n = (total <= MAX_STRIP_LEDS) ? total : MAX_STRIP_LEDS;
    const uint32_t lit = (count <= n) ? count : n;

    uint8_t buf_r[MAX_STRIP_LEDS];
    uint8_t buf_g[MAX_STRIP_LEDS];
    uint8_t buf_b[MAX_STRIP_LEDS];

    for (uint32_t logical = 0; logical < n; logical++)
    {
        const uint32_t phys = (n == LED_STRIP_COUNT) ? ring_index(logical) : logical;
        if (logical >= lit)
        {
            buf_r[phys] = 0U;
            buf_g[phys] = 0U;
            buf_b[phys] = 0U;
        }
        else if (mode == BAR_MODE_RAINBOW)
        {
            // Span RAINBOW_HUE_SPAN from logical 0 (physical 6) around to logical n-1 (physical 5).
            uint8_t hue = (uint8_t)(((logical * RAINBOW_HUE_SPAN) / ((n > 1U) ? (n - 1U) : 1U)) + g);
            rainbow_wheel(hue, r, &buf_r[phys], &buf_g[phys], &buf_b[phys]);
        }
        else
        {
            buf_r[phys] = r;
            buf_g[phys] = g;
            buf_b[phys] = b;
        }
    }

    transmit_pixels(pin, buf_r, buf_g, buf_b, n);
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

static bool knob5_recently_turned(void)
{
    return pb.last_turn.valid &&
           pb.last_turn.knob == KNOB5_INDEX &&
           (pb.time_ms - pb.last_turn.time_ms) < KNOB5_RECENT_MS;
}

// Pure white bar for Master Output Volume: MUTE = 0 LEDs, -24..0 dB = 1..16 LEDs.
static void show_master_volume(pin_t pin, uint8_t brightness)
{
    if (pb_output_is_muted())
    {
        leds_set_bar(pin, 0U, 0U, 0U, 0U);
        return;
    }

    float db = pb.settings[SETTING_OUTPUT_LEVEL];
    if (db < OUTPUT_LEVEL_MIN_DB) { db = OUTPUT_LEVEL_MIN_DB; }
    if (db > OUTPUT_LEVEL_MAX_DB) { db = OUTPUT_LEVEL_MAX_DB; }
    float span = OUTPUT_LEVEL_MAX_DB - OUTPUT_LEVEL_MIN_DB;
    float fraction = (span > 0.0f) ? ((db - OUTPUT_LEVEL_MIN_DB) / span) : 1.0f;
    uint32_t lit = 1U + (uint32_t)(fraction * (float)(LED_STRIP_COUNT - 1U) + 0.5f);
    if (lit > LED_STRIP_COUNT) { lit = LED_STRIP_COUNT; }
    leds_set_white(pin, lit, brightness);
}

// 4-zone stompbox mirror on Pedalboard: 4 LEDs per slot starting at logical 0 (physical 6)
// in each pedal's enclosure color. Selected slot is bright (or center-2 dim when bypassed);
// unselected active pedals glow softly; selected "+ ADD" slot glows soft white.
static void show_pedalboard_zones(pin_t pin, uint8_t brightness)
{
    uint8_t buf_r[LED_STRIP_COUNT] = { 0 };
    uint8_t buf_g[LED_STRIP_COUNT] = { 0 };
    uint8_t buf_b[LED_STRIP_COUNT] = { 0 };

    int last_cursor = (pb.board_count < PB_MAX_PEDALS) ? pb.board_count : (pb.board_count - 1);
    if (last_cursor < 0) { last_cursor = 0; }
    int cursor = pb.cursor.board;
    if (cursor < 0) { cursor = 0; }
    if (cursor > last_cursor) { cursor = last_cursor; }

    const uint8_t dim_bright = (brightness >= 3U) ? (uint8_t)(brightness / 3U) : 1U;
    const uint8_t add_bright = (brightness >= 2U) ? (uint8_t)(brightness / 2U) : 1U;

    for (int s = 0; s < PB_MAX_PEDALS; s++)
    {
        const uint32_t base = (uint32_t)s * 4U;
        const bool is_selected = (s == cursor);

        if (s < pb.board_count)
        {
            const slot_t *slot = &pb.board[s];
            if (slot->type < 0 || slot->type >= FX_TYPE_COUNT) { continue; }
            const rgb_t col = FX_LIBRARY[slot->type].color;
            const uint8_t cr = (uint8_t)((col >> 16) & 0xFFU);
            const uint8_t cg = (uint8_t)((col >> 8) & 0xFFU);
            const uint8_t cb = (uint8_t)(col & 0xFFU);

            if (is_selected && slot->on)
            {
                for (uint32_t k = 0U; k < 4U; k++)
                {
                    const uint32_t idx = ring_index(base + k);
                    buf_r[idx] = scale_channel(cr, brightness);
                    buf_g[idx] = scale_channel(cg, brightness);
                    buf_b[idx] = scale_channel(cb, brightness);
                }
            }
            else if (is_selected && !slot->on)
            {
                // Center 2 LEDs lit dimly in the pedal's color = selected, bypassed.
                for (uint32_t k = 1U; k <= 2U; k++)
                {
                    const uint32_t idx = ring_index(base + k);
                    buf_r[idx] = scale_channel(cr, dim_bright);
                    buf_g[idx] = scale_channel(cg, dim_bright);
                    buf_b[idx] = scale_channel(cb, dim_bright);
                }
            }
            else if (slot->on)
            {
                for (uint32_t k = 0U; k < 4U; k++)
                {
                    const uint32_t idx = ring_index(base + k);
                    buf_r[idx] = scale_channel(cr, dim_bright);
                    buf_g[idx] = scale_channel(cg, dim_bright);
                    buf_b[idx] = scale_channel(cb, dim_bright);
                }
            }
        }
        else if (s == pb.board_count && is_selected)
        {
            // Cursor is on the "+ ADD" tile -> soft white in that slot's zone.
            for (uint32_t k = 0U; k < 4U; k++)
            {
                const uint32_t idx = ring_index(base + k);
                buf_r[idx] = add_bright;
                buf_g[idx] = add_bright;
                buf_b[idx] = add_bright;
            }
        }
    }

    transmit_pixels(pin, buf_r, buf_g, buf_b, LED_STRIP_COUNT);
}

// Live tuner meter centered on pixel index 9 (10th pixel in the chain).
// Symmetric +/-6 LEDs: flat = 8..3, center = 9, sharp = 10..15.
// Temporarily shows the blue A4 reference pitch bar while turning Knob 5.
static void show_tuner_leds(pin_t pin, uint8_t brightness)
{
    if (knob5_recently_turned())
    {
        float span = (float)(TUNER_REFERENCE_MAX - TUNER_REFERENCE_MIN);
        float fraction = (float)(pb.tuner.reference - TUNER_REFERENCE_MIN) / span;
        leds_show_level(pin, fraction,
                        scale_channel(25U,  brightness),
                        scale_channel(120U, brightness),
                        scale_channel(255U, brightness));
        return;
    }

    static const float LED_EDGES[TUNER_SIDE_LEDS] = { 4.0f, 8.0f, 14.0f, 22.0f, 34.0f, 50.0f };

    uint8_t buf_r[LED_STRIP_COUNT] = { 0 };
    uint8_t buf_g[LED_STRIP_COUNT] = { 0 };
    uint8_t buf_b[LED_STRIP_COUNT] = { 0 };

    const uint8_t target_g = (brightness >= 5U) ? (uint8_t)(brightness / 5U) : 1U;
    const uint8_t wing_g   = (brightness >= 4U) ? (uint8_t)(brightness / 4U) : 1U;

    if (!pb.tuner.signal)
    {
        // Faint green target dot at center (index 9) while waiting for a string.
        buf_g[TUNER_CENTER_LED] = target_g;
        transmit_pixels(pin, buf_r, buf_g, buf_b, LED_STRIP_COUNT);
        return;
    }

    const float cents = pb.tuner.cents;
    const float distance = fabsf(cents);

    if (distance <= TUNER_IN_TUNE_CENTS)
    {
        // Dead-on in tune: bright green center with soft green wings.
        buf_g[TUNER_CENTER_LED] = brightness;
        buf_g[TUNER_CENTER_LED - 1U] = wing_g;
        buf_g[TUNER_CENTER_LED + 1U] = wing_g;
    }
    else
    {
        uint32_t steps = TUNER_SIDE_LEDS;
        for (uint32_t i = 0U; i < TUNER_SIDE_LEDS; i++)
        {
            if (distance <= LED_EDGES[i])
            {
                steps = i + 1U;
                break;
            }
        }

        const bool close = (distance <= TUNER_CLOSE_CENTS);
        const uint8_t lr = scale_channel(255U, brightness);
        const uint8_t lg = close ? scale_channel(150U, brightness) : 0U;

        // Keep a dim green center target dot so the player can steer right into index 9.
        buf_g[TUNER_CENTER_LED] = target_g;

        for (uint32_t s = 1U; s <= steps; s++)
        {
            uint32_t idx = (cents < 0.0f) ? (TUNER_CENTER_LED - s) : (TUNER_CENTER_LED + s);
            if (idx < LED_STRIP_COUNT)
            {
                buf_r[idx] = lr;
                buf_g[idx] = lg;
            }
        }
    }

    transmit_pixels(pin, buf_r, buf_g, buf_b, LED_STRIP_COUNT);
}

void leds_update_for_pedalboard(pin_t pin, uint8_t brightness)
{
    switch (pb.screen)
    {
        case SCREEN_HOME:
        case SCREEN_MENU:
        case SCREEN_PRESETS:
        case SCREEN_SYSTEM:
            // Knob 5 controls Master Output Volume (MUTE, -24..0 dB) -> white bar.
            show_master_volume(pin, brightness);
            return;

        case SCREEN_LOOPER:
        {
            // Knob 5 controls loop volume (0..100%) -> static rainbow gradient.
            float fraction = (float)pb.looper.volume_percent / 100.0f;
            uint32_t lit = fraction_to_count(fraction);
            transmit_bar(pin, lit, BAR_MODE_RAINBOW, brightness, 0U, 0U);
            return;
        }

        case SCREEN_BOARD:
            // Knob 5 selects pedal slot -> 4-zone stompbox color mirror.
            show_pedalboard_zones(pin, brightness);
            return;

        case SCREEN_EQ:
        {
            // Knob 5 controls Global Noise Filter (0..10) -> cyan bar (amber while turning).
            if (pb.noise_filter <= 0)
            {
                leds_set_bar(pin, 0U, 0U, 0U, 0U);
                return;
            }
            float fraction = (float)pb.noise_filter / (float)NOISE_FILTER_MAX;
            if (knob5_recently_turned())
            {
                leds_show_level(pin, fraction,
                                scale_channel(255U, brightness),
                                scale_channel(165U, brightness),
                                0U);
            }
            else
            {
                leds_show_level(pin, fraction,
                                0U,
                                scale_channel(210U, brightness),
                                scale_channel(235U, brightness));
            }
            return;
        }

        case SCREEN_TUNER:
            // Live tuning meter centered at index 9; blue A4 bar while turning Knob 5.
            show_tuner_leds(pin, brightness);
            return;

        case SCREEN_SETTINGS:
        {
            // Knob 5 adjusts the selected setting's value, with distinct colors
            // per setting and per choice option.
            int cursor = pb.cursor.settings;
            if (cursor < 0)              { cursor = 0; }
            if (cursor >= SETTING_COUNT) { cursor = SETTING_COUNT - 1; }

            if (cursor == SETTING_OUTPUT_LEVEL)
            {
                show_master_volume(pin, brightness);
                return;
            }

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
                case SETTING_LIGHT_MODE:
                    if (option == LIGHT_MODE_ON) { r = 255U; g = 245U; b = 220U; } // Warm white (Light mode)
                    else                         { r = 60U;  g = 90U;  b = 180U; } // Deep blue (Dark mode)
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

        default:
            leds_set_bar(pin, 0U, 0U, 0U, 0U);
            return;
    }
}
