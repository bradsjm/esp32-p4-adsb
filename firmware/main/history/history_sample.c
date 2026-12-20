#include "history.h"
#include "acquisition.h"
#include "decoder.h"
#include "feed.h"
#include "health.h"
#include "network.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_timer.h"

// Keep cumulative values under the same names as their interval columns.
static history_row_t previous;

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
    // Wait for a concurrent Wi-Fi scan before sampling the fast counters.
    const network_t net = network_status();
    // Read receiver state, live readings and cumulative counters as one snapshot.
    const acquisition_t rx = acquisition_snapshot();
    // Read decoder counters and timing as one snapshot.
    const decoder_stats_t dsp = decoder_snapshot();
    // Read forwarding totals as one typed snapshot.
    const feed_stats_t tx = feed_snapshot();
    // Read boot identity and retained service state.
    const health_state_t health = health_snapshot();
    // Measure from boot on the first call. Subtract whole uptimes so intervals add up.
    const uint32_t uptime_s = esp_timer_get_time() / 1000000;
    // Check the verified station lease before publishing the Wi-Fi state.
    const bool wifi = network_lease() != 0;
    // Keep a signed station level only while the station snapshot is online.
    const int rssi = wifi && net.channel ? net.rssi : 0;
    // Preserve boot and service state identifiers as their recorded enum values.
    row->boot_id = health.boot_id;
    row->uptime_s = uptime_s;
    row->interval_s = advance(uptime_s, &previous.uptime_s);
    row->reset = (uint32_t)esp_reset_reason();
    row->restart = (uint32_t)health.last_restart_reason;
    row->radio = (uint32_t)health.radio;
    row->health = (uint32_t)health.reason;
    row->wifi = wifi;
    // Preserve 1 for connected and reserve legacy 0 for an unknown enable setting.
    enum { CONNECTED = 1, DISABLED = 2, DISCONNECTED = 3 };
    row->feed = !tx.enabled ? DISABLED : feed_session() ? CONNECTED : DISCONNECTED;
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
