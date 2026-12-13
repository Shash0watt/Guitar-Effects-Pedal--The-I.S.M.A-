// The screen on the pedal: turns the encoders and buttons into events for the
// pedalboard (api/pedalboard), keeps the audio in step with it, and redraws.
//
// Everything here runs from the main loop, once per millisecond:
//   1. encoder clicks -> TURN events, knob presses -> PRESS events
//   2. BUTTON2 and the footswitches -> their events
//   3. if the pedalboard changed anything the audio uses, apply it
//   4. every 50 ms: the tuner's pitch reading, and the CPU load
//   5. a new frame after any event, and at least every 50 ms (meters,
//      toasts). gfx sends only the tiles that changed, so an idle frame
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

#define FRAME_INTERVAL_MS          50u
#define CONFETTI_FRAME_INTERVAL_MS 33u  // smoother animation while the confetti easter egg plays
#define TUNER_INTERVAL_MS       20u     // 50 Hz tuner updates for snappy response
#define CPU_LOAD_INTERVAL_MS    500u
#define DISPLAY_CHECK_MS        1000u   // how often to make sure the display is still awake
#define TUNER_HOLD_MS           250u    // keep showing the last pitch through short gaps
#define TUNER_SNAP_CENTS        45.0f   // jump larger than this = new string / note
#define TUNER_CONFIRM_CENTS     30.0f   // two readings within this confirm a lock or jump
#define METER_RANGE_DB          48.0f   // the meters show the top 48 dB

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

bool ui_looper_screen_is_open(void) { return pb.screen == SCREEN_LOOPER; }

static void read_encoders(void)
{
    for (int knob = 0; knob < NUM_ENCODERS; knob++) {
        int clicks = encoder_take_clicks(knob);
        for (; clicks > 0; clicks--) { send_event(PB_EVENT_TURN, knob, +1); }
        for (; clicks < 0; clicks++) { send_event(PB_EVENT_TURN, knob, -1); }
        if (encoder_was_pressed(knob)) { send_event(PB_EVENT_PRESS, knob, 0); }
    }
}

// The looper's footswitches, on its screen, are handled in main_helpers.c.
static bool is_for_the_looper(int button)
{
    return ui_looper_screen_is_open() &&
           (button == LOOPER_PREV_BUTTON || button == LOOPER_RECORD_BUTTON ||
            button == LOOPER_PLAY_BUTTON || button == LOOPER_NEXT_BUTTON);
}

static void read_footswitches(void)
{
    for (int index = 0; index < FOOTSWITCH_COUNT; index++) {
        const int button = BUTTON_0 + index;
        if (!is_for_the_looper(button) && button_was_pressed(button)) { send_event(PB_EVENT_FOOTSWITCH, index, 0); }
    }
}

static void read_buttons(void)
{
    if (button_was_pressed(BUTTON_ONBOARD_2)) { send_event(PB_EVENT_BUTTON2, 0, 0); }
    read_footswitches();
}


// ============================================================================
// Readings from the audio side
// ============================================================================

static float median3(float a, float b, float c)
{
    if (a > b) { float t = a; a = b; b = t; }
    if (b > c) { float t = b; b = c; c = t; }
    if (a > b) { float t = a; a = b; b = t; }
    return b;
}

static float cents_between(float a_hz, float b_hz)
{
    return 1200.0f * log2f(a_hz / b_hz);
}

static void update_tuner(void)
{
    static bool has_lock;
    static bool has_pending;
    static float pending_hz;
    static float smoothed_hz;
    static float history[3];
    static uint8_t history_index;

    if (pb.screen != SCREEN_TUNER) {
        has_lock = false;
        has_pending = false;
        return;
    }
    if (now_ms - last_tuner_ms < TUNER_INTERVAL_MS) { return; }
    last_tuner_ms = now_ms;

    float hz = 0.0f;
    if (!pitch_measure(&hz)) {
        if (now_ms - last_pitch_ms > TUNER_HOLD_MS) {
            has_lock = false;
            has_pending = false;
            if (pb.tuner.signal) {
                pb_set_tuner_reading(false, 0.0f);
                events_this_millisecond = true;
            }
        }
        return;
    }

    last_pitch_ms = now_ms;

    // Coming from silence, or jumping to a different note/string: wait for two
    // agreeing readings (20 ms) so single-frame pick transients or octave blips
    // never flash wrong notes, then snap immediately.
    if (!has_lock || fabsf(cents_between(hz, smoothed_hz)) > TUNER_SNAP_CENTS) {
        if (has_pending && fabsf(cents_between(hz, pending_hz)) <= TUNER_CONFIRM_CENTS) {
            smoothed_hz = 0.5f * (pending_hz + hz);
            history[0] = history[1] = history[2] = smoothed_hz;
            history_index = 0;
            has_lock = true;
            has_pending = false;
            pb_set_tuner_reading(true, smoothed_hz);
            events_this_millisecond = true;
        } else {
            pending_hz = hz;
            has_pending = true;
        }
        return;
    }

    // Locked onto the current note: 3-sample median kills isolated jitter, and
    // adaptive smoothing keeps the readout steady near tune while tracking peg turns.
    has_pending = false;
    history[history_index] = hz;
    history_index = (uint8_t)((history_index + 1u) % 3u);
    const float med_hz = median3(history[0], history[1], history[2]);
    const float diff_cents = fabsf(cents_between(med_hz, smoothed_hz));
    const float alpha = (diff_cents < 4.0f)  ? 0.25f
                      : (diff_cents < 15.0f) ? 0.50f
                                             : 0.80f;
    smoothed_hz += alpha * (med_hz - smoothed_hz);
    pb_set_tuner_reading(true, smoothed_hz);
    events_this_millisecond = true;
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
    case LOOPER_ACTION_ERASE_ALL:       looper_clear_all();       break;
    default: break;
    }
    looper_set_level((float)pb.looper.volume_percent / 100.0f);
    uint8_t occupied_mask = 0;
    looper_state_t slot_states[LOOPER_SLOT_COUNT];
    for (int slot = 0; slot < (int)LOOPER_SLOT_COUNT; slot++) {
        if (looper_slot_has_loop(slot)) { occupied_mask |= (uint8_t)(1U << slot); }
        slot_states[slot] = looper_get_slot_state(slot);
    }
    pb_set_looper(looper_get_state(), looper_get_position_seconds(), looper_get_length_seconds(),
                  looper_get_slot(), occupied_mask, slot_states);
    if (wanted == LOOPER_ACTION_RECORD_OR_LAYER && pb.looper.state == LOOPER_NO_CARD) {
        pb_toast("NO USABLE SD CARD", 2000);
    }
}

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

    read_buttons();         // first: a press belongs to the screen it was made on
    read_encoders();
    if (pb_audio_dirty) {
        pb_audio_dirty = false;
        pedal_apply_board();
    }
    update_looper();
    update_tuner();
    pedal_poll_synth(now_ms);
    update_cpu_load();
    keep_display_running();

    const uint32_t frame_interval = pb_confetti_active() ? CONFETTI_FRAME_INTERVAL_MS : FRAME_INTERVAL_MS;
    if (events_this_millisecond || now_ms - last_frame_ms >= frame_interval) {
        last_frame_ms = now_ms;
        const uint32_t start_cycle = DWT->CYCCNT;
        ui_render_frame();
        dbg_ui_frame_us = (DWT->CYCCNT - start_cycle) / (SystemCoreClock / 1000000u);
        if (dbg_ui_frame_us > dbg_ui_slowest_frame_us) { dbg_ui_slowest_frame_us = dbg_ui_frame_us; }
    }
}
