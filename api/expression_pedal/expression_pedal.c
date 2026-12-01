// Expression pedal: a pot in a foot pedal, read by the ADC every 1 ms.
// Measured at the jack: 0.60 V foot off, 2.22 V fully pressed, 3.3 V unplugged.
#include "../board.h"

// ADC codes: volts / 3.3 * 4095. Each end is moved in a little (0.60 V is 745
// and 2.22 V is 2755) so the pedal always reaches exactly 0 and 1.
#define CODE_FOOT_OFF       800
#define CODE_FULLY_PRESSED  2700
#define CODE_UNPLUGGED      3475    // 2.8 V, halfway between fully pressed and unplugged

#define PLUG_IN_MS          50      // ignore the contacts bouncing as the plug goes in
#define FILTER_MS           20.0f

// Watch this in the debugger (Live Watch) to check the codes above.
volatile uint16_t dbg_expression_code;

static volatile bool connected;
static volatile float position;
static float filtered_code;
static int plugged_in_ms;

bool expression_pedal_is_connected(void)  { return connected; }
float expression_pedal_position(void)     { return position; }

static float position_from_code(float code)
{
    const float fraction = (code - CODE_FOOT_OFF) / (float)(CODE_FULLY_PRESSED - CODE_FOOT_OFF);
    if (fraction < 0.0f) { return 0.0f; }
    if (fraction > 1.0f) { return 1.0f; }
    return fraction;
}

static uint16_t read_code(void)
{
    const uint16_t code = adc_read_expression_pedal();   // started 1 ms ago
    adc_start_expression_pedal_conversion();
    return code;
}

void poll_expression_pedal(void)
{
    const uint16_t code = read_code();
    dbg_expression_code = code;

    if (code > CODE_UNPLUGGED) {
        connected = false;
        plugged_in_ms = 0;
        return;
    }
    if (plugged_in_ms < PLUG_IN_MS) {
        plugged_in_ms++;
        filtered_code = code;       // so the filter starts where the pedal is
        return;
    }
    filtered_code += (code - filtered_code) / FILTER_MS;
    position = position_from_code(filtered_code);
    connected = true;               // last: position is already right
}
