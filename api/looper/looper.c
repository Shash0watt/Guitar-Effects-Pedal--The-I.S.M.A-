// Multi-track looper (LOOPER_SLOT_COUNT independent tracks that can play
// simultaneously, plus one track recording or overdubbing at a time).
//
//   audio interrupt (looper_process)     main loop (poll_looper)
//   live sample -> shared record ring -> write chunks to that track's WAV file
//   4 tracks    <- 4 play rings       <- read chunks from each active WAV file
//
// Each track has its own play ring (~220 ms buffered) so all four loops can
// run together while SD card reads are scheduled most-urgent-first. Only one
// track owns the shared record ring (~350 ms buffered) at a time. Only the main
// loop waits for the card; the audio interrupt never does.
//
// Starting to play without a gap: the first PLAY_SLOTS chunks of a recording
// are copied straight into that track's play ring as they are written, so
// ending a recording with Play starts immediately.
//
// Overdubbing: when a track enters overdub, it claims the shared record ring
// and begins mixing live audio into clean chunks on the next chunk boundary
// (<= 11 ms). Two rules keep old and new versions apart: a chunk is never read
// while a write of that track's chunk is still waiting, and a loop is always
// longer than PLAY_SLOTS + WRITE_BATCH chunks.
#include "loop_file.h"
#include "cybsp.h"
#include <stdio.h>
#include <string.h>

// 11 ms and 1.5 KB per slot. Total ring RAM = (32 + 4 * 20) * 1.5 KB = 168 KB.
#define RECORD_SLOTS         32U      // ~349 ms shared record buffer
#define PLAY_SLOTS           20U      // ~218 ms play buffer per track (x4 tracks)
#define WRITE_BATCH          8U       // 8 chunks = 12 KB, every ~87 ms
#define WRITE_MOST           16U      // max chunks in one write when catching up
#define READ_BATCH           4U       // 4 chunks = 6 KB, every ~44 ms
#define CARD_JOBS_PER_POLL   6U

// Fades at the ends of recordings, and around overdubs and stopping, so
// nothing starts or ends with a click: 128 samples = 2.7 ms.
#define FADE_SHIFT           7
#define FADE_SAMPLES         (1 << FADE_SHIFT)

#define LEVEL_SHIFT          8        // master loop volume: 256 = 1.0

// The files are 24-bit whatever the converters are.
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
               "the shortest loop must be longer than a play ring and a write batch");

typedef struct {
    uint32_t chunk;            // which chunk of the loop this is
    uint32_t count;            // samples in it: a full chunk, except the last one
    uint8_t  track;            // which track (0..LOOPER_SLOT_COUNT - 1)
    bool     is_overdub;
} slot_t;

typedef struct {
    // --- play ring (main loop moves head, audio interrupt moves tail) ---
    slot_t   play_slots[PLAY_SLOTS];
    uint8_t  play_data[PLAY_SLOTS][LOOP_CHUNK_BYTES] __attribute__((aligned(4)));
    volatile uint32_t play_head;
    volatile uint32_t play_tail;

    // --- shared by both halves ---
    volatile looper_state_t state;
    volatile uint32_t loop_samples;          // 0 = empty
    volatile uint32_t position;              // samples into the recording or loop
    volatile uint32_t record_target;         // where the recording ends
    volatile bool     play_after_recording;
    volatile bool     overdub_when_loaded;
    volatile bool     length_is_unsaved;
    volatile bool     record_ring_overflowed;
    volatile bool     fade_is_done;

    // --- audio interrupt only (main loop resets while idle) ---
    uint32_t play_index;
    int32_t  overdub_gain;                   // 0..FADE_SAMPLES
    int32_t  stop_gain;                      // FADE_SAMPLES..0 while STOPPING
    bool     has_overdub_slot;               // record slot reserved for this chunk
    bool     overdub_slot_is_dirty;

    // --- main loop only ---
    uint32_t next_chunk_to_read;
    uint32_t wanted_samples;                 // pending recording length; 0 = none
    bool     clear_is_wanted;
} track_t;

// Shared record ring (owned by at most one track at a time).
static slot_t   record_slots[RECORD_SLOTS];
static uint8_t  record_data[RECORD_SLOTS][LOOP_CHUNK_BYTES] __attribute__((aligned(4)));
static volatile uint32_t record_head;        // moved by the interrupt
static volatile uint32_t record_tail;        // moved by the main loop
static uint32_t record_index;                // samples in the record slot being filled

// Four independent loop tracks.
static track_t  tracks[LOOPER_SLOT_COUNT];
static volatile bool card_ready;
static volatile int  selected_slot;          // 0..LOOPER_SLOT_COUNT - 1
static volatile int  record_owner = -1;      // track currently writing to record_data[], or -1
static volatile int32_t level = 1 << LEVEL_SHIFT;
static bool     clear_all_is_wanted;

// Watch these in the debugger. Both should stay 0.
volatile uint32_t dbg_looper_underruns;      // samples a play ring didn't have in time
volatile uint32_t dbg_looper_overruns;       // chunks lost to a full record ring


// --- small helpers ------------------------------------------------------------

static inline __attribute__((always_inline)) void put_sample(uint8_t *data, uint32_t index, int32_t sample)
{
    uint8_t *bytes = &data[index * LOOP_SAMPLE_BYTES];
    bytes[0] = (uint8_t)sample;
    bytes[1] = (uint8_t)(sample >> 8);
    bytes[2] = (uint8_t)(sample >> 16);
}

static inline __attribute__((always_inline)) int32_t get_sample(const uint8_t *data, uint32_t index)
{
    const uint8_t *bytes = &data[index * LOOP_SAMPLE_BYTES];
    uint32_t top = ((uint32_t)bytes[0] << 8) | ((uint32_t)bytes[1] << 16) | ((uint32_t)bytes[2] << 24);
    return (int32_t)top >> 8;                // arithmetic shift sign-extends
}

static inline __attribute__((always_inline)) int32_t clip_24_bit(int32_t sample)
{
    if (sample > MAX_24_BIT) { return MAX_24_BIT; }
    if (sample < MIN_24_BIT) { return MIN_24_BIT; }
    return sample;
}

static inline __attribute__((always_inline)) int32_t fade(int32_t sample, int32_t gain)
{
    return (sample * gain) >> FADE_SHIFT;
}

static inline __attribute__((always_inline)) uint32_t record_slots_used(void)               { return record_head - record_tail; }
static inline __attribute__((always_inline)) uint32_t play_slots_used(const track_t *t)     { return t->play_head - t->play_tail; }
static inline __attribute__((always_inline)) uint32_t record_write_slot(void)               { return record_head % RECORD_SLOTS; }
static inline __attribute__((always_inline)) uint32_t record_read_slot(void)                { return record_tail % RECORD_SLOTS; }
static inline __attribute__((always_inline)) uint32_t play_write_slot(const track_t *t)     { return t->play_head % PLAY_SLOTS; }
static inline __attribute__((always_inline)) uint32_t play_read_slot(const track_t *t)      { return t->play_tail % PLAY_SLOTS; }

static uint32_t lock(void)
{
    uint32_t saved = __get_PRIMASK();
    __disable_irq();
    return saved;
}

static void unlock(uint32_t saved) { __set_PRIMASK(saved); }

static inline looper_state_t idle_state(const track_t *t)
{
    if (!card_ready) { return LOOPER_NO_CARD; }
    return t->loop_samples > 0 ? LOOPER_STOPPED : LOOPER_EMPTY;
}

static bool change_track_state(track_t *t, looper_state_t from, looper_state_t to)
{
    uint32_t saved = lock();
    bool is_unchanged = (t->state == from);
    if (is_unchanged) { t->state = to; }
    unlock(saved);
    return is_unchanged;
}


// --- audio interrupt ----------------------------------------------------------

static void begin_playing(int idx, track_t *t)
{
    t->position = 0;
    t->play_index = 0;
    t->overdub_gain = 0;
    t->stop_gain = FADE_SAMPLES;
    t->has_overdub_slot = false;
    t->overdub_slot_is_dirty = false;
    if (t->overdub_when_loaded && (record_owner < 0 || record_owner == idx))
    {
        record_owner = idx;
        t->state = LOOPER_OVERDUBBING;
    }
    else
    {
        t->overdub_when_loaded = false;
        t->state = LOOPER_PLAYING;
    }
}

static void finish_recording(int idx, track_t *t)
{
    t->loop_samples = t->record_target;
    t->length_is_unsaved = true;
    t->position = 0;
    if (record_owner == idx) { record_owner = -1; }
    if (!t->play_after_recording)               { t->state = LOOPER_STOPPED; }
    else if (play_slots_used(t) == PLAY_SLOTS)  { begin_playing(idx, t); }
    else                                        { t->state = LOOPER_LOADING; }
}

static void record_sample(int idx, track_t *t, int32_t sample)
{
    if (record_index == 0 && record_slots_used() == RECORD_SLOTS)
    {
        dbg_looper_overruns++;
        t->record_ring_overflowed = true;
        t->fade_is_done = true;
        if (record_owner == idx) { record_owner = -1; }
        t->state = LOOPER_STOPPING;
        return;
    }

    uint32_t samples_left = t->record_target - 1U - t->position;
    int32_t gain = FADE_SAMPLES;
    if (t->position < (uint32_t)gain)  { gain = (int32_t)t->position; }
    if (samples_left < (uint32_t)gain) { gain = (int32_t)samples_left; }

    put_sample(record_data[record_write_slot()], record_index, fade(sample, gain));
    record_index++;
    bool is_last = (samples_left == 0);

    if (record_index == LOOP_CHUNK_SAMPLES || is_last)
    {
        slot_t *slot = &record_slots[record_write_slot()];
        slot->chunk = t->position / LOOP_CHUNK_SAMPLES;
        slot->count = record_index;
        slot->track = (uint8_t)idx;
        slot->is_overdub = false;
        record_index = 0;
        record_head++;
    }
    t->position++;
    if (is_last) { finish_recording(idx, t); }
}

static void move_overdub_gain(track_t *t)
{
    if (t->state == LOOPER_OVERDUBBING) { if (t->overdub_gain < FADE_SAMPLES) { t->overdub_gain++; } }
    else                                { if (t->overdub_gain > 0)            { t->overdub_gain--; } }
}

static void overdub_sample(track_t *t, int32_t loop_sample, int32_t live_sample)
{
    if (t->overdub_gain > 0)
    {
        loop_sample = clip_24_bit(loop_sample + fade(live_sample, t->overdub_gain));
        t->overdub_slot_is_dirty = true;
    }
    put_sample(record_data[record_write_slot()], t->play_index, loop_sample);
}

static void hand_over_overdub_slot(int idx, track_t *t, const slot_t *played)
{
    if (t->overdub_slot_is_dirty && t->has_overdub_slot)
    {
        slot_t *slot = &record_slots[record_write_slot()];
        slot->chunk = played->chunk;
        slot->count = played->count;
        slot->track = (uint8_t)idx;
        slot->is_overdub = true;
        record_head++;
    }
    else if (t->overdub_slot_is_dirty)
    {
        dbg_looper_overruns++;
    }
    t->overdub_slot_is_dirty = false;
    t->has_overdub_slot = false;
    if (t->state != LOOPER_OVERDUBBING && t->overdub_gain == 0 && record_owner == idx)
    {
        record_owner = -1;
    }
}

static int32_t play_sample(int idx, track_t *t, int32_t live_sample)
{
    if (t->fade_is_done) { return 0; }
    if (play_slots_used(t) == 0)
    {
        dbg_looper_underruns++;
        if (t->state == LOOPER_STOPPING) { t->fade_is_done = true; }
        return 0;
    }

    const slot_t *slot = &t->play_slots[play_read_slot(t)];
    if (t->play_index == 0)
    {
        bool want_od = (record_owner == idx) && (t->state == LOOPER_OVERDUBBING || t->overdub_gain > 0);
        t->has_overdub_slot = want_od && (record_slots_used() < RECORD_SLOTS);
    }

    int32_t sample = get_sample(t->play_data[play_read_slot(t)], t->play_index);
    if (t->has_overdub_slot)
    {
        move_overdub_gain(t);
        overdub_sample(t, sample, live_sample);
    }

    t->play_index++;
    t->position++;
    if (t->play_index >= slot->count)
    {
        hand_over_overdub_slot(idx, t, slot);
        t->play_index = 0;
        t->play_tail++;
    }
    if (t->position >= t->loop_samples) { t->position = 0; }

    if (t->state == LOOPER_STOPPING)
    {
        t->stop_gain--;
        sample = fade(sample, t->stop_gain);
        if (t->stop_gain == 0) { t->fade_is_done = true; }
    }
    return sample;
}

__attribute__((optimize("O2")))
int32_t looper_process(int32_t sample)
{
    int32_t live = sample * (1 << TO_24_BIT_SHIFT);
    int32_t mix = 0;

    for (int i = 0; i < (int)LOOPER_SLOT_COUNT; i++)
    {
        track_t *t = &tracks[i];
        if (t->state == LOOPER_LOADING && play_slots_used(t) == PLAY_SLOTS)
        {
            begin_playing(i, t);
        }
        switch (t->state)
        {
        case LOOPER_RECORDING:
            record_sample(i, t, live);
            break;
        case LOOPER_PLAYING:
        case LOOPER_OVERDUBBING:
        case LOOPER_STOPPING:
            mix += play_sample(i, t, live);
            break;
        default:
            break;
        }
    }

    int32_t scaled_mix = (int32_t)(((int64_t)mix * (int64_t)level) >> LEVEL_SHIFT);
    int32_t out = clip_24_bit(live + scaled_mix);
    return out >> TO_24_BIT_SHIFT;
}


// --- main loop: changing state ------------------------------------------------

static void empty_play_ring(track_t *t)
{
    t->play_head = 0;
    t->play_tail = 0;
    t->play_index = 0;
    t->next_chunk_to_read = 0;
}

static void card_failed(void)
{
    uint32_t saved = lock();
    card_ready = false;
    record_owner = -1;
    record_tail = record_head;
    for (int i = 0; i < (int)LOOPER_SLOT_COUNT; i++)
    {
        track_t *t = &tracks[i];
        t->state = LOOPER_NO_CARD;
        t->loop_samples = 0;
        t->position = 0;
        empty_play_ring(t);
        t->length_is_unsaved = false;
        t->play_after_recording = false;
        t->overdub_when_loaded = false;
        t->record_ring_overflowed = false;
        t->fade_is_done = false;
        t->has_overdub_slot = false;
        t->overdub_slot_is_dirty = false;
        t->overdub_gain = 0;
        t->wanted_samples = 0;
        t->clear_is_wanted = false;
    }
    unlock(saved);
    clear_all_is_wanted = false;
    printf("looper: the SD card failed\n");
}

static bool open_card(void)
{
    uint32_t samples[LOOPER_SLOT_COUNT];
    if (!loop_file_open(samples))
    {
        printf("looper: %s\n", loop_file_problem());
        return false;
    }

    uint32_t saved = lock();
    card_ready = true;
    record_owner = -1;
    record_head = 0;
    record_tail = 0;
    record_index = 0;
    for (int i = 0; i < (int)LOOPER_SLOT_COUNT; i++)
    {
        track_t *t = &tracks[i];
        t->loop_samples = (samples[i] < LOOP_MIN_SAMPLES) ? 0U : samples[i];
        t->position = 0;
        empty_play_ring(t);
        t->state = idle_state(t);
    }
    unlock(saved);
    return true;
}

static void begin_stopping_track(track_t *t)
{
    uint32_t saved = lock();
    if (t->state == LOOPER_PLAYING || t->state == LOOPER_OVERDUBBING)
    {
        t->fade_is_done = false;
        t->state = LOOPER_STOPPING;
    }
    unlock(saved);
}

static void finish_partial_overdub(int idx, track_t *t)
{
    if (!t->overdub_slot_is_dirty || t->play_index == 0) { return; }
    const slot_t *played = &t->play_slots[play_read_slot(t)];
    if (t->has_overdub_slot)
    {
        uint32_t done = t->play_index * LOOP_SAMPLE_BYTES;
        memcpy(&record_data[record_write_slot()][done], &t->play_data[play_read_slot(t)][done],
               played->count * LOOP_SAMPLE_BYTES - done);
    }
    hand_over_overdub_slot(idx, t, played);
}

static void finish_stopping_tracks(void)
{
    for (int i = 0; i < (int)LOOPER_SLOT_COUNT; i++)
    {
        track_t *t = &tracks[i];
        if (t->state != LOOPER_STOPPING || !t->fade_is_done) { continue; }

        if (t->record_ring_overflowed)
        {
            printf("looper: loop %d recording lost, SD card too slow\n", i + 1);
            record_tail = record_head;
            t->record_ring_overflowed = false;
            t->loop_samples = 0;
            t->length_is_unsaved = true;
        }
        else
        {
            finish_partial_overdub(i, t);
        }
        uint32_t saved = lock();
        t->overdub_slot_is_dirty = false;
        t->has_overdub_slot = false;
        t->overdub_gain = 0;
        if (record_owner == i) { record_owner = -1; }
        empty_play_ring(t);
        t->position = 0;
        t->fade_is_done = false;
        t->state = idle_state(t);
        unlock(saved);
    }
}

static void finish_recording_track(track_t *t)
{
    if (t->state != LOOPER_RECORDING) { return; }
    uint32_t target = t->position + 2U * FADE_SAMPLES;
    if (target < LOOP_MIN_SAMPLES) { target = LOOP_MIN_SAMPLES; }

    uint32_t saved = lock();
    if (t->state == LOOPER_RECORDING && target < t->record_target && t->position + FADE_SAMPLES < target)
    {
        t->record_target = target;
    }
    unlock(saved);
}

static void stop_track(track_t *t)
{
    t->wanted_samples = 0;
    t->play_after_recording = false;
    t->overdub_when_loaded = false;
    switch (t->state)
    {
    case LOOPER_RECORDING:
        finish_recording_track(t);
        break;
    case LOOPER_LOADING:
        if (!change_track_state(t, LOOPER_LOADING, LOOPER_STOPPED)) { begin_stopping_track(t); }
        break;
    default:
        begin_stopping_track(t);
        break;
    }
}

// Stops any other track that currently owns the shared record ring so a new
// track can record or overdub without stopping tracks that are merely playing.
static void release_other_recorders(int except_slot)
{
    for (int i = 0; i < (int)LOOPER_SLOT_COUNT; i++)
    {
        if (i == except_slot) { continue; }
        track_t *t = &tracks[i];
        t->wanted_samples = 0;
        if (t->state == LOOPER_RECORDING)
        {
            t->play_after_recording = false;
            finish_recording_track(t);
        }
        else if (t->state == LOOPER_OVERDUBBING)
        {
            change_track_state(t, LOOPER_OVERDUBBING, LOOPER_PLAYING);
        }
        else if (t->state == LOOPER_LOADING)
        {
            t->overdub_when_loaded = false;
        }
    }
}

static void start_recording_track(int idx, track_t *t)
{
    empty_play_ring(t);
    record_head = 0;
    record_tail = 0;
    record_index = 0;
    t->loop_samples = 0;
    t->position = 0;
    t->record_target = t->wanted_samples;
    t->wanted_samples = 0;
    record_owner = idx;
    __DMB();
    t->state = LOOPER_RECORDING;
}

static void start_wanted_recordings(void)
{
    if (clear_all_is_wanted) { return; }
    for (int i = 0; i < (int)LOOPER_SLOT_COUNT; i++)
    {
        track_t *t = &tracks[i];
        if (t->wanted_samples == 0) { continue; }
        switch (t->state)
        {
        case LOOPER_PLAYING:
        case LOOPER_OVERDUBBING:
            begin_stopping_track(t);
            break;
        case LOOPER_LOADING:
            change_track_state(t, LOOPER_LOADING, LOOPER_STOPPED);
            break;
        case LOOPER_EMPTY:
        case LOOPER_STOPPED:
            if (record_owner < 0 && record_slots_used() == 0 &&
                !t->length_is_unsaved && !t->clear_is_wanted)
            {
                start_recording_track(i, t);
            }
            break;
        default:
            break;
        }
    }
}

static void clear_tracks_if_wanted(void)
{
    for (int i = 0; i < (int)LOOPER_SLOT_COUNT; i++)
    {
        track_t *t = &tracks[i];
        if (!t->clear_is_wanted || (t->state != LOOPER_STOPPED && t->state != LOOPER_EMPTY)) { continue; }
        uint32_t saved = lock();
        t->loop_samples = 0;
        empty_play_ring(t);
        t->position = 0;
        t->state = LOOPER_EMPTY;
        unlock(saved);
        t->length_is_unsaved = true;
        t->clear_is_wanted = false;
    }
}

static bool all_tracks_idle(void)
{
    for (int i = 0; i < (int)LOOPER_SLOT_COUNT; i++)
    {
        if (tracks[i].state != LOOPER_STOPPED && tracks[i].state != LOOPER_EMPTY) { return false; }
    }
    return true;
}

static void clear_all_if_wanted(void)
{
    if (!clear_all_is_wanted || !all_tracks_idle() || record_slots_used() != 0) { return; }
    for (int i = 0; i < (int)LOOPER_SLOT_COUNT; i++)
    {
        tracks[i].length_is_unsaved = false;
        tracks[i].clear_is_wanted = false;
        if (!loop_file_write_slot_length(i, 0))
        {
            card_failed();
            return;
        }
    }
    uint32_t saved = lock();
    for (int i = 0; i < (int)LOOPER_SLOT_COUNT; i++)
    {
        tracks[i].loop_samples = 0;
        empty_play_ring(&tracks[i]);
        tracks[i].position = 0;
        tracks[i].state = LOOPER_EMPTY;
    }
    record_owner = -1;
    unlock(saved);
    clear_all_is_wanted = false;
    printf("looper: cleared all %u loops\n", (unsigned)LOOPER_SLOT_COUNT);
}


// --- main loop: the card ------------------------------------------------------

static void publish_play_slot(track_t *t)
{
    __DMB();
    t->play_head++;
}

// The start of a new recording also goes straight to that track's play ring.
static void keep_for_playing(uint32_t record_slot)
{
    const slot_t *recorded = &record_slots[record_slot];
    if (recorded->is_overdub || recorded->track >= LOOPER_SLOT_COUNT) { return; }
    track_t *t = &tracks[recorded->track];
    if (recorded->chunk != t->next_chunk_to_read) { return; }
    if (play_slots_used(t) == PLAY_SLOTS) { return; }
    t->play_slots[play_write_slot(t)] = *recorded;
    memcpy(t->play_data[play_write_slot(t)], record_data[record_slot], LOOP_CHUNK_BYTES);
    publish_play_slot(t);
    t->next_chunk_to_read++;
}

// Batch neighboring chunks that belong to the same track and follow each other
// both in the file and in the record ring.
static uint32_t chunks_in_next_write(void)
{
    uint32_t first = record_read_slot();
    uint32_t limit = record_slots_used();
    if (limit > WRITE_MOST)           { limit = WRITE_MOST; }
    if (limit > RECORD_SLOTS - first) { limit = RECORD_SLOTS - first; }

    uint8_t track = record_slots[first].track;
    uint32_t count = 1;
    while (count < limit &&
           record_slots[first + count].track == track &&
           record_slots[first + count].chunk == record_slots[first].chunk + count)
    {
        count++;
    }
    return count;
}

static bool write_waiting_chunks(void)
{
    uint32_t first = record_read_slot();
    uint32_t count = chunks_in_next_write();
    int track = (int)record_slots[first].track;
    __DMB();
    if (!loop_file_write_slot_chunks(track, record_slots[first].chunk, record_data[first], count))
    {
        card_failed();
        return false;
    }
    for (uint32_t index = 0; index < count; index++) { keep_for_playing(first + index); }
    __DMB();
    record_tail += count;
    return true;
}

static bool save_any_unsaved_length(void)
{
    for (int i = 0; i < (int)LOOPER_SLOT_COUNT; i++)
    {
        track_t *t = &tracks[i];
        if (!t->length_is_unsaved || t->state == LOOPER_RECORDING) { continue; }
        t->length_is_unsaved = false;
        if (!loop_file_write_slot_length(i, t->loop_samples)) { card_failed(); return false; }
        return true;
    }
    return false;
}

static bool write_is_waiting_for(int track, uint32_t chunk)
{
    for (uint32_t index = record_tail; index != record_head; index++)
    {
        const slot_t *s = &record_slots[index % RECORD_SLOTS];
        if ((int)s->track == track && s->chunk == chunk) { return true; }
    }
    return false;
}

static uint32_t chunks_in_next_read(int idx)
{
    const track_t *t = &tracks[idx];
    uint32_t chunk_count = (t->loop_samples + LOOP_CHUNK_SAMPLES - 1U) / LOOP_CHUNK_SAMPLES;
    uint32_t free_slots = PLAY_SLOTS - play_slots_used(t);
    if (chunk_count == 0 || free_slots == 0) { return 0; }
    if (t->state != LOOPER_LOADING && t->state != LOOPER_PLAYING && t->state != LOOPER_OVERDUBBING)
    {
        return 0;
    }

    // While running, wait until a full batch is free to keep SD transfers batched.
    if ((t->state == LOOPER_PLAYING || t->state == LOOPER_OVERDUBBING) && free_slots < READ_BATCH)
    {
        return 0;
    }

    uint32_t limit = READ_BATCH;
    if (limit > free_slots)                         { limit = free_slots; }
    if (limit > PLAY_SLOTS - play_write_slot(t))    { limit = PLAY_SLOTS - play_write_slot(t); }
    if (limit > chunk_count - t->next_chunk_to_read) { limit = chunk_count - t->next_chunk_to_read; }

    uint32_t count = 0;
    while (count < limit && !write_is_waiting_for(idx, t->next_chunk_to_read + count)) { count++; }
    return count;
}

static bool read_chunks_for(int idx, uint32_t count)
{
    if (count == 0) { return false; }
    track_t *t = &tracks[idx];
    uint32_t samples = t->loop_samples;
    if (!loop_file_read_slot_chunks(idx, t->next_chunk_to_read, t->play_data[play_write_slot(t)], count))
    {
        card_failed();
        return false;
    }
    for (uint32_t index = 0; index < count; index++)
    {
        uint32_t chunk = t->next_chunk_to_read;
        uint32_t samples_left = samples - chunk * LOOP_CHUNK_SAMPLES;
        bool is_last = (samples_left <= LOOP_CHUNK_SAMPLES);
        t->play_slots[play_write_slot(t)] = (slot_t){
            .chunk = chunk,
            .count = is_last ? samples_left : LOOP_CHUNK_SAMPLES,
            .track = (uint8_t)idx,
        };
        publish_play_slot(t);
        t->next_chunk_to_read = is_last ? 0 : chunk + 1U;
    }
    return true;
}

// Pick whichever active track is closest to running out of buffered audio.
static int most_urgent_reader(uint32_t *count_out, uint32_t *used_out)
{
    int best = -1;
    uint32_t best_used = PLAY_SLOTS + 1U;
    uint32_t best_count = 0;
    for (int i = 0; i < (int)LOOPER_SLOT_COUNT; i++)
    {
        uint32_t count = chunks_in_next_read(i);
        if (count == 0) { continue; }
        uint32_t used = play_slots_used(&tracks[i]);
        if (used < best_used)
        {
            best = i;
            best_used = used;
            best_count = count;
        }
    }
    *count_out = best_count;
    *used_out = best_used;
    return best;
}

static bool any_read_blocked_by_write(void)
{
    for (int i = 0; i < (int)LOOPER_SLOT_COUNT; i++)
    {
        const track_t *t = &tracks[i];
        if (t->loop_samples > 0 &&
            (t->state == LOOPER_LOADING || t->state == LOOPER_PLAYING || t->state == LOOPER_OVERDUBBING) &&
            write_is_waiting_for(i, t->next_chunk_to_read))
        {
            return true;
        }
    }
    return false;
}

static bool should_write(void)
{
    if (record_slots_used() == 0) { return false; }
    bool more_are_coming = (record_owner >= 0);
    return record_slots_used() >= WRITE_BATCH || !more_are_coming || any_read_blocked_by_write();
}

static bool do_one_card_job(void)
{
    if (!card_ready) { return false; }
    uint32_t read_count = 0, reader_used = 0;
    int reader = most_urgent_reader(&read_count, &reader_used);
    if (reader >= 0 && reader_used < RECORD_SLOTS - record_slots_used())
    {
        return read_chunks_for(reader, read_count);
    }
    if (!card_ready) { return false; }
    if (should_write()) { return write_waiting_chunks(); }
    if (record_slots_used() == 0 && save_any_unsaved_length()) { return true; }
    if (card_ready && reader >= 0) { return read_chunks_for(reader, read_count); }
    return false;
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
    static looper_state_t last_states[LOOPER_SLOT_COUNT];
    static bool initialized = false;
    if (!initialized)
    {
        for (int i = 0; i < (int)LOOPER_SLOT_COUNT; i++) { last_states[i] = LOOPER_NO_CARD; }
        initialized = true;
    }

    for (int i = 0; i < (int)LOOPER_SLOT_COUNT; i++)
    {
        looper_state_t now = tracks[i].state;
        if (now == last_states[i]) { continue; }
        last_states[i] = now;
        printf("looper[%d]: %s", i + 1, names[now]);
        if (now == LOOPER_RECORDING)
        {
            printf(" (up to %.2f s)", (double)tracks[i].record_target / AUDIO_SAMPLE_RATE_HZ);
        }
        else if (tracks[i].loop_samples > 0)
        {
            printf(" (%.2f s)", (double)tracks[i].loop_samples / AUDIO_SAMPLE_RATE_HZ);
        }
        printf("\n");
    }
}

void init_looper(void)
{
    for (int i = 0; i < (int)LOOPER_SLOT_COUNT; i++) { tracks[i].state = LOOPER_NO_CARD; }
    open_card();
    print_state_changes();
}

void poll_looper(void)
{
    finish_stopping_tracks();
    clear_all_if_wanted();
    clear_tracks_if_wanted();
    start_wanted_recordings();
    for (uint32_t job = 0; job < CARD_JOBS_PER_POLL; job++)
    {
        if (!do_one_card_job()) { break; }
    }
    print_state_changes();
}


// --- main loop: public actions in board.h -------------------------------------

static track_t *current_track(void) { return &tracks[selected_slot]; }

looper_state_t looper_get_state(void)
{
    return card_ready ? tracks[selected_slot].state : LOOPER_NO_CARD;
}

looper_state_t looper_get_slot_state(int slot)
{
    if (!card_ready) { return LOOPER_NO_CARD; }
    if (slot < 0 || slot >= (int)LOOPER_SLOT_COUNT) { return LOOPER_EMPTY; }
    return tracks[slot].state;
}

bool looper_is_busy(void)
{
    for (int i = 0; i < (int)LOOPER_SLOT_COUNT; i++)
    {
        looper_state_t s = tracks[i].state;
        if (s == LOOPER_RECORDING || s == LOOPER_OVERDUBBING ||
            s == LOOPER_LOADING || s == LOOPER_STOPPING)
        {
            return true;
        }
    }
    return false;
}

static bool track_is_playing(const track_t *t)
{
    return t->state == LOOPER_PLAYING || t->state == LOOPER_OVERDUBBING;
}

static bool want_recording(uint32_t samples)
{
    if (!card_ready && !open_card()) { return false; }
    int idx = selected_slot;
    track_t *t = &tracks[idx];
    if (t->state == LOOPER_RECORDING) { return false; }

    release_other_recorders(idx);
    t->wanted_samples = samples;
    t->play_after_recording = true;
    t->overdub_when_loaded = false;
    start_wanted_recordings();
    return true;
}

bool looper_record_seconds(float seconds)
{
    if (!(seconds >= (float)LOOPER_MIN_SECONDS)) { seconds = (float)LOOPER_MIN_SECONDS; }
    if (seconds > (float)LOOPER_MAX_SECONDS)     { seconds = (float)LOOPER_MAX_SECONDS; }
    return want_recording((uint32_t)(seconds * (float)AUDIO_SAMPLE_RATE_HZ + 0.5f));
}

bool looper_record(void)
{
    return want_recording(LOOP_MAX_SAMPLES);
}

void looper_toggle_record(void)
{
    if (current_track()->state == LOOPER_RECORDING) { looper_finish_recording(); }
    else                                            { looper_record(); }
}

// May run in PendSV: only shortens the selected track's recording end.
void looper_finish_recording(void)
{
    finish_recording_track(&tracks[selected_slot]);
}

void looper_finish_and_play(void)
{
    track_t *t = &tracks[selected_slot];
    if (t->state != LOOPER_RECORDING) { return; }
    t->play_after_recording = true;
    finish_recording_track(t);
}

static void start_loading(track_t *t, bool overdub)
{
    t->overdub_when_loaded = overdub;
    __DMB();
    t->state = LOOPER_LOADING;
}

bool looper_play(void)
{
    if (!card_ready && !open_card()) { return false; }
    if (clear_all_is_wanted) { return false; }
    track_t *t = current_track();
    if (t->state == LOOPER_RECORDING || t->wanted_samples > 0)
    {
        t->play_after_recording = true;
        if (t->state != LOOPER_STOPPED) { return true; }
    }
    if (t->state != LOOPER_STOPPED || t->wanted_samples > 0) { return false; }

    start_loading(t, false);
    return true;
}

void looper_stop(void)
{
    stop_track(current_track());
}

void looper_toggle_play(void)
{
    track_t *t = current_track();
    if (t->state == LOOPER_RECORDING)                       { looper_finish_and_play(); }
    else if (track_is_playing(t) || t->state == LOOPER_LOADING) { looper_stop(); }
    else                                                    { looper_play(); }
}

// May run in PendSV while playing/overdubbing.
void looper_toggle_overdub(void)
{
    int idx = selected_slot;
    track_t *t = &tracks[idx];
    uint32_t saved = lock();
    if (t->state == LOOPER_OVERDUBBING)
    {
        t->state = LOOPER_PLAYING;
        unlock(saved);
        return;
    }
    if (t->state == LOOPER_PLAYING)
    {
        if (record_owner < 0 || record_owner == idx)
        {
            record_owner = idx;
            t->state = LOOPER_OVERDUBBING;
        }
        unlock(saved);
        return;
    }
    unlock(saved);

    if (t->state == LOOPER_LOADING && (record_owner < 0 || record_owner == idx))
    {
        t->overdub_when_loaded = !t->overdub_when_loaded;
    }
    else if (t->state == LOOPER_STOPPED && t->wanted_samples == 0 && record_owner < 0)
    {
        start_loading(t, true);
    }
}

void looper_record_or_layer(void)
{
    if (!card_ready && !open_card()) { return; }
    track_t *t = current_track();
    switch (t->state)
    {
    case LOOPER_EMPTY:
    case LOOPER_STOPPED:   looper_record();          break;
    case LOOPER_RECORDING: looper_finish_and_play(); break;
    default:
        release_other_recorders(selected_slot);
        looper_toggle_overdub();
        break;
    }
}

void looper_clear(void)
{
    if (!card_ready) { return; }
    track_t *t = current_track();
    stop_track(t);
    t->clear_is_wanted = true;
}

void looper_clear_all(void)
{
    if (!card_ready) { return; }
    for (int i = 0; i < (int)LOOPER_SLOT_COUNT; i++) { stop_track(&tracks[i]); }
    clear_all_is_wanted = true;
}

// Switching the selected slot never interrupts tracks that are already playing.
void looper_select_slot(int slot)
{
    slot %= (int)LOOPER_SLOT_COUNT;
    if (slot < 0) { slot += (int)LOOPER_SLOT_COUNT; }
    selected_slot = slot;
}

void looper_next_slot(void) { looper_select_slot(selected_slot + 1); }
void looper_prev_slot(void) { looper_select_slot(selected_slot - 1); }
int  looper_get_slot(void)  { return selected_slot; }

bool looper_slot_has_loop(int slot)
{
    if (!card_ready || slot < 0 || slot >= (int)LOOPER_SLOT_COUNT) { return false; }
    return tracks[slot].loop_samples > 0U;
}

void looper_set_level(float new_level)
{
    if (!(new_level > 0.0f)) { new_level = 0.0f; }
    if (new_level > 1.0f)    { new_level = 1.0f; }
    level = (int32_t)(new_level * (float)(1 << LEVEL_SHIFT) + 0.5f);
}

float looper_get_length_seconds(void)
{
    return (float)tracks[selected_slot].loop_samples / (float)AUDIO_SAMPLE_RATE_HZ;
}

float looper_get_position(void)
{
    const track_t *t = &tracks[selected_slot];
    uint32_t length = (t->state == LOOPER_RECORDING) ? t->record_target : t->loop_samples;
    return length > 0 ? (float)t->position / (float)length : 0.0f;
}

float looper_get_position_seconds(void)
{
    return (float)tracks[selected_slot].position / (float)AUDIO_SAMPLE_RATE_HZ;
}
