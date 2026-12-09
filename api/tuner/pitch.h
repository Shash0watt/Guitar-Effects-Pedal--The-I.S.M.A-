#ifndef PITCH_H
#define PITCH_H

/*
 * Pitch detector for the tuner (YIN method).
 *
 *   audio interrupt, every sample:  pitch_capture_sample(sample)
 *   main loop, every 50 ms:         if (pitch_measure(&hz)) show hz
 *
 * The interrupt side only stores the sample in a ring buffer (a handful of
 * cycles). All the work happens in pitch_measure(), on the last ~40 ms of
 * audio, and takes about 1-3 ms. See pitch.c for how it works.
 */

#include <stdbool.h>
#include <stdint.h>

/* The windows in pitch.c are sized for this rate. It must equal
 * AUDIO_SAMPLE_RATE_HZ in api/board.h (the I2S path). The on-chip path runs at
 * 96 kHz and would need the sizes in pitch.c reworked. */
#define PITCH_SAMPLE_RATE_HZ 46875U

/* The range it looks for. 60 Hz leaves room below the low E (82.4 Hz) for
 * drop tunings; 1000 Hz is above the 12th fret of the high E (659 Hz). */
#define PITCH_MIN_HZ 60U
#define PITCH_MAX_HZ 1000U

/* Call from the audio interrupt for every input sample (-32768 .. 32767).
 * Never loops, never waits. */
void pitch_capture_sample(int32_t sample);

/* Call from the main loop every 50 ms. Returns true and writes the frequency
 * in Hz when the input holds a clear, steady pitch; false when it is silent,
 * too quiet, noisy or ambiguous (*hz is left alone then). */
bool pitch_measure(float *hz);

/* Low-latency pitch detector for live synth effects (Chiptune, Arpeggiator).
 * Uses a newest-aligned half-length window (~14-23 ms instead of 39 ms) and
 * early-exit YIN (~3-5x faster CPU). Optionally writes YIN dip depth (0 =
 * pure steady tone, ~0.18 = borderline) to *dip_out. */
bool pitch_measure_fast(float *hz, float *dip_out);

#endif
