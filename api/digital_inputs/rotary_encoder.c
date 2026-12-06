#include "../board.h"

// How the knob is read (quadrature decoding):
// Pins A and B together make a 2-bit state, A in bit 1 and B in bit 0. The knob
// rests at 11 in every detent, and one click walks through all four states:
//   clockwise:          11 -> 01 -> 00 -> 10 -> 11
//   counter-clockwise:  11 -> 10 -> 00 -> 01 -> 11
// Every step changes exactly one pin, and which pin changed first gives the
// direction. A click is counted when the knob lands back at 11.
#define DETENT_STATE 0x3

// A knob's button has to hold a new level this long before it counts.
#define PRESS_DEBOUNCE_MS 20

// rotary encoder struct (private to this file; other files use the functions in board.h)
typedef struct {
    pin_t pin_a, pin_b;          // A is the KY-040's CLK pin, B is its DT pin
    pin_t button_pin;
    uint8_t previous_state;      // last AB state (2 bits)
    int8_t  steps_since_detent;  // steps turned since the last detent: + clockwise, - counter-clockwise
    volatile int32_t clicks;     // clicks turned since the main loop last took them: + clockwise
    uint8_t ms_different;        // how long the button has disagreed with is_pressed
    volatile uint8_t is_pressed; // 1 while the button is held down
    volatile uint8_t was_pressed; // set by a press, cleared when it is asked for
} encoder_t;

// all encoders on the board
static encoder_t encoders[NUM_ENCODERS] = {
    { .pin_a = { ENCODER_0_CLK_PIN }, .pin_b = { ENCODER_0_DT_PIN }, .button_pin = { ENCODER_0_BUTTON_PIN } },
    { .pin_a = { ENCODER_1_CLK_PIN }, .pin_b = { ENCODER_1_DT_PIN }, .button_pin = { ENCODER_1_BUTTON_PIN } },
    { .pin_a = { ENCODER_2_CLK_PIN }, .pin_b = { ENCODER_2_DT_PIN }, .button_pin = { ENCODER_2_BUTTON_PIN } },
    { .pin_a = { ENCODER_3_CLK_PIN }, .pin_b = { ENCODER_3_DT_PIN }, .button_pin = { ENCODER_3_BUTTON_PIN } },
    { .pin_a = { ENCODER_4_CLK_PIN }, .pin_b = { ENCODER_4_DT_PIN }, .button_pin = { ENCODER_4_BUTTON_PIN } },
};

// Pressing the knob pulls the button pin low, so pressed reads as 0.
static void debounce_press(encoder_t *encoder) {
    uint8_t reads_pressed = (read_pin(encoder->button_pin) == 0);
    if (reads_pressed == encoder->is_pressed) {
        encoder->ms_different = 0;
        return;
    }
    if (++encoder->ms_different < PRESS_DEBOUNCE_MS) return;

    encoder->ms_different = 0;
    encoder->is_pressed = reads_pressed;
    if (reads_pressed) encoder->was_pressed = 1;
}

static uint8_t read_state(const encoder_t *encoder) {
    return (read_pin(encoder->pin_a) << 1) | read_pin(encoder->pin_b);
}

// +1 for a clockwise step, -1 for a counter-clockwise step.
// 0 when both pins changed at once: a step was missed, so the direction is unknown.
static int8_t turn_direction(uint8_t previous_state, uint8_t current_state) {
    uint8_t changed_pins = previous_state ^ current_state;
    if (changed_pins == 0x3) return 0;

    // Turning clockwise, the new B always equals the old A.
    uint8_t previous_a = (previous_state >> 1) & 1;
    uint8_t current_b = current_state & 1;
    return (previous_a == current_b) ? 1 : -1;
}

// Called when the knob lands back in a detent. A full click is 4 steps, but 2 is
// enough to count it, so one missed step does not lose the click.
static void count_click(encoder_t *encoder) {
    if      (encoder->steps_since_detent >=  2) encoder->clicks++;
    else if (encoder->steps_since_detent <= -2) encoder->clicks--;
    encoder->steps_since_detent = 0;
}

static void poll_encoder(encoder_t *encoder) {
    // read the button first: it must update even when the knob has not moved
    debounce_press(encoder);

    uint8_t current_state = read_state(encoder);
    if (current_state == encoder->previous_state) return;

    encoder->steps_since_detent += turn_direction(encoder->previous_state, current_state);
    encoder->previous_state = current_state;

    if (current_state == DETENT_STATE) count_click(encoder);
}

void init_encoders(void) {
    const XMC_GPIO_CONFIG_t input_with_pull_up = { .mode = XMC_GPIO_MODE_INPUT_PULL_UP };
    for (int encoder_index = 0; encoder_index < NUM_ENCODERS; encoder_index++) {
        encoder_t *encoder = &encoders[encoder_index];
        XMC_GPIO_Init(encoder->pin_a.port, encoder->pin_a.number, &input_with_pull_up);
        XMC_GPIO_Init(encoder->pin_b.port, encoder->pin_b.number, &input_with_pull_up);
        XMC_GPIO_Init(encoder->button_pin.port, encoder->button_pin.number, &input_with_pull_up);
        encoder->previous_state = read_state(encoder);
    }
}

// called every 1 ms by poll_inputs()
void poll_encoders(void) {
    for (int encoder_index = 0; encoder_index < NUM_ENCODERS; encoder_index++) {
        poll_encoder(&encoders[encoder_index]);
    }
}

// Clicks turned since the last call: + clockwise, - counter-clockwise. The
// encoders are counted in the input interrupt (PendSV), so the read and the reset
// happen with interrupts held off, or a click landing in between would be lost.
int encoder_take_clicks(int index) {
    __disable_irq();
    const int32_t clicks = encoders[index].clicks;
    encoders[index].clicks = 0;
    __enable_irq();
    return (int)clicks;
}

uint8_t encoder_is_pressed(int index) {
    return encoders[index].is_pressed;
}

// Interrupts are off for a moment so a press can't land between the read and the clear.
bool encoder_was_pressed(int index) {
    __disable_irq();
    const bool was_pressed = encoders[index].was_pressed;
    encoders[index].was_pressed = 0;
    __enable_irq();
    return was_pressed;
}
