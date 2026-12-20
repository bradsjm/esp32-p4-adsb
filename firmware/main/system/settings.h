/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

/** Current schema and blob version. */
#define SETTINGS_VERSION 1u

/** Longest device display name in bytes, excluding the terminating zero. */
#define SETTINGS_DEVICE_NAME_MAX 31
/** Longest DHCP and mDNS host name in bytes, excluding the terminating zero. */
#define SETTINGS_HOSTNAME_MAX 31
/** Longest station SSID in bytes, excluding the terminating zero. */
#define SETTINGS_SSID_MAX 32
/** Longest station password in bytes, excluding the terminating zero. */
#define SETTINGS_PASSWORD_MAX 64

/** NVS namespace of the management firmware. The stock namespace is never opened. */
#define SETTINGS_NVS_NAMESPACE "adsb_p4"
/** NVS key of the single versioned settings blob. */
#define SETTINGS_NVS_KEY "cfg"

/** Device and Wi-Fi settings. */
typedef struct {
    uint16_t version; /**< Settings schema version, SETTINGS_VERSION. */
    char device_name[SETTINGS_DEVICE_NAME_MAX + 1]; /**< Device display name. */
    char hostname[SETTINGS_HOSTNAME_MAX + 1]; /**< DHCP and mDNS host name without ".local". */
    char wifi_ssid[SETTINGS_SSID_MAX + 1]; /**< Saved station SSID, empty before first setup. */
    char wifi_password[SETTINGS_PASSWORD_MAX + 1]; /**< Saved station password, empty for an open network. */
} settings_t;


// Check the settings schema and bounded strings.
bool settings_valid(const settings_t *cfg);
// Load a committed record without erasing incompatible data.
esp_err_t settings_load(settings_t *cfg);
// Save one complete record after handover.
esp_err_t settings_save(const settings_t *cfg);
