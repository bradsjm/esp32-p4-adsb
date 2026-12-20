#pragma once
#include <stdbool.h>
#include <stdint.h>

// Count disjoint windows over one valid half-second interval.
typedef struct {
    // Count windows below the low and high thresholds respectively.
    unsigned low, below_high;
    // Count windows above the strong-signal threshold.
    unsigned loud;
    // Count pairs at either converter rail and estimate the median window magnitude.
    unsigned clipped, median;
} gain_counts_t;

// Carry only unfinished measurements between consecutive transfers.
typedef struct {
    // Preserve a partial window and its complex sample count.
    unsigned sum, pairs;
    // Track the number of complete windows in this interval.
    unsigned windows;
    // Preserve the three classification counts.
    gain_counts_t counts;
    // Group 56-pair means into bins of 64 magnitude units.
    uint16_t levels[1024];
} gain_meter_t;

// Keep the policy independent of receiver and RTOS state.
typedef struct {
    // Limit accelerated startup to four valid observations.
    unsigned startup;
    // Require consecutive quiet observations before raising gain.
    unsigned quiet;
    // Track unrecovered loud reductions, not attempted changes.
    unsigned credit;
} gain_policy_t;

// Label decisions independently of whether a neighboring step exists.
typedef enum {
    GAIN_HOLD, GAIN_QUIET, GAIN_NOISY, GAIN_LOUD, GAIN_SEVERE
} gain_reason_t;

// Build the packed CU8 table before starting the single DSP consumer.
void gain_init(void);
// Consume one 2-byte-aligned 16 KiB USB transfer and return any completed interval.
bool gain_measure(gain_meter_t *meter, const uint8_t *iq, gain_counts_t *completed);
// Evaluate one complete interval and update quiet and startup timers.
gain_reason_t gain_decide(gain_policy_t *policy, gain_counts_t counts);
// Account only for confirmed changes in the bounded tuner ladder.
void gain_applied(gain_policy_t *policy, gain_reason_t reason, unsigned steps);
