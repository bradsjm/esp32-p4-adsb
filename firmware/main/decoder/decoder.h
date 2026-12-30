#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "shadow.h"
#include "decoder_options.h"

// One complete high-speed USB transfer contains 8192 CU8 pairs.
enum { BLOCK_BYTES = 16384 };

// Identify the first pair of a reserved transfer within a continuous stream.
typedef struct {
    // Advance even if a full queue drops this transfer.
    uint64_t first;
    // Retire old work on unknown loss or restart.
    uint32_t epoch;
    // Bind queued samples to the connection open at acquisition.
    unsigned session;
} decoder_stamp_t;

// Publish live state and boot totals independently of RF traffic.
typedef struct {
    // Distinguish an unavailable worker from one waiting for valid samples.
    bool available, active;
    // Count processed blocks, queue losses and validated messages.
    uint64_t blocks, dropped, frames, df17_18;
    // Report peak backlog and elapsed processing times in microseconds.
    unsigned queue_peak, mean_us, peak_us;
    // Identify which profile session supplied the current timing window.
    uint32_t generation;
    // Separate meter cost from total decoder time.
    unsigned shadow_us;
    // Zero intervals means no current recommendation.
    shadow_t shadow;
    // Publish Overview traffic even while gain advice is unavailable.
    reception_t reception;
} decoder_stats_t;

// Fence stale blocks and optionally reset the policy on a new mode or attachment.
void decoder_ladder(const int *steps, unsigned count, int current, bool observe, bool reset, bool loss);
// Initialize once before USB delivery starts.
void decoder_start(void);
// Invalidate overlap and in-flight work without discarding boot totals.
void decoder_reset(void);
// Keep the original sample index across excluded blocks and decoder drops.
bool decoder_reserve(decoder_stamp_t *stamp, uint64_t first);
// Consume exactly one reservation and copy before returning to USB.
void decoder_submit(decoder_stamp_t stamp, const uint8_t *data);
// Include copies in progress and work still owned by the consumer.
bool decoder_busy(void);
// Copy a coherent snapshot without reading the ring.
decoder_stats_t decoder_snapshot(void);
