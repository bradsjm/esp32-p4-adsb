#pragma once
#include "web.h"

// Arm rollback supervision before starting the C5.
void boot_start(void);
// Signal that all management routes are registered.
void boot_online(void);
// Select the standalone page after repeated startup failures.
bool boot_recovery(void);
// Block settings, scans and updates during trial and reboot.
bool boot_locked(void);
// Distinguish pending verification from flash updates and restart reservations.
bool boot_trial(void);
// Check continuous healthy operation during a trial.
bool boot_ready(void);
// Confirm the pending image before the deadline.
esp_err_t boot_confirm(void);
// Reserve a restart after sending the HTTP response.
void boot_restart(void);
// Request a manual reboot only from a confirmed idle image.
bool boot_manual(void);
// Handle the dedicated empty HTTP restart request.
esp_err_t restart_request(httpd_req_t *req);
// Exclude automatic restarts during slot selection or flash writes.
bool boot_update_begin(void);
// Release the update reservation after an unsuccessful operation.
void boot_update_cancel(void);
// Handle serialized upload, confirmation and manual fallback requests.
esp_err_t ota_request(httpd_req_t *req);
// Return true only for an exact match with the running project name.
bool ota_same_project(const char *candidate);
