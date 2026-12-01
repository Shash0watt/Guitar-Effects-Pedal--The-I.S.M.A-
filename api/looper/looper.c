// The looper. Two halves that run at different speeds:
//
//   audio interrupt (looper_process)     main loop (poll_looper)
//   live sample -> record ring  ------>  write chunks to the card
//   loop sample <- play ring    <------  read chunks from the card, ahead of time
//
// Each ring holds half a second or more, so the card can stall for a while
// (cards do, while they tidy up) without a gap in the audio. Only the main loop
// waits for the card; the interrupt never does.
//
// A card draws pulses of current while it stores data, and they can be heard.
// So the main loop lets chunks pile up and writes WRITE_BATCH of them in one
// command: a few short bursts a second instead of a steady 92 Hz buzz. Reads are
// batched too. One big transfer is also much faster than many small ones.
//
// A ring is an array of slots, one chunk each. One side only moves the head
// and the other only moves the tail, so they need no lock. Head and tail count
// up forever; head - tail is how many slots are full.
//
// Starting to play without a gap: the first slots of a recording are also
// copied straight into the play ring, so the start of the loop is in memory
// the moment the recording ends.
//
// Overdubbing: while playing, the interrupt always builds the next version of
// the current chunk in the free record slot. If something was added to it, the
// slot is handed over to be written back; otherwise it is simply reused.
// Two rules keep the old and new versions apart: a chunk is never read while a
// write of it is still waiting, and a loop is always longer than the play ring,
// so a chunk is never read again before it has been played.
#include "loop_file.h"
#include "cybsp.h"
#include <stdio.h>
#include <string.h>

// 11 ms and 1.5 KB per slot. The record ring must fit a batch that is piling up
// and, while the card stores it, the chunks still coming: 64 - 16 = 48, 0.52 s.
#define RECORD_SLOTS         64U
#define PLAY_SLOTS           48U
#define WRITE_BATCH          16U      // 16 chunks = 24 KB, every 175 ms. 1 = write each one at once
#define WRITE_MOST           32U      // in one command, when catching up after a stall
#define READ_BATCH           8U       // 8 chunks = 12 KB, every 87 ms. Leaves 40 slots, 0.44 s, at worst
#define CARD_JOBS_PER_POLL   4U

// Fades at the ends of the recording, and around overdubs and stopping, so
// nothing starts or ends with a click: 128 samples = 2.7 ms.
#define FADE_SHIFT           7
#define FADE_SAMPLES         (1 << FADE_SHIFT)

#define LEVEL_SHIFT          8        // loop volume: 256 = 1.0

// The file is 24-bit whatever the converters are.
#if AUDIO_FULL_SCALE == 8388608
#define TO_24_BIT_SHIFT      0
#elif AUDIO_FULL_SCALE == 2048
#define TO_24_BIT_SHIFT      12
#else
#error "looper.c needs to know how to turn this sample format into 24 bits"
#endif
#define MAX_24_BIT           8388607
#define MIN_24_BIT           (-8388608)

#define LOOP_MIN_SAMPLES     (LOOPER_MIN_SECONDS * AUDIO_SAMPLE_RATE_HZ)
_Static_assert(LOOP_MIN_SAMPLES >= (PLAY_SLOTS + WRITE_BATCH + 4U) * LOOP_CHUNK_SAMPLES,
               "the shortest loop must be longer than the play ring and a batch (see the top of this file)");

typedef struct {
    uint32_t chunk;            // which chunk of the loop this is
    uint32_t count;            // samples in it: a full chunk, except the last one
    bool is_overdub;
} slot_t;

// The samples are kept apart from the slots, so that neighboring chunks are
// next to each other in memory and can be written together.
static slot_t record_slots[RECORD_SLOTS];
static slot_t play_slots[PLAY_SLOTS];
static uint8_t record_data[RECORD_SLOTS][LOOP_CHUNK_BYTES] __attribute__((aligned(4)));
static uint8_t play_data[PLAY_SLOTS][LOOP_CHUNK_BYTES] __attribute__((aligned(4)));
static volatile uint32_t record_head;    // moved by the interrupt
static volatile uint32_t record_tail;    // moved by the main loop
static volatile uint32_t play_head;      // moved by the main loop
static volatile uint32_t play_tail;      // moved by the interrupt

// --- shared by both halves ---
// The main loop changes these only with interrupts off, or in a state where
// the interrupt doesn't use them.
static volatile looper_state_t state = LOOPER_NO_CARD;
static volatile uint32_t loop_samples;         // 0 = no loop
static volatile uint32_t position;             // samples into the recording or the loop
static volatile uint32_t record_target;        // where the recording ends
static volatile bool play_after_recording;
static volatile bool overdub_when_loaded;      // LOADING: start out overdubbing
static volatile bool length_is_unsaved;        // the file's header is out of date
static volatile bool record_ring_overflowed;
static volatile bool fade_is_done;             // STOPPING: the interrupt has finished with the rings
static volatile int32_t level = 1 << LEVEL_SHIFT;

// --- audio interrupt only (the main loop resets them while it is idle) ---
static uint32_t record_index;            // samples in the record slot being filled
static uint32_t play_index;              // samples used of the play slot
static int32_t overdub_gain;             // 0..FADE_SAMPLES
static int32_t stop_gain;                // FADE_SAMPLES..0 while STOPPING
static bool has_overdub_slot;            // a record slot was free when this chunk started
static bool overdub_slot_is_dirty;

// --- main loop only ---
static uint32_t next_chunk_to_read;
static uint32_t wanted_samples;          // a recording waiting to start; 0 = none
static bool clear_is_wanted;

// Watch these in the debugger. Both should stay 0.
volatile uint32_t dbg_looper_underruns;  // samples the play ring didn't have in time
volatile uint32_t dbg_looper_overruns;   // chunks of overdub, or recordings, lost to a full record ring


// --- small helpers ------------------------------------------------------------

static inline void put_sample(uint8_t *data, uint32_t index, int32_t sample)
{
    uint8_t *bytes = &data[index * LOOP_SAMPLE_BYTES];
    bytes[0] = (uint8_t)sample;
    bytes[1] = (uint8_t)(sample >> 8);
    bytes[2] = (uint8_t)(sample >> 16);
}

static inline int32_t get_sample(const uint8_t *data, uint32_t index)
{
    const uint8_t *bytes = &data[index * LOOP_SAMPLE_BYTES];
    uint32_t top = ((uint32_t)bytes[0] << 8) | ((uint32_t)bytes[1] << 16) | ((uint32_t)bytes[2] << 24);
    return (int32_t)top >> 8;            // the shift sign-extends it
}

static inline int32_t clip_24_bit(int32_t sample)
{
    if (sample > MAX_24_BIT) { return MAX_24_BIT; }
    if (sample < MIN_24_BIT) { return MIN_24_BIT; }
    return sample;
}

// gain: 0..FADE_SAMPLES. A 24-bit sample times 128 still fits in 32 bits.
static inline int32_t fade(int32_t sample, int32_t gain)
{
    return (sample * gain) >> FADE_SHIFT;
}

static inline uint32_t record_slots_used(void) { return record_head - record_tail; }
static inline uint32_t play_slots_used(void)   { return play_head - play_tail; }

// Where each side is in its ring.
static inline uint32_t record_write_slot(void) { return record_head % RECORD_SLOTS; }
static inline uint32_t record_read_slot(void)  { return record_tail % RECORD_SLOTS; }
static inline uint32_t play_write_slot(void)   { return play_head % PLAY_SLOTS; }
static inline uint32_t play_read_slot(void)    { return play_tail % PLAY_SLOTS; }

static uint32_t lock(void)
{
    uint32_t saved = __get_PRIMASK();
    __disable_irq();
    return saved;
}

static void unlock(uint32_t saved) { __set_PRIMASK(saved); }


// --- audio interrupt ------------------------------------------------------------

static void begin_playing(void)
{
    position = 0;
    play_index = 0;
    overdub_gain = 0;
    stop_gain = FADE_SAMPLES;
    overdub_slot_is_dirty = false;
    state = overdub_when_loaded ? LOOPER_OVERDUBBING : LOOPER_PLAYING;
}

static void finish_recording(void)
{
    loop_samples = record_target;
    length_is_unsaved = true;
    position = 0;
    if (!play_after_recording)                     { state = LOOPER_STOPPED; }
    else if (play_slots_used() == PLAY_SLOTS)      { begin_playing(); }
    else                                           { state = LOOPER_LOADING; }   // plays a moment late
}

static void record_sample(int32_t sample)
{
    if (record_index == 0 && record_slots_used() == RECORD_SLOTS)
    {
        dbg_looper_overruns++;                     // the card is too slow: give up (see poll_looper)
        record_ring_overflowed = true;
        fade_is_done = true;
        state = LOOPER_STOPPING;
        return;
    }

    uint32_t samples_left = record_target - 1U - position;
    int32_t gain = FADE_SAMPLES;
    if (position < (uint32_t)gain)     { gain = (int32_t)position; }
    if (samples_left < (uint32_t)gain) { gain = (int32_t)samples_left; }

    put_sample(record_data[record_write_slot()], record_index, fade(sample, gain));
    record_index++;
    bool is_last = (samples_left == 0);

    if (record_index == LOOP_CHUNK_SAMPLES || is_last)
    {
        slot_t *slot = &record_slots[record_write_slot()];
        slot->chunk = position / LOOP_CHUNK_SAMPLES;
        slot->count = record_index;
        slot->is_overdub = false;
        record_index = 0;
        record_head++;
    }
    position++;
    if (is_last) { finish_recording(); }
}

static void move_overdub_gain(void)
{
    if (state == LOOPER_OVERDUBBING) { if (overdub_gain < FADE_SAMPLES) { overdub_gain++; } }
    else                             { if (overdub_gain > 0)            { overdub_gain--; } }
}

// Writes the new version of this sample into the spare record slot.
static void overdub_sample(int32_t loop_sample, int32_t live_sample)
{
    if (overdub_gain > 0)
    {
        loop_sample = clip_24_bit(loop_sample + fade(live_sample, overdub_gain));
        overdub_slot_is_dirty = true;
    }
    if (has_overdub_slot)
    {
        put_sample(record_data[record_write_slot()], play_index, loop_sample);
    }
}

static void hand_over_overdub_slot(const slot_t *played)
{
    if (overdub_slot_is_dirty && has_overdub_slot)
    {
        slot_t *slot = &record_slots[record_write_slot()];
        slot->chunk = played->chunk;
        slot->count = played->count;
        slot->is_overdub = true;
        record_head++;
    }
    else if (overdub_slot_is_dirty)
    {
        dbg_looper_overruns++;       // this chunk keeps its old sound
    }
    overdub_slot_is_dirty = false;
}

// Returns the loop's next sample. When the ring is empty (the card is late) it
// returns silence and the loop waits, so it picks up exactly where it was.
static int32_t play_sample(int32_t live_sample)
{
    if (fade_is_done) { return 0; }
    if (play_slots_used() == 0)
    {
        dbg_looper_underruns++;
        if (state == LOOPER_STOPPING) { fade_is_done = true; }
        return 0;
    }

    const slot_t *slot = &play_slots[play_read_slot()];
    if (play_index == 0) { has_overdub_slot = record_slots_used() < RECORD_SLOTS; }

    int32_t sample = get_sample(play_data[play_read_slot()], play_index);
    move_overdub_gain();
    overdub_sample(sample, live_sample);

    play_index++;
    position++;
    if (play_index >= slot->count)
    {
        hand_over_overdub_slot(slot);
        play_index = 0;
        play_tail++;
    }
    if (position >= loop_samples) { position = 0; }

    if (state == LOOPER_STOPPING)
    {
        stop_gain--;
        sample = fade(sample, stop_gain);
        if (stop_gain == 0) { fade_is_done = true; }
    }
    return (sample * level) >> LEVEL_SHIFT;
}

int32_t looper_process(int32_t sample)
{
    int32_t live = sample * (1 << TO_24_BIT_SHIFT);
    int32_t loop = 0;

    if (state == LOOPER_LOADING && play_slots_used() == PLAY_SLOTS) { begin_playing(); }

    switch (state)
    {
    case LOOPER_RECORDING:
        record_sample(live);
        break;
    case LOOPER_PLAYING:
    case LOOPER_OVERDUBBING:
    case LOOPER_STOPPING:
        loop = play_sample(live);
        break;
    default:
        break;
    }

    return sample + (loop >> TO_24_BIT_SHIFT);
}


// --- main loop: changing state ------------------------------------------------------

// Only in a state where the interrupt doesn't use the play ring, or locked.
static void empty_play_ring(void)
{
    play_head = 0;
    play_tail = 0;
    play_index = 0;
    next_chunk_to_read = 0;
}

// What the looper does when it isn't doing anything.
static looper_state_t idle_state(void)
{
    return loop_samples > 0 ? LOOPER_STOPPED : LOOPER_EMPTY;
}

// Changes state only if the interrupt hasn't moved on from `from` meanwhile.
static bool change_state(looper_state_t from, looper_state_t to)
{
    uint32_t saved = lock();
    bool is_unchanged = (state == from);
    if (is_unchanged) { state = to; }
    unlock(saved);
    return is_unchanged;
}

static void card_failed(void)
{
    uint32_t saved = lock();
    state = LOOPER_NO_CARD;
    loop_samples = 0;
    position = 0;
    record_tail = record_head;
    empty_play_ring();
    length_is_unsaved = false;
    play_after_recording = false;
    record_ring_overflowed = false;
    fade_is_done = false;
    overdub_slot_is_dirty = false;
    unlock(saved);
    wanted_samples = 0;
    clear_is_wanted = false;
    printf("looper: the SD card failed\n");
}

static bool open_card(void)
{
    uint32_t samples;
    if (!loop_file_open(&samples))
    {
        printf("looper: %s\n", loop_file_problem());
        return false;
    }
    if (samples < LOOP_MIN_SAMPLES) { samples = 0; }

    uint32_t saved = lock();
    loop_samples = samples;
    empty_play_ring();
    state = idle_state();
    unlock(saved);
    return true;
}

// Fades out; poll_looper finishes the job once the interrupt is done.
static void begin_stopping(void)
{
    uint32_t saved = lock();
    if (state == LOOPER_PLAYING || state == LOOPER_OVERDUBBING)
    {
        fade_is_done = false;
        state = LOOPER_STOPPING;
    }
    unlock(saved);
}

// Stopped in the middle of an overdubbed chunk: the rest of it keeps its old sound.
static void finish_partial_overdub(void)
{
    if (!overdub_slot_is_dirty || play_index == 0) { return; }
    const slot_t *played = &play_slots[play_read_slot()];
    if (has_overdub_slot)
    {
        uint32_t done = play_index * LOOP_SAMPLE_BYTES;
        memcpy(&record_data[record_write_slot()][done], &play_data[play_read_slot()][done],
               played->count * LOOP_SAMPLE_BYTES - done);
    }
    hand_over_overdub_slot(played);
}

static void finish_stopping(void)
{
    if (state != LOOPER_STOPPING || !fade_is_done) { return; }

    if (record_ring_overflowed)
    {
        printf("looper: recording lost, the SD card is too slow\n");
        record_tail = record_head;
        record_ring_overflowed = false;
        loop_samples = 0;
        length_is_unsaved = true;
    }
    else
    {
        finish_partial_overdub();
    }
    uint32_t saved = lock();
    overdub_slot_is_dirty = false;
    empty_play_ring();
    position = 0;
    fade_is_done = false;
    state = idle_state();
    unlock(saved);
}

static void start_recording(void)
{
    empty_play_ring();
    record_head = 0;                     // already empty; start at the beginning of the
    record_tail = 0;                     // memory, so the batches don't straddle its end
    record_index = 0;
    loop_samples = 0;
    position = 0;
    record_target = wanted_samples;
    wanted_samples = 0;
    __DMB();                             // everything above before the interrupt starts
    state = LOOPER_RECORDING;
}

// Moves a wanted recording along: stop what is playing, let the last writes
// finish, then start.
static void start_wanted_recording(void)
{
    if (wanted_samples == 0) { return; }
    switch (state)
    {
    case LOOPER_PLAYING:
    case LOOPER_OVERDUBBING:
        begin_stopping();
        break;
    case LOOPER_LOADING:
        change_state(LOOPER_LOADING, LOOPER_STOPPED);
        break;
    case LOOPER_EMPTY:
    case LOOPER_STOPPED:
        if (record_slots_used() == 0 && !length_is_unsaved && !clear_is_wanted) { start_recording(); }
        break;
    default:
        break;                           // STOPPING: wait for it
    }
}

static void clear_if_wanted(void)
{
    if (!clear_is_wanted || (state != LOOPER_STOPPED && state != LOOPER_EMPTY)) { return; }
    uint32_t saved = lock();
    loop_samples = 0;
    empty_play_ring();
    state = LOOPER_EMPTY;
    unlock(saved);
    length_is_unsaved = true;
    clear_is_wanted = false;
}


// --- main loop: the card ----------------------------------------------------------------

static void publish_play_slot(void)
{
    __DMB();                             // the slot's contents before the new head
    play_head++;
}

// The start of a new recording also goes straight to the play ring.
static void keep_for_playing(uint32_t record_slot)
{
    const slot_t *recorded = &record_slots[record_slot];
    if (recorded->is_overdub || recorded->chunk != next_chunk_to_read) { return; }
    if (play_slots_used() == PLAY_SLOTS) { return; }
    play_slots[play_write_slot()] = *recorded;
    memcpy(play_data[play_write_slot()], record_data[record_slot], LOOP_CHUNK_BYTES);
    publish_play_slot();
    next_chunk_to_read++;
}

// How many waiting chunks can go in one write: they must follow each other both
// in the loop and in memory.
static uint32_t chunks_in_next_write(void)
{
    uint32_t first = record_read_slot();
    uint32_t limit = record_slots_used();
    if (limit > WRITE_MOST)           { limit = WRITE_MOST; }
    if (limit > RECORD_SLOTS - first) { limit = RECORD_SLOTS - first; }

    uint32_t count = 1;
    while (count < limit && record_slots[first + count].chunk == record_slots[first].chunk + count) { count++; }
    return count;
}

static bool write_waiting_chunks(void)
{
    uint32_t first = record_read_slot();
    uint32_t count = chunks_in_next_write();
    __DMB();
    if (!loop_file_write_chunks(record_slots[first].chunk, record_data[first], count))
    {
        card_failed();
        return false;
    }
    for (uint32_t index = 0; index < count; index++) { keep_for_playing(first + index); }
    __DMB();
    record_tail += count;
    return true;
}

static bool save_length(void)
{
    if (!length_is_unsaved || state == LOOPER_RECORDING) { return false; }
    length_is_unsaved = false;
    if (!loop_file_write_length(loop_samples)) { card_failed(); return false; }
    return true;
}

static bool write_is_waiting_for(uint32_t chunk)
{
    for (uint32_t index = record_tail; index != record_head; index++)
    {
        if (record_slots[index % RECORD_SLOTS].chunk == chunk) { return true; }
    }
    return false;
}

// How many chunks to read next, in one read: they must follow each other both
// in the loop and in memory, and none may have a write waiting (see the top of
// this file). 0 = nothing to read for now.
static uint32_t chunks_in_next_read(void)
{
    uint32_t chunk_count = (loop_samples + LOOP_CHUNK_SAMPLES - 1U) / LOOP_CHUNK_SAMPLES;
    uint32_t free_slots = PLAY_SLOTS - play_slots_used();
    if (chunk_count == 0 || free_slots == 0 || state == LOOPER_STOPPING) { return 0; }

    // While the loop runs, wait until a whole batch is free.
    if ((state == LOOPER_PLAYING || state == LOOPER_OVERDUBBING) && free_slots < READ_BATCH) { return 0; }

    uint32_t limit = READ_BATCH;
    if (limit > free_slots)                        { limit = free_slots; }
    if (limit > PLAY_SLOTS - play_write_slot())    { limit = PLAY_SLOTS - play_write_slot(); }
    if (limit > chunk_count - next_chunk_to_read)  { limit = chunk_count - next_chunk_to_read; }

    uint32_t count = 0;
    while (count < limit && !write_is_waiting_for(next_chunk_to_read + count)) { count++; }
    return count;
}

static bool read_chunks(uint32_t count)
{
    if (count == 0) { return false; }
    uint32_t samples = loop_samples;
    if (!loop_file_read_chunks(next_chunk_to_read, play_data[play_write_slot()], count))
    {
        card_failed();
        return false;
    }
    for (uint32_t index = 0; index < count; index++)
    {
        uint32_t chunk = next_chunk_to_read;
        uint32_t samples_left = samples - chunk * LOOP_CHUNK_SAMPLES;
        bool is_last = (samples_left <= LOOP_CHUNK_SAMPLES);
        play_slots[play_write_slot()] = (slot_t){ .chunk = chunk,
                                                  .count = is_last ? samples_left : LOOP_CHUNK_SAMPLES };
        publish_play_slot();
        next_chunk_to_read = is_last ? 0 : chunk + 1U;
    }
    return true;
}

// Reading is more urgent when the play ring is nearer to running out than the
// record ring is to filling up.
static bool should_read_first(void)
{
    return play_slots_used() < RECORD_SLOTS - record_slots_used();
}

// Waits for a full batch while more chunks are coming. Otherwise writes what
// there is. A read that needs one of the waiting chunks can't wait either.
static bool should_write(void)
{
    if (record_slots_used() == 0) { return false; }
    bool more_are_coming = (state == LOOPER_RECORDING || state == LOOPER_OVERDUBBING);
    return record_slots_used() >= WRITE_BATCH || !more_are_coming ||
           (loop_samples > 0 && write_is_waiting_for(next_chunk_to_read));
}

// Does the most urgent thing. False = nothing to do, or the card failed.
static bool do_one_card_job(void)
{
    if (state == LOOPER_NO_CARD) { return false; }
    if (should_read_first() && read_chunks(chunks_in_next_read())) { return true; }
    if (state == LOOPER_NO_CARD) { return false; }
    if (should_write())          { return write_waiting_chunks(); }
    if (record_slots_used() == 0 && save_length()) { return true; }
    return state != LOOPER_NO_CARD && read_chunks(chunks_in_next_read());
}

static void print_state_changes(void)
{
    static const char *const names[] = {
        [LOOPER_NO_CARD]      = "no card",
        [LOOPER_EMPTY]        = "empty",
        [LOOPER_STOPPED]      = "stopped",
        [LOOPER_RECORDING]    = "recording",
        [LOOPER_LOADING]      = "loading",
        [LOOPER_PLAYING]      = "playing",
        [LOOPER_OVERDUBBING]  = "overdubbing",
        [LOOPER_STOPPING]     = "stopping",
    };
    static looper_state_t last_state = LOOPER_NO_CARD;

    looper_state_t now = state;
    if (now == last_state) { return; }
    last_state = now;
    printf("looper: %s", names[now]);
    if (now == LOOPER_RECORDING)       { printf(" (up to %.2f s)", (double)record_target / AUDIO_SAMPLE_RATE_HZ); }
    else if (loop_samples > 0)         { printf(" (%.2f s loop)", (double)looper_get_length_seconds()); }
    printf("\n");
}

void init_looper(void)
{
    open_card();
    print_state_changes();
}

void poll_looper(void)
{
    finish_stopping();
    clear_if_wanted();
    start_wanted_recording();
    for (uint32_t job = 0; job < CARD_JOBS_PER_POLL; job++)
    {
        if (!do_one_card_job()) { break; }
    }
    print_state_changes();
}


// --- main loop: the actions in board.h ------------------------------------------------------

looper_state_t looper_get_state(void) { return state; }

static bool is_playing(void)
{
    return state == LOOPER_PLAYING || state == LOOPER_OVERDUBBING;
}

static bool want_recording(uint32_t samples)
{
    if (state == LOOPER_RECORDING)                   { return false; }
    if (state == LOOPER_NO_CARD && !open_card())     { return false; }

    wanted_samples = samples;
    play_after_recording = false;
    overdub_when_loaded = false;
    start_wanted_recording();
    return true;
}

bool looper_record_seconds(float seconds)
{
    if (!(seconds >= (float)LOOPER_MIN_SECONDS)) { seconds = (float)LOOPER_MIN_SECONDS; }
    if (seconds > (float)LOOPER_MAX_SECONDS)     { seconds = (float)LOOPER_MAX_SECONDS; }
    return want_recording((uint32_t)(seconds * (float)AUDIO_SAMPLE_RATE_HZ + 0.5f));
}

// Open-ended: as long as a loop can be, until something ends it.
bool looper_record(void)
{
    return want_recording(LOOP_MAX_SAMPLES);
}

void looper_toggle_record(void)
{
    if (state == LOOPER_RECORDING) { looper_finish_recording(); }
    else                           { looper_record(); }
}

// May run in the input interrupt: it only moves the end of the recording.
void looper_finish_recording(void)
{
    if (state != LOOPER_RECORDING) { return; }

    // Far enough ahead that there is still time to fade out.
    uint32_t target = position + 2U * FADE_SAMPLES;
    if (target < LOOP_MIN_SAMPLES) { target = LOOP_MIN_SAMPLES; }

    uint32_t saved = lock();
    if (state == LOOPER_RECORDING && target < record_target && position + FADE_SAMPLES < target)
    {
        record_target = target;
    }
    unlock(saved);
}

void looper_finish_and_play(void)
{
    if (state != LOOPER_RECORDING) { return; }
    play_after_recording = true;
    looper_finish_recording();
}

// Plays as soon as the play ring is full.
static void start_loading(bool overdub)
{
    overdub_when_loaded = overdub;
    __DMB();
    state = LOOPER_LOADING;
}

bool looper_play(void)
{
    if (state == LOOPER_NO_CARD && !open_card()) { return false; }
    if (state == LOOPER_RECORDING || wanted_samples > 0)
    {
        play_after_recording = true;
        if (state != LOOPER_STOPPED) { return true; }   // it ended just before that was set: play now
    }
    if (state != LOOPER_STOPPED || wanted_samples > 0) { return false; }

    start_loading(false);
    return true;
}

void looper_stop(void)
{
    wanted_samples = 0;
    play_after_recording = false;
    switch (state)
    {
    case LOOPER_RECORDING:
        looper_finish_recording();
        break;
    case LOOPER_LOADING:
        if (!change_state(LOOPER_LOADING, LOOPER_STOPPED)) { begin_stopping(); }
        break;
    default:
        begin_stopping();
        break;
    }
}

void looper_toggle_play(void)
{
    if (state == LOOPER_RECORDING)                       { looper_finish_and_play(); }
    else if (is_playing() || state == LOOPER_LOADING)    { looper_stop(); }
    else                                                 { looper_play(); }
}

void looper_toggle_overdub(void)
{
    if (change_state(LOOPER_PLAYING, LOOPER_OVERDUBBING)) { return; }
    if (change_state(LOOPER_OVERDUBBING, LOOPER_PLAYING)) { return; }

    if (state == LOOPER_LOADING)                               { overdub_when_loaded = !overdub_when_loaded; }
    else if (state == LOOPER_STOPPED && wanted_samples == 0)   { start_loading(true); }
}

void looper_record_or_layer(void)
{
    if (state == LOOPER_NO_CARD && !open_card()) { return; }   // there may be a loop on it
    switch (state)
    {
    case LOOPER_EMPTY:     looper_record();           break;
    case LOOPER_RECORDING: looper_finish_recording(); break;
    default:               looper_toggle_overdub();   break;
    }
}

void looper_clear(void)
{
    if (state == LOOPER_NO_CARD) { return; }
    looper_stop();
    clear_is_wanted = true;              // once it has stopped: see clear_if_wanted()
}

void looper_set_level(float new_level)
{
    if (!(new_level > 0.0f)) { new_level = 0.0f; }
    if (new_level > 1.0f)    { new_level = 1.0f; }
    level = (int32_t)(new_level * (float)(1 << LEVEL_SHIFT) + 0.5f);
}

float looper_get_length_seconds(void)
{
    return (float)loop_samples / (float)AUDIO_SAMPLE_RATE_HZ;
}

float looper_get_position(void)
{
    uint32_t length = (state == LOOPER_RECORDING) ? record_target : loop_samples;
    return length > 0 ? (float)position / (float)length : 0.0f;
}

float looper_get_position_seconds(void)
{
    return (float)position / (float)AUDIO_SAMPLE_RATE_HZ;
}
