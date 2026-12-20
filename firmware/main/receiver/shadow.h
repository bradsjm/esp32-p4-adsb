#pragma once
#include "autogain.h"

// Keep one signal distribution and DF17 airborne position count per observation.
typedef struct {
    // Partition validated frames by their existing Beast amplitude byte.
    unsigned weak, medium, strong;
    // Count position messages, not aircraft or resolved coordinates.
    unsigned positions;
    // Measure duration in complete transfers, not worker wall time.
    unsigned blocks;
} traffic_t;

// Measure disjoint minutes of continuous samples, independent of HTTP polling.
typedef struct {
    // Count accepted broadcasts and airborne position messages.
    unsigned frames, positions;
    // Count repeat DF17 addresses and broadcasts near the local noise estimate.
    unsigned aircraft, low_margin;
    // Reject incomplete diversity comparisons instead of using a capped count.
    bool overflow;
    // Count pressure, severe overload and quiet half-seconds.
    unsigned pressure, severe, quiet;
    // Count intervals with at least one clipped pair per thousand.
    unsigned clipping;
} reception_t;

// A minute contains 120 complete 500.01 ms observations.
enum { RECEPTION_INTERVALS = 120 };

// Copy the last completed observation together with its rolling traffic totals.
typedef struct {
    // Count continuous observations and decisions relative to fixed gain.
    unsigned intervals, up, down;
    // Count consecutive half-seconds of sustained converter overload.
    unsigned overload;
    // Count all clipped pairs and DF17 position broadcasts in completed intervals since reset.
    uint64_t clipped_total, positions_total;
    // Publish the last full minute until the next one completes.
    reception_t minute;
    // Explain the most recent decision.
    gain_reason_t reason;
    // Retain the latest half-second measurements.
    gain_counts_t counts;
    // Sum up to twenty consecutive observations.
    traffic_t traffic;
} shadow_t;

// Count only validated frames on the decoder worker.
void shadow_frame(const uint8_t *msg, uint8_t signal);
// Consume one transfer after its frame callbacks and publish only complete observations.
bool shadow_block(const uint8_t *iq, shadow_t *out);
// Discard unfinished work on a gap, renewing startup only for a new stream.
void shadow_reset(bool restart);
