#include "history.h"
#include "acquisition.h"
#include "decoder.h"
#include "feed.h"
#include "health.h"
#include "network.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_timer.h"

// Retain the cumulative counters used to report per-minute deltas.
typedef struct {
    // Count decoder transfers since boot.
    uint32_t blocks;
    // Count validated frames since boot.
    uint32_t frames;
    // Count validated DF17 and DF18 frames since boot.
    uint32_t df17_18;
    // Count queued decoder transfers dropped since boot.
    uint32_t dropped;
    // Count receiver continuity gaps since boot.
    uint32_t gaps;
    // Count receiver USB transfer errors since boot.
    uint32_t usb_errors;
    // Count receiver buffer overruns since boot.
    uint32_t overruns;
    // Count receiver USB disconnects since boot.
    uint32_t usb_disconnects;
    // Count station disconnects since boot.
    uint32_t wifi_disconnects;
    // Count completed Beast socket connections since boot.
    uint32_t connections;
    // Count complete Beast records accepted by the socket since boot.
    uint32_t sent;
    // Count records lost across every forwarding boundary since boot.
    uint32_t lost;
    // Count completed gain changes since boot.
    uint32_t gain_changes;
    // Count failed gain changes since boot.
    uint32_t gain_faults;
} history_previous_t;

// Start at zero so the first sample reports totals since boot.
static history_previous_t previous;

// Retain the previous sample time in microseconds.
static int64_t sampled_at;

// Return a wrapping unsigned delta and update the stored baseline.
static uint32_t advance(uint32_t current, uint32_t *prior)
{
    // Save the difference before replacing the prior count.
    const uint32_t delta = current - *prior;
    *prior = current;
    return delta;
}

// Populate the measured columns of one zeroed history row.
void history_sample(history_row_t *row)
{
    // Read receiver state, live readings and cumulative counters as one snapshot.
    const acquisition_t rx = acquisition_snapshot();
    // Read decoder counters and timing as one snapshot.
    const decoder_stats_t dsp = decoder_snapshot();
    // Read forwarding totals as one typed snapshot.
    const feed_stats_t tx = feed_snapshot();
    // Read boot identity and retained service state.
    const health_state_t health = health_snapshot();
    // Read the station channel, RSSI and disconnect total together.
    const network_t net = network_status();
    // Measure the current uptime and the interval since the last sample.
    const int64_t now = esp_timer_get_time();
    // Report whole seconds since boot.
    const uint32_t uptime_s = (uint32_t)(now / 1000000);
    // Measure from boot on the first call and from the prior call thereafter.
    const uint32_t interval_s = (uint32_t)((now - sampled_at) / 1000000);
    sampled_at = now;
    // Check the verified station lease before publishing the Wi-Fi state.
    const bool wifi = network_lease() != 0;
    // Keep a signed station level only while the station snapshot is online.
    const int rssi = wifi && net.channel ? net.rssi : 0;
    // Preserve boot and service state identifiers as their recorded enum values.
    row->boot_id = health.boot_id;
    row->uptime_s = uptime_s;
    row->interval_s = interval_s;
    row->reset = (uint32_t)esp_reset_reason();
    row->restart = (uint32_t)health.last_restart_reason;
    row->radio = (uint32_t)health.radio;
    row->health = (uint32_t)health.reason;
    row->wifi = wifi;
    row->feed = feed_session() != 0;
    // Store the signed dBm value in the unsigned row field.
    row->rssi_dbm = (uint32_t)rssi;
    // Copy the live receiver and decoder readings without differencing.
    row->gain_tenth_db = rx.gain_tenth_db;
    row->sps = rx.measured_sps;
    row->mean_us = dsp.mean_us;
    row->peak_us = dsp.peak_us;
    row->heap_min = (uint32_t)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    // Report each cumulative counter as an unsigned delta from the prior sample.
    row->blocks = advance((uint32_t)dsp.blocks, &previous.blocks);
    row->frames = advance((uint32_t)dsp.frames, &previous.frames);
    row->df17_18 = advance((uint32_t)dsp.df17_18, &previous.df17_18);
    row->dropped = advance((uint32_t)dsp.dropped, &previous.dropped);
    row->gaps = advance(rx.gaps, &previous.gaps);
    row->usb_errors = advance(rx.usb_errors, &previous.usb_errors);
    row->overruns = advance(rx.overruns, &previous.overruns);
    row->usb_disconnects = advance(rx.disconnects, &previous.usb_disconnects);
    row->wifi_disconnects = advance((uint32_t)net.disconnects, &previous.wifi_disconnects);
    row->connections = advance(tx.connections, &previous.connections);
    row->sent = advance(tx.sent, &previous.sent);
    row->lost = advance(tx.lost, &previous.lost);
    row->gain_changes = advance(rx.changes, &previous.gain_changes);
    row->gain_faults = advance(rx.faults, &previous.gain_faults);
}
