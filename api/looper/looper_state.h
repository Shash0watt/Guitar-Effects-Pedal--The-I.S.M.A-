#ifndef LOOPER_STATE_H
#define LOOPER_STATE_H

// What the looper is doing. On its own so the screens can use it without the
// hardware in board.h.

#define LOOPER_MAX_SECONDS   32U
#define LOOPER_MIN_SECONDS   1U
#define LOOPER_SLOT_COUNT    4U

typedef enum {
    LOOPER_NO_CARD,       // no usable card. Record and play try it again
    LOOPER_EMPTY,         // card ready, nothing recorded
    LOOPER_STOPPED,       // has a loop
    LOOPER_RECORDING,
    LOOPER_LOADING,       // about to play: reading the start of the loop from the card
    LOOPER_PLAYING,
    LOOPER_OVERDUBBING,   // playing, and adding the live sound to the loop
    LOOPER_STOPPING,      // the last few ms: fading out and rewinding
} looper_state_t;

#endif /* LOOPER_STATE_H */
