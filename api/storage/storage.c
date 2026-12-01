// Keeps the presets and settings on the SD card, so they survive power-off.
//
// There are two files, written in turn: a save always replaces the older one.
// If the power goes in the middle of a save, the other file is still whole, and
// its save number says it is the newest good one.
//
// Nothing tells this file what changed: it compares what would be saved with
// what is on the card. A change is saved once it has been left alone for
// SETTLE_MS (so turning a knob is one save), or at once when the player asks
// (pb_save_wanted: SAVE on the Presets screen, factory reset).
//
// The looper opens the card (api/looper/loop_file.c mounts it); this only uses
// it while it is open. A card is always read before it is written, so the
// factory presets can't replace the ones on a card that was inserted late.
// At power-on the preset that was in use is loaded; a late card's is not, so it
// can't change the sound while someone is playing.
#include "../board.h"
#include "../pedalboard/pedalboard.h"
#include "ff.h"
#include "save_format.h"

#include <stdio.h>
#include <string.h>

#define SAVE_DIR        "pedal"
#define FILE_COUNT      2
#define POLL_MS         100U
#define SETTLE_MS       2000U
#define RETRY_MS        10000U      // after the card failed

static const char *const FILE_NAMES[FILE_COUNT] = { "pedal/save_a.bin", "pedal/save_b.bin" };

static uint32_t now_ms;
static uint32_t wait_until_ms;
static uint32_t last_change_ms;
static bool card_was_read;                          // this card's saves have been looked at
static uint32_t newest_number;                      // the newest good save on the card; 0 = none
static int newest_file = FILE_COUNT - 1;
static uint8_t card_bytes[SAVE_FILE_BYTES];         // what the card holds (as save number 0)
static uint8_t current_bytes[SAVE_FILE_BYTES];      // what the pedal holds (as save number 0)
static uint8_t previous_bytes[SAVE_FILE_BYTES];     // ... at the last poll
static uint8_t file_bytes[SAVE_FILE_BYTES];
static pb_saved_t saved;

// Watch in the debugger: FatFs's result from the last save or load that failed, and saves done.
volatile FRESULT dbg_storage_result;
volatile uint32_t dbg_storage_saves;


// --- files ---

static bool failed(FRESULT result)
{
    dbg_storage_result = result;
    return false;
}

// False when the card failed. A file that isn't there is fine: *is_good is false.
static bool read_file(int file_index, bool *is_good, uint32_t *number)
{
    FIL file;
    UINT count = 0;
    *is_good = false;
    FRESULT result = f_open(&file, FILE_NAMES[file_index], FA_OPEN_EXISTING | FA_READ);
    if (result == FR_NO_FILE || result == FR_NO_PATH) { return true; }
    if (result != FR_OK) { return failed(result); }
    result = f_read(&file, file_bytes, SAVE_FILE_BYTES, &count);
    f_close(&file);
    if (result != FR_OK) { return failed(result); }
    *is_good = count == SAVE_FILE_BYTES && save_decode(file_bytes, &saved, number);
    return true;
}

static bool write_file(int file_index)
{
    FIL file;
    UINT count = 0;
    FRESULT result = f_mkdir(SAVE_DIR);
    if (result != FR_OK && result != FR_EXIST) { return failed(result); }
    result = f_open(&file, FILE_NAMES[file_index], FA_OPEN_ALWAYS | FA_WRITE);
    if (result != FR_OK) { return failed(result); }
    result = f_write(&file, file_bytes, SAVE_FILE_BYTES, &count);
    const FRESULT closed = f_close(&file);
    if (result != FR_OK) { return failed(result); }
    if (count != SAVE_FILE_BYTES) { return failed(FR_DENIED); }      // the card is full
    return closed == FR_OK ? true : failed(closed);
}


// --- loading and saving ---

static void encode_current(void)
{
    pb_get_saved(&saved);
    save_encode(&saved, 0, current_bytes);
}

// Finds the newest good save on the card, and uses it unless it is the one this
// pedal wrote last (the same card, back again). False = the card failed.
static bool read_card(bool load_last_preset)
{
    uint32_t best_number = 0;
    int best_file = FILE_COUNT - 1;
    for (int index = 0; index < FILE_COUNT; index++) {
        bool is_good;
        uint32_t number;
        if (!read_file(index, &is_good, &number)) { return false; }
        if (is_good && number > best_number) { best_number = number; best_file = index; }
    }

    if (best_number != 0 && best_number != newest_number) {
        bool is_good;
        uint32_t number;
        if (!read_file(best_file, &is_good, &number) || !is_good) { return false; }
        pb_restore(&saved, load_last_preset);
        printf("storage: loaded save %lu\n", (unsigned long)best_number);
    }
    if (best_number != newest_number || best_number == 0) {
        encode_current();
        memcpy(card_bytes, current_bytes, SAVE_FILE_BYTES);
        memcpy(previous_bytes, current_bytes, SAVE_FILE_BYTES);
    }
    newest_number = best_number;
    newest_file = best_file;
    card_was_read = true;
    return true;
}

static bool write_card(void)
{
    const int file_index = (newest_file + 1) % FILE_COUNT;
    pb_get_saved(&saved);
    save_encode(&saved, newest_number + 1U, file_bytes);
    if (!write_file(file_index)) { return false; }
    newest_number++;
    newest_file = file_index;
    memcpy(card_bytes, current_bytes, SAVE_FILE_BYTES);
    dbg_storage_saves++;
    return true;
}

// The looper is writing to the card, or is about to play: leave the card to it.
static bool looper_needs_the_card(void)
{
    const looper_state_t state = looper_get_state();
    return state == LOOPER_RECORDING || state == LOOPER_OVERDUBBING ||
           state == LOOPER_LOADING || state == LOOPER_STOPPING;
}

static void try_again_later(const char *message)
{
    wait_until_ms = now_ms + RETRY_MS;
    pb_toast(message, 2500);
    printf("storage: %s (%d)\n", message, (int)dbg_storage_result);
}

static void save_if_changed(void)
{
    encode_current();
    if (memcmp(current_bytes, previous_bytes, SAVE_FILE_BYTES) != 0) {
        memcpy(previous_bytes, current_bytes, SAVE_FILE_BYTES);
        last_change_ms = now_ms;
    }
    const bool is_changed = memcmp(current_bytes, card_bytes, SAVE_FILE_BYTES) != 0;
    const bool has_settled = now_ms - last_change_ms >= SETTLE_MS;
    if (!is_changed) { pb_save_wanted = false; return; }
    if (!pb_save_wanted && !has_settled) { return; }

    pb_save_wanted = false;
    if (!write_card()) { try_again_later("COULD NOT SAVE TO THE SD CARD"); }
}

void init_storage(void)
{
    if (sd_card_is_ready() && !read_card(true)) { try_again_later("COULD NOT READ SAVED PRESETS"); }
}

void poll_storage(void)
{
    now_ms++;
    if (now_ms % POLL_MS != 0) { return; }

    if (!sd_card_is_ready()) {
        card_was_read = false;
        wait_until_ms = now_ms;
        if (pb_save_wanted) { pb_toast("NO SD CARD: LOST AT POWER-OFF", 2500); }
        pb_save_wanted = false;
        return;
    }
    if (looper_needs_the_card() || (int32_t)(now_ms - wait_until_ms) < 0) { return; }
    if (!card_was_read && !read_card(false)) { try_again_later("COULD NOT READ SAVED PRESETS"); return; }
    save_if_changed();
}
