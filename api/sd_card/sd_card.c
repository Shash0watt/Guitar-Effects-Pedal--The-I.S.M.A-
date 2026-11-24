// microSD card (socket X401) on the SDMMC peripheral: 4-bit bus, 512-byte
// sectors. This file knows nothing about files or audio; FatFs sits on top of
// it through diskio.c.
//
// Everything here waits (polls) until the card is done, up to hundreds of
// milliseconds when the card is busy. Call it only from the main loop. The
// audio interrupt keeps running in the middle of a transfer: the SDMMC holds
// the card's clock whenever its buffer is full or empty, so no data is lost.
//
// Pins: board user manual, table 9. (The BSP's CYBSP_MMC_DAT0 / DAT3 names are
// swapped; the manual and the chip's pin map agree on the ones in board.h.)
// X401 has no card-detect switch, so a missing card shows up as a failed init.
#include "../board.h"
#include "cybsp.h"
#include "xmc_scu.h"
#include "xmc_sdmmc.h"

#define SDMMC_BASE_CLOCK_HZ   48000000U                  // 288 MHz PLL / 6
#define CLOCK_DIVIDER_INIT    XMC_SDMMC_CLK_DIV_128      // 375 kHz: cards must start under 400 kHz
// 24 MHz on 4 lines is up to 12 MB/s; 25 MHz is the limit without the special
// high-speed mode. If a transfer fails, the bus drops to 12 MHz and stays there.
#define CLOCK_DIVIDER_FAST    XMC_SDMMC_CLK_DIV_2
#define CLOCK_DIVIDER_SAFE    XMC_SDMMC_CLK_DIV_4

#define COMMAND_TIMEOUT_MS    100U
#define CARD_DETECT_TIMEOUT_MS 1000U  // the controller debounces its card-detect input
#define DATA_TIMEOUT_MS       1000U   // the SD spec allows 500 ms of write busy
#define POWER_UP_TIMEOUT_MS   1000U   // the SD spec's limit for ACMD41
#define MAX_SECTORS_PER_TRANSFER 65535U

#define SECTOR_WORDS          (SD_CARD_SECTOR_BYTES / 4U)

// Normal (low half) and error (high half) status bits this driver looks at.
#define NORMAL_EVENTS  ((uint32_t)XMC_SDMMC_CMD_COMPLETE | (uint32_t)XMC_SDMMC_TX_COMPLETE | \
                        (uint32_t)XMC_SDMMC_BUFFER_WRITE_READY | (uint32_t)XMC_SDMMC_BUFFER_READ_READY)
#define ERROR_EVENTS   0x01FF0000UL
#define ALL_EVENTS     (NORMAL_EVENTS | ERROR_EVENTS)

// Card status (R1 response): every bit that means "that command failed".
#define R1_ERROR_BITS        0xFDF98008UL
#define R1_WRITE_PROTECTED   ((1UL << 26) | (1UL << 15))
#define R1_READY_FOR_DATA    (1UL << 8)
#define R1_STATE(r1)         (((r1) >> 9) & 0xFU)
#define R1_STATE_TRANSFER    4U

// CSD bits 13 and 12 (permanent and temporary write protect), shifted down by
// 8 like the rest of the CSD (see sectors_from_csd).
#define CSD_WRITE_PROTECT    (3UL << 4)

// What to write to make the controller see a card. XMCLib has the two names
// swapped for the XMC4700: the bit stands for the card-detect pin, which is low
// when a card is in. (Checked on the board: with _INSERTED, the CARD_INSERTED
// status reads 0, and the controller keeps the bus power and clock off.)
#define CARD_DETECT_CARD_IN  XMC_SDMMC_CD_STATUS_NO_CARD
#define CARD_IN_AND_STABLE   (SDMMC_PRESENT_STATE_CARD_INSERTED_Msk | SDMMC_PRESENT_STATE_CARD_STATE_STABLE_Msk)

#define OCR_READY            (1UL << 31)
#define OCR_HIGH_CAPACITY    (1UL << 30)
#define OCR_VOLTAGE_WINDOW   0x00FF8000UL   // 2.7..3.6 V

// TRANSFER_MODE bits
#define TRANSFER_READ        SDMMC_TRANSFER_MODE_TX_DIR_SELECT_Msk
#define TRANSFER_MULTI       (SDMMC_TRANSFER_MODE_MULTI_BLOCK_SELECT_Msk | \
                              SDMMC_TRANSFER_MODE_BLOCK_COUNT_EN_Msk |     \
                              (1UL << SDMMC_TRANSFER_MODE_ACMD_EN_Pos))   // auto CMD12 at the end

// The last step to start. If it isn't INIT_DONE, that step failed.
typedef enum { INIT_CONTROLLER = 1, INIT_POWER_UP, INIT_IDENTIFY, INIT_FAST_BUS, INIT_TEST_READ, INIT_DONE } init_step_t;
typedef enum { RESPONSE_NONE, RESPONSE_R1, RESPONSE_R1B, RESPONSE_R2, RESPONSE_R3 } response_t;

static bool card_is_ready;
static bool card_is_write_protected; // the card itself says so, or has refused a write
static bool card_is_high_capacity;   // SDHC/SDXC: addresses count sectors, not bytes
static uint32_t card_address;        // the RCA, already in bits 31..16
static uint32_t card_sectors;

// Watch these in the debugger: the slowest single call since start-up. They
// must stay well below the looper's buffer time (RECORD_SLOTS and PLAY_SLOTS in looper.c).
volatile uint32_t dbg_sd_worst_read_us;
volatile uint32_t dbg_sd_worst_write_us;
volatile uint32_t dbg_sd_read_us, dbg_sd_read_sectors;      // totals: 512000 * sectors / us = KB/s
volatile uint32_t dbg_sd_write_us, dbg_sd_write_sectors;
volatile uint32_t dbg_sd_bus_hz;
volatile uint32_t dbg_sd_last_error;     // event bits of the last failed command or transfer
volatile uint32_t dbg_sd_init_step;      // where the last init_sd_card() got to: see init_step_t
volatile uint32_t dbg_sd_write_status;   // R1 error bits of the last refused write; bit 26 = write protected


// --- time ---------------------------------------------------------------------
// The CPU's cycle counter. It wraps every 29 s; nothing here waits that long.

static void start_cycle_counter(void)
{
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}

static bool has_elapsed(uint32_t start, uint32_t milliseconds)
{
    return (DWT->CYCCNT - start) >= milliseconds * (SystemCoreClock / 1000U);
}

static void wait_ms(uint32_t milliseconds)
{
    uint32_t start = DWT->CYCCNT;
    while (!has_elapsed(start, milliseconds)) { }
}

static void note_time(uint32_t start, uint32_t sectors,
                      volatile uint32_t *worst_us, volatile uint32_t *total_us, volatile uint32_t *total_sectors)
{
    uint32_t us = (DWT->CYCCNT - start) / (SystemCoreClock / 1000000U);
    if (us > *worst_us) { *worst_us = us; }
    *total_us += us;
    *total_sectors += sectors;
}


// --- controller -----------------------------------------------------------------

static void init_pins(void)
{
    // The SDMMC drives these pins itself (hardware control) and decides their
    // direction; the mode set here only adds the pull-ups the SD bus needs.
    const XMC_GPIO_CONFIG_t config = { .mode = XMC_GPIO_MODE_INPUT_PULL_UP,
                                       .output_level = XMC_GPIO_OUTPUT_LEVEL_HIGH,
                                       .output_strength = XMC_GPIO_OUTPUT_STRENGTH_STRONG_MEDIUM_EDGE };
    static const pin_t pins[] = { { SD_CLK_PIN },  { SD_CMD_PIN },  { SD_DAT0_PIN },
                                  { SD_DAT1_PIN }, { SD_DAT2_PIN }, { SD_DAT3_PIN } };

    for (uint32_t index = 0; index < sizeof pins / sizeof pins[0]; index++)
    {
        XMC_GPIO_Init(pins[index].port, pins[index].number, &config);
        XMC_GPIO_SetHardwareControl(pins[index].port, pins[index].number,
                                    XMC_GPIO_HWCTRL_PERIPHERAL1);
    }
}

// USB and SDMMC share one clock divider; the pedal doesn't use USB.
static void init_module_clock(void)
{
    XMC_SCU_CLOCK_SetUsbClockSource(XMC_SCU_CLOCK_USBCLKSRC_SYSPLL);
    XMC_SCU_CLOCK_SetUsbClockDivider(XMC_SCU_CLOCK_GetSystemPllClockFrequency() / SDMMC_BASE_CLOCK_HZ);
    XMC_SCU_CLOCK_EnableClock(XMC_SCU_CLOCK_MMC);
    XMC_SDMMC_Enable(XMC_SDMMC);
}

static bool reset_lines(uint32_t which)
{
    uint32_t start = DWT->CYCCNT;
    XMC_SDMMC_SetSWReset(XMC_SDMMC, which);
    while (XMC_SDMMC_GetSWResetStatus(XMC_SDMMC) & which)
    {
        if (has_elapsed(start, COMMAND_TIMEOUT_MS)) { return false; }
    }
    return true;
}

static bool set_bus_clock(XMC_SDMMC_SDCLK_FREQ_SEL_t divider)
{
    uint32_t start = DWT->CYCCNT;
    XMC_SDMMC->CLOCK_CTRL = 0;     // the divider may only change while the clock is off
    XMC_SDMMC->CLOCK_CTRL = (uint16_t)(((uint32_t)divider << SDMMC_CLOCK_CTRL_SDCLK_FREQ_SEL_Pos) |
                                       SDMMC_CLOCK_CTRL_INTERNAL_CLOCK_EN_Msk);
    while (!XMC_SDMMC_GetClockStability(XMC_SDMMC))
    {
        if (has_elapsed(start, COMMAND_TIMEOUT_MS)) { return false; }
    }
    XMC_SDMMC_SDClockEnable(XMC_SDMMC);
    dbg_sd_bus_hz = SDMMC_BASE_CLOCK_HZ / (2U * (uint32_t)divider);      // the field holds divider / 2
    return true;
}

// The bus power and clock only stay on while the controller sees a card.
static bool wait_for_card_detect(void)
{
    uint32_t start = DWT->CYCCNT;
    while ((XMC_SDMMC->PRESENT_STATE & CARD_IN_AND_STABLE) != CARD_IN_AND_STABLE)
    {
        if (has_elapsed(start, CARD_DETECT_TIMEOUT_MS)) { return false; }
    }
    return true;
}

static bool init_controller(void)
{
    init_module_clock();
    if (!reset_lines(XMC_SDMMC_SW_RESET_ALL)) { return false; }

    // No card-detect or write-protect switch is wired: report "card in, writable".
    XMC_SDMMC_SetCardDetectionStatus(XMC_SDMMC, CARD_DETECT_CARD_IN);
    XMC_SDMMC_SetCardDetectionSource(XMC_SDMMC, XMC_SDMMC_CD_SOURCE_SW);
    XMC_SDMMC_SetWriteProtectionStatus(XMC_SDMMC, XMC_SDMMC_WP_STATUS_NO_WRITE_PROTECTION);
    XMC_SDMMC_SetWriteProtectionSource(XMC_SDMMC, XMC_SDMMC_WP_SOURCE_SW);
    if (!wait_for_card_detect()) { return false; }

    XMC_SDMMC_SetBusVoltage(XMC_SDMMC, XMC_SDMMC_BUS_VOLTAGE_3_3_VOLTS);
    XMC_SDMMC_BusPowerOn(XMC_SDMMC);
    XMC_SDMMC->HOST_CTRL = 0;                                             // 1 data line for now
    XMC_SDMMC->TIMEOUT_CTRL = (uint8_t)XMC_SDMMC_DAT_TIMEOUT_COUNTER_2_POW_27;
    XMC_SDMMC_EnableEventStatus(XMC_SDMMC, ALL_EVENTS);                   // status bits, no interrupt
    if (!set_bus_clock(CLOCK_DIVIDER_INIT)) { return false; }
    wait_ms(10);                                                          // the card wants 74 clocks first
    return true;
}


// --- commands ---------------------------------------------------------------------

static uint32_t read_events(void)
{
    return (uint32_t)XMC_SDMMC->INT_STATUS_NORM | ((uint32_t)XMC_SDMMC->INT_STATUS_ERR << 16);
}

static void clear_events(uint32_t events)
{
    XMC_SDMMC->INT_STATUS_NORM = (uint16_t)events;
    XMC_SDMMC->INT_STATUS_ERR  = (uint16_t)(events >> 16);
}

// Waits for one event. False on a timeout or any error event.
static bool wait_for_event(uint32_t event, uint32_t timeout_ms)
{
    uint32_t start = DWT->CYCCNT;
    for (;;)
    {
        uint32_t events = read_events();
        if (events & ERROR_EVENTS) { dbg_sd_last_error = events; return false; }
        if (events & event)        { clear_events(event);        return true;  }
        if (has_elapsed(start, timeout_ms)) { dbg_sd_last_error = events; return false; }
    }
}

static bool wait_while_busy(uint32_t inhibit_bits, uint32_t timeout_ms)
{
    uint32_t start = DWT->CYCCNT;
    while (XMC_SDMMC->PRESENT_STATE & inhibit_bits)
    {
        if (has_elapsed(start, timeout_ms)) { return false; }
    }
    return true;
}

static uint16_t command_bits(uint32_t index, response_t response, bool has_data)
{
    const uint32_t checks = SDMMC_COMMAND_CMD_CRC_CHECK_EN_Msk | SDMMC_COMMAND_CMD_IND_CHECK_EN_Msk;
    uint32_t bits = index << SDMMC_COMMAND_CMD_IND_Pos;

    switch (response)
    {
    case RESPONSE_R1:  bits |= (uint32_t)XMC_SDMMC_COMMAND_RESPONSE_SHORT | checks;      break;
    case RESPONSE_R1B: bits |= (uint32_t)XMC_SDMMC_COMMAND_RESPONSE_SHORT_BUSY | checks; break;
    case RESPONSE_R2:  bits |= (uint32_t)XMC_SDMMC_COMMAND_RESPONSE_LONG |
                               SDMMC_COMMAND_CMD_CRC_CHECK_EN_Msk;                       break;
    case RESPONSE_R3:  bits |= (uint32_t)XMC_SDMMC_COMMAND_RESPONSE_SHORT;               break;  // has no CRC or index
    default:           break;
    }
    if (has_data) { bits |= SDMMC_COMMAND_DATA_PRESENT_SELECT_Msk; }
    return (uint16_t)bits;
}

// Sends one command and waits for its response (left in RESPONSE[]).
static bool send(uint32_t index, uint32_t argument, response_t response, bool has_data)
{
    uint32_t inhibit = SDMMC_PRESENT_STATE_COMMAND_INHIBIT_CMD_Msk;
    if (has_data || response == RESPONSE_R1B) { inhibit |= SDMMC_PRESENT_STATE_COMMAND_INHIBIT_DAT_Msk; }
    if (!wait_while_busy(inhibit, DATA_TIMEOUT_MS)) { return false; }

    clear_events(ALL_EVENTS);
    XMC_SDMMC->ARGUMENT1 = argument;
    if (!has_data) { XMC_SDMMC->TRANSFER_MODE = 0; }
    XMC_SDMMC->COMMAND = command_bits(index, response, has_data);   // this write starts it

    if (!wait_for_event(XMC_SDMMC_CMD_COMPLETE, COMMAND_TIMEOUT_MS))
    {
        reset_lines(XMC_SDMMC_SW_RST_CMD_LINE);
        clear_events(ALL_EVENTS);
        return false;
    }
    if (response == RESPONSE_R1B && !wait_for_event(XMC_SDMMC_TX_COMPLETE, DATA_TIMEOUT_MS))
    {
        reset_lines(XMC_SDMMC_SW_RST_CMD_LINE | XMC_SDMMC_SW_RST_DAT_LINE);
        clear_events(ALL_EVENTS);
        return false;
    }
    return true;
}

// A command whose R1 response reports whether the card accepted it.
static bool send_checked(uint32_t index, uint32_t argument, response_t response, bool has_data)
{
    if (!send(index, argument, response, has_data)) { return false; }
    return (XMC_SDMMC->RESPONSE[0] & R1_ERROR_BITS) == 0;
}

// "Application" commands are announced by a CMD55.
static bool send_app(uint32_t index, uint32_t argument, response_t response)
{
    return send(55, card_address, RESPONSE_R1, false) && send(index, argument, response, false);
}

// Waits until the card has finished programming and is ready for the next
// transfer. Collects the errors the card reports meanwhile: it reports each one
// only once, and a write it refused shows up nowhere else.
static bool wait_until_card_is_ready(uint32_t *errors)
{
    uint32_t start = DWT->CYCCNT;
    do
    {
        if (!send(13, card_address, RESPONSE_R1, false)) { return false; }
        uint32_t status = XMC_SDMMC->RESPONSE[0];
        *errors |= status & R1_ERROR_BITS;
        if ((status & R1_READY_FOR_DATA) && R1_STATE(status) == R1_STATE_TRANSFER) { return true; }
    } while (!has_elapsed(start, DATA_TIMEOUT_MS));
    return false;
}


// --- card start-up (SD Physical Layer Simplified Spec, chapter 4) ---------------------

static bool power_up_card(void)
{
    send(0, 0, RESPONSE_NONE, false);                       // CMD0: reset
    wait_ms(2);

    // CMD8: cards older than SD 2.0 don't answer it, and can't be high capacity.
    bool is_version_2 = send(8, 0x1AA, RESPONSE_R1, false) &&
                        (XMC_SDMMC->RESPONSE[0] & 0xFFFU) == 0x1AAU;
    uint32_t argument = OCR_VOLTAGE_WINDOW | (is_version_2 ? OCR_HIGH_CAPACITY : 0U);

    uint32_t start = DWT->CYCCNT;
    do
    {
        if (!send_app(41, argument, RESPONSE_R3)) { return false; }   // nothing in the socket
        uint32_t ocr = XMC_SDMMC->RESPONSE[0];
        if (ocr & OCR_READY)
        {
            card_is_high_capacity = (ocr & OCR_HIGH_CAPACITY) != 0;
            return true;
        }
        wait_ms(5);
    } while (!has_elapsed(start, POWER_UP_TIMEOUT_MS));
    return false;
}

// The controller drops the CSD's last 8 bits (its CRC), so CSD bit n is bit n - 8 here.
static uint32_t sectors_from_csd(void)
{
    uint32_t r1 = XMC_SDMMC->RESPONSE[1], r2 = XMC_SDMMC->RESPONSE[2], r3 = XMC_SDMMC->RESPONSE[3];
    if (((r3 >> 22) & 0x3U) == 1U)                          // version 2: SDHC/SDXC
    {
        return (((r1 >> 8) & 0x3FFFFFU) + 1U) * 1024U;
    }
    uint32_t size = ((r2 & 0x3U) << 10) | (r1 >> 22);       // version 1
    uint32_t multiplier_exponent = ((r1 >> 7) & 0x7U) + 2U;
    uint32_t block_exponent = (r2 >> 8) & 0xFU;             // log2 of 512, 1024 or 2048
    return (size + 1U) << (multiplier_exponent + block_exponent - 9U);
}

static bool identify_card(void)
{
    if (!send(2, 0, RESPONSE_R2, false)) { return false; }                        // CID (unused)
    if (!send(3, 0, RESPONSE_R1, false)) { return false; }                        // get its address
    card_address = XMC_SDMMC->RESPONSE[0] & 0xFFFF0000UL;

    if (!send(9, card_address, RESPONSE_R2, false)) { return false; }             // CSD
    card_sectors = sectors_from_csd();
    card_is_write_protected = (XMC_SDMMC->RESPONSE[0] & CSD_WRITE_PROTECT) != 0;

    if (!send_checked(7, card_address, RESPONSE_R1B, false)) { return false; }    // select it
    return send_checked(16, SD_CARD_SECTOR_BYTES, RESPONSE_R1, false);            // 512-byte blocks
}

static bool use_fast_bus(void)
{
    if (!send_app(6, 2, RESPONSE_R1)) { return false; }                           // card: 4 lines
    XMC_SDMMC->HOST_CTRL |= (uint8_t)SDMMC_HOST_CTRL_DATA_TX_WIDTH_Msk;           // us: 4 lines
    return set_bus_clock(CLOCK_DIVIDER_FAST);
}


// --- data -----------------------------------------------------------------------------

static void read_sector_buffer(uint8_t *data)
{
    for (uint32_t word = 0; word < SECTOR_WORDS; word++, data += 4)
    {
        __UNALIGNED_UINT32_WRITE(data, XMC_SDMMC->DATA_BUFFER);   // FatFs buffers may be unaligned
    }
}

static void write_sector_buffer(const uint8_t *data)
{
    for (uint32_t word = 0; word < SECTOR_WORDS; word++, data += 4)
    {
        XMC_SDMMC->DATA_BUFFER = __UNALIGNED_UINT32_READ(data);
    }
}

// Puts the controller and the card back in order after a failed transfer.
static void recover(void)
{
    reset_lines(XMC_SDMMC_SW_RST_CMD_LINE | XMC_SDMMC_SW_RST_DAT_LINE);
    clear_events(ALL_EVENTS);
    send(12, 0, RESPONSE_R1, false);      // CMD12: stop whatever the card is still doing
    uint32_t ignored = 0;
    wait_until_card_is_ready(&ignored);
}

// True when the card really stored the write that just ended. With auto CMD12
// the card may already have reported its error in that command's response.
static bool write_was_accepted(bool is_multi)
{
    uint32_t errors = is_multi ? (XMC_SDMMC->RESPONSE[3] & R1_ERROR_BITS) : 0U;
    if (!wait_until_card_is_ready(&errors)) { return false; }
    if (errors == 0) { return true; }

    dbg_sd_write_status = errors;
    if (errors & R1_WRITE_PROTECTED) { card_is_write_protected = true; }
    return false;
}

// Moves `count` sectors one way: into read_to, or out of write_from when read_to is NULL.
static bool transfer(uint32_t sector, uint8_t *read_to, const uint8_t *write_from, uint32_t count)
{
    bool is_read  = (read_to != NULL);
    bool is_multi = (count > 1U);
    uint32_t ready_event = is_read ? XMC_SDMMC_BUFFER_READ_READY : XMC_SDMMC_BUFFER_WRITE_READY;
    uint32_t command = (is_read ? 17U : 24U) + (is_multi ? 1U : 0U);   // 17/18 read, 24/25 write
    uint32_t address = card_is_high_capacity ? sector : sector * SD_CARD_SECTOR_BYTES;

    // ACMD23: says how much is coming, so the card can erase it all at once
    // beforehand. Only a hint; a card may ignore it.
    if (!is_read && is_multi) { send_app(23, count, RESPONSE_R1); }

    XMC_SDMMC->BLOCK_SIZE = SD_CARD_SECTOR_BYTES;
    XMC_SDMMC->BLOCK_COUNT = (uint16_t)count;
    XMC_SDMMC->TRANSFER_MODE = (uint16_t)((is_read ? TRANSFER_READ : 0U) |
                                          (is_multi ? TRANSFER_MULTI : 0U));
    if (!send_checked(command, address, RESPONSE_R1, true))
    {
        if (!is_read && (XMC_SDMMC->RESPONSE[0] & R1_WRITE_PROTECTED)) { card_is_write_protected = true; }
        recover();
        return false;
    }

    for (uint32_t done = 0; done < count; done++)
    {
        if (!wait_for_event(ready_event, DATA_TIMEOUT_MS)) { recover(); return false; }
        if (is_read) { read_sector_buffer(read_to + done * SD_CARD_SECTOR_BYTES); }
        else         { write_sector_buffer(write_from + done * SD_CARD_SECTOR_BYTES); }
    }
    if (!wait_for_event(XMC_SDMMC_TX_COMPLETE, DATA_TIMEOUT_MS)) { recover(); return false; }
    return is_read || write_was_accepted(is_multi);
}

// One retry, on a slower bus: a single error shouldn't end a recording.
static bool transfer_with_retry(uint32_t sector, uint8_t *read_to, const uint8_t *write_from, uint32_t count)
{
    if (!card_is_ready || count == 0U || count > MAX_SECTORS_PER_TRANSFER) { return false; }
    if (sector >= card_sectors || count > card_sectors - sector)           { return false; }

    if (transfer(sector, read_to, write_from, count)) { return true; }
    set_bus_clock(CLOCK_DIVIDER_SAFE);
    if (transfer(sector, read_to, write_from, count)) { return true; }
    card_is_ready = false;                  // pulled out or broken; init_sd_card() to try again
    return false;
}

// Checks that the fast bus clock works with this card.
static bool test_read(void)
{
    static uint8_t scratch[SD_CARD_SECTOR_BYTES];
    for (uint32_t repeat = 0; repeat < 8U; repeat++)
    {
        if (!transfer(0, scratch, NULL, 1)) { return false; }
    }
    return true;
}


// --- public -----------------------------------------------------------------------------

bool init_sd_card(void)
{
    start_cycle_counter();
    card_is_ready = false;
    card_is_write_protected = false;
    card_address = 0;

    init_pins();
    dbg_sd_init_step = INIT_CONTROLLER;
    if (!init_controller()) { return false; }
    dbg_sd_init_step = INIT_POWER_UP;
    if (!power_up_card())   { return false; }
    dbg_sd_init_step = INIT_IDENTIFY;
    if (!identify_card())   { return false; }
    dbg_sd_init_step = INIT_FAST_BUS;
    if (!use_fast_bus())    { return false; }
    dbg_sd_init_step = INIT_TEST_READ;
    if (!test_read() && !(set_bus_clock(CLOCK_DIVIDER_SAFE) && test_read())) { return false; }

    dbg_sd_init_step = INIT_DONE;
    card_is_ready = true;
    return true;
}

bool sd_card_is_ready(void)         { return card_is_ready; }
bool sd_card_is_write_protected(void) { return card_is_write_protected; }
uint32_t sd_card_sector_count(void) { return card_is_ready ? card_sectors : 0U; }

bool sd_card_read(uint32_t sector, void *data, uint32_t count)
{
    uint32_t start = DWT->CYCCNT;
    bool ok = transfer_with_retry(sector, (uint8_t *)data, NULL, count);
    note_time(start, count, &dbg_sd_worst_read_us, &dbg_sd_read_us, &dbg_sd_read_sectors);
    return ok;
}

// Returns once the card has stored the data. False if the card refused it.
bool sd_card_write(uint32_t sector, const void *data, uint32_t count)
{
    uint32_t start = DWT->CYCCNT;
    bool ok = transfer_with_retry(sector, NULL, (const uint8_t *)data, count);
    note_time(start, count, &dbg_sd_worst_write_us, &dbg_sd_write_us, &dbg_sd_write_sectors);
    return ok;
}

// Waits until everything written so far is stored.
bool sd_card_sync(void)
{
    uint32_t errors = 0;
    return card_is_ready && wait_until_card_is_ready(&errors);
}
