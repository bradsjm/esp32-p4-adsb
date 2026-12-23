#pragma once
#include "web.h"

// Record first observations independently: driver and IP events can arrive out of order.
typedef enum {
    START_STA, STOP_STA, JOIN_REQUEST, ASSOCIATED, GOT_ADDRESS, VERIFIED, WEB_STARTED,
    INFO_REQUEST, TRIAL_READY, STARTUP_EVENTS
} startup_event_t;

// Identify the last check that prevented publication of a station lease.
typedef enum {
    NOT_CHECKED, WAIT_LEASE, READ_ADDRESS, NO_ADDRESS, READ_AP, WRONG_SSID, LEASE_CHANGED, LEASE_OK
} startup_check_t;

// Load prior checkpoints after settings initialization and before starting the radio.
void startup_begin(esp_err_t storage);
// Record evidence in RAM only. Callback arguments are copied before returning.
void startup_note(startup_event_t event, int value, const uint8_t *bssid);
// Publish the last verification result and associated ESP-IDF status.
void startup_check(startup_check_t check, esp_err_t error);
// Return startup evidence independently of the network manager lock.
cJSON *startup_report(void);
