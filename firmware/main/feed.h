#pragma once
#include "feed_config.h"
#include "cJSON.h"

// Load the destination and start the sole socket owner.
void feed_start(void);
// Keep the original endpoint-only API distinct from temporary and persistent changes.
typedef enum { FEED_LEGACY, FEED_TEMPORARY, FEED_PERSIST } feed_save_t;
// Publish the endpoint after any requested storage operation.
esp_err_t feed_configure(const feed_config_t *next, feed_save_t save);
// Retire a sample clock before the decoder accepts more work.
void feed_reset(void);
// Stamp samples with the connected socket or zero during outages.
unsigned feed_session(void);
// Publish the first active block in this epoch.
void feed_active(void);
// Enqueue only validated frames from the active sample clock.
void feed_submit(const uint8_t *msg, size_t length, uint64_t ticks, uint8_t signal, unsigned generation);
// Hold cumulative forwarding totals for periodic history deltas.
typedef struct {
    // Count completed TCP connections since boot.
    uint32_t connections;
    // Count complete records accepted by the socket since boot.
    uint32_t sent;
    // Sum the same loss boundaries reported by feed_report.
    uint32_t lost;
} feed_stats_t;
// Copy forwarding totals without taking the queue lock.
feed_stats_t feed_snapshot(void);
// Report forwarding independently of receiver health.
void feed_report(cJSON *doc);
