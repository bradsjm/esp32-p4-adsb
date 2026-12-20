#pragma once
#include "network.h"

// Validate, confirm and persist an identity change in one request.
esp_err_t network_save_identity(const char *name, const char *hostname, const char *local);
