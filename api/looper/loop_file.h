// The loop's WAV file on the SD card. Private to api/looper: the rest of the
// firmware uses the looper functions in board.h.
#ifndef LOOP_FILE_H
#define LOOP_FILE_H

#include "../board.h"

// The loop moves to and from the card in chunks: 512 samples of 3 bytes =
// 1536 bytes = exactly 3 sectors, about 11 ms of audio.
#define LOOP_CHUNK_SAMPLES  512U
#define LOOP_SAMPLE_BYTES   3U
#define LOOP_CHUNK_BYTES    (LOOP_CHUNK_SAMPLES * LOOP_SAMPLE_BYTES)
#define LOOP_MAX_SAMPLES    (LOOPER_MAX_SECONDS * AUDIO_SAMPLE_RATE_HZ)
#define LOOP_MAX_CHUNKS     ((LOOP_MAX_SAMPLES + LOOP_CHUNK_SAMPLES - 1U) / LOOP_CHUNK_SAMPLES)

// All of these wait for the card. Main loop only. False = the card failed.
// A loop of 0 samples means there is no loop in that slot.
bool loop_file_open(uint32_t samples[LOOPER_SLOT_COUNT]);    // mount the card, open or create all slot files
const char *loop_file_problem(void);                         // why the last loop_file_open() failed, to print
bool loop_file_write_slot_length(int slot, uint32_t samples);
// Any number of neighboring chunks in a slot, in one card command.
bool loop_file_read_slot_chunks(int slot, uint32_t first_chunk, void *data, uint32_t count);
bool loop_file_write_slot_chunks(int slot, uint32_t first_chunk, const void *data, uint32_t count);

#endif /* LOOP_FILE_H */
