#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "web.h"

// Keep thirty days of one-minute intervals in physical sequence order.
enum { HISTORY_CAPACITY = 43200 };

// Define version one of the little-endian card record and its numeric CSV order.
typedef struct {
    // Order events independently of clock corrections or absent UTC.
    uint32_t seq, utc_s, boot_id, uptime_s, interval_s;
    // Record boot causes and the sampled receiver, Wi-Fi and sender states.
    uint32_t reset, restart, radio, health, wifi, feed;
    // Store signed RSSI in its two's complement representation.
    uint32_t rssi_dbm, gain_tenth_db, sps, mean_us, peak_us;
    // Count completed work and faults during this interval only.
    uint32_t blocks, frames, df17_18, dropped, gaps, usb_errors, overruns, usb_disconnects;
    // Count network events, forwarding outcomes and gain adjustments.
    uint32_t wifi_disconnects, connections, sent, lost, gain_changes, gain_faults;
    // Include minimum internal heap and protect all preceding words.
    uint32_t heap_min, crc;
} history_row_t;
_Static_assert(sizeof(history_row_t) == 128, "History layout changed");

// Load the card into an unpublished mirror and return a stop reason or NULL.
const char *history_open(history_row_t *rows, uint32_t *last, uint32_t *bad);
// Commit a record before publishing it for HTTP.
bool history_append(const history_row_t *row);
// Collect interval deltas from existing receiver counters.
void history_sample(history_row_t *row);
// Start optional logging without delaying boot.
void history_start(void);
// Report storage health and the accessible sequence range.
void history_report(cJSON *doc);
// Serve a bounded sequence range without touching the card.
esp_err_t history_csv(httpd_req_t *req);
