#pragma once
#include "modes.h"
#include <stdbool.h>

// Count only clean broadcasts in the denominator and ordinary additions.
typedef struct {
    // Separate normal and experimental reception.
    uint64_t stock_es, extra_es, experimental_es;
    // Preserve totals and the subset comparable to the baseline.
    uint64_t counts[MODES_OPTION_COUNT], es_counts[MODES_OPTION_COUNT];
} decoder_window_t;

// Capture all public values at a single worker publication boundary.
typedef struct {
    // Distinguish a pending change from the last published mask.
    modes_options_t requested, active;
    // Negative means the startup value could not be verified.
    int saved;
    // Use zero before the first valid publication.
    uint32_t generation, elapsed_s;
    // Keep boot-local totals and minute-aligned rolling observations.
    decoder_window_t m15, h1, session;
} decoder_options_t;

// Load the startup mask before the worker accepts transfers.
void decoder_options_load(void);
// Commit and verify a separately requested startup value.
bool decoder_options_save(modes_options_t mask);
// Request a validated mask without changing an in-flight decoder.
bool decoder_options_apply(unsigned mask);
// Read once at the start of each accepted block.
modes_options_t decoder_options_requested(void);
// Return the active generation inside the valid acquisition epoch publication branch.
uint32_t decoder_options_commit_block(const modes_t *state, unsigned broadcasts, int64_t now_us);
// Read rolling counts without holding the acquisition fence.
void decoder_options_snapshot(decoder_options_t *out, int64_t now_us);
