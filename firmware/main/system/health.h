#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>

// Identify the first failing service and retained restart cause.
typedef enum { OK_SERVICE, ACQUISITION, DECODER, SENDER, NETWORK, HTTP_SERVICE,
               USB_DISABLED, UNSUPPORTED, MANUAL } service_t;
// Distinguish a verified idle radio from incomplete startup.
typedef enum { INSTALLING, ABSENT, ATTACHED, FOREIGN_RADIO, SAFE_MODE } radio_state_t;
// Index independent counters without synchronizing the workers.
typedef enum { OWNER_TICK, SAMPLE, RETURNED, SENDER_TICK, NETWORK_TICK, HTTP_TICK,
               DECODED, SENT_RECORD, EVENTS } progress_t;
// Publish worker evidence without acquiring any service locks.
typedef struct {
    // Count completed events modulo 2^32.
    atomic_uint events[EVENTS];
    // Track reservations through return, including discarded items.
    atomic_uint pending;
    // Distinguish an empty queue from a missing worker.
    atomic_bool decoder, sender, paused, current_decode;
    // Publish discovery only after the USB owner observes the device.
    atomic_int radio;
} progress_bus_t;
// Share only atomic fields across worker tasks.
extern progress_bus_t progress_bus;
// Supply a single observation to the host-testable policy.
typedef struct {
    // Use monotonic milliseconds for timeout arithmetic.
    uint32_t now, events[EVENTS];
    // Capture worker status and intentional exceptions.
    bool decoder, sender, pending, paused, current_decode, recovery, updating;
    // Record the latest enumeration outcome.
    radio_state_t radio;
} health_input_t;
// Maintain elapsed-time baselines independently of service state.
typedef struct {
    // Preserve evidence and deadlines across supervisor ticks.
    uint32_t last[EVENTS], since[EVENTS], observed[EVENTS], started;
    // Record which events have occurred even after counter rollover.
    bool seen[EVENTS], initialized, pending, attached, suspended, updating;
    // Publish the current assessment and deadline outcome.
    bool ready, fatal;
    // Identify the most urgent problem.
    service_t reason;
    // Include retained history when publishing the snapshot.
    unsigned automatic_restarts, failure_streak, boot_id;
    // Identify the previous automatic or manual restart.
    service_t last_restart_reason;
    // Preserve the last radio observation for diagnostics.
    radio_state_t radio;
} health_state_t;
// Describe the supervised services outside recovery mode.
const char *health_condition(const health_state_t *state);
// Evaluate one supervisor tick without external calls.
void health_step(health_state_t *state, const health_input_t *input);
// Count consecutive failures only on confirmed images.
unsigned health_streak(unsigned previous, bool failure, bool trial);
// Read a coherent policy decision from the boot supervisor.
health_state_t health_snapshot(void);
