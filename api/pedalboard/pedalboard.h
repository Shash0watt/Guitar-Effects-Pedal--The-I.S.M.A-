#ifndef PEDALBOARD_H
#define PEDALBOARD_H

// The pedal as the player sees it: a chain of up to 4 effects ("pedals"),
// each on or off with its own settings, plus presets, tuner and
// settings. Plain C with no hardware access: the screens read `pb` and change
// it only through the pb_* actions below; api/pedal applies the chain to the
// audio.
//
// Controls (handled in pb_handle_global_input, the rest by each screen):
//   footswitch tap   1-4: toggles pedal 1-4 (the first: or next preset, see settings)
//                    Looper screen: 2 and 3 work the looper (main_helpers.c)
//                    Tuner: any of them leaves it
//   BUTTON2          home: select the next pedal; any other screen: home
//   encoders         depend on the screen; knob 4 press is BACK outside home

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../looper/looper_state.h"

#define PB_MAX_PEDALS   4       // one for each footswitch
#define PB_MAX_PARAMS   6
#define PB_PRESET_COUNT 9
#define PB_NAME_LENGTH  12
#define PB_PASSTHROUGH_PRESET 0     // no pedals; can't be saved over
#define PB_CHIPTUNE_PRESET    6     // fixed Chiptune preset; can't be saved over
#define PB_VIOLIN_PRESET      7     // fixed Bowed Violin preset; can't be saved over
#define TUNER_REFERENCE_MIN 430     // A4, Hz
#define TUNER_REFERENCE_MAX 450
#define GLOBAL_EQ_BANDS     4       // 100 Hz, 400 Hz, 1.6 kHz, 4.5 kHz
#define GLOBAL_EQ_MIN_DB    (-12.0f)
#define GLOBAL_EQ_MAX_DB    12.0f
#define GLOBAL_EQ_STEP_DB   0.5f
#define NOISE_FILTER_MAX     10      // 0 = off, 1..10 = hum filter + gate (-75..-30 dB)
#define OUTPUT_LEVEL_MUTE_DB (-25.0f)   // bottom step = full mute (0 LEDs, 0.0 gain)
#define OUTPUT_LEVEL_MIN_DB  (-24.0f)   // quietest audible step (1 LED)
#define OUTPUT_LEVEL_MAX_DB  0.0f       // unity gain (no boost)
#define OUTPUT_LEVEL_STEP_DB 1.0f

// Colours are written 0xRRGGBB everywhere in the UI and converted to the
// display's RGB565 when drawn.
typedef uint32_t rgb_t;

// === The effect library ===

typedef enum {
    FX_GATE, FX_COMP, FX_BOOST, FX_DRIVE, FX_DIST, FX_FUZZ, FX_EQ,
    FX_WAH, FX_WHAMMY,
    FX_CHORUS, FX_FLANGE, FX_PHASER, FX_TREM, FX_DELAY, FX_REVERB,
    FX_CHIPTUNE, FX_VIOLIN, FX_ARP,
    FX_TYPE_COUNT,
    FX_EMPTY = -1,      // "no pedal": used to remove one in the editor
} fx_type_t;

// One setting of an effect: a number (min..max in steps) or a choice of options.
typedef struct {
    const char *label;              // "DRIVE"
    const char *unit;               // "dB", "ms", "" ...
    float minimum, maximum, step;
    float default_value;            // for options: the option index
    bool show_plus;                 // "+6" rather than "6"
    const char *const *options;     // NULL for numbers
    uint8_t option_count;
} fx_param_t;

typedef struct {
    const char *tile;               // name on the little stompbox: "DRIVE"
    const char *name;               // full name: "OVERDRIVE"
    const char *kind;               // "GAIN", "MODULATION" ...
    const char *blurb;              // one sentence on what it does
    rgb_t color;                    // enclosure colour
    const fx_param_t *params;
    uint8_t param_count;
} fx_info_t;

extern const fx_info_t FX_LIBRARY[FX_TYPE_COUNT];

// === The chain ===

typedef struct {
    int8_t type;                    // fx_type_t
    bool on;
    float values[PB_MAX_PARAMS];    // options are stored as their index
} slot_t;

typedef struct {
    char name[PB_NAME_LENGTH];
    uint8_t count;
    slot_t slots[PB_MAX_PEDALS];
} preset_t;

// === Screens, settings and lists ===

typedef enum {
    SCREEN_HOME, SCREEN_MENU, SCREEN_PRESETS, SCREEN_BOARD,
    SCREEN_TUNER, SCREEN_LOOPER, SCREEN_SETTINGS, SCREEN_SYSTEM,
    SCREEN_EQ,
    SCREEN_COUNT,
} screen_id_t;

typedef enum {
    SETTING_FOOTSWITCH, SETTING_BYPASS, SETTING_INPUT_TRIM,
    SETTING_OUTPUT_LEVEL, SETTING_TUNER_MUTE, SETTING_SCREEN_SAVER,
    SETTING_LIGHT_MODE,
    SETTING_COUNT,
} setting_id_t;

// Option indexes of the option settings.
enum { LIGHT_MODE_OFF = 0, LIGHT_MODE_ON = 1 };
enum { FOOTSWITCH_STOMP = 0, FOOTSWITCH_PRESET = 1 };
enum { TUNER_MUTE_ON = 0, TUNER_MUTE_OFF = 1 };
enum { TEST_SIGNAL_OFF = 0, TEST_SIGNAL_TONE = 1, TEST_SIGNAL_MUTE = 2, TEST_SIGNAL_COUNT = 3 };

typedef struct {
    const char *label;
    const char *const *options;     // NULL for numbers
    uint8_t option_count;
    float minimum, maximum, step;
    const char *unit;
    bool show_plus;
} setting_info_t;

extern const setting_info_t SETTINGS[SETTING_COUNT];
extern const char *const TEST_SIGNAL_NAMES[TEST_SIGNAL_COUNT];   // "OFF", "1 kHz TONE", "MUTE"

// What the Looper screen can ask for. The firmware carries it out and clears it.
typedef enum {
    LOOPER_ACTION_NONE,
    LOOPER_ACTION_RECORD_OR_LAYER,
    LOOPER_ACTION_TOGGLE_PLAY,
    LOOPER_ACTION_ERASE,
    LOOPER_ACTION_ERASE_ALL,
} looper_action_t;

typedef struct { screen_id_t screen; const char *label; } menu_item_t;
#define MENU_ITEM_COUNT 6
extern const menu_item_t MENU_ITEMS[MENU_ITEM_COUNT];

typedef struct { const char *note; int octave; float hz; } guitar_string_t;
#define GUITAR_STRING_COUNT 6
extern const guitar_string_t GUITAR_STRINGS[GUITAR_STRING_COUNT];   // low E to high E

// === The state ===

typedef struct {
    bool valid;
    int knob;
    int dir;
    uint32_t time_ms;
} pb_moment_t;

typedef struct {
    uint32_t time_ms;               // milliseconds since start-up

    screen_id_t screen;
    screen_id_t tuner_return;       // where leaving the tuner goes back to
    screen_id_t eq_return;          // where leaving global EQ goes back to

    preset_t presets[PB_PRESET_COUNT];
    int preset_index;               // the loaded preset

    slot_t board[PB_MAX_PEDALS];    // the working chain
    int board_count;
    bool edited;                    // working chain differs from the stored preset
    int selected;                   // pedal the home dials edit
    int page;                       // which 4 parameters of it the dials show

    struct { int menu, presets, board, settings, system; } cursor;   // screens may change these directly

    struct {
        int reference;              // A4 in Hz, 430..450
        char note[3];               // "E", "F#"
        int octave;
        float hz;
        float cents;                // -50..+50 from the nearest note
        int string;                 // nearest guitar string, 0..5
        bool signal;                // false: nothing to measure
    } tuner;

    float settings[SETTING_COUNT];  // numbers, or option indexes

    struct {
        bool on;                            // true = active post-chain
        float bands[GLOBAL_EQ_BANDS];       // -12..+12 dB (100, 400, 1.6k, 4.5k)
    } global_eq;
    int noise_filter;                       // 0 = off, 1..10 = hum filter + gate level

    struct {
        int test_signal;            // TEST_SIGNAL_*
        uint32_t reset_armed_until;
        int cpu_load_percent;       // measured by the firmware
    } system;

    struct {
        looper_state_t state;                       // selected slot's state
        looper_state_t slot_states[LOOPER_SLOT_COUNT];  // live state of every slot
        float position_seconds;                     // through the selected slot's recording or loop
        float loop_seconds;                         // 0 = no loop in selected slot
        int slot;                                   // selected loop slot, 0..LOOPER_SLOT_COUNT - 1
        uint8_t occupied_mask;                      // bit i = 1 when slot i holds a loop
        int volume_percent;
        looper_action_t wanted;
        uint32_t erase_armed_until;
        uint32_t erase_all_armed_until;
    } looper;

    struct {
        float in, out;              // 0..1: the top 48 dB
        uint32_t clip_until;
    } meters;

    struct { char text[40]; uint32_t until; } toast;

    struct {
        uint32_t start_ms;
        uint32_t until;
        uint32_t seed;
    } confetti;

    pb_moment_t last_turn;
    pb_moment_t last_press;
} pb_state_t;

extern pb_state_t pb;

// === Input events ===

typedef enum {
    PB_EVENT_TURN,                  // knob 0..4, dir +1 / -1 (knob 4 = 5th encoder)
    PB_EVENT_PRESS,                 // knob 0..4
    PB_EVENT_BUTTON2,
    PB_EVENT_FOOTSWITCH,            // knob 0..3: which footswitch
} pb_event_type_t;

typedef struct {
    pb_event_type_t type;
    int knob;
    int dir;
} pb_event_t;

// Records the turn/press and handles the controls that work on every screen.
// Returns true when the event was used up; otherwise the current screen gets it.
bool pb_handle_global_input(const pb_event_t *event);

// === Actions: the only way the state changes ===

void pb_init(void);                     // factory presets, PASSTHROUGH loaded
void pb_set_time(uint32_t time_ms);

void pb_go(screen_id_t screen);
void pb_go_home(void);
void pb_toast(const char *text, uint32_t duration_ms);
void pb_trigger_confetti(void);
bool pb_confetti_active(void);

void pb_load_preset(int index);
void pb_next_preset(void);
void pb_save_preset(int index);
bool pb_preset_is_locked(int index);

void pb_select_pedal(int index);
void pb_next_pedal(void);
void pb_toggle_pedal(int index);
void pb_next_page(void);
bool pb_change_param(int slot_index, int param_index, int dir);
void pb_set_pedal_type(int slot_index, int type);   // FX_EMPTY removes; index == board_count appends
int  pb_move_pedal(int slot_index, int dir);        // returns the pedal's new index

void pb_open_tuner(void);
void pb_leave_tuner(void);
void pb_change_reference(int dir);

void pb_open_eq(void);
void pb_leave_eq(void);
void pb_toggle_global_eq(void);
void pb_change_global_eq_band(int band, int dir);
void pb_reset_global_eq(void);
void pb_change_noise_filter(int dir);
float pb_noise_filter_threshold_db(int level);

void pb_change_setting(int setting, int dir);
void pb_change_volume(int dir);         // adjusts OUTPUT LEVEL (MUTE, -24..0 dB) + toast
bool pb_output_is_muted(void);
void pb_change_test_signal(int dir);
void pb_factory_reset(void);            // first call arms it for 3 s, a second call resets

void pb_looper_do(looper_action_t action);
void pb_looper_erase(void);             // first call arms it for 3 s, a second call erases current slot
bool pb_looper_erase_is_armed(void);
void pb_looper_erase_all(void);         // first call arms it for 3 s, a second call erases all slots
bool pb_looper_erase_all_is_armed(void);
void pb_change_looper_volume(int dir);
void pb_set_looper(looper_state_t state, float position_seconds, float loop_seconds,
                   int slot, uint8_t occupied_mask,
                   const looper_state_t slot_states[LOOPER_SLOT_COUNT]);  // by the firmware

// Called by the firmware every 50 ms.
void pb_set_levels(float input_level, float output_level, bool clipped);   // levels 0..1
void pb_set_tuner_reading(bool signal, float hz);

// Set when the chain or anything the audio uses changed; the firmware clears it.
extern volatile bool pb_audio_dirty;

// === What is kept on the SD card (api/storage) ===

typedef struct {
    preset_t presets[PB_PRESET_COUNT];
    float settings[SETTING_COUNT];
    int tuner_reference;
    int looper_volume_percent;
    int preset_index;               // the preset in use
    bool global_eq_on;
    float global_eq_bands[GLOBAL_EQ_BANDS];
    int noise_filter;
} pb_saved_t;

void pb_get_saved(pb_saved_t *saved);
void pb_restore(const pb_saved_t *saved, bool load_last_preset);
// Set when the player asked for a save; the firmware saves at once and clears it.
extern bool pb_save_wanted;

// === Values, for drawing ===

const fx_param_t *pb_param(const slot_t *slot, int param_index);   // NULL past the last
void pb_value_text(const slot_t *slot, int param_index, char *out, size_t size);  // "+20", "380", "HALL"
const char *pb_value_unit(const slot_t *slot, int param_index);
float pb_value_fraction(const slot_t *slot, int param_index);      // 0..1 for a dial
int pb_pages(const slot_t *slot);                                   // groups of 4 parameters
void pb_setting_text(int setting, char *out, size_t size);          // "OFF", "STOMP", "+3.0 dB"

// Writes value with a fixed number of decimals ("-12.5", "+6"); no printf floats needed.
void format_fixed(char *out, size_t size, float value, int decimals, bool show_plus);

#endif /* PEDALBOARD_H */
