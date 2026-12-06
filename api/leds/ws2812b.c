#include "api/leds/ws2812b.h"
#include "api/pedalboard/pedalboard.h"

#include "xmc_device.h"
#include "xmc_gpio.h"

// WS2812B 800 kHz single-wire bit-bang helper using the Cortex-M4 DWT cycle
// counter. Works on any free GPIO pin (configured via LED_DATA_PIN in board.h).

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
        .output_strength = XMC_GPIO_OUTPUT_STRENGTH_STRONG_SHARP_EDGE,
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

    // Precompute per-LED colors before masking interrupts.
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

    // Hold low briefly so the strip is guaranteed to be in reset before frame 0.
    pin.port->OMR = reset_mask;
    wait_cycles(DWT->CYCCNT, reset_cycles);

    // The audio interrupt (priority 0) must not wait for the whole strip: 16
    // LEDs take ~480 us, and the I2S receive FIFO only holds 4 frames (~85 us)
    // at 46.875 kHz, so masking the whole strip drops audio and causes clicks
    // (a ~60 Hz buzz on the Looper screen, where the strip updates every 16 ms).
    //
    // So interrupts are masked one LED at a time (~30 us, under 2 frames). In
    // the gaps between LEDs the audio interrupt catches up. The data line is
    // low in those gaps, and the LEDs only latch after 50 us or more low, so a
    // short gap doesn't break the frame. Every other interrupt is held off
    // for the whole strip with BASEPRI, so only the short audio handler can
    // run in a gap.
    const uint32_t old_basepri = __get_BASEPRI();
    __set_BASEPRI(1UL << (8U - __NVIC_PRIO_BITS));   // mask priority 1 and lower; audio (0) still runs
    const uint32_t primask = __get_PRIMASK();

    for (uint32_t i = 0; i < n; i++)
    {
        __disable_irq();
        // WS2812B expects GRB order, MSB first.
        send_byte(pin.port, set_mask, reset_mask, buf_g[i], t0h_cycles, t1h_cycles, bit_cycles);
        send_byte(pin.port, set_mask, reset_mask, buf_r[i], t0h_cycles, t1h_cycles, bit_cycles);
        send_byte(pin.port, set_mask, reset_mask, buf_b[i], t0h_cycles, t1h_cycles, bit_cycles);
        if (primask == 0U)
        {
            __enable_irq();   // the audio interrupt runs here if a frame is waiting
        }
    }

    __set_BASEPRI(old_basepri);

    // Latch the new frame (>280 us low).
    wait_cycles(DWT->CYCCNT, reset_cycles);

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
