#pragma once
#include <stdbool.h>
#include <stdint.h>

// Match readsb's default 128 KiB input buffers, 2.4 MS/s tail, compact skip cap and tuner AGC code.
enum { GAIN_PAIRS = 8192, GAIN_TAIL = 326, GAIN_BUFFERS = 19, GAIN_BUFFER_PAIRS = 65536,
       GAIN_SAMPLES = GAIN_BUFFERS * GAIN_BUFFER_PAIRS, GAIN_AGC = 590, GAIN_START = 300,
       GAIN_MAX_SKIPS = 128 };

// Store one accepted Mode S frame skip position relative to the current transfer.
typedef struct {
    // Hold the preamble offset within [0, GAIN_PAIRS + GAIN_TAIL).
    int16_t pos;
    // Hold twice the frame bit count to skip after the preamble.
    uint8_t len;
} gain_skip_t;

// Count samples in qualifying windows, but count individual loud events.
typedef struct {
    // Count samples below each noise threshold.
    unsigned low, below_high;
    // Count windows above the strong-signal threshold.
    unsigned loud;
    // Report rail clipping and median magnitude without affecting control.
    unsigned clipped, median;
} gain_counts_t;

// Reassemble readsb's scan across smaller P4 transfers without storing a full buffer.
typedef struct {
    // Retain enough lookahead for statistics and keep the base 16-byte aligned for PIE loads.
    uint16_t mag[GAIN_PAIRS + GAIN_TAIL] __attribute__((aligned(16)));
    // Keep accepted Mode S preamble skips sorted by position instead of a sparse 8.5 KiB array.
    gain_skip_t skips[GAIN_MAX_SKIPS];
    // Count active skip entries in skips[].
    uint16_t skip_count;
    // Track scan and statistics cursors relative to the next transfer.
    int scan, next;
    // Track progress through the current observation and its median histogram.
    unsigned pairs, windows;
    // Accumulate the current interval.
    gain_counts_t counts;
    // Group 56-pair means into bins of 64 magnitude units.
    uint16_t levels[1024];
} gain_meter_t;

// Persist readsb's feedback state across gain changes on one attachment.
typedef struct {
    // Halve the initial step multiplier after each observation.
    unsigned startup;
    // Accumulate qualifying observations, including nonconsecutive ones.
    unsigned slow_rise;
    // Recover faster after strong signals subside.
    float rebound;
    // Retain an increase deferred by the tuner AGC re-entry timer.
    bool raise;
    // Keep a concurrent reduction pending while readsb defers AGC re-entry.
    int lower;
    // Limit re-entry to tuner AGC without delaying ordinary gain changes.
    int64_t next_agc_us;
} gain_policy_t;

// Label the signal condition independently of the tuner's limits.
typedef enum {
    GAIN_HOLD, GAIN_QUIET, GAIN_NOISY, GAIN_LOUD, GAIN_SEVERE
} gain_reason_t;

// Build the packed CU8 table before starting the single DSP consumer.
void gain_init(void);
// Record one accepted Mode S frame skip in sorted position order.
void gain_skip(gain_meter_t *meter, uint64_t offset, uint8_t len);
// Consume one complete USB transfer and return any completed interval.
bool gain_measure(gain_meter_t *meter, const uint8_t *iq, gain_counts_t *completed);
// Resolve one readsb decision on a nonempty ladder containing the current step.
int gain_decide(gain_policy_t *policy, gain_counts_t counts, const int *steps, int count,
                int current, int64_t now_us, gain_reason_t *reason);
