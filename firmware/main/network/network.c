#include "network_internal.h"
#include "health.h"
#include "ota.h"
#include "driver/gpio.h"
#include "startup.h"
#include "web.h"
#if CONFIG_ESP_HOSTED_ENABLED
#include "wifi_health.h"
#include "network_wifi.h"
#endif
#include "esp_timer.h"
#if ADSB_HAS_ETH
#include "esp_mac.h"
#include "network_eth.h"
#endif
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

// Recheck the request's original lease or the local setup interface under the lock.
bool network_can_save(const char *local, unsigned generation)
{
    if (boot_locked() || boot_recovery() || network_state.stage || network_state.roaming) return false;
    if (network_state.ap && !strcmp(local, "192.168.254.1")) return true;
    return generation && generation == network_lease() && !strcmp(local, network_state.ip);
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
#if CONFIG_ESP_HOSTED_ENABLED
    // The selected transport and override are immutable after startup.
    const bool station = !strcmp(network_state.transport, "wifi") && !network_state.setup_override;
#endif
    for (;;) {
        xSemaphoreTake(network_lock, portMAX_DELAY);
#if ADSB_HAS_ETH
        if (!strcmp(network_state.transport, "ethernet")) network_eth_tick();
#endif
#if CONFIG_ESP_HOSTED_ENABLED
        if (station) network_wifi_tick(esp_timer_get_time());
#endif
        xSemaphoreGive(network_lock);
#if CONFIG_ESP_HOSTED_ENABLED
        if (station) wifi_health_tick();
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

// Track the current level's uninterrupted duration from the first sample.
typedef struct {
    int64_t since; // Microseconds from the start of the window.
    bool low; // Pressed level on GPIO35.
    bool requested; // Qualified hold, pending safe release.
} boot_button_t;

// Accept one hold that started inside the window. Never hand a low pin to RMII.
static esp_err_t sample_boot(boot_button_t *button, int64_t elapsed, bool low, bool enabled)
{
    if (enabled && button->low && button->since < 2000000 && elapsed - button->since >= 300000)
        button->requested = true;
    if (button->low != low) {
        button->low = low;
        button->since = elapsed;
    }
    if (!low && elapsed - button->since >= 50000 && (!enabled || elapsed >= 2000000))
        return ESP_OK;
    return elapsed >= 4000000 ? ESP_ERR_TIMEOUT : ESP_ERR_NOT_FINISHED;
}

// Sample the shared BOOT/TXD1 pin only before the Ethernet driver owns it.
static esp_err_t setup_requested(void)
{
    // BOOT shorts GPIO35 to ground when pressed.
    const gpio_config_t input = {
        .pin_bit_mask = BIT64(GPIO_NUM_35), .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE, .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE
    };
    // A configuration failure cannot authorize Ethernet or setup.
    esp_err_t err = gpio_config(&input);
    if (err) return err;
    // Trials and crash recovery need only the release check.
    const bool enabled = !boot_trial() && !boot_recovery();
    if (enabled) ESP_LOGI("net", "Hold BOOT now for network setup");
    // Track time independently of scheduling jitter.
    const int64_t start = esp_timer_get_time();
    // The pull-up keeps the released pin high.
    boot_button_t button = {0};
    do {
        err = sample_boot(&button, esp_timer_get_time() - start, !gpio_get_level(GPIO_NUM_35), enabled);
        if (err == ESP_ERR_NOT_FINISHED) vTaskDelay(pdMS_TO_TICKS(10));
    } while (err == ESP_ERR_NOT_FINISHED);
    if (err) {
        ESP_LOGE("net", "Release BOOT and reset");
        return err;
    }
    err = gpio_reset_pin(GPIO_NUM_35);
    network_state.setup_override = !err && button.requested;
    return err;
}

// Bring up common services, then the selected transport backend.
esp_err_t network_start(void)
{
    network_lock = xSemaphoreCreateMutex();
    if (!network_lock) return ESP_ERR_NO_MEM;
    network_storage = settings_load(&network_saved);
#if ADSB_HAS_ETH
    network_load_ethernet();
#endif
#if CONFIG_ESP_HOSTED_ENABLED
    // Advertise the board's radio even when it stays off for this boot.
    strcpy(network_state.coprocessor_target, CONFIG_ESP_HOSTED_IDF_SLAVE_TARGET);
    network_wifi_load_band();
#endif
    startup_begin(network_storage);
    if (network_storage) snprintf(network_state.error, sizeof(network_state.error), "Storage: %s. Settings are read-only.", esp_err_to_name(network_storage));
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(mdns_init());
    // Never drive TXD1 if the button failed to release.
    esp_err_t err = setup_requested();
    if (err && err != ESP_ERR_TIMEOUT) return err;
#if ADSB_HAS_ETH
    // Share an unsaved default across boot modes when the board supplies an Ethernet MAC.
    const bool default_name = !*network_saved.hostname;
    // Never use an invalid address to generate a name.
    uint8_t mac[6];
    if (default_name && !esp_read_mac(mac, ESP_MAC_ETH) && !(mac[0] & 1) && memcmp(mac, (uint8_t[6]){0}, 6))
        snprintf(network_saved.hostname, sizeof(network_saved.hostname), "adsb-p4-%02x%02x", mac[4], mac[5]);
#if CONFIG_ESP_HOSTED_ENABLED
    if (!err && !network_state.setup_override) {
        err = network_eth_start(default_name);
        if (err && (err != ESP_ERR_NOT_FOUND || *network_state.transport)) return err;
    }
#else
    if (!err) {
        err = network_eth_start(default_name);
        if (err) return err;
    } else {
        strcpy(network_state.transport, "ethernet");
        strcpy(network_state.error, "Release BOOT and reset");
        network_state.configured = true;
    }
#endif
#endif
#if CONFIG_ESP_HOSTED_ENABLED
    if (!*network_state.transport) {
        err = network_wifi_start();
        if (err) return err;
    }
#endif
    return xTaskCreate(manage, "network", 6144, NULL, 4, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
