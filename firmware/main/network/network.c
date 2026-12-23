#include "network_internal.h"
#include "health.h"
#include "startup.h"
#include "web.h"
#if CONFIG_ESP_HOSTED_ENABLED
#include "wifi_health.h"
#endif
#include "esp_timer.h"
#include "esp_log.h"
#include "mdns.h"
#include "freertos/task.h"
#include <string.h>

// Serialize management requests with transport transitions, never with event callbacks.
SemaphoreHandle_t network_lock;
// Public state and the last confirmed record. Backends use these under the lock.
network_t network_state;
settings_t network_saved = {.version = SETTINGS_VERSION, .device_name = "ADS-B receiver"};
// Refuse replacement of unreadable records.
esp_err_t network_storage;
// The event loop signals a fresh DHCP lease without taking the manager lock.
atomic_bool network_leased;
// Separate event generation from the last verified generation to reject racing link loss.
atomic_uint network_generation = 1, network_verified, network_published;
// Preserve link evidence even after reconnecting to the same address.
atomic_uint network_disconnects, network_disconnect_reason;

// A stale DHCP event must not revive an old TCP session.
unsigned network_lease(void)
{
    // Read the verified token before checking for a newer event.
    const unsigned token = network_verified;
    return token == network_generation ? token : 0;
}

// Record a fresh lease so older sender tokens stop matching.
void network_lease_acquired(void)
{
    network_leased = true;
    network_generation++;
}

// Record link or address loss at the first indication.
void network_lease_lost(void)
{
    network_leased = false;
    network_generation++;
}

// Expose the active identity without the password. Caller holds the lock.
void network_identify(const settings_t *cfg)
{
    // Publish the label and names from the record being applied.
    strcpy(network_state.name, cfg->device_name);
    strcpy(network_state.hostname, cfg->hostname);
    // The persisted hostname may differ until the next restart.
    strcpy(network_state.saved_hostname, network_saved.hostname);
    strcpy(network_state.ssid, cfg->wifi_ssid);
    // Wi-Fi setup trusts a saved SSID. Ethernet overrides this flag.
    network_state.configured = network_saved.wifi_ssid[0] != 0;
    network_state.ip[0] = 0;
    network_state.channel = 0;
    network_state.rssi = 0;
}

// Keep HTTP and event handlers free of retry loops.
static void manage(void *arg)
{
    for (;;) {
        xSemaphoreTake(network_lock, portMAX_DELAY);
        network_backend_tick(esp_timer_get_time());
        xSemaphoreGive(network_lock);
#if CONFIG_ESP_HOSTED_ENABLED
        wifi_health_tick();
#endif
        progress_bus.events[NETWORK_TICK]++;
        web_probe();
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

// A blocked scan must not delay the rollback deadline or trip the watchdog.
bool network_healthy(void)
{
    // Ethernet needs only a verified lease. Wi-Fi also needs the reported peer version.
    return network_lease() != 0 && (strcmp(network_state.transport, "ethernet") == 0 || network_state.c5[0]);
}

// Return a coherent snapshot from the network manager.
network_t network_status(void)
{
    xSemaphoreTake(network_lock, portMAX_DELAY);
    // Capture the snapshot and its publication token in one locked section.
    network_t copy = network_state;
    const unsigned published = network_published;
    const unsigned generation = network_generation;
    xSemaphoreGive(network_lock);
    // Never pair a newer generation with the address from an older lease.
    if (published != generation) {
        copy.ip[0] = 0;
        copy.channel = 0;
        copy.rssi = 0;
    }
    if (!copy.channel) {
        copy.bssid[0] = 0;
        copy.smooth_rssi = 0;
    }
    copy.disconnects = network_disconnects;
    copy.reason = network_disconnect_reason;
    copy.generation = generation;
    return copy;
}

// Bring up common services, then the selected transport backend.
esp_err_t network_start(void)
{
    network_lock = xSemaphoreCreateMutex();
    if (!network_lock) return ESP_ERR_NO_MEM;
    network_storage = settings_load(&network_saved);
    startup_begin(network_storage);
    if (network_storage) snprintf(network_state.error, sizeof(network_state.error), "Storage: %s. Settings are read-only.", esp_err_to_name(network_storage));
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(mdns_init());
    esp_err_t err = network_backend_start();
    if (err) return err;
    return xTaskCreate(manage, "network", 6144, NULL, 4, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
