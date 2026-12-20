#pragma once
#include "shadow.h"

// Keep the incumbent separate from a provisional tuner request.
typedef struct {
    // Use exact tenths of a dB from the verified hardware ladder.
    int stable, target;
    // Record the most recent uninterrupted baseline for candidate scoring.
    reception_t baseline;
    // Track requests and returns independently of the USB stream counters.
    unsigned trials, reversions, last_pause_ms;
    // Count complete cooldown minutes and consecutive quiet minutes.
    unsigned cooldown, quiet;
    // Require two successful minutes before replacing the incumbent.
    bool confirming;
} adaptive_t;

// Return to the incumbent and suppress immediate repeat trials.
void adaptive_cancel(adaptive_t *a);
// Consume exactly one new, complete measurement minute.
void adaptive_step(adaptive_t *a, reception_t sample, int lower, int higher);
// Describe the current controller state for the dashboard.
const char *adaptive_phase(const adaptive_t *a);
