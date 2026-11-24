# FatFs R0.16 (patch 1 + patch 2)

ChaN's FAT filesystem, from http://elm-chan.org/fsw/ff/. `ff.c` has both
published patches applied; `ff.h`, `diskio.h` and `ffunicode.c` are unmodified
(line endings changed to LF). License: see the top of `ff.c`.

Only `ffconf.h` is ours. Changed from the defaults:

| Setting | Value | Why |
|---|---|---|
| `FF_USE_EXPAND` | 1 | the loop file is allocated once, in one contiguous piece |
| `FF_USE_FASTSEEK` | 1 | seeking in the loop file never has to read the FAT |
| `FF_USE_LFN` | 1 | keeps names lowercase (`looper/loop.wav`) |
| `FF_CODE_PAGE` | 437 | needed by LFN; the smallest table |
| `FF_FS_NORTC` | 1 | no real-time clock; files get a fixed date |

The disk functions FatFs calls are in `api/sd_card/diskio.c`.
