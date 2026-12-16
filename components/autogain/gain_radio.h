#pragma once
#include "esp_rtl_sdr_acquisition.h"

// Carry both the Beast clock and gain-measurement continuity through the ring.
typedef struct {
    // Count the first pair within the current Beast clock.
    uint64_t first;
    // Invalidate frames from a retired clock.
    unsigned generation;
    // Also invalidate gain measurements across known queue losses.
    unsigned segment;
} gain_stamp_t;

// Enable extended callbacks before starting the single V3 stream.
bool gain_prepare(esp_rtl_sdr_handle_t radio, const int *steps, size_t count);
// Transfer tuner ownership to the control task after stream startup.
bool gain_start(void);
// End the session permanently on USB detach.
void gain_stop(void);
// Pair the two synchronous IQ callbacks without retaining the borrowed data.
bool gain_accept(const esp_rtl_sdr_iq_block_t *block, const esp_rtl_sdr_sample_meta_t *meta, gain_stamp_t *stamp);
// Invalidate pending decisions on a known application queue loss.
void gain_drop(void);
// Measure one complete transfer on the decoder task.
void gain_observe(const uint8_t *iq, unsigned segment);
// Report control state independently of the requested-value getter.
void gain_report(void);
