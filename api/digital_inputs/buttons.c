#include "../board.h"
#include "cybsp.h"

// A new level has to hold this long before it counts. Switch contacts bounce
// for a few ms; a footswitch may need more.
#define DEBOUNCE_MS 10
#define PULL_DOWN_SETTLE_MS 1

typedef struct {
    pin_t pin;
    bool is_footswitch;                // see below
    uint8_t ms_different;              // how long the pin has disagreed with level
    uint8_t level;                     // the pin's level, debounced
    volatile uint8_t was_pressed;      // set by a press, cleared when it is asked for
} button_t;

// The footswitches latch: each step flips the switch between GND and 3.3 V, and
// it stays there. So every change of level is one press, whichever way it goes.
// The buttons on the kit spring back: they pull their pin to GND while pressed,
// and only that counts.

static button_t buttons[NUM_BUTTONS] = {
    [BUTTON_0]         = { .pin = { BUTTON_0_PIN }, .is_footswitch = true },
    [BUTTON_1]         = { .pin = { BUTTON_1_PIN }, .is_footswitch = true },
    [BUTTON_2]         = { .pin = { BUTTON_2_PIN }, .is_footswitch = true },
    [BUTTON_3]         = { .pin = { BUTTON_3_PIN }, .is_footswitch = true },
    [BUTTON_ONBOARD_1] = { .pin = { ONBOARD_BUTTON_1_PIN } },
    [BUTTON_ONBOARD_2] = { .pin = { ONBOARD_BUTTON_2_PIN } },
};

static void debounce(button_t *button) {
    uint8_t new_level = (uint8_t)read_pin(button->pin);
    if (new_level == button->level) {
        button->ms_different = 0;
        return;
    }
    if (++button->ms_different < DEBOUNCE_MS) return;

    button->ms_different = 0;
    button->level = new_level;
    if (button->is_footswitch || new_level == 0) button->was_pressed = 1;
}

// The board config gives every button a pull-up. The footswitches get a
// pull-down instead, so one that isn't plugged in reads a steady GND. Then every
// level is read once: a footswitch left at 3.3 V at power-on isn't a press.
void init_buttons(void) {
    const XMC_GPIO_CONFIG_t input_with_pull_down = { .mode = XMC_GPIO_MODE_INPUT_PULL_DOWN };
    for (int button_index = 0; button_index < NUM_BUTTONS; button_index++) {
        const button_t *button = &buttons[button_index];
        if (button->is_footswitch) XMC_GPIO_Init(button->pin.port, button->pin.number, &input_with_pull_down);
    }
    XMC_Delay(PULL_DOWN_SETTLE_MS);
    for (int button_index = 0; button_index < NUM_BUTTONS; button_index++) {
        buttons[button_index].level = (uint8_t)read_pin(buttons[button_index].pin);
    }
}

// called every 1 ms by poll_inputs()
void poll_buttons(void) {
    for (int button_index = 0; button_index < NUM_BUTTONS; button_index++) {
        debounce(&buttons[button_index]);
    }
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
