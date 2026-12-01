#ifndef SAVE_FORMAT_H
#define SAVE_FORMAT_H

// What a save file holds: pb_saved_t as bytes, with a save number and a
// checksum. No hardware and no files here: storage.c does those.

#include <stdbool.h>
#include <stdint.h>

#include "../pedalboard/pedalboard.h"

#define SAVE_FILE_BYTES 2048U       // 4 whole SD card sectors; the end is padding

void save_encode(const pb_saved_t *saved, uint32_t save_number, uint8_t bytes[SAVE_FILE_BYTES]);
// False when the bytes aren't a whole save from a firmware with the same
// effects and settings. Values out of range are brought back into it.
bool save_decode(const uint8_t bytes[SAVE_FILE_BYTES], pb_saved_t *saved, uint32_t *save_number);

#endif /* SAVE_FORMAT_H */
