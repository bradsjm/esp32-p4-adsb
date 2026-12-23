#pragma once
#include "settings.h"
#include "esp_netif.h"

// Public snapshot. Never copy the password into this structure.
typedef struct {
    char name[32]; // Device label.
    char hostname[32]; // Active DHCP and mDNS name.
    char saved_hostname[32]; // Persisted hostname. Applies on restart.
    char ssid[33]; // Selected network.
    char hotspot[20]; // Setup network.
    char ip[16]; // Station lease.
    char c5[32]; // Coprocessor version on C5 builds.
    const char *wifi_band; // Saved band policy literal, or NULL on single-band hardware.
    const char *wifi_band_pending; // Proposed band literal only during a band-only stage.
    const char *ps_before, *ps_effective; // Static mode names before and after the latest modem request.
    esp_err_t ps_before_error, ps_set_error, ps_read_error; // Hosted results in request order.
    char transport[10]; // "wifi" or "ethernet".
    char coprocessor_target[16]; // Build-time slave target on Wi-Fi builds.
    char mac[18]; // Selected interface address.
    char error[96]; // Last connection or storage issue.
    bool configured; // Saved SSID exists, or Ethernet is selected.
    bool setup_override; // Temporary network setup requested with BOOT.
    bool ap; // Setup radio is available.
    bool link; // Physical link or association is present.
    uint32_t stage; // Nonzero until the handover finishes.
    unsigned disconnects; // Link disconnect events since boot.
    unsigned reason; // Last station disconnect code.
    unsigned generation; // Correlate route changes with sender exits.
    char bssid[18]; // Associated AP address for the verified lease.
    int channel; // Zero if unavailable.
    int rssi; // Signal level in dBm.
    int smooth_rssi; // Filtered station signal in dBm, or zero without a sample.
    bool roaming; // A background scan or reassociation owns the radio.
    unsigned roam_scans; // Background scan attempts since boot.
    unsigned roam_successes, roam_failures; // Verified AP changes and failed handovers.
    int64_t roam_scan_s; // Uptime in seconds at the last scan attempt.
    char roam_candidate[18]; // Best eligible alternate from that scan.
    int roam_rssi; // Candidate signal before applying band preference.
    char roam_from[18]; // AP before the last handover attempt.
    bool roam_critical; // The critical signal threshold triggered that attempt.
} network_t;

// Read a verified station generation without blocking capture.
unsigned network_lease(void);
// Initialize the selected transport and its manager.
esp_err_t network_start(void);
// Return the latest coherent snapshot.
network_t network_status(void);
// Bound the supervisor wait during a scan or radio transition.
bool network_healthy(void);
