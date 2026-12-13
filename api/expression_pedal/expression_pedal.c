// Expression pedal: a pot in a foot pedal, read by the ADC every 1 ms.
//
// Measured on 2026-12-01 (dbg_expression_code, pedal held at each position):
//   heel down (foot off)  ~800      halfway  ~1880      3/4  ~2650
//   toe down              ~2905     unplugged: 3.3 V = 4095
// Halfway sits halfway between the ends, so the pot is linear (a log pot
// would read ~1000 there). The reading is noisy: +-40 codes at rest, with the
// odd spike of +-150.
//
// Cleaning it up, every 1 ms:
//   raw code -> median of the last 3 (throws out single spikes)
//            -> low-pass (30 ms) -> position 0..1 between the two ends
//            -> volume curve -> expression_pedal_volume()
#include "../board.h"
#include <math.h>
#include <stdio.h>

// The ends are moved in from the measured ~800 and ~2905 by more than the
// filtered noise, so heel down always gives exactly 0 and toe down exactly 1.
#define CODE_FOOT_OFF       870
#define CODE_FULLY_PRESSED  2840
#define CODE_UNPLUGGED      3475    // 2.8 V: well above toe down, well below 3.3 V

#define PLUG_IN_MS          50      // ignore the contacts bouncing as the plug goes in
#define FILTER_MS           30.0f

// The volume curve: even steps in loudness along the travel, like the audio
// taper pot in a real volume pedal. Halfway is -20 dB (a quarter as loud),
// 1/4 is about -10 dB, 3/4 about -33 dB, and toe down is silent.
//   volume = (e^(-k p) - e^(-k)) / (1 - e^(-k)),  k = 4.6 (e^(-k/2) = 0.1)
// The e^(-k) terms pull the curve down to exactly 0 at the toe and keep 1 at
// the heel.
#define VOLUME_CURVE_K      4.6f

// Watch these in the debugger (Live Watch) to check the codes above.
volatile uint16_t dbg_expression_code;           // raw
volatile uint16_t dbg_expression_filtered_code;

static volatile bool connected;
static volatile float position;
static volatile float volume = 1.0f;
static float filtered_code;
static uint16_t recent_codes[3];
static int plugged_in_ms;

bool expression_pedal_is_connected(void)  { return connected; }
float expression_pedal_position(void)     { return position; }
__attribute__((optimize("O2")))
float expression_pedal_volume(void)       { return connected ? volume : 1.0f; }

static float position_from_code(float code)
{
    const float fraction = (code - CODE_FOOT_OFF) / (float)(CODE_FULLY_PRESSED - CODE_FOOT_OFF);
    if (fraction < 0.0f) { return 0.0f; }
    if (fraction > 1.0f) { return 1.0f; }
    return fraction;
}

static float volume_from_position(float travel)
{
    const float floor = expf(-VOLUME_CURVE_K);
    return (expf(-VOLUME_CURVE_K * travel) - floor) / (1.0f - floor);
}

static uint16_t median_of_3(uint16_t a, uint16_t b, uint16_t c)
{
    if (a > b) { uint16_t t = a; a = b; b = t; }
    if (b > c) { b = c; }
    return (a > b) ? a : b;
}

static uint16_t read_code(void)
{
    const uint16_t code = adc_read_expression_pedal();   // started 1 ms ago
    adc_start_expression_pedal_conversion();
    return code;
}

void poll_expression_pedal(void)
{
    const uint16_t raw = read_code();
    dbg_expression_code = raw;
    recent_codes[2] = recent_codes[1];
    recent_codes[1] = recent_codes[0];
    recent_codes[0] = raw;

    if (raw > CODE_UNPLUGGED) {
        connected = false;
        plugged_in_ms = 0;
        return;
    }
    if (plugged_in_ms < PLUG_IN_MS) {
        plugged_in_ms++;
        filtered_code = raw;        // so the filter starts where the pedal is
        recent_codes[1] = recent_codes[2] = raw;
        return;
    }
    const uint16_t code = median_of_3(recent_codes[0], recent_codes[1], recent_codes[2]);
    filtered_code += (code - filtered_code) / FILTER_MS;
    dbg_expression_filtered_code = (uint16_t)filtered_code;
    position = position_from_code(filtered_code);
    volume = volume_from_position(position);
    connected = true;               // last: position and volume are already right
}

void print_expression_pedal_status(void)
{
    static bool was_connected;
    const bool is_connected = connected;
    if (is_connected == was_connected) { return; }
    was_connected = is_connected;
    if (is_connected) {
        printf("expression pedal detected (adc=%u, pos=%d%%)\n",
               (unsigned)dbg_expression_code, (int)(position * 100.0f + 0.5f));
    } else {
        printf("expression pedal disconnected (adc=%u)\n",
               (unsigned)dbg_expression_code);
    }
}
