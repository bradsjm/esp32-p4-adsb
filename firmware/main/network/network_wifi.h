#pragma once
#include "network.h"
#include "esp_wifi.h"

// Read the independent band setting without initializing the radio.
void network_wifi_load_band(void);
// Store credentials or a band for the next Wi-Fi boot without a station restart.
esp_err_t network_save_wifi(const settings_t *credentials, const char *band, const char *local, unsigned generation);
// Stage changes, confirm them over the station, or reject conflicts.
esp_err_t network_stage(const settings_t *cfg, uint32_t *id);
// Stage a band-only policy change using the saved credentials.
esp_err_t network_stage_band(const char *band, uint32_t *id);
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
