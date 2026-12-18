#pragma once
#include "settings.h"
#include "esp_netif.h"
#include "esp_wifi.h"

// Public snapshot. Never copy the password into this structure.
typedef struct {
    char name[32]; // Device label.
    char hostname[32]; // DHCP and mDNS name.
    char ssid[33]; // Selected network.
    char hotspot[20]; // Setup network.
    char ip[16]; // Station lease.
    char c5[32]; // Coprocessor version.
    char error[96]; // Last connection or storage issue.
    bool configured; // A saved SSID exists.
    bool ap; // Setup radio is available.
    uint32_t stage; // Nonzero until the handover finishes.
    unsigned disconnects; // Station disconnect events since boot.
    unsigned reason; // Last station disconnect code from the C5.
    unsigned generation; // Correlate route changes with sender exits.
    int channel; // Zero if unavailable.
    int rssi; // Signal level in dBm.
} network_t;

// Read a verified 5 GHz station generation without blocking capture.
unsigned network_lease(void);
// Initialize the hosted radio and its manager.
esp_err_t network_start(void);
// Return the latest coherent snapshot.
network_t network_status(void);
// Bound the supervisor wait during a scan or radio transition.
bool network_healthy(void);
// Stage changes, confirm them over the station, or reject conflicts.
esp_err_t network_stage(const settings_t *cfg, uint32_t *id);
// Schedule the switch after the server sends its response.
void network_join(void);
// Commit only from the new station address.
esp_err_t network_confirm(uint32_t id, const char *local);
// Scan the currently available bands.
esp_err_t network_scan(wifi_ap_record_t *records, uint16_t *count);
// Start Panda's captive DNS service.
bool pd_net_dns_start(esp_netif_t *ap);
// Stop DNS before disabling the AP.
void pd_net_dns_stop(void);
