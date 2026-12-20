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

// Measure accepted samples across gain changes without mixing signal levels.
typedef struct {
    // Sum messages and airborne positions over up to twenty sample intervals.
    unsigned blocks, messages, positions;
    // Count repeat DF17 addresses in the last complete minute.
    unsigned aircraft;
    // Distinguish a quiet minute from startup and an exhausted address table.
    bool complete, overflow;
} reception_t;

// Report the first whole observation at or beyond one minute.
enum { RECEPTION_INTERVALS = (60 * 2400000 + GAIN_SAMPLES - 1) / GAIN_SAMPLES };

// Copy the last completed observation together with its rolling traffic totals.
typedef struct {
    // Count continuous observations and decisions relative to fixed gain.
    unsigned intervals, up, down;
    // Resolve startup and regular steps against the active tuner ladder.
    int target;
    // Count all clipped pairs and DF17 position broadcasts in completed intervals since reset.
    uint64_t clipped_total, positions_total;
    // Compare signal levels only within a single gain setting.
    unsigned low_margin_minute;
    // Explain the most recent decision.
    gain_reason_t reason;
    // Retain the latest half-second measurements.
    gain_counts_t counts;
    // Sum up to twenty consecutive observations.
    traffic_t traffic;
} shadow_t;

// Count only validated frames on the decoder worker.
void shadow_frame(const uint8_t *msg, uint8_t signal, unsigned length, uint64_t offset);
// Consume one transfer after its frame callbacks and publish only complete observations.
bool shadow_block(const uint8_t *iq, shadow_t *out);
// Advance the Overview clock independently of gain observations.
bool reception_block(reception_t *out);
// Reset signal measurements on every boundary and traffic only on loss or restart.
void shadow_reset(bool reset_traffic);
