// The screen on the pedal: turns the encoders and buttons into events for the
// pedalboard (api/pedalboard), keeps the audio in step with it, and redraws.
//
// Everything here runs from the main loop, once per millisecond:
//   1. encoder clicks -> TURN events, knob presses -> PRESS events
//   2. BUTTON1, BUTTON2 and the footswitch (tap, or held 0.6 s) -> their events
//   3. if the pedalboard changed anything the audio uses, apply it
//   4. every 50 ms: the tuner's pitch reading, and the CPU load
//   5. a new frame after any event, and at least every 50 ms (meters, beat
//      lamp, toasts). gfx sends only the tiles that changed, so an idle frame
//      costs nothing on the display bus.
// Drawing a frame blocks the loop for up to ~80 ms on a change of screen. The
// encoders and buttons don't notice: they are read in the input interrupt
// (PendSV, every 1 ms), and this file asks for what they saw.
#include "../board.h"
#include "../display/hx8357.h"
#include "../pedalboard/pedalboard.h"
#include "../tuner/pitch.h"
#include "cybsp.h"
#include "gfx.h"
#include "ui_frame.h"

#include <math.h>

#define FRAME_INTERVAL_MS       50u
#define TUNER_INTERVAL_MS       50u
#define CPU_LOAD_INTERVAL_MS    500u
#define DISPLAY_CHECK_MS        1000u   // how often to make sure the display is still awake
#define SETTLE_MS               20u     // a button press must hold this long to count
#define FOOTSWITCH_HOLD_MS      600u    // held this long: tuner
#define TUNER_HOLD_MS           400u    // keep showing the last pitch through short gaps
#define METER_RANGE_DB          48.0f   // the meters show the top 48 dB

// A switch read every millisecond, with contact bounce filtered out.
typedef struct {
    bool is_down;           // settled state
    uint8_t settle_ms;      // how long the raw reading has disagreed with it
} debounced_switch_t;

static uint32_t now_ms;
static uint32_t last_frame_ms;
static uint32_t last_tuner_ms;
static uint32_t last_cpu_ms;
static uint32_t last_pitch_ms;
static uint32_t last_display_check_ms;

// Watch in the debugger: how many times the display had to be set up again.
volatile uint32_t dbg_display_restarts;
static bool events_this_millisecond;

// Watch in the debugger: how long drawing takes, in microseconds.
volatile uint32_t dbg_ui_frame_us;          // the last frame
volatile uint32_t dbg_ui_slowest_frame_us;  // the slowest since start-up (a change of screen)

static debounced_switch_t tap_tempo_button;
static debounced_switch_t button2;
static debounced_switch_t footswitch;
static uint32_t footswitch_down_since;
static bool footswitch_hold_sent;


// ============================================================================
// Where gfx sends finished pixels: the HX8357 driver
// ============================================================================

void gfx_backend_begin_window(int x, int y, int width, int height)
{
    display_start_pixels((uint16_t)x, (uint16_t)y, (uint16_t)width, (uint16_t)height);
}

void gfx_backend_send_pixels(const uint16_t *pixels, uint32_t count) { display_send_pixels(pixels, count); }
void gfx_backend_end_window(void) { display_finish_pixels(); }


// ============================================================================
// Inputs -> events
// ============================================================================

static void send_event(pb_event_type_t type, int knob, int dir)
{
    const pb_event_t event = { .type = type, .knob = knob, .dir = dir };
    ui_handle_event(&event);
    events_this_millisecond = true;
}

// Returns +1 on the millisecond a press settles down, -1 when it settles up, 0 otherwise.
static int settle(debounced_switch_t *button, bool reads_down)
{
    if (reads_down == button->is_down) {
        button->settle_ms = 0;
        return 0;
    }
    if (++button->settle_ms < SETTLE_MS) { return 0; }
    button->is_down = reads_down;
    button->settle_ms = 0;
    return reads_down ? 1 : -1;
}

static void read_encoders(void)
{
    for (int knob = 0; knob < NUM_ENCODERS; knob++) {
        int clicks = encoder_take_clicks(knob);
        for (; clicks > 0; clicks--) { send_event(PB_EVENT_TURN, knob, +1); }
        for (; clicks < 0; clicks++) { send_event(PB_EVENT_TURN, knob, -1); }
        if (encoder_was_pressed(knob)) { send_event(PB_EVENT_PRESS, knob, 0); }
    }
}

// A tap counts on release, so a hold can become the tuner instead.
static void read_footswitch(void)
{
    const int change = settle(&footswitch, button_is_pressed(FOOTSWITCH_BUTTON) != 0);
    if (change > 0) {
        footswitch_down_since = now_ms;
        footswitch_hold_sent = false;
    }
    if (footswitch.is_down && !footswitch_hold_sent && now_ms - footswitch_down_since >= FOOTSWITCH_HOLD_MS) {
        footswitch_hold_sent = true;
        send_event(PB_EVENT_FOOTSWITCH_HOLD, 0, 0);
    }
    if (change < 0 && !footswitch_hold_sent) { send_event(PB_EVENT_FOOTSWITCH, 0, 0); }
}

static void read_buttons(void)
{
    if (settle(&tap_tempo_button, button_is_pressed(BUTTON_ONBOARD_1) != 0) > 0) { send_event(PB_EVENT_BUTTON1, 0, 0); }
    if (settle(&button2, button_is_pressed(BUTTON_ONBOARD_2) != 0) > 0) { send_event(PB_EVENT_BUTTON2, 0, 0); }
    read_footswitch();
}


// ============================================================================
// Readings from the audio side
// ============================================================================

static void update_tuner(void)
{
    if (pb.screen != SCREEN_TUNER || now_ms - last_tuner_ms < TUNER_INTERVAL_MS) { return; }
    last_tuner_ms = now_ms;
    float hz = 0.0f;
    if (pitch_measure(&hz)) {
        last_pitch_ms = now_ms;
        pb_set_tuner_reading(true, hz);
    } else if (now_ms - last_pitch_ms > TUNER_HOLD_MS) {
        pb_set_tuner_reading(false, 0.0f);
    }
}

// Carries out what the Looper screen asked for, and copies the looper's state to it.
static void update_looper(void)
{
    const looper_action_t wanted = pb.looper.wanted;
    pb.looper.wanted = LOOPER_ACTION_NONE;
    switch (wanted) {
    case LOOPER_ACTION_RECORD_OR_LAYER: looper_record_or_layer(); break;
    case LOOPER_ACTION_TOGGLE_PLAY:     looper_toggle_play();     break;
    case LOOPER_ACTION_ERASE:           looper_clear();           break;
    default: break;
    }
    looper_set_level((float)pb.looper.volume_percent / 100.0f);
    pb_set_looper(looper_get_state(), looper_get_position_seconds(), looper_get_length_seconds());
    if (wanted == LOOPER_ACTION_RECORD_OR_LAYER && pb.looper.state == LOOPER_NO_CARD) {
        pb_toast("NO USABLE SD CARD", 2000);
    }
}

bool ui_looper_screen_is_open(void) { return pb.screen == SCREEN_LOOPER; }

static void update_cpu_load(void)
{
    if (now_ms - last_cpu_ms < CPU_LOAD_INTERVAL_MS) { return; }
    last_cpu_ms = now_ms;
    pb.system.cpu_load_percent = audio_cpu_load_percent();
}

// If the display restarted (its power was cut and restored, or it missed its
// set-up at power-on) it shows white and ignores pictures until it is set up
// again. So every second, ask it; if it answers that it's asleep, set it up and
// resend the whole screen. Setting up takes about a second, which is fine: it
// only happens when something went wrong.
static void keep_display_running(void)
{
    if (now_ms - last_display_check_ms < DISPLAY_CHECK_MS) { return; }
    last_display_check_ms = now_ms;
    if (!display_needs_setup()) { return; }
    dbg_display_restarts++;
    display_init();
    gfx_invalidate();
}

static float peak_to_level(uint32_t peak)
{
    if (peak == 0) { return 0.0f; }
    const float decibels = 20.0f * log10f((float)peak / (float)AUDIO_FULL_SCALE);
    return (decibels + METER_RANGE_DB) / METER_RANGE_DB;
}

void ui_show_levels(uint32_t input_peak, uint32_t output_peak)
{
    pb_set_levels(peak_to_level(input_peak), peak_to_level(output_peak), output_peak >= (uint32_t)AUDIO_FULL_SCALE - 1u);
}


// ============================================================================
// Public
// ============================================================================

void init_ui(void)
{
    display_init();
    pb_init();
    gfx_invalidate();
}

void ui_poll(void)
{
    now_ms++;
    pb_set_time(now_ms);
    events_this_millisecond = false;

    read_encoders();
    read_buttons();
    if (pb_audio_dirty) {
        pb_audio_dirty = false;
        pedal_apply_board();
    }
    update_looper();
    update_tuner();
    update_cpu_load();
    keep_display_running();

    if (events_this_millisecond || now_ms - last_frame_ms >= FRAME_INTERVAL_MS) {
        last_frame_ms = now_ms;
        const uint32_t start_cycle = DWT->CYCCNT;
        ui_render_frame();
        dbg_ui_frame_us = (DWT->CYCCNT - start_cycle) / (SystemCoreClock / 1000000u);
        if (dbg_ui_frame_us > dbg_ui_slowest_frame_us) { dbg_ui_slowest_frame_us = dbg_ui_frame_us; }
    }
}
