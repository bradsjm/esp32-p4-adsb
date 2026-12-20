/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

/** Beast destination endpoint and forwarding switch. */
typedef struct {
    char host[16]; /**< Canonical dotted-decimal IPv4 address, empty when unconfigured. */
    uint16_t port; /**< TCP destination port, default 30004 when no endpoint is stored. */
    bool enabled; /**< Allow forwarding to this destination. */
} feed_config_t;

// Load the stored endpoint and check its matching startup permission.
esp_err_t feed_config_load(feed_config_t *out);
// Validate temporary and saved endpoints identically.
bool feed_config_valid(const feed_config_t *cfg);
// Save the legacy endpoint and grant or revoke permission to resume.
esp_err_t feed_config_save(const feed_config_t *cfg, bool resume);
