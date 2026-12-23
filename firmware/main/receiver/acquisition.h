#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "autogain.h"

// Fixed receiver settings in Hz and complex pairs per second.
enum { RX_HZ = 1090000000, RX_SPS = 2400000 };

// Store only user requests, never a learned target or a pending adjustment.
typedef struct {
    // Use positive ladder steps in tenths of a dB.
    uint16_t gain;
    // Validate both flags as bytes before converting to bool.
    uint8_t shadow, automatic;
} gain_request_t;

// Report feedback separately from the unchanged manual preference.
typedef struct {
    // Identify the requested hardware step, including readsb's tuner AGC code.
    int target;
    // Preserve the last automatic change across later hold observations.
    gain_reason_t reason;
    // Count confirmed automatic movements on this attachment.
    unsigned increases, decreases;
    // Measure command and settling latency through the first clean block.
    unsigned last_pause_ms;
} automatic_gain_t;

// Keep a copyable RAM snapshot; strings have static lifetime.
typedef struct {
    // Describe the current service state and accepted tuner.
    const char *state, *profile;
    // Report attachment independently of sample delivery.
    bool present;
    // Keep the declared bus current valid only while the radio is present.
    uint16_t usb_max_power_ma;
    // A zero gain indicates unknown startup settings after a storage error.
    gain_request_t saved;
    // Keep the requested settings separate from settled samples.
    int requested_tenth_db;
    // Automatic control always requires signal measurements.
    bool shadow_enabled, automatic_enabled, automatic_available;
    // Keep the automatic target separate from the confirmed hardware gain.
    automatic_gain_t automatic;
    // Distinguish a confirmed 0 dB step from startup and settling.
    bool gain_known;
    // Clear live readings between streams.
    uint32_t measured_sps, gain_tenth_db;
    // Count lifecycle events since boot.
    uint32_t streams, disconnects, retries;
    // Count transfer and delivery faults since boot.
    uint32_t gaps, short_blocks, invalid_blocks, usb_errors, overruns;
    // Count successful live writes, excluded blocks and failed transitions.
    uint32_t changes, excluded, faults;
    // Retain the most recent acquisition failure.
    esp_err_t last_error;
    // Preserve the most recent failed live gain request across stream retries.
    esp_err_t gain_error;
} acquisition_t;

// Copy only selectable steps reported by the attached tuner.
unsigned acquisition_gains(int *out, unsigned max_count);
// Restore the boot preference before web and receiver tasks start.
void acquisition_restore(void);
// Save the current request without touching the live tuner.
esp_err_t acquisition_save(void);
// Change the gain mode on the receiver owner.
esp_err_t acquisition_configure(int gain, bool shadow, bool automatic);
// Start the single USB owner without blocking management.
void acquisition_start(void);
// Prevent new streams and wait for the owner to report idle.
bool acquisition_pause(void);
// Release the OTA interlock after a failed change.
void acquisition_resume(void);
// Read live measurements without calling USB.
acquisition_t acquisition_snapshot(void);
