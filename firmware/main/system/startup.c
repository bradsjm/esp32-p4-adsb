#include "startup.h"
#include "health.h"
#include "network_internal.h"
#include "ota.h"
#include "esp_mac.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs.h"
#include <stdio.h>
#include <string.h>

// Version the fixed NVS layout independently of credentials and SD history.
#define STARTUP_KEY "startup_v1"

// Keep one bounded checkpoint, not a continuous flash log.
typedef struct {
    char digest[65]; // Identify builds even when the version is unchanged.
    uint8_t slot, trial, reset; // Capture the bootloader decision before confirmation.
    uint32_t boot_id, uptime_ms; // Correlate checkpoints with the receiver history.
    uint32_t first_ms[STARTUP_EVENTS]; // Zero means the event was not observed.
    uint32_t starts, stops, joins, associations, addresses; // Count repeated transitions.
    uint8_t bssid[6], channel; // Last association, even when DHCP never completes.
    uint8_t check; // Last station verification step.
    esp_ip4_addr_t address; // Last IPv4 event in network byte order.
    int32_t join_error, check_error; // Last connect and verification return codes.
    uint32_t disconnects, reason; // Preserve the last disconnect reason after reconnect.
    uint32_t network_ticks, http_ticks, health_reason; // Separate local progress from remote requests.
} checkpoint_t;

// Retain the most recent earlier trial across ordinary boots and legacy rollbacks.
typedef struct {
    checkpoint_t latest, earlier_trial; // Replace both together under a single NVS key.
} startup_log_t;

// Publish the loaded records once, before starting network and HTTP workers.
static startup_log_t prior;
// Event callbacks update only this RAM record, never storage.
static checkpoint_t current;
// Hold the lock only for bounded copies and counter updates.
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
// Stop collecting after the startup window, independently of storage health.
static atomic_bool collecting;
// Publish the last completed write and any storage failure separately.
static atomic_uint saved_ms;
static atomic_int storage_error; // Never fail receiver startup for missing diagnostics.

// Use monotonic time even before DHCP and clock synchronization.
static uint32_t elapsed(void)
{
    // Reserve zero for a missing milestone.
    const uint32_t ms = esp_timer_get_time() / 1000;
    return ms ? ms : 1;
}

// Preserve first-event ordering and the latest connection details.
void startup_note(startup_event_t event, int value, const uint8_t *bssid)
{
    if (!collecting || (unsigned)event >= STARTUP_EVENTS) return;
    // Sample time outside the publication lock.
    const uint32_t now = elapsed();
    portENTER_CRITICAL(&lock);
    if (!collecting) { portEXIT_CRITICAL(&lock); return; }
    if (!current.first_ms[event]) current.first_ms[event] = now;
    switch (event) {
    case START_STA: current.starts++; break;
    case STOP_STA: current.stops++; break;
    case JOIN_REQUEST: current.joins++; current.join_error = value; break;
    case ASSOCIATED:
        current.associations++;
        current.channel = value;
        if (bssid) memcpy(current.bssid, bssid, sizeof(current.bssid));
        break;
    case GOT_ADDRESS: current.addresses++; current.address.addr = value; break;
    default: break;
    }
    portEXIT_CRITICAL(&lock);
}

// Distinguish a missing event from a rejected address or failed Hosted query.
void startup_check(startup_check_t check, esp_err_t error)
{
    if (!collecting) return;
    // Record the first success with its corresponding verification result.
    const uint32_t now = elapsed();
    portENTER_CRITICAL(&lock);
    if (collecting) {
        current.check = check;
        current.check_error = error;
        if (check == LEASE_OK && !current.first_ms[VERIFIED]) current.first_ms[VERIFIED] = now;
    }
    portEXIT_CRITICAL(&lock);
}

// Carry the last trial forward even if several confirmed boots follow it.
static const checkpoint_t *previous_trial(void)
{
    return prior.latest.trial ? &prior.latest : &prior.earlier_trial;
}

// Read progress without asking the network manager or HTTP task to respond.
static checkpoint_t snapshot(void)
{
    portENTER_CRITICAL(&lock);
    // Keep event payloads and timestamps together.
    checkpoint_t copy = current;
    portEXIT_CRITICAL(&lock);
    if (copy.uptime_ms) return copy;
    copy.uptime_ms = elapsed();
    copy.disconnects = network_disconnects;
    copy.reason = network_disconnect_reason;
    copy.network_ticks = progress_bus.events[NETWORK_TICK];
    copy.http_ticks = progress_bus.events[HTTP_TICK];
    copy.health_reason = health_snapshot().reason;
    return copy;
}

// Replace only our diagnostic blob. Never erase NVS or retry a failed write.
static esp_err_t save(void)
{
    // Preserve the previous trial across every checkpoint of this boot.
    const startup_log_t log = {.latest = snapshot(), .earlier_trial = *previous_trial()};
    // Keep the handle local to this one transaction.
    nvs_handle_t handle;
    // The settings loader has already initialized NVS.
    esp_err_t err = nvs_open(SETTINGS_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err) return err;
    err = nvs_set_blob(handle, STARTUP_KEY, &log, sizeof(log));
    if (!err) err = nvs_commit(handle);
    nvs_close(handle);
    if (!err) saved_ms = log.latest.uptime_ms;
    return err;
}

// Checkpoint independently of the manager, HTTP handler and rollback watchdog.
static void record(void *unused)
{
    // Capture early startup, the confirmation window and a late unconfirmed trial.
    const unsigned deadlines[] = {10000, 45000, 165000};
    for (unsigned i = 0; i < sizeof(deadlines) / sizeof(deadlines[0]); i++) {
        // Do not keep the task alive for a late checkpoint on a confirmed boot.
        if (i == 2 && !boot_trial()) break;
        // Skip elapsed waits if early initialization was slow.
        const uint32_t now = elapsed();
        if (now < deadlines[i]) vTaskDelay(pdMS_TO_TICKS(deadlines[i] - now));
        if ((boot_locked() && !boot_trial()) || (i == 2 && !boot_trial())) break;
        // Preserve unreadable records and keep recording in RAM after a write failure.
        if (!storage_error) storage_error = save();
    }
    collecting = false;
    // Freeze progress with the startup events instead of mixing them with later activity.
    const checkpoint_t final = snapshot();
    portENTER_CRITICAL(&lock);
    current = final;
    portEXIT_CRITICAL(&lock);
    vTaskDelete(NULL);
}

// Reject malformed or unterminated identities before exposing flash data as text.
static bool valid(const checkpoint_t *item)
{
    return item->uptime_ms && item->digest[64] == 0 && strspn(item->digest, "0123456789abcdef") == 64 &&
        item->trial <= 1 && item->check <= LEASE_OK;
}

// Disable writes if the previous record cannot be read or its layout is unknown.
static esp_err_t load_prior(void)
{
    // Read without creating a namespace on a new receiver.
    nvs_handle_t handle;
    // An absent namespace or key means this is the first instrumented boot.
    esp_err_t err = nvs_open(SETTINGS_NVS_NAMESPACE, NVS_READONLY, &handle);
    if (!err) {
        // Accept only a complete record from this layout.
        size_t size = sizeof(prior);
        err = nvs_get_blob(handle, STARTUP_KEY, &prior, &size);
        nvs_close(handle);
        if (!err && (size != sizeof(prior) || !valid(&prior.latest) ||
            (prior.earlier_trial.trial ? !valid(&prior.earlier_trial) :
                memcmp(&prior.earlier_trial, &(checkpoint_t){0}, sizeof(checkpoint_t)) != 0)))
            err = ESP_ERR_INVALID_VERSION;
    }
    if (err) {
        prior = (startup_log_t){0};
        if (err != ESP_ERR_NVS_NOT_FOUND) return err;
    }
    return ESP_OK;
}

// Initialize RAM evidence before the first call into the network driver.
void startup_begin(esp_err_t storage)
{
    running_digest(current.digest);
    current.slot = esp_ota_get_running_partition()->subtype - ESP_PARTITION_SUBTYPE_APP_OTA_0;
    current.trial = boot_trial();
    current.reset = esp_reset_reason();
    current.boot_id = health_snapshot().boot_id;
    storage_error = storage ? storage : load_prior();
    // A trial can hang before any network worker runs. Save its identity first.
    if (!storage_error && current.trial) storage_error = save();
    collecting = true;
    if (xTaskCreate(record, "startup", 4096, NULL, 1, NULL) != pdPASS) {
        collecting = false;
        storage_error = ESP_ERR_NO_MEM;
    }
}

// Encode only bounded numeric observations and the validated image identity.
static void describe(cJSON *doc, const char *name, const checkpoint_t *item)
{
    if (!item->digest[0]) { cJSON_AddNullToObject(doc, name); return; }
    // Keep diagnostic names stable independently of the enum's numeric order.
    static const char *const events[] = {"sta_start", "sta_stop", "connect_return", "associated",
        "got_ip", "verified", "web_started", "info_request", "trial_ready"};
    // Map verification failures to the exact stage of the station check.
    static const char *const checks[] = {"not_checked", "wait_lease", "read_address", "no_address", "read_ap",
        "wrong_ssid", "lease_changed", "verified"};
    // Publish one nested object per boot.
    cJSON *out = cJSON_AddObjectToObject(doc, name);
    if (!out) return;
    cJSON_AddStringToObject(out, "elf_sha256", item->digest);
    cJSON_AddNumberToObject(out, "slot", item->slot);
    cJSON_AddBoolToObject(out, "trial", item->trial);
    cJSON_AddNumberToObject(out, "reset_reason", item->reset);
    cJSON_AddNumberToObject(out, "boot_id", item->boot_id);
    cJSON_AddNumberToObject(out, "uptime_ms", item->uptime_ms);
    // Omit milestones that have not occurred at this checkpoint.
    cJSON *times = cJSON_AddObjectToObject(out, "first_ms");
    if (times) for (unsigned i = 0; i < STARTUP_EVENTS; i++)
        if (item->first_ms[i]) cJSON_AddNumberToObject(times, events[i], item->first_ms[i]);
    cJSON_AddNumberToObject(out, "starts", item->starts);
    cJSON_AddNumberToObject(out, "stops", item->stops);
    cJSON_AddNumberToObject(out, "connect_calls", item->joins);
    cJSON_AddNumberToObject(out, "connect_error", item->join_error);
    cJSON_AddNumberToObject(out, "associations", item->associations);
    cJSON_AddNumberToObject(out, "ip_events", item->addresses);
    if (item->associations) {
        // Format the station event's AP address, not the receiver MAC.
        char mac[18];
        snprintf(mac, sizeof(mac), MACSTR, MAC2STR(item->bssid));
        cJSON_AddStringToObject(out, "last_bssid", mac);
        cJSON_AddNumberToObject(out, "last_channel", item->channel);
    }
    if (item->addresses) {
        // Show the last address even if the lease was later rejected.
        char ip[16];
        snprintf(ip, sizeof(ip), IPSTR, IP2STR(&item->address));
        cJSON_AddStringToObject(out, "last_ip", ip);
    }
    cJSON_AddStringToObject(out, "lease_check", checks[item->check]); // Index validated on load.
    cJSON_AddNumberToObject(out, "check_error", item->check_error);
    cJSON_AddNumberToObject(out, "disconnects", item->disconnects);
    cJSON_AddNumberToObject(out, "disconnect_reason", item->reason);
    cJSON_AddNumberToObject(out, "network_ticks", item->network_ticks);
    cJSON_AddNumberToObject(out, "http_ticks", item->http_ticks);
    cJSON_AddNumberToObject(out, "health_reason", item->health_reason);
}

// Serve RAM copies only, including the trial preceding a legacy rollback.
cJSON *startup_report(void)
{
    // Avoid leaving credentials or private driver structures in the response.
    cJSON *doc = cJSON_CreateObject();
    if (!doc) return NULL;
    // Copy the current startup evidence before allocating individual JSON nodes.
    const checkpoint_t live = snapshot();
    cJSON_AddNumberToObject(doc, "saved_ms", saved_ms);
    cJSON_AddNumberToObject(doc, "storage_error", storage_error);
    describe(doc, "current", &live);
    describe(doc, "previous", &prior.latest);
    describe(doc, "previous_trial", previous_trial());
    return doc;
}
