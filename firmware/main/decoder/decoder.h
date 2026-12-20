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
    // Separate meter cost from total decoder time.
    unsigned shadow_us;
#ifdef ADSB_PROFILE
    // Keep summed wall and off-core microseconds for the same 256 transfers.
    uint64_t wall_total, meter_total, away_total, meter_away_total;
    // Keep summed candidate-attempt counts for the same 256 transfers.
    uint64_t floor_total, preamble_total, slice_total, parity_total;
#endif
    // Report the measured ladder neighbors, or zero when unavailable.
    int lower, higher;
    // Zero intervals means no current recommendation.
    shadow_t shadow;
} decoder_stats_t;

// Start the shadow policy with this attachment's adjacent gain steps.
void decoder_ladder(int lower, int higher, bool shadow);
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
