// The loop's WAV file: looper/loop.wav, 24-bit mono, readable on any computer.
//
//   byte 0    RIFF header, "fmt " chunk
//   byte 36   "JUNK" chunk: padding that players skip. It marks the file as ours.
//   16376     "data" chunk header
//   16384     samples, packed 24-bit little-endian
//
// The padding makes the samples start 16 KB into the file. Every chunk is then
// 3 whole sectors, and every batch of 8 chunks starts and ends on a 4 KB
// boundary: cards store data in pages, and writing part of one is slow.
// Only the first and the last sector of the header matter, so only those are
// ever read or written.
//
// The file is created once at its full 32 s size, in one contiguous piece.
// After that nothing ever grows it, so recording never touches the FAT (which
// is where a FAT filesystem's slow moments come from). Only the sizes in the
// header change. Bytes past the end of the loop are leftovers that players
// ignore.
//
// Being in one piece, the file is also just a run of sectors. The samples are
// read and written there directly: FatFs would split every transfer at cluster
// boundaries (often 4 KB), and many small writes are slower and electrically
// noisier than one big one. FatFs still does everything else, and it never
// holds samples in a buffer of its own, so the two can't disagree.
#include "loop_file.h"
#include "ff.h"
#include "diskio.h"
#include <string.h>

#define HEADER_BYTES      16384U
#define JUNK_OFFSET       36U
#define MAGIC_OFFSET      (JUNK_OFFSET + 8U)     // inside the JUNK chunk
#define DATA_OFFSET       (HEADER_BYTES - 8U)
#define FILE_BYTES        (HEADER_BYTES + LOOP_MAX_CHUNKS * LOOP_CHUNK_BYTES)

#define SECTOR            SD_CARD_SECTOR_BYTES
#define TAIL_START        (HEADER_BYTES - SECTOR)     // the header's last sector
#define DATA_TAG          (DATA_OFFSET - TAIL_START)  // offsets within it
#define DATA_SIZE         (DATA_TAG + 4U)

#define MAGIC             0x414D5349U            // "ISMA"

// FatFs's map of where the file is on the card (fast seek): the number of
// entries, then a length and a first cluster per piece, then 0. With room for
// one piece only, a file that isn't contiguous doesn't fit and is made again.
#define LINK_MAP_ENTRIES  4U
#define FIRST_CLUSTER     2U      // entry: where the piece starts

static const char *const SLOT_FILES[LOOPER_SLOT_COUNT] = {
    LOOPER_FILE,
    "looper/loop2.wav",
    "looper/loop3.wav",
    "looper/loop4.wav",
};

static FATFS filesystem;
static FIL file;
static DWORD link_map[LINK_MAP_ENTRIES];
static LBA_t slot_first_sector[LOOPER_SLOT_COUNT];   // first sector of each slot's WAV file
static uint8_t head[SECTOR];      // the first sector of the header
static uint8_t tail[SECTOR];      // and the last
static const char *problem = "";

// Watch this in the debugger: FatFs's result code from opening the card and the file.
volatile FRESULT dbg_loop_file_result;


// --- little-endian numbers in the header ---

static void put16(uint8_t *at, uint32_t value)
{
    at[0] = (uint8_t)value;
    at[1] = (uint8_t)(value >> 8);
}

static void put32(uint8_t *at, uint32_t value)
{
    put16(at, value);
    put16(at + 2, value >> 16);
}

static uint32_t get16(const uint8_t *at) { return at[0] | ((uint32_t)at[1] << 8); }
static uint32_t get32(const uint8_t *at) { return get16(at) | (get16(at + 2) << 16); }

static void put_tag(uint8_t *at, const char *tag)       { memcpy(at, tag, 4); }
static bool has_tag(const uint8_t *at, const char *tag) { return memcmp(at, tag, 4) == 0; }


// --- header ---

static void build_header(uint32_t samples)
{
    uint32_t data_bytes = samples * LOOP_SAMPLE_BYTES;

    memset(head, 0, sizeof head);
    memset(tail, 0, sizeof tail);
    put_tag(&head[0], "RIFF");
    put32(&head[4], HEADER_BYTES - 8U + data_bytes + (data_bytes & 1U));   // odd chunks count a pad byte
    put_tag(&head[8], "WAVE");

    put_tag(&head[12], "fmt ");
    put32(&head[16], 16);                                          // size of this chunk
    put16(&head[20], 1);                                           // PCM
    put16(&head[22], 1);                                           // mono
    put32(&head[24], AUDIO_SAMPLE_RATE_HZ);
    put32(&head[28], AUDIO_SAMPLE_RATE_HZ * LOOP_SAMPLE_BYTES);    // bytes per second
    put16(&head[32], LOOP_SAMPLE_BYTES);                           // bytes per frame
    put16(&head[34], LOOP_SAMPLE_BYTES * 8U);                      // bits per sample

    put_tag(&head[JUNK_OFFSET], "JUNK");
    put32(&head[JUNK_OFFSET + 4], DATA_OFFSET - MAGIC_OFFSET);
    put32(&head[MAGIC_OFFSET], MAGIC);

    put_tag(&tail[DATA_TAG], "data");
    put32(&tail[DATA_SIZE], data_bytes);
}

// Reads the loop's length out of head[] and tail[]. False = not a file we wrote.
static bool parse_header(uint32_t *samples)
{
    if (!has_tag(&head[0], "RIFF") || !has_tag(&head[8], "WAVE") || !has_tag(&head[12], "fmt ") ||
        !has_tag(&head[JUNK_OFFSET], "JUNK") || !has_tag(&tail[DATA_TAG], "data") ||
        get32(&head[MAGIC_OFFSET]) != MAGIC)
    {
        return false;
    }
    uint32_t length = get32(&tail[DATA_SIZE]) / LOOP_SAMPLE_BYTES;
    bool is_playable = get16(&head[20]) == 1U && get16(&head[22]) == 1U &&
                       get32(&head[24]) == AUDIO_SAMPLE_RATE_HZ &&
                       get16(&head[34]) == LOOP_SAMPLE_BYTES * 8U && length <= LOOP_MAX_SAMPLES;

    *samples = is_playable ? length : 0U;     // 0: e.g. recorded at another sample rate
    return true;
}


// --- what went wrong ---

const char *loop_file_problem(void) { return problem; }

static bool failed(const char *step, FRESULT result)
{
    dbg_loop_file_result = result;
    switch (result)
    {
    case FR_NOT_READY:       problem = "no SD card found"; break;
    case FR_NO_FILESYSTEM:   problem = "the SD card is not FAT32 or FAT16"; break;
    case FR_WRITE_PROTECTED: problem = "the SD card is write protected"; break;
    default:
        problem = sd_card_is_write_protected() ? "the SD card is write protected" : step;
        break;
    }
    return false;
}


// --- file ---

static bool read_at(uint32_t offset, void *data, uint32_t bytes)
{
    UINT done;
    return f_lseek(&file, offset) == FR_OK &&
           f_read(&file, data, bytes, &done) == FR_OK && done == bytes;
}

static bool write_at(uint32_t offset, const void *data, uint32_t bytes)
{
    UINT done;
    return f_lseek(&file, offset) == FR_OK &&
           f_write(&file, data, bytes, &done) == FR_OK && done == bytes;
}

static bool build_link_map(LBA_t *sector_out)
{
    link_map[0] = LINK_MAP_ENTRIES;
    file.cltbl = link_map;
    if (f_lseek(&file, CREATE_LINKMAP) == FR_OK)
    {
        // Clusters are numbered from 2, starting where the data area does.
        *sector_out = filesystem.database + (LBA_t)filesystem.csize * (link_map[FIRST_CLUSTER] - 2U);
        return true;
    }
    file.cltbl = NULL;
    return false;
}

static bool open_existing_slot(int slot, uint32_t *samples)
{
    if (f_open(&file, SLOT_FILES[slot], FA_OPEN_EXISTING | FA_READ | FA_WRITE) != FR_OK) { return false; }
    LBA_t sector = 0;
    bool ok = f_size(&file) == FILE_BYTES && build_link_map(&sector) &&
              read_at(0, head, SECTOR) && read_at(TAIL_START, tail, SECTOR) && parse_header(samples);
    f_close(&file);
    if (ok) { slot_first_sector[slot] = sector; }
    return ok;
}

static bool create_new_slot(int slot, uint32_t *samples)
{
    const char *path = SLOT_FILES[slot];
    // For slot 0, a loop.wav that isn't ours (copied onto the card, or edited on
    // a computer) is kept as old.wav instead of being overwritten.
    if (f_stat(path, NULL) == FR_OK)
    {
        if (slot == 0)
        {
            f_unlink(LOOPER_OLD_FILE);
            FRESULT renamed = f_rename(path, LOOPER_OLD_FILE);
            if (renamed != FR_OK) { return failed("could not rename the old loop.wav", renamed); }
        }
        else
        {
            f_unlink(path);
        }
    }
    FRESULT opened = f_open(&file, path, FA_CREATE_NEW | FA_READ | FA_WRITE);
    if (opened != FR_OK) { return failed("could not create looper slot file", opened); }

    *samples = 0;
    LBA_t sector = 0;
    FRESULT expanded = f_expand(&file, FILE_BYTES, 1);
    bool ok = false;
    if (expanded == FR_OK && build_link_map(&sector))
    {
        build_header(0);
        ok = write_at(0, head, SECTOR) && write_at(TAIL_START, tail, SECTOR) && f_sync(&file) == FR_OK;
    }
    if (ok && f_close(&file) == FR_OK)
    {
        slot_first_sector[slot] = sector;
        return true;
    }

    failed("could not make room for looper slot file", expanded);      // e.g. the card is full
    f_close(&file);
    f_unlink(path);
    return false;
}

bool loop_file_open(uint32_t samples[LOOPER_SLOT_COUNT])
{
    for (int slot = 0; slot < (int)LOOPER_SLOT_COUNT; slot++)
    {
        samples[slot] = 0;
        slot_first_sector[slot] = 0;
    }
    FRESULT result = f_mount(&filesystem, "", 1);      // also starts the card
    if (result != FR_OK) { return failed("could not read the SD card", result); }

    result = f_mkdir(LOOPER_DIR);
    if (result != FR_OK && result != FR_EXIST) { return failed("could not create the looper folder", result); }

    for (int slot = 0; slot < (int)LOOPER_SLOT_COUNT; slot++)
    {
        if (!open_existing_slot(slot, &samples[slot]) && !create_new_slot(slot, &samples[slot]))
        {
            return false;
        }
    }
    return true;
}

bool loop_file_write_slot_length(int slot, uint32_t samples)
{
    if (slot < 0 || slot >= (int)LOOPER_SLOT_COUNT) { return false; }
    LBA_t base = slot_first_sector[slot];
    if (base == 0) { return false; }
    build_header(samples);
    return disk_write(filesystem.pdrv, head, base, 1) == RES_OK &&
           disk_write(filesystem.pdrv, tail, base + TAIL_START / SECTOR, 1) == RES_OK &&
           disk_ioctl(filesystem.pdrv, CTRL_SYNC, NULL) == RES_OK;
}


// --- samples ---

#define SECTORS_PER_CHUNK  (LOOP_CHUNK_BYTES / SECTOR)
_Static_assert(LOOP_CHUNK_BYTES % SECTOR == 0 && HEADER_BYTES % SECTOR == 0,
               "chunks must be whole sectors");

// False when any of the chunks is outside the file: never write outside it.
static bool chunks_are_in_file(uint32_t first_chunk, uint32_t count)
{
    return first_chunk < LOOP_MAX_CHUNKS && count <= LOOP_MAX_CHUNKS - first_chunk;
}

static LBA_t sector_of_chunk(int slot, uint32_t chunk)
{
    return slot_first_sector[slot] + HEADER_BYTES / SECTOR + chunk * SECTORS_PER_CHUNK;
}

bool loop_file_read_slot_chunks(int slot, uint32_t first_chunk, void *data, uint32_t count)
{
    return slot >= 0 && slot < (int)LOOPER_SLOT_COUNT && slot_first_sector[slot] != 0 &&
           chunks_are_in_file(first_chunk, count) &&
           disk_read(filesystem.pdrv, data, sector_of_chunk(slot, first_chunk), count * SECTORS_PER_CHUNK) == RES_OK;
}

bool loop_file_write_slot_chunks(int slot, uint32_t first_chunk, const void *data, uint32_t count)
{
    return slot >= 0 && slot < (int)LOOPER_SLOT_COUNT && slot_first_sector[slot] != 0 &&
           chunks_are_in_file(first_chunk, count) &&
           disk_write(filesystem.pdrv, data, sector_of_chunk(slot, first_chunk), count * SECTORS_PER_CHUNK) == RES_OK;
}
