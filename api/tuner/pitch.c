/*
 * Pitch detector for the tuner, using YIN (de Cheveigne & Kawahara, 2002).
 *
 * The idea: a note repeats itself every period. Slide a copy of the signal
 * along itself; at a lag of exactly one period the copy lines up and the
 * difference between the two nearly vanishes. YIN measures that difference at
 * every lag, normalises it so it reads ~1 for "no match" and ~0 for "perfect
 * match", and takes the FIRST lag whose dip goes below a threshold. Taking the
 * first dip (not the deepest) is what stops it reading an octave low, since a
 * note also lines up at 2, 3, 4 ... periods.
 *
 * Steps in pitch_measure():
 *   1. Copy the last ~39 ms of samples out of the ring buffer.
 *   2. Low-pass them (two 8-sample moving sums) to calm the upper harmonics,
 *      remove DC, and give up if the level is below the gate (silence, hum).
 *   3. Coarse search on every 4th sample (11.7 kHz): the YIN steps over lags
 *      60 Hz .. 1000 Hz. This finds which dip is the period, to about a sample.
 *   4. Fine search at the full 46.875 kHz rate, on just a few lags around the
 *      coarse answer, with a parabola through the three lowest points. Working
 *      at the full rate makes the parabola's error tiny (well under a cent).
 *   5. Octave check: if the dip at twice that period is far deeper, the note
 *      is really an octave lower (a low string with a weak fundamental).
 *
 * Doing step 3 at a quarter of the rate keeps the cost down: the coarse search
 * is about 197 lags x 256 samples instead of 790 x 1024.
 *
 * Everything is float, never double: the XMC4700's FPU only does single
 * precision.
 */

#include "pitch.h"
#include "../effects/fx_biquad.h"

#include <math.h>
#include <string.h>

// Optimise YIN even in Debug builds so pitch_measure() takes ~1-2 ms instead of ~10 ms.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize ("O2")
#endif

/* === Ring buffer (written by the audio interrupt) === */

/* Holds the newest 2048 samples (44 ms). A power of two, so the write index
 * wraps with a mask instead of a compare. The samples are 16-bit, so int16
 * halves the RAM. */
#define RING_LENGTH     2048U
#define RING_INDEX_MASK (RING_LENGTH - 1U)

/* === Analysis sizes === */

/* The low-pass is two moving sums of this many samples (a triangle 15 samples
 * wide). Its first null is at 46875 / 8 = 5.86 kHz, which is exactly the
 * Nyquist frequency of the coarse rate, so it also stops aliasing when the
 * coarse search keeps only every 4th sample. At 1 kHz it loses 0.8 dB. */
#define MOVING_SUM_LENGTH 8U
#define LOWPASS_GAIN      (float)(MOVING_SUM_LENGTH * MOVING_SUM_LENGTH)
#define SAMPLES_LOST_TO_LOWPASS (2U * (MOVING_SUM_LENGTH - 1U))

/* Coarse search: every 4th sample, so 11718.75 Hz. */
#define DECIMATION       4U
/* Lags to search, in coarse samples: 11 (1065 Hz) .. 197 (59.5 Hz). The top
 * gets 2 extra lags so a dip right at 60 Hz still has a neighbour on each side. */
#define COARSE_MIN_LAG   (PITCH_SAMPLE_RATE_HZ / (DECIMATION * PITCH_MAX_HZ))
#define COARSE_MAX_LAG   (PITCH_SAMPLE_RATE_HZ / (DECIMATION * PITCH_MIN_HZ) + 2U)
/* Samples compared at each lag: 256 coarse samples = 21.8 ms, almost two
 * periods of the low E. Longer is steadier but costs more. */
#define COARSE_WINDOW    256U
#define COARSE_LENGTH    (COARSE_WINDOW + COARSE_MAX_LAG)

/* Fine search: the same 21.8 ms window at the full rate, on a few lags either
 * side of 4 x the coarse lag. The coarse answer is good to about half a coarse
 * sample (2 full-rate samples), so +-3 covers it. */
#define FINE_WINDOW      (COARSE_WINDOW * DECIMATION)
#define FINE_RADIUS      3U
#define FINE_MAX_LAG     (COARSE_MAX_LAG * DECIMATION + FINE_RADIUS + 1U)

/* Low-passed samples needed, and raw samples needed to make them. */
#define FILTERED_LENGTH  (FINE_WINDOW + FINE_MAX_LAG)
#define SNAPSHOT_LENGTH  (FILTERED_LENGTH + SAMPLES_LOST_TO_LOWPASS)

/* === Decision thresholds === */

/* YIN's absolute threshold: the first dip of the normalised difference below
 * this is the period. Clean notes dip to ~0.01, guitar-like notes to a few
 * hundredths, noise stays near 1. 0.15 is the usual choice: lower drops real
 * notes that are slightly out of shape (pluck, decay, pickup noise). */
#define YIN_THRESHOLD    0.15f

/* Octave check. The classic tuner mistake is a low string whose 2nd harmonic
 * is much stronger than its fundamental: the signal nearly repeats every HALF
 * period, so that dip can sneak under the threshold first and the tuner reads
 * an octave high. A true period also shows a dip at twice the lag, about as
 * deep (or shallower, as the note decays). So if the dip at twice the lag is
 * far deeper than the one we picked, the picked one was only half the period.
 * Dips already below OCTAVE_CHECK_MIN_DIP are clean enough to trust as they
 * are; this also keeps two tiny noise-level numbers from being compared. */
#define OCTAVE_CHECK_MIN_DIP 0.01f
#define OCTAVE_CHECK_RATIO   0.65f
#define MAX_ACCEPTED_DIP     0.20f

/* Harmonic-suppression low-pass applied inside pitch_measure() before YIN.
 * Keeps fundamentals up to 1 kHz intact while suppressing upper pick-attack
 * overtones that cause octave errors on low strings. */
#define TUNER_LPF_HZ         1400.0f
#define TUNER_LPF_Q          0.7071f

/* Level gate: RMS of the low-passed input, as a fraction of full scale.
 * Because pedal.c feeds the tuner with a +12 dB (4x) boost, 0.004 corresponds
 * to about -60 dBFS at the ADC: sensitive to quiet decay and high strings
 * while still gating out silence once 60/120 Hz hum is notched out. */
#define MIN_RMS_LEVEL    0.004f
#define FULL_SCALE       32768.0f

_Static_assert((RING_LENGTH & RING_INDEX_MASK) == 0U, "ring length must be a power of two");
/* The interrupt keeps writing while we copy. It overwrites the oldest slots
 * first, so the copy is safe as long as it takes less time than the spare
 * slots last: 2048 - 1830 = 218 samples = 4.6 ms, against a copy of ~20 us. */
_Static_assert(SNAPSHOT_LENGTH + 128U <= RING_LENGTH, "ring buffer too short for the snapshot");
_Static_assert((COARSE_LENGTH - 1U) * DECIMATION < FILTERED_LENGTH, "coarse search runs off the end");
_Static_assert(COARSE_WINDOW % 4U == 0U, "difference_at_lag() works in groups of 4");

/* Written only by the interrupt. */
static int16_t ring_buffer[RING_LENGTH];
static volatile uint32_t ring_write_index;   /* where the next sample goes */

/* Work buffers for pitch_measure(), static so they live outside the stack. */
static float analysis_samples[SNAPSHOT_LENGTH];        /* raw, then low-passed */
static float coarse_samples[COARSE_LENGTH];            /* every 4th low-passed sample */
static float normalized_difference[COARSE_MAX_LAG + 1U];
static fx_biquad_coefficients_t tuner_lpf;
static bool tuner_lpf_ready;
static fx_biquad_coefficients_t fast_coarse_lpf;
static bool fast_coarse_lpf_ready;

void pitch_capture_sample(int32_t sample)
{
    if (sample > 32767)  { sample = 32767; }
    if (sample < -32768) { sample = -32768; }
    uint32_t index = ring_write_index;
    ring_buffer[index] = (int16_t)sample;
    /* pitch_measure() only ever runs between two of these interrupts, so it
     * always sees the sample and the index updated together. */
    ring_write_index = (index + 1U) & RING_INDEX_MASK;
}

/* Copies the newest SNAPSHOT_LENGTH samples, oldest first, as floats. */
static void copy_latest_samples(float *destination)
{
    uint32_t read_index = (ring_write_index - SNAPSHOT_LENGTH) & RING_INDEX_MASK;
    for (uint32_t sample_index = 0; sample_index < SNAPSHOT_LENGTH; sample_index++)
    {
        destination[sample_index] = (float)ring_buffer[read_index];
        read_index = (read_index + 1U) & RING_INDEX_MASK;
    }
}

/* Replaces each value with the sum of it and the next 7, in place. The result
 * is MOVING_SUM_LENGTH - 1 values shorter. A running sum: add the value
 * entering the window, subtract the one leaving. The values are whole numbers
 * below 2^24, so the float sums are exact and no rounding builds up. */
static void moving_sum_in_place(float *values, uint32_t output_length)
{
    float window_sum = 0.0f;
    for (uint32_t sample_index = 0; sample_index < MOVING_SUM_LENGTH; sample_index++)
    {
        window_sum += values[sample_index];
    }
    for (uint32_t sample_index = 0; sample_index < output_length; sample_index++)
    {
        float leaving = values[sample_index];
        values[sample_index] = window_sum;
        if (sample_index + 1U < output_length)   /* the last step has nothing left to add */
        {
            window_sum += values[sample_index + MOVING_SUM_LENGTH] - leaving;
        }
    }
}

/* Two moving sums in a row: a gentle triangle-shaped low-pass. */
static void lowpass_in_place(float *values)
{
    moving_sum_in_place(values, SNAPSHOT_LENGTH - (MOVING_SUM_LENGTH - 1U));
    moving_sum_in_place(values, FILTERED_LENGTH);
}

/* Scales the samples to +-1, subtracts their average (DC offset from the
 * converter would otherwise look like a huge difference at every lag), runs
 * a 1.4 kHz 2-pole Butterworth low-pass to suppress upper harmonics and hiss,
 * and returns the band-limited RMS level as a fraction of full scale. */
static float condition_and_measure_level(float *values, uint32_t length)
{
    if (!tuner_lpf_ready)
    {
        fx_biquad_low_pass(&tuner_lpf, (float)PITCH_SAMPLE_RATE_HZ, TUNER_LPF_HZ, TUNER_LPF_Q);
        tuner_lpf_ready = true;
    }

    const float scale = 1.0f / (LOWPASS_GAIN * FULL_SCALE);
    float sum = 0.0f;
    for (uint32_t sample_index = 0; sample_index < length; sample_index++)
    {
        values[sample_index] *= scale;
        sum += values[sample_index];
    }
    float mean = sum / (float)length;

    fx_biquad_state_t lpf_state;
    memset(&lpf_state, 0, sizeof(lpf_state));
    float sum_of_squares = 0.0f;
    for (uint32_t sample_index = 0; sample_index < length; sample_index++)
    {
        float y = fx_biquad_process(&tuner_lpf, &lpf_state, values[sample_index] - mean);
        values[sample_index] = y;
        sum_of_squares += y * y;
    }
    return sqrtf(sum_of_squares / (float)length);
}

static void keep_every_fourth_sample(const float *filtered, float *coarse)
{
    for (uint32_t sample_index = 0; sample_index < COARSE_LENGTH; sample_index++)
    {
        coarse[sample_index] = filtered[sample_index * DECIMATION];
    }
}

/* YIN's difference function at one lag: the sum over the window of
 * (sample - sample one lag later)^2. Near 0 when the lag is a period. This is
 * the inner loop that sets the cost, so it keeps four separate sums: each
 * multiply-add then doesn't have to wait for the previous one to finish. */
static float difference_at_lag(const float *samples, uint32_t window, uint32_t lag)
{
    const float *later = samples + lag;
    float sum_0 = 0.0f, sum_1 = 0.0f, sum_2 = 0.0f, sum_3 = 0.0f;
    for (uint32_t sample_index = 0; sample_index < window; sample_index += 4U)
    {
        float delta_0 = samples[sample_index]      - later[sample_index];
        float delta_1 = samples[sample_index + 1U] - later[sample_index + 1U];
        float delta_2 = samples[sample_index + 2U] - later[sample_index + 2U];
        float delta_3 = samples[sample_index + 3U] - later[sample_index + 3U];
        sum_0 += delta_0 * delta_0;
        sum_1 += delta_1 * delta_1;
        sum_2 += delta_2 * delta_2;
        sum_3 += delta_3 * delta_3;
    }
    return (sum_0 + sum_1) + (sum_2 + sum_3);
}

/* YIN's "cumulative mean normalised difference": each lag's difference divided
 * by the average difference over all shorter lags. It reads 1 at lag 0 and
 * stays near 1 for noise, so one fixed threshold works at any level. It also
 * stays high at very short lags, where the raw difference is small just
 * because neighbouring samples are alike. */
static void compute_normalized_difference(const float *samples, float *normalized)
{
    float running_sum = 0.0f;
    normalized[0] = 1.0f;
    for (uint32_t lag = 1; lag <= COARSE_MAX_LAG; lag++)
    {
        float difference = difference_at_lag(samples, COARSE_WINDOW, lag);
        running_sum += difference;
        normalized[lag] = (running_sum > 0.0f)
                        ? difference * (float)lag / running_sum
                        : 1.0f;
    }
}

/* Walks downhill from lag to the bottom of the dip it is in. Returns 0 if
 * that runs off either end of the search range. Each step goes to a strictly
 * lower value, so it always stops. */
static uint32_t follow_dip_down(const float *normalized, uint32_t lag)
{
    for (;;)
    {
        if (lag < COARSE_MIN_LAG || lag >= COARSE_MAX_LAG)
        {
            return 0U;
        }
        if (normalized[lag - 1U] < normalized[lag])      lag--;
        else if (normalized[lag + 1U] < normalized[lag]) lag++;
        else return lag;
    }
}

/* YIN's absolute threshold step: the first lag whose dip goes below the
 * threshold, followed down to the bottom of that dip. Returns 0 when no dip
 * is deep enough (no clear pitch) or the dip runs off the end of the range. */
static uint32_t find_first_dip(const float *normalized)
{
    for (uint32_t lag = COARSE_MIN_LAG; lag < COARSE_MAX_LAG; lag++)
    {
        if (normalized[lag] < YIN_THRESHOLD)
        {
            return follow_dip_down(normalized, lag);
        }
    }
    return 0U;
}

/* Fits a parabola through three equally spaced points around a minimum and
 * returns how far the parabola's bottom is from the middle point, in samples
 * (-0.5 .. +0.5). This is what gives a fraction of a sample. */
static float parabola_minimum_offset(float before, float middle, float after)
{
    float curvature = before - 2.0f * middle + after;
    if (curvature <= 0.0f)
    {
        return 0.0f;   /* flat or not a minimum: stay on the middle point */
    }
    float offset = 0.5f * (before - after) / curvature;
    if (offset > 0.5f)  offset = 0.5f;
    if (offset < -0.5f) offset = -0.5f;
    return offset;
}

/* The height of that parabola's bottom: the depth of the dip between samples. */
static float parabola_minimum_value(float before, float middle, float after)
{
    float curvature = before - 2.0f * middle + after;
    if (curvature <= 0.0f)
    {
        return middle;
    }
    float slope = before - after;
    return middle - slope * slope / (8.0f * curvature);
}

/* A whole-sample dip position plus the parabola's fraction. */
static float interpolated_lag(const float *values, uint32_t lag)
{
    return (float)lag + parabola_minimum_offset(values[lag - 1U], values[lag], values[lag + 1U]);
}

static float energy_of(const float *samples, uint32_t length)
{
    float sum = 0.0f;
    for (uint32_t sample_index = 0; sample_index < length; sample_index++)
    {
        sum += samples[sample_index] * samples[sample_index];
    }
    return sum;
}

/* Searches full-rate lags within FINE_RADIUS of expected_period and returns
 * the period in full-rate samples, to a fraction of a sample. Also writes how
 * deep the dip is: its difference divided by the energy of the two stretches
 * compared, so ~0 is a perfect repeat and ~1 is no likeness at all.
 * Returns 0 if the lowest point is at the edge of the search (the coarse and
 * fine searches disagree, which means the note is changing). */
static float refine_period(const float *filtered, float expected_period, float *dip_depth)
{
    /* The search span plus one neighbour each side for the parabola. */
    enum { FINE_LAG_COUNT = 2 * FINE_RADIUS + 3 };
    float fine_difference[FINE_LAG_COUNT];
    uint32_t first_lag = (uint32_t)lroundf(expected_period) - FINE_RADIUS - 1U;

    uint32_t lowest = 0;
    for (uint32_t index = 0; index < FINE_LAG_COUNT; index++)
    {
        fine_difference[index] = difference_at_lag(filtered, FINE_WINDOW, first_lag + index);
        if (fine_difference[index] < fine_difference[lowest])
        {
            lowest = index;
        }
    }
    if (lowest == 0U || lowest == FINE_LAG_COUNT - 1U)
    {
        return 0.0f;
    }

    float before = fine_difference[lowest - 1U];
    float middle = fine_difference[lowest];
    float after  = fine_difference[lowest + 1U];
    uint32_t lowest_lag = first_lag + lowest;
    float energy = energy_of(filtered, FINE_WINDOW)
                 + energy_of(filtered + lowest_lag, FINE_WINDOW);
    *dip_depth = (energy > 0.0f) ? parabola_minimum_value(before, middle, after) / energy : 1.0f;
    return (float)lowest_lag + parabola_minimum_offset(before, middle, after);
}

/* The octave check described at OCTAVE_CHECK_MIN_DIP. Finds the dip at about
 * twice the coarse period (walking down to its bottom, since the half-period
 * dip can sit a few samples off), measures it at the full rate, and returns
 * that period instead if its dip is far deeper. The depths are compared at
 * the full rate because at the coarse rate a dip falling between two samples
 * looks shallower than it is. */
static float correct_octave_error(const float *filtered, const float *normalized,
                                  float coarse_period, float period, float dip_depth)
{
    if (dip_depth < OCTAVE_CHECK_MIN_DIP)
    {
        return period;   /* a clean dip: trust it */
    }
    uint32_t double_lag = follow_dip_down(normalized, (uint32_t)lroundf(2.0f * coarse_period));
    if (double_lag == 0U)
    {
        return period;   /* twice the period would be below 60 Hz */
    }
    float double_dip_depth;
    float double_period = refine_period(filtered,
                                        interpolated_lag(normalized, double_lag) * (float)DECIMATION,
                                        &double_dip_depth);
    if (double_period > 0.0f && double_dip_depth < OCTAVE_CHECK_RATIO * dip_depth)
    {
        return double_period;
    }
    return period;
}

bool pitch_measure(float *hz)
{
    copy_latest_samples(analysis_samples);
    lowpass_in_place(analysis_samples);
    float level = condition_and_measure_level(analysis_samples, FILTERED_LENGTH);
    if (level < MIN_RMS_LEVEL)
    {
        return false;   /* silence or noise floor */
    }

    keep_every_fourth_sample(analysis_samples, coarse_samples);
    compute_normalized_difference(coarse_samples, normalized_difference);
    uint32_t coarse_lag = find_first_dip(normalized_difference);
    if (coarse_lag == 0U)
    {
        return false;   /* noisy or no clear pitch */
    }
    float coarse_period = interpolated_lag(normalized_difference, coarse_lag);

    float dip_depth;
    float period = refine_period(analysis_samples, coarse_period * (float)DECIMATION, &dip_depth);
    if (period <= 0.0f || dip_depth > MAX_ACCEPTED_DIP)
    {
        return false;   /* unsteady or noisy transient */
    }
    period = correct_octave_error(analysis_samples, normalized_difference,
                                  coarse_period, period, dip_depth);
    *hz = (float)PITCH_SAMPLE_RATE_HZ / period;
    return true;
}

/* ============================================================================
 * Low-latency synth pitch detector (newest-aligned YIN + early exit)
 * ============================================================================
 * Standard pitch_measure() compares the OLDEST samples in its 39 ms buffer,
 * throwing away ~15-22 ms of the newest audio on mid/high notes.
 * pitch_measure_fast() anchors the comparison window to the NEWEST 10.9 ms
 * of audio, filters at the 11.7 kHz coarse rate (4x less work), exits early
 * once the first dip and its octave check are computed, and refines on a
 * 5.5 ms full-rate window. */

#define FAST_MIN_HZ             72U
#define FAST_COARSE_WINDOW      128U    /* 512 full-rate samples = 10.9 ms */
#define FAST_MIN_LAG            COARSE_MIN_LAG
#define FAST_MAX_LAG            (PITCH_SAMPLE_RATE_HZ / (DECIMATION * FAST_MIN_HZ) + 2U)
#define FAST_COARSE_LENGTH      (FAST_COARSE_WINDOW + FAST_MAX_LAG)
#define FAST_FINE_WINDOW        256U    /* 5.46 ms full-rate refinement */
#define FAST_FINE_RADIUS        2U
#define FAST_FILTERED_LENGTH    ((FAST_COARSE_LENGTH - 1U) * DECIMATION + FAST_FINE_RADIUS + 4U)
#define FAST_SNAPSHOT_LENGTH    (FAST_FILTERED_LENGTH + SAMPLES_LOST_TO_LOWPASS)
#define FAST_YIN_THRESHOLD      0.17f
#define FAST_MAX_ACCEPTED_DIP   0.22f

_Static_assert(FAST_SNAPSHOT_LENGTH <= SNAPSHOT_LENGTH, "fast snapshot fits in analysis_samples");
_Static_assert(FAST_COARSE_LENGTH <= COARSE_LENGTH, "fast coarse fits in coarse_samples");
_Static_assert(FAST_MAX_LAG <= COARSE_MAX_LAG, "fast lags fit in normalized_difference");

bool pitch_measure_fast(float *hz, float *dip_out)
{
    /* 1. Copy only the newest ~25 ms from the ring buffer. */
    uint32_t read_index = (ring_write_index - FAST_SNAPSHOT_LENGTH) & RING_INDEX_MASK;
    for (uint32_t i = 0; i < FAST_SNAPSHOT_LENGTH; i++) {
        analysis_samples[i] = (float)ring_buffer[read_index];
        read_index = (read_index + 1U) & RING_INDEX_MASK;
    }

    /* 2. Triangle anti-alias low-pass before 4x decimation. */
    moving_sum_in_place(analysis_samples, FAST_SNAPSHOT_LENGTH - (MOVING_SUM_LENGTH - 1U));
    moving_sum_in_place(analysis_samples, FAST_FILTERED_LENGTH);

    /* 3. Decimate to 11.7 kHz, scale, remove DC, and apply 1.4 kHz Butterworth LPF
     *    on only 293 coarse samples (6x faster than filtering at 46.875 kHz). */
    const float scale = 1.0f / (LOWPASS_GAIN * FULL_SCALE);
    const uint32_t dec_start = FAST_FILTERED_LENGTH - 1U - (FAST_COARSE_LENGTH - 1U) * DECIMATION;
    float sum = 0.0f;
    for (uint32_t i = 0; i < FAST_COARSE_LENGTH; i++) {
        float v = analysis_samples[dec_start + i * DECIMATION] * scale;
        coarse_samples[i] = v;
        sum += v;
    }
    const float mean = sum / (float)FAST_COARSE_LENGTH;

    if (!fast_coarse_lpf_ready) {
        fx_biquad_low_pass(&fast_coarse_lpf, (float)PITCH_SAMPLE_RATE_HZ / (float)DECIMATION,
                           TUNER_LPF_HZ, TUNER_LPF_Q);
        fast_coarse_lpf_ready = true;
    }
    fx_biquad_state_t lpf_state = { 0.0f, 0.0f };
    const uint32_t base = FAST_COARSE_LENGTH - FAST_COARSE_WINDOW;
    float newest_energy = 0.0f;
    for (uint32_t i = 0; i < FAST_COARSE_LENGTH; i++) {
        float y = fx_biquad_process(&fast_coarse_lpf, &lpf_state, coarse_samples[i] - mean);
        coarse_samples[i] = y;
        if (i >= base) { newest_energy += y * y; }
    }
    /* Gate on the NEWEST 10.9 ms only so fresh notes pass immediately. */
    if (sqrtf(newest_energy / (float)FAST_COARSE_WINDOW) < MIN_RMS_LEVEL) {
        return false;
    }

    /* 4. Newest-aligned YIN with early exit once the first dip + octave check finish. */
    float running_sum = 0.0f;
    normalized_difference[0] = 1.0f;
    uint32_t first_dip_lag = 0U;
    uint32_t stop_lag = FAST_MAX_LAG;

    for (uint32_t lag = 1U; lag <= stop_lag; lag++) {
        /* Compares coarse[base - lag .. base - lag + W - 1] vs coarse[base .. base + W - 1]. */
        float diff = difference_at_lag(&coarse_samples[base - lag], FAST_COARSE_WINDOW, lag);
        running_sum += diff;
        normalized_difference[lag] = (running_sum > 0.0f)
                                   ? diff * (float)lag / running_sum
                                   : 1.0f;

        if (first_dip_lag == 0U && lag > FAST_MIN_LAG
            && normalized_difference[lag - 1U] < FAST_YIN_THRESHOLD
            && normalized_difference[lag] >= normalized_difference[lag - 1U]) {
            first_dip_lag = lag - 1U;
            /* Only continue far enough to check 2x lag for an octave error. */
            uint32_t octave_end = 2U * first_dip_lag + 4U;
            if (octave_end < stop_lag) { stop_lag = octave_end; }
        }
    }

    if (first_dip_lag < FAST_MIN_LAG || first_dip_lag >= stop_lag) {
        return false;
    }

    /* Quick octave check at 2x lag (if inside range and significantly deeper). */
    uint32_t chosen_lag = first_dip_lag;
    float best_norm = normalized_difference[first_dip_lag];
    if (best_norm >= OCTAVE_CHECK_MIN_DIP) {
        uint32_t dbl = 2U * first_dip_lag;
        if (dbl > FAST_MIN_LAG && dbl < stop_lag) {
            /* Check small neighborhood around 2x lag. */
            uint32_t best_dbl = dbl;
            if (normalized_difference[dbl - 1U] < normalized_difference[best_dbl]) best_dbl = dbl - 1U;
            if (normalized_difference[dbl + 1U] < normalized_difference[best_dbl]) best_dbl = dbl + 1U;
            if (normalized_difference[best_dbl] < OCTAVE_CHECK_RATIO * best_norm) {
                chosen_lag = best_dbl;
                best_norm = normalized_difference[best_dbl];
            }
        }
    }

    if (best_norm > FAST_MAX_ACCEPTED_DIP) {
        return false;
    }

    /* 5. Fast full-rate parabolic refinement on the newest 5.5 ms. */
    float coarse_period = interpolated_lag(normalized_difference, chosen_lag);
    int32_t center_lag = (int32_t)lroundf(coarse_period * (float)DECIMATION);
    int32_t first_fine = center_lag - (int32_t)FAST_FINE_RADIUS - 1;
    enum { FAST_FINE_COUNT = 2 * FAST_FINE_RADIUS + 3 };

    if (first_fine < 1 || (uint32_t)(first_fine + FAST_FINE_COUNT) + FAST_FINE_WINDOW > FAST_FILTERED_LENGTH) {
        *hz = (float)PITCH_SAMPLE_RATE_HZ / (coarse_period * (float)DECIMATION);
        if (dip_out) *dip_out = best_norm;
        return true;
    }

    const uint32_t fine_base = FAST_FILTERED_LENGTH - FAST_FINE_WINDOW;
    float fine_diff[FAST_FINE_COUNT];
    uint32_t lowest = 0U;
    for (uint32_t i = 0; i < FAST_FINE_COUNT; i++) {
        uint32_t lag = (uint32_t)(first_fine + (int32_t)i);
        fine_diff[i] = difference_at_lag(&analysis_samples[fine_base - lag], FAST_FINE_WINDOW, lag);
        if (fine_diff[i] < fine_diff[lowest]) { lowest = i; }
    }

    float period;
    if (lowest == 0U || lowest == FAST_FINE_COUNT - 1U) {
        period = coarse_period * (float)DECIMATION;
    } else {
        period = (float)(first_fine + (int32_t)lowest)
               + parabola_minimum_offset(fine_diff[lowest - 1U], fine_diff[lowest], fine_diff[lowest + 1U]);
    }

    *hz = (float)PITCH_SAMPLE_RATE_HZ / period;
    if (dip_out) *dip_out = best_norm;
    return true;
}
