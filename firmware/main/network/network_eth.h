#pragma once
#include "network.h"

// Load the independent Ethernet key before selecting a medium.
void network_load_ethernet(void);
// Validate a fixed tuple from storage or a request.
bool ethernet_ipv4_valid(ethernet_ipv4_t value);
// Save for the next Ethernet boot without changing the running interface.
esp_err_t network_save_ethernet(ethernet_ipv4_t value, const char *local, unsigned generation);
// Validate, confirm and persist an identity change in one request.
esp_err_t network_save_identity(const char *name, const char *hostname, const char *local, unsigned generation);
