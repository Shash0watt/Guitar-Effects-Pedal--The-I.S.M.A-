# Looper and SD card

_Last updated: 2026-11-23. If the code has changed since then, check this page
against it before trusting the details._

Records what comes out of the effect to a microSD card and plays it back in a
loop under the live sound.

## Using it

Format the card as FAT32 (32 GB or smaller) and put it in X401 before power-on.

| Control | Does |
|---|---|
| P0.14 button, no loop yet | Starts recording one; press again to end it. 1 s at least; it ends by itself at 32 s |
| P0.14 button, with a loop | Adds a layer; press again to end it. If the loop is stopped, this also starts it |
| P0.13 button | Plays or stops the loop. Pressed during a recording, it ends the recording and plays it without a gap |
| P0.13 button, held for 1 s | Erases the loop |

BUTTON1 and BUTTON2 on the kit belong to the screen (tap tempo, next pedal /
home), so the looper uses two footswitches on the header. Each must send 3.3 V
while pressed and GND otherwise.

The Looper screen (in the menu) shows the state, the time and the place in the
loop, and works the looper without footswitches:

| Knob | Does |
|---|---|
| Knob 1 press | The same as P0.14: record, then layers |
| Knob 2 press | The same as P0.13: play or stop; while recording, ends it and plays |
| Knob 3 press, twice within 3 s | Erases the loop |
| Knob 4 turn | Loop volume |
| Knob 4 press | Back to the menu

LED1 is solid while recording the loop or a layer, and flashes at the start of
every pass while playing. The debug UART prints every change.

A layer is added to the loop itself, on the card, and is heard from the next
pass on. It can go on for as many passes as you like. Layers can't be taken out
again, and the sum is limited to full scale: many loud layers will distort.

The recording is `looper/loop.wav` on the card: 24-bit mono at the pedal's
sample rate. It survives power-off, and any computer can play it. A `loop.wav`
the pedal didn't make is renamed to `old.wav`, replacing any earlier `old.wav`.

## How the audio moves

```mermaid
flowchart LR
    subgraph interrupt["Audio interrupt: every sample, never waits"]
        effect["Effect output"] --> mix["Mix"] --> dac["DAC"]
    end
    effect --> record["Record ring<br/>64 chunks, 0.70 s"]
    play["Play ring<br/>48 chunks, 0.52 s"] --> mix
    subgraph main_loop["Main loop: poll_looper(), may wait for the card"]
        record --> write["Write 16 chunks at once"]
        read["Read 8 chunks at once"] --> play
    end
    write --> card["looper/loop.wav"]
    card --> read

    classDef hardware fill:#F1EFE8,stroke:#5F5E5A,color:#444441
    classDef firmware fill:#EEEDFE,stroke:#534AB7,color:#3C3489
    class dac,card hardware
    class effect,mix,record,play,write,read firmware
```

A chunk is 512 samples: 1536 bytes, exactly 3 sectors, 11 ms. A card sometimes
goes quiet for 100 ms or more; the rings cover 0.4 to 0.5 s of that.
Chunks are written 16 at a time because the card's current pulses while it
stores data can be heard: `WRITE_BATCH` in `api/looper/looper.c`.
While the main loop waits, a low-priority interrupt (PendSV, every 1 ms) keeps
polling the knobs and buttons.

## Functions to call

All in `api/board.h`. Call them from the main loop. The "buttons" part of
`main_helpers.c` is the only place that connects them to buttons, so moving the
trigger to a footswitch changes only that part and the button table. Ending a
recording, with a footswitch or a knob, is handled in the 1 ms input interrupt, because the main loop may be
waiting for the card and the loop would come out too long.

| To | Call |
|---|---|
| Record until told to stop | `looper_toggle_record()`, or `looper_record()` and `looper_finish_recording()` |
| Record x seconds | `looper_record_seconds(x)` |
| End a recording and play it at once | `looper_finish_and_play()` |
| Play, stop, erase | `looper_play()`, `looper_stop()`, `looper_clear()` |
| Start or end a layer | `looper_toggle_overdub()` |
| Do all of recording with one button or footswitch | `looper_record_or_layer()` |

## If it doesn't work

| Symptom | Look at |
|---|---|
| "no SD card found" | Is the card seated? `dbg_sd_init_step` is the step that failed: 1 controller, 2 no answer from a card, 3 identifying it, 4 switching to 4 lines, 5 reading. Also `dbg_sd_last_error` |
| "the SD card is write protected" | The card itself refuses writes (worn out, or locked); use another one. A computer shows it as read-only too |
| "the SD card is not FAT32 or FAT16" | exFAT (most cards over 32 GB) isn't supported |
| "could not ..." | `dbg_loop_file_result` (a FatFs `FRESULT`), `dbg_sd_write_status`, `dbg_sd_last_error` |
| How fast the card is | `dbg_sd_bus_hz` (24 MHz, or 12 MHz after an error). KB/s = 512000 * `dbg_sd_read_sectors` / `dbg_sd_read_us`, and the same with `write` |
| "the SD card is too slow" | `dbg_sd_worst_write_us`: over 500000 means a stall longer than the record ring |
| Gaps in playback | `dbg_looper_underruns` counts missing samples, `dbg_sd_worst_read_us` the slowest read |
| Overdub missing in places | `dbg_looper_overruns` |

Pins, from the board manual's table 9: CLK P3.6, CMD P3.5, DAT0 P4.0, DAT1 P1.6,
DAT2 P1.7, DAT3 P4.1. The BSP's `CYBSP_MMC_DAT0` and `CYBSP_MMC_DAT3` names are
swapped; don't use them.
