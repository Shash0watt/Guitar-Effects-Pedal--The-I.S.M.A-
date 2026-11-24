// The functions FatFs (lib/fatfs) calls to reach the card. There is only one
// drive, so the drive number is ignored.
#include "../board.h"
#include "ff.h"
#include "diskio.h"

static DSTATUS status(void)
{
    if (!sd_card_is_ready()) { return STA_NOINIT; }
    return sd_card_is_write_protected() ? STA_PROTECT : 0;
}

DSTATUS disk_initialize(BYTE drive)
{
    (void)drive;
    init_sd_card();
    return status();
}

DSTATUS disk_status(BYTE drive)
{
    (void)drive;
    return status();
}

DRESULT disk_read(BYTE drive, BYTE *data, LBA_t sector, UINT count)
{
    (void)drive;
    if (!sd_card_is_ready()) { return RES_NOTRDY; }
    return sd_card_read(sector, data, count) ? RES_OK : RES_ERROR;
}

DRESULT disk_write(BYTE drive, const BYTE *data, LBA_t sector, UINT count)
{
    (void)drive;
    if (!sd_card_is_ready()) { return RES_NOTRDY; }
    return sd_card_write(sector, data, count) ? RES_OK : RES_ERROR;
}

DRESULT disk_ioctl(BYTE drive, BYTE command, void *buffer)
{
    (void)drive;
    switch (command)
    {
    case CTRL_SYNC:
        return sd_card_sync() ? RES_OK : RES_ERROR;
    case GET_SECTOR_COUNT:
        *(LBA_t *)buffer = sd_card_sector_count();
        return RES_OK;
    case GET_SECTOR_SIZE:
        *(WORD *)buffer = SD_CARD_SECTOR_BYTES;
        return RES_OK;
    case GET_BLOCK_SIZE:
        *(DWORD *)buffer = 1;     // erase block size unknown
        return RES_OK;
    default:
        return RES_PARERR;
    }
}
