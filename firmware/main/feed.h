#pragma once
#include "feed_config.h"
#include "cJSON.h"

// Load the destination and start the sole socket owner.
void feed_start(void);
// Save and publish a complete replacement endpoint.
esp_err_t feed_configure(const feed_config_t *next);
// Exclude automatic tuner trials while forwarding is requested.
bool feed_enabled(void);
// Retire a sample clock before the decoder accepts more work.
void feed_reset(void);
// Stamp samples with the connected socket or zero during outages.
unsigned feed_session(void);
// Publish the first active block in this epoch.
void feed_active(void);
// Enqueue only validated frames from the active sample clock.
void feed_submit(const uint8_t *msg, size_t length, uint64_t ticks, uint8_t signal, unsigned generation);
// Report forwarding independently of receiver health.
void feed_report(cJSON *doc);
