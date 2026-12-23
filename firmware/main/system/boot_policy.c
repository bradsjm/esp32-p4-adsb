#include "ota.h"
#include "network.h"
#include "health.h"
#include "startup.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "esp_ota_ops.h"
#include "esp_task_wdt.h"
#include "esp_system.h"
#include "esp_log.h"
#include <stdatomic.h>

// Serialize policy restarts, trial decisions and flash operations.
enum phase { NORMAL, TRIAL, CONFIRMING, UPDATING, RESTART, EXPIRED };
// Reserve each transition before performing irreversible work.
static atomic_int phase;
// Record the start of the current healthy trial interval.
static atomic_uint healthy;
// Start worker deadlines only after the web server comes online.
static atomic_bool online;
// Identify this layout in retained memory across image changes.
#define BOOT_MAGIC 0x41445332u
// Preserve failure history without flash writes.
RTC_NOINIT_ATTR static volatile struct {
    // Validate the layout before interpreting retained fields.
    uint32_t magic;
    // Count consecutive failed boots and automatic restarts since power-up.
    unsigned streak, total;
    // Consume the software restart cause exactly once.
    service_t pending;
} history;
// Keep recovery mode fixed for the current boot.
static bool recovery;
// Protect publication, not the work of sampling services.
static portMUX_TYPE publication = portMUX_INITIALIZER_UNLOCKED;
// Store the last completed observation.
static health_state_t published;

// Return a consistent assessment for HTTP readers.
health_state_t health_snapshot(void)
{
    portENTER_CRITICAL(&publication);
    // Copy before releasing the cross-core lock.
    health_state_t result = published;
    result.failure_streak = history.streak;
    result.automatic_restarts = history.total;
    portEXIT_CRITICAL(&publication);
    return result;
}

// Read the device uptime in whole seconds.
static unsigned seconds(void)
{
    return esp_timer_get_time()/1000000;
}

// Require at least thirty full seconds before the trial deadline.
static bool eligible(unsigned now, unsigned since)
{
    return since && now > since && now - since >= 31 && now < 180;
}

// Sample only nonblocking publications, never a driver or network mutex.
static void observe(health_state_t *state, bool updating)
{
    // Take one bounded observation per supervisor tick.
    health_input_t input = {
        .now = esp_timer_get_time()/1000, .recovery = recovery, .updating = updating,
        .decoder = progress_bus.decoder, .sender = progress_bus.sender,
        .pending = progress_bus.pending != 0, .paused = progress_bus.paused,
        .current_decode = progress_bus.current_decode, .radio = progress_bus.radio
    };
    // Each counter has one owner and wraps independently.
    for (unsigned i = 0; i < EVENTS; ++i) input.events[i] = progress_bus.events[i];
    health_step(state, &input);
    portENTER_CRITICAL(&publication);
    state->boot_id = published.boot_id;
    state->last_restart_reason = published.last_restart_reason;
    published = *state;
    portEXIT_CRITICAL(&publication);
}

// Arbitrate one tick against concurrent HTTP operations.
static void supervise_tick(unsigned now)
{
    // Only this task updates elapsed-time state.
    static health_state_t state;
    // Keep recovery streak clearing independent of network reachability.
    static unsigned stable, updating_since;
    // Use compare-and-exchange below if another task advances this phase.
    int current = phase;
    if (current == RESTART) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        esp_restart();
        return;
    }
    if (current == CONFIRMING && now >= 185) esp_restart();
    if (current != UPDATING) updating_since = 0;
    else if (!updating_since) updating_since = now;
    // Allow header, drain and body deadlines. Leave a stuck flash operation to the watchdog.
    else if (now - updating_since > 240) {
        while (phase == UPDATING) vTaskDelay(pdMS_TO_TICKS(250));
        return;
    }
    if (online) observe(&state, current == UPDATING);
    if (current == TRIAL) {
        if (!online || !network_healthy()) healthy = 0;
        else if (!healthy) healthy = now;
        // Record readiness even when no external management request can reach us.
        if (boot_ready()) startup_note(TRIAL_READY, 0, NULL);
        if ((now >= 180 || state.fatal) && atomic_compare_exchange_strong(&phase, &current, EXPIRED)) {
            ESP_LOGE("boot", "Trial failed; reverting firmware");
            ESP_LOGE("boot", "Rollback returned %s", esp_err_to_name(esp_ota_mark_app_invalid_rollback_and_reboot()));
            esp_restart();
        }
    } else if (current == NORMAL && online) {
        if (!state.ready) stable = 0;
        else if (!stable) stable = now;
        else if (now - stable >= 61) {
            portENTER_CRITICAL(&publication);
            history.streak = 0;
            portEXIT_CRITICAL(&publication);
        }
        if (state.fatal && atomic_compare_exchange_strong(&phase, &current, EXPIRED)) {
            history.pending = state.reason;
            esp_restart();
        }
    } else stable = 0;
}

// Keep the task watchdog as a fallback for a blocked supervisor.
static void supervise(void *arg)
{
    (void)arg;
    ESP_ERROR_CHECK(esp_task_wdt_add(NULL));
    for (;;) {
        supervise_tick(seconds());
        ESP_ERROR_CHECK(esp_task_wdt_reset());
        vTaskDelay(pdMS_TO_TICKS(250));
    }
}

// Select recovery only for consecutive failures on a confirmed image.
void boot_start(void)
{
    // Read the bootloader decision before starting any worker.
    esp_ota_img_states_t state;
    ESP_ERROR_CHECK(esp_ota_get_state_partition(esp_ota_get_running_partition(), &state));
    phase = state == ESP_OTA_IMG_PENDING_VERIFY ? TRIAL : NORMAL;
    // Ignore uninitialized RTC memory and stale markers after power loss.
    const esp_reset_reason_t reason = esp_reset_reason();
    if (reason == ESP_RST_POWERON || reason == ESP_RST_BROWNOUT || history.magic != BOOT_MAGIC ||
        history.streak > 3 || (unsigned)history.pending > MANUAL) {
        history.magic = BOOT_MAGIC;
        history.streak = history.total = history.pending = 0;
    }
    // Only a matching software reset can consume a policy restart marker.
    const bool failed = reason == ESP_RST_PANIC || reason == ESP_RST_WDT || reason == ESP_RST_INT_WDT ||
        reason == ESP_RST_TASK_WDT || (reason == ESP_RST_SW && history.pending && history.pending != MANUAL);
    published.boot_id = esp_random();
    published.last_restart_reason = reason == ESP_RST_SW ? history.pending : OK_SERVICE;
    history.pending = OK_SERVICE;
    if (failed) history.total++;
    history.streak = health_streak(history.streak, failed, phase == TRIAL);
    recovery = history.streak >= 3;
    if (xTaskCreate(supervise, "boot", 4096, NULL, 6, NULL) != pdPASS) abort();
}

// Begin deadlines only after management is available.
void boot_online(void) { online = true; }
// Select management-only startup after repeated faults.
bool boot_recovery(void) { return recovery; }
// Serialize mutations with trial, maintenance and restart.
bool boot_locked(void) { return phase != NORMAL; }
// Report only the active trial, not confirmation or rollback.
bool boot_trial(void) { return phase == TRIAL; }
// Require fresh service evidence even when the station has stayed connected.
bool boot_ready(void)
{
    if (phase != TRIAL || !eligible(seconds(), healthy) || !network_healthy()) return false;
    // Reject a newly detached or restarted stream between supervisor samples.
    const health_state_t state = health_snapshot();
    // A trial cannot scan, upload or stage a network while it awaits confirmation.
    const uint32_t now = esp_timer_get_time()/1000;
    return state.ready && state.radio == (radio_state_t)progress_bus.radio && !progress_bus.paused &&
        now - state.since[NETWORK_TICK] < 2500 && now - state.since[HTTP_TICK] < 3000 &&
        now - state.since[OWNER_TICK] < 2000 && now - state.since[SENDER_TICK] < 5000 &&
        (state.radio == ABSENT || (state.radio == ATTACHED && progress_bus.current_decode &&
         now - state.since[SAMPLE] < 1000 && now - state.since[DECODED] < 1000));
}

// Reserve confirmation against the trial watchdog.
esp_err_t boot_confirm(void)
{
    // Only an active trial may transition to confirmation.
    int expected = TRIAL;
    if (!boot_ready() || !atomic_compare_exchange_strong(&phase, &expected, CONFIRMING)) return ESP_ERR_INVALID_STATE;
    // Release the reservation if the bootloader rejects the change.
    esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    phase = err ? TRIAL : NORMAL;
    return err;
}

// Keep the supervisor out of flash and boot selection operations.
bool boot_update_begin(void)
{
    // Reject a competing restart.
    int expected = NORMAL;
    return atomic_compare_exchange_strong(&phase, &expected, UPDATING);
}

// Never undo a successful transition to RESTART.
void boot_update_cancel(void)
{
    // Release only a live maintenance reservation.
    int expected = UPDATING;
    atomic_compare_exchange_strong(&phase, &expected, NORMAL);
}

// Reserve a manual restart before publishing its cause.
bool boot_manual(void)
{
    if (!boot_update_begin()) return false;
    history.pending = MANUAL;
    return true;
}

// Schedule a delayed reboot after successful slot selection.
void boot_restart(void) { phase = RESTART; }
