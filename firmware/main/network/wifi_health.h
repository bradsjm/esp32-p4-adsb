#pragma once
#include "network.h"
#include "cJSON.h"

// Advance asynchronous gateway probes and rolling Wi-Fi health windows.
void wifi_health_tick(void);
// Add the rolling Wi-Fi health object to a diagnostics document.
void wifi_health_report(cJSON *doc, const network_t *net);
