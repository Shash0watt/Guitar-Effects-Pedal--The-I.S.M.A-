#ifndef BOARD_H
#define BOARD_H

#include "xmc_gpio.h"
#include "looper/looper_state.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// === Pins ===
// Every pin the pedal uses, named once here; the rest of the code only uses
// these names. Each name stands for a port and a pin number together (P0_2
// means "XMC_GPIO_PORT0, 2"), so it can be passed straight to an XMC_GPIO
// function or used to fill in a pin_t.

// Which converters carry the audio:
//   1  external PCM1808 ADC + PCM5102 DAC over I2S (pins below)
//   0  the XMC's own ADC (P14.0) and DAC (P14.8)
// Both circuits can stay wired; only the selected one runs.
#define AUDIO_USE_I2S 1

// Which PCM1808 input channel(s) carry the guitar when AUDIO_USE_I2S is 1:
//   0  left only   (avoids mixing in a floating right channel)
//   1  right only  (avoids mixing in a floating left channel)
//   2  average left + right
#define AUDIO_I2S_INPUT_MODE 0

// On-chip audio. These two are fixed by the chip: P14.0 is the ADC input used
// (group 0, channel 0) and P14.8 is the output of DAC0.
#define AUDIO_INPUT_PIN         P14_0   // biased to 1.65 V
#define AUDIO_OUTPUT_PIN        P14_8

// Expression pedal jack: Arduino A2, ADC group 1, channel 2 (fixed by the chip).
// Through 1k, with 100 nF from the pin to GND. The jack must read 3.3 V with
// nothing plugged in; a floating pin would be taken for a pedal.
#define EXPRESSION_PEDAL_PIN    P14_2

// I2S audio: USIC2 channel 1, all on port 3 (headers X1/X2). See api/i2s/i2s.c.
// Clear of the encoders, buttons, LEDs, Ethernet, microSD and debug UART.
#define I2S_MCLK_PIN            P3_4    // X1.1   12 MHz -> PCM1808 SCKI
#define I2S_BCK_PIN             P3_13   // X2.1   3 MHz  -> both BCK
#define I2S_LRCK_PIN            P3_0    // X1.14  46.875 kHz -> both LRCK
#define I2S_DATA_IN_PIN         P3_12   // X2.2   <- PCM1808 DOUT
#define I2S_DATA_OUT_PIN        P3_11   // X2.3   -> PCM5102 DIN

// KY-040 encoders: CLK and DT are the two turn signals. All their pins read low
// when active. Their pull-ups come from the board config (Device Configurator),
// so a pin moved off P0 needs a pull-up set there too.
#define ENCODER_0_CLK_PIN       P0_0
#define ENCODER_0_DT_PIN        P0_1
#define ENCODER_0_BUTTON_PIN    P0_2
#define ENCODER_1_CLK_PIN       P0_3
#define ENCODER_1_DT_PIN        P0_4
#define ENCODER_1_BUTTON_PIN    P0_5
#define ENCODER_2_CLK_PIN       P0_6
#define ENCODER_2_DT_PIN        P0_7
#define ENCODER_2_BUTTON_PIN    P0_8
#define ENCODER_3_CLK_PIN       P0_9
#define ENCODER_3_DT_PIN        P0_10
#define ENCODER_3_BUTTON_PIN    P0_11
#define ENCODER_4_CLK_PIN       P1_0
#define ENCODER_4_DT_PIN        P1_1
#define ENCODER_4_BUTTON_PIN    P1_8

// The footswitches latch: each step flips between GND and 3.3 V, and every flip is
// one press. init_buttons() gives their pins pull-downs, so an unused one is steady.
// Footswitches 1-4 are BUTTON_0..3: each turns its own pedal in the chain on and
// off. On the Looper screen, 2 and 3 work the looper instead.
#define BUTTON_0_PIN            P0_15
#define BUTTON_1_PIN            P0_14
#define BUTTON_2_PIN            P0_13
#define BUTTON_3_PIN            P0_12

// microSD socket X401 on the Relax Kit (board user manual, table 9). Fixed by
// the board; driven by the SDMMC peripheral. There is no card-detect pin.
#define SD_CLK_PIN              P3_6
#define SD_CMD_PIN              P3_5
#define SD_DAT0_PIN             P4_0
#define SD_DAT1_PIN             P1_6
#define SD_DAT2_PIN             P1_7
#define SD_DAT3_PIN             P4_1

// On the Relax Kit itself.
#define ONBOARD_BUTTON_1_PIN    P15_13  // BUTTON1: spare
#define ONBOARD_BUTTON_2_PIN    P15_12  // BUTTON2: next pedal / home
#define TEST_MODE_LED_PIN       P5_9    // LED1
#define SIGNAL_LED_PIN          P5_8    // LED2: input health / signal present

// WS2812B LED strip: header X2 (P6.6). Set LED_STRIP_ENABLED to 1 to drive it.
#define LED_STRIP_ENABLED       1
#define LED_DATA_PIN            P6_6
#define LED_STRIP_COUNT         16U

// printf goes out the board's debug UART (P1.5 TX, P1.4 RX, 115200 baud),
// which the board config sets up.

// A pin stored in a table: fill it in with one of the names above.
typedef struct {
    XMC_GPIO_PORT_t *port;
    uint8_t number;
} pin_t;

// 1 when the pin is high, 0 when it is low.
static inline uint32_t read_pin(pin_t pin)
{
    return XMC_GPIO_GetInput(pin.port, pin.number);
}


// === Digital inputs (api/digital_inputs) ===
// poll_inputs() runs every 1 ms from a low-priority interrupt (PendSV, set off by
// the audio engine), so no click or press is missed while the main loop waits
// for the SD card. It must never call printf; print from the main loop instead.
// The interrupt itself, PendSV_Handler, is in main_helpers.c.

void poll_inputs(void);             // add any new input to it
void print_encoder_presses(void);   // call from the main loop

// The encoders have no end stops: they report clicks turned, and the screen
// decides what a click changes (a setting, a cursor...).
#define NUM_ENCODERS 5    // must match encoders[] in rotary_encoder.c
void init_encoders(void);                      // call once, after init_board() and before init_audio()
void poll_encoders(void);
int encoder_take_clicks(int index);            // clicks since the last call: + clockwise
uint8_t encoder_is_pressed(int index);         // 1 while the knob is pushed in (debounced)
bool encoder_was_pressed(int index);           // true once per press. A press is kept until it is asked for

// What each button does is decided in two places: the screen's buttons
// (BUTTON2, the footswitches) in api/ui/ui.c, the looper's in the
// "buttons" part of main_helpers.c. A new button is one more line in buttons[]
// and one more here.
enum {                    // must match buttons[] in buttons.c
    BUTTON_0, BUTTON_1, BUTTON_2, BUTTON_3,    // external, P0.15 .. P0.12
    BUTTON_ONBOARD_1,                          // BUTTON1 on the kit, P15.13
    BUTTON_ONBOARD_2,                          // BUTTON2 on the kit, P15.12
    NUM_BUTTONS
};
void init_buttons(void);                 // call once, after init_board() and before init_audio()
void poll_buttons(void);
bool button_was_pressed(int index);      // true once per press (a footswitch: per flip). Kept until it is asked for
#define FOOTSWITCH_COUNT 4               // footswitch 1 is BUTTON_0, 2 is BUTTON_1...
#define LOOPER_PREV_BUTTON   BUTTON_0    // on the Looper screen: footswitch 1, P0.15 (previous loop)
#define LOOPER_RECORD_BUTTON BUTTON_1    // footswitch 2, P0.14 (start / stop recording, or layer)
#define LOOPER_PLAY_BUTTON   BUTTON_2    // footswitch 3, P0.13 (turn loop on / off)
#define LOOPER_NEXT_BUTTON   BUTTON_3    // footswitch 4, P0.12 (next loop)


// === Expression pedal (api/expression_pedal) ===
// A foot pedal that works like a knob. Controls volume post-effects / pre-looper
// by default, and automatically drives WAH / WHAMMY whenever either is active.

void poll_expression_pedal(void);           // part of poll_inputs()
void print_expression_pedal_status(void);   // call from the main loop
bool expression_pedal_is_connected(void);
float expression_pedal_position(void);      // 0 = foot off (up) .. 1 = fully pressed
// The volume for the position, 1 (heel) .. 0 (toe), even in loudness along the
// travel; 1 when unplugged. Worked out every 1 ms, so it's cheap to read.
float expression_pedal_volume(void);


// === Audio engine (api/audio) ===
// An interrupt at the sample rate: read input -> effect -> write output.
// It runs at the highest priority (0); every other interrupt must use a lower
// priority (a larger number) or the audio will glitch.
//   I2S:     the I2S receive interrupt (USIC2_0_IRQn), once per frame.
//            The converters' clocks set the rate.
//   on-chip: SysTick.
// Every 1 ms it also sets off PendSV, the lowest-priority interrupt, which runs
// poll_inputs(). After the effect, the sample goes through looper_process().
//
// Samples are signed and centered on 0, in the range
// -AUDIO_FULL_SCALE .. AUDIO_FULL_SCALE - 1, on both paths.
#if AUDIO_USE_I2S
// 144 MHz / 3072: fixed by the I2S clock plan (exact 48 kHz isn't reachable).
#define AUDIO_SAMPLE_RATE_HZ 46875U
#define AUDIO_FULL_SCALE     8388608 // 24-bit samples
#else
// 96 kHz keeps the DAC's stair-step artifacts far above what we can hear.
// 48000U halves the processor load.
#define AUDIO_SAMPLE_RATE_HZ 96000U
#define AUDIO_FULL_SCALE     2048    // 12-bit samples
#endif

// An effect takes one sample and returns one sample, both centered on 0. It
// runs inside the audio interrupt, so it must be quick (under ~2500 CPU cycles
// at 46.875 kHz, ~1200 at 96 kHz) and never wait. The result is clipped for you.
typedef int32_t (*audio_effect_t)(int32_t sample);

typedef enum {
    AUDIO_TEST_NONE = 0,   // normal: input -> effect -> output
    AUDIO_TEST_MIDSCALE,   // output held at 0: silence
    AUDIO_TEST_SINE_1K,    // output plays a 1 kHz sine
} audio_test_mode_t;

void init_audio(uint32_t sample_rate_hz);          // call once, after cybsp_init()
void audio_set_effect(audio_effect_t effect);      // NULL = straight passthrough (the default)
void audio_set_test_mode(audio_test_mode_t mode);
audio_test_mode_t audio_test_mode(void);
uint32_t audio_sample_count(void);                 // samples since init (wraps around)

// Meters. Reading one clears it, so each call covers the time since the last.
uint32_t audio_out_peak(void);  // loudest output, 0..AUDIO_FULL_SCALE
uint32_t audio_in_peak(void);   // loudest input, 0..AUDIO_FULL_SCALE
// Share of the CPU the audio interrupt used since the last call, 0..100.
int audio_cpu_load_percent(void);
int32_t audio_in_mean(void);    // average input; ~0 when the input bias is right


// === Pedal (api/pedal) ===
// Runs the pedalboard's chain (api/pedalboard) on the live audio. The
// pedalboard holds what the player set; this applies it to the sound.

void init_pedal(void);              // call once, after init_audio() and init_ui()
void pedal_apply_board(void);       // call when pb_audio_dirty is set
void pedal_poll_synth(uint32_t now_ms);  // feeds YIN pitch to pitch-tracked synth pedals


// === Screen (api/ui, drawn by api/display) ===
// The 480 x 320 display and the controls. ui_poll() turns encoder clicks and
// button presses into events for the pedalboard (api/pedalboard), then redraws
// the current screen; only the 16 x 16 tiles that changed are sent.
//   BUTTON2 (P15.12)    home: next pedal; elsewhere: back to home
//   footswitches 1-4    tap: pedal 1-4 on/off
// The looper's footswitches, and its screen's urgent knob presses, are in main_helpers.c.

void init_ui(void);                // call once, before init_audio(): blocks about 1 s
void ui_poll(void);                 // call every 1 ms, from the main loop
bool ui_looper_screen_is_open(void);   // may be called from the input interrupt
// Call every 50 ms with the peaks from audio_in_peak() and audio_out_peak().
void ui_show_levels(uint32_t input_peak, uint32_t output_peak);


// === Freeze monitor (api/freeze_monitor) ===
// Records where the main loop was when it stopped, or where the firmware
// crashed, and prints it at the next start-up. While frozen, LED1 and LED2 blink
// in turn; after a crash both are solid. Needs AUDIO_USE_I2S (it uses SysTick).

typedef enum {
    LOOP_STEP_START_UP, LOOP_STEP_WAITING, LOOP_STEP_BUTTONS,
    LOOP_STEP_SCREEN, LOOP_STEP_LOOPER, LOOP_STEP_STATUS,
    LOOP_STEP_COUNT
} loop_step_t;

void freeze_monitor_report(void);           // call once, after init_board(): prints the last run's freeze
void freeze_monitor_start(void);            // call once, just before the main loop
void freeze_monitor_loop_ran(void);         // call once per pass of the main loop
void freeze_monitor_step(loop_step_t step); // call before each step of the main loop


// === SD card (api/sd_card) ===
// The card in X401 as numbered 512-byte sectors. Every call waits for the card
// (a few ms, sometimes 100+), so call them only from the main loop, never from
// an interrupt. Files are FatFs's job (lib/fatfs), which uses these through
// api/sd_card/diskio.c; writing sectors directly would damage the files on it.
#define SD_CARD_SECTOR_BYTES 512U

bool init_sd_card(void);               // false = no card, or it didn't answer. Can be called again
bool sd_card_is_ready(void);           // false before init, and after a read or write has failed
bool sd_card_is_write_protected(void); // the card refuses writes; reading still works
uint32_t sd_card_sector_count(void);   // 0 when not ready
bool sd_card_read(uint32_t sector, void *data, uint32_t count);
bool sd_card_write(uint32_t sector, const void *data, uint32_t count);
bool sd_card_sync(void);               // waits until everything written is stored


// === Looper (api/looper) ===
// Records what comes out of the effect to looper/loop.wav on the SD card and
// plays it back in a loop, mixed with the live sound. The live sound always
// passes through, whatever the looper or the card is doing.
//
// The looper never reads a button or a knob: something else calls these
// actions. For now that is the "buttons" part of main_helpers.c.
// Call everything here from the main loop only, except where it says otherwise.

#define LOOPER_DIR           "looper"
#define LOOPER_FILE          "looper/loop.wav"
#define LOOPER_OLD_FILE      "looper/old.wav"   // a loop.wav the looper didn't make
// The states and the shortest and longest loop: api/looper/looper_state.h

void init_looper(void);      // call once, after init_audio(). Opens the card; keeps the loop on it
void poll_looper(void);      // call every 1 ms: all of the looper's card work happens here
looper_state_t looper_get_state(void);
int32_t looper_process(int32_t sample);   // audio interrupt only: live sample in, mix out

// Recording. Each starts a new loop, replacing the old one, and stops by itself
// at the end. False = not now (already recording) or no card.
// looper_record() goes on until it is ended, or for LOOPER_MAX_SECONDS.
bool looper_record(void);
void looper_toggle_record(void);             // start / end; always a new loop
// The one-button looper: the first recording makes the loop, and after that it
// starts and ends layers on top of it. Use looper_clear() to start over.
void looper_record_or_layer(void);
bool looper_record_seconds(float seconds);   // a fixed length
// End the recording now, but never before LOOPER_MIN_SECONDS. These two may
// also be called from the input interrupt (PendSV), so the end isn't late when
// the main loop is waiting for the card.
void looper_finish_recording(void);
void looper_finish_and_play(void);           // ... and play it without a gap

// Playing
bool looper_play(void);          // while recording: play without a gap as soon as it ends
void looper_stop(void);          // while recording: ends it
void looper_toggle_play(void);   // while recording: ends it and plays
// Layers: adds the live sound to the loop, pass after pass, until it is called
// again. When the loop is stopped, plays it from the start and adds to it. May
// also be called from the input interrupt while the loop is playing.
void looper_toggle_overdub(void);
void looper_clear(void);         // stop and forget the current loop slot
void looper_clear_all(void);     // stop and forget all loop slots
void looper_select_slot(int slot);
void looper_next_slot(void);
void looper_prev_slot(void);
int  looper_get_slot(void);                  // selected slot, 0..LOOPER_SLOT_COUNT - 1
looper_state_t looper_get_slot_state(int slot);  // state of any slot (all 4 can play at once)
bool looper_slot_has_loop(int slot);         // true when that slot holds a recorded loop
bool looper_is_busy(void);                   // true when any slot is recording, layering, loading or stopping
void looper_set_level(float level);          // master loop volume, 0..1

float looper_get_length_seconds(void);       // 0 when there is no loop
float looper_get_position(void);             // 0..1 through the recording or the loop
float looper_get_position_seconds(void);     // the same, in seconds


// === Saved presets and settings (api/storage) ===
// On the SD card, in pedal/save_a.bin and save_b.bin. Main loop only: may wait
// for the card.

void init_storage(void);     // call once, after init_looper() has opened the card: loads them
void poll_storage(void);     // call every 1 ms: saves what changed


// === I2S (api/i2s) ===
// Used by the audio engine when AUDIO_USE_I2S is 1. Mono for now: the engine
// averages left and right in, and writes the same sample to both out.

void init_i2s(void);            // starts the clocks and the receive interrupt
// True when it has read a whole frame (left + right) from the receive FIFO.
// Samples are 24-bit, sign-extended to 32.
bool i2s_read_frame(int32_t *left, int32_t *right);
void i2s_write_frame(int32_t left, int32_t right);


// === ADC (api/adc) ===
// Two inputs, each on its own converter so neither delays the other: the audio
// (used only when AUDIO_USE_I2S is 0) and the expression pedal (always used).
// 12-bit. Each sample is the average of ADC_OVERSAMPLE quick conversions;
// averaging 4 halves the noise.
#define ADC_OVERSAMPLE 4   // 1, 2 or 4

void init_adc(void);            // call once, before init_audio(): sets up both
void adc_start_conversion(void);
uint16_t adc_read(void);        // 0..4095, from the conversion started last
void adc_start_expression_pedal_conversion(void);
uint16_t adc_read_expression_pedal(void);   // the same, for the pedal


// === DAC (api/dac) ===
// A write changes the output pin immediately. 0..4095 -> about 0.3..2.5 V.

void init_dac(void);
void dac_write(uint16_t code);  // 0..4095


// === LEDs (api/leds) ===
// Drives the WS2812B strip on `pin` (LED_DATA_PIN = P6_6). Keep `brightness`
// low (e.g. <= 50) if powered from the XMC's 5 V pin.
void leds_set_bar(pin_t pin, uint32_t count, uint8_t r, uint8_t g, uint8_t b);
void leds_set_white(pin_t pin, uint32_t count, uint8_t brightness);
void leds_show_level(pin_t pin, float fraction, uint8_t r, uint8_t g, uint8_t b);
void leds_update_for_pedalboard(pin_t pin, uint8_t brightness);

#ifdef __cplusplus
}
#endif

#endif /* BOARD_H */
