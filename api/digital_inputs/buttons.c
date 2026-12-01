#include "../board.h"
#include "cybsp.h"

// A new level has to hold this long before it counts. Switch contacts bounce
// for a few ms; a footswitch may need more.
#define DEBOUNCE_MS 10

typedef struct {
    pin_t pin;
    uint8_t pressed_level;             // what the pin reads while pressed
    uint8_t ms_different;              // how long the pin has disagreed with is_pressed
    uint16_t ms_held;                  // how long it has been held down; stops at BUTTON_HOLD_MS
    volatile uint8_t is_pressed;       // 1 while the button is held down
    volatile uint8_t was_pressed;      // set by a press, cleared when it is asked for
    volatile uint8_t was_held;         // the same, for a hold
} button_t;

// A footswitch sends 3.3 V while pressed and GND otherwise. The buttons on the
// kit pull their pin to GND.
#define FOOTSWITCH_PRESSED     1
#define ONBOARD_BUTTON_PRESSED 0

static button_t buttons[NUM_BUTTONS] = {
    [BUTTON_0]         = { .pin = { BUTTON_0_PIN }, .pressed_level = FOOTSWITCH_PRESSED },
    [BUTTON_1]         = { .pin = { BUTTON_1_PIN }, .pressed_level = FOOTSWITCH_PRESSED },
    [BUTTON_2]         = { .pin = { BUTTON_2_PIN }, .pressed_level = FOOTSWITCH_PRESSED },
    [BUTTON_3]         = { .pin = { BUTTON_3_PIN }, .pressed_level = FOOTSWITCH_PRESSED },
    [BUTTON_ONBOARD_1] = { .pin = { ONBOARD_BUTTON_1_PIN }, .pressed_level = ONBOARD_BUTTON_PRESSED },
    [BUTTON_ONBOARD_2] = { .pin = { ONBOARD_BUTTON_2_PIN }, .pressed_level = ONBOARD_BUTTON_PRESSED },
};

static void count_hold(button_t *button) {
    if (!button->is_pressed) {
        button->ms_held = 0;
        return;
    }
    if (button->ms_held == BUTTON_HOLD_MS) return;   // this hold has been counted
    if (++button->ms_held == BUTTON_HOLD_MS) button->was_held = 1;
}

static void debounce(button_t *button) {
    uint8_t reads_pressed = (read_pin(button->pin) == button->pressed_level);
    if (reads_pressed == button->is_pressed) {
        button->ms_different = 0;
        return;
    }
    if (++button->ms_different < DEBOUNCE_MS) return;

    button->ms_different = 0;
    button->is_pressed = reads_pressed;
    if (reads_pressed) button->was_pressed = 1;
}

static void poll_button(button_t *button) {
    debounce(button);
    count_hold(button);
}

// The board config gives every button a pull-up. The footswitches need a
// pull-down instead: they rest at GND, and one that isn't plugged in must not
// read as pressed.
void init_buttons(void) {
    const XMC_GPIO_CONFIG_t input_with_pull_down = { .mode = XMC_GPIO_MODE_INPUT_PULL_DOWN };
    for (int button_index = 0; button_index < NUM_BUTTONS; button_index++) {
        const button_t *button = &buttons[button_index];
        if (button->pressed_level != FOOTSWITCH_PRESSED) continue;
        XMC_GPIO_Init(button->pin.port, button->pin.number, &input_with_pull_down);
    }
}

// called every 1 ms by poll_inputs()
void poll_buttons(void) {
    for (int button_index = 0; button_index < NUM_BUTTONS; button_index++) {
        poll_button(&buttons[button_index]);
    }
}

uint8_t button_is_pressed(int index) {
    return buttons[index].is_pressed;
}

// Interrupts are off for a moment so a press can't land between the read and the clear.
static bool take(volatile uint8_t *flag) {
    __disable_irq();
    bool was_set = *flag;
    *flag = 0;
    __enable_irq();
    return was_set;
}

bool button_was_pressed(int index) {
    return take(&buttons[index].was_pressed);
}

bool button_was_held(int index) {
    return take(&buttons[index].was_held);
}
