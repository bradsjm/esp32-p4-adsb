/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

/** Beast destination endpoint and current-boot forwarding switch. */
typedef struct {
    char host[16]; /**< Canonical dotted-decimal IPv4 address, empty when unconfigured. */
    uint16_t port; /**< TCP destination port, default 30004 when no endpoint is stored. */
    bool enabled; /**< Current-boot forwarding switch; loading always clears it. */
} feed_config_t;

// Load the stored endpoint with defaults on a missing record and forwarding disabled.
esp_err_t feed_config_load(feed_config_t *out);
// Validate the endpoint and persist only host and port under the settings namespace.
esp_err_t feed_config_save(const feed_config_t *cfg);
