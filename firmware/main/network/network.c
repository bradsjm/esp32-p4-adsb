#include "network.h"
#include "health.h"
#include "web.h"
#include "esp_hosted.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "esp_log.h"
#include "mdns.h"
#include "lwip/ip4_addr.h"
#include "freertos/semphr.h"
#include <string.h>
#include <stdatomic.h>

// Serialize management requests with radio transitions, never with event callbacks.
static SemaphoreHandle_t lock;
// Interfaces persist across station restarts.
static esp_netif_t *sta, *ap;
// Public state and the last confirmed record.
static network_t state;
// Only the manager and confirmation path touch credentials.
static settings_t saved = {.version = SETTINGS_VERSION, .device_name = "ADS-B receiver"}, candidate;
// Refuse replacement of unreadable records.
static esp_err_t storage;
// The event loop signals a fresh DHCP lease without taking the manager lock.
static atomic_bool leased;
// Separate event generation from the last verified generation to reject racing link loss.
static atomic_uint generation = 1, verified;
// Preserve link evidence even after the manager reconnects to the same address.
static atomic_uint disconnects, disconnect_reason;

// A stale DHCP event must not revive an old TCP session.
unsigned network_lease(void)
{
    // Read the verified token before checking for a newer event.
    const unsigned token = verified;
    return token == generation ? token : 0;
}
// Monotonic deadlines in microseconds.
static int64_t switch_at, expires, started, offline, retry_at;
// Delay in seconds between saved station retries.
static unsigned backoff = 1;
// Retry failed radio transitions independently of station association.
static bool restoring, reopen;
// Limit management retries even while the station is offline.
static int64_t mode_retry;
// Cap retry delays at the station retry ceiling.
static unsigned mode_delay = 1;

// Schedule the next failed mode change without aborting the receiver.
static void defer_mode(int64_t now)
{
    mode_retry = now + mode_delay * 1000000LL;
    mode_delay = mode_delay < 16 ? mode_delay * 2 : 30;
}
// Shared setup and recovery profile.
static wifi_config_t hotspot = {.ap = {.password = "987654321", .max_connection = 4, .authmode = WIFI_AUTH_WPA2_PSK}};

// Drop cached leases at the first indication of link loss.
static void event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        disconnect_reason = data ? ((wifi_event_sta_disconnected_t *)data)->reason : 0;
        disconnects++;
    }
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        leased = true;
        generation++;
    }
    if ((base == IP_EVENT && id == IP_EVENT_STA_LOST_IP) ||
        (base == WIFI_EVENT && (id == WIFI_EVENT_STA_DISCONNECTED || id == WIFI_EVENT_STA_STOP))) {
        leased = false;
        generation++;
    }
}

// Expose the active identity without the password.
static void identify(const settings_t *cfg)
{
    strcpy(state.name, cfg->device_name);
    strcpy(state.hostname, cfg->hostname);
    strcpy(state.ssid, cfg->wifi_ssid);
    state.configured = saved.wifi_ssid[0] != 0;
    state.ip[0] = 0;
    state.channel = 0;
}

// Restore setup access even when the proposed network uses a different band.
static esp_err_t setup_ap(void)
{
    if (state.ap) return ESP_OK;
    // Keep saved retries on 5 GHz even while the recovery hotspot runs.
    hotspot.ap.channel = state.configured ? 36 : 1;
    // First use can advertise on 2.4 GHz while scanning both bands.
    esp_err_t err = esp_wifi_set_band_mode(state.configured ? WIFI_BAND_MODE_5G_ONLY : WIFI_BAND_MODE_AUTO);
    if (!err) err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (!err) err = esp_wifi_set_config(WIFI_IF_AP, &hotspot);
    if (!err) {
        state.ap = true;
        if (!pd_net_dns_start(ap)) ESP_LOGW("net", "Use http://192.168.254.1 for setup");
    }
    return err;
}

// Start a new radio session so an old association cannot confirm a proposal.
static esp_err_t connect_to(const settings_t *cfg)
{
    pd_net_dns_stop();
    state.ap = false;
    identify(cfg);
    // Set the station profile while WiFi is stopped.
    wifi_config_t profile = {0};
    memcpy(profile.sta.ssid, cfg->wifi_ssid, strlen(cfg->wifi_ssid));
    strcpy((char *)profile.sta.password, cfg->wifi_password);
    profile.sta.threshold.authmode = *cfg->wifi_password ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
    // Stop first to release any previous lease and reset retry state.
    esp_err_t err = esp_wifi_stop();
    if (err == ESP_ERR_WIFI_NOT_STARTED) err = ESP_OK;
    leased = false;
    if (!err) err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (!err && *cfg->wifi_ssid) err = esp_wifi_set_config(WIFI_IF_STA, &profile);
    if (!err) err = esp_netif_set_hostname(sta, cfg->hostname);
    if (!err) err = mdns_hostname_set(cfg->hostname);
    if (!err) err = esp_wifi_start();
    if (!err && *cfg->wifi_ssid) err = esp_wifi_set_band_mode(WIFI_BAND_MODE_5G_ONLY);
    if (!err && *cfg->wifi_ssid) err = esp_wifi_connect();
    started = offline = esp_timer_get_time();
    retry_at = started + 1000000;
    backoff = 1;
    return err;
}

// Ignore stale driver events until the current AP and station address agree.
static bool refresh(void)
{
    // Get current link and address rather than trusting the cached event payload.
    wifi_ap_record_t link = {0};
    // The station must have a usable DHCP lease on the requested SSID.
    esp_netif_ip_info_t address;
    if (!leased || esp_netif_get_ip_info(sta, &address) || !address.ip.addr ||
        esp_wifi_sta_get_ap_info(&link) || link.primary <= 14 || strcmp((char *)link.ssid, state.ssid)) {
        state.channel = 0;
        state.ip[0] = 0;
        return false;
    }
    snprintf(state.ip, sizeof(state.ip), IPSTR, IP2STR(&address.ip));
    state.channel = link.primary;
    state.rssi = link.rssi;
    return true;
}

// Run the staged join once, then either keep it for confirmation or restore settings.
static void tick(int64_t now)
{
    if (restoring) {
        if (now < mode_retry) return;
        if (connect_to(&saved)) { defer_mode(now); return; }
        restoring = false;
        reopen = true;
        mode_retry = 0;
        mode_delay = 1;
    }
    if (state.stage && switch_at) {
        if (now < switch_at) return;
        switch_at = 0;
        if (connect_to(&candidate) == ESP_OK) return;
        expires = now;
    }
    // Publish only the station generation examined by refresh.
    const unsigned token = generation;
    // Staged credentials are not a confirmed route.
    bool online = refresh();
    if (!online && verified == token) generation++;
    verified = online && !state.stage ? token : 0;
    if (state.stage) {
        if (now < expires && (online || now - started < 30000000)) return;
        strcpy(state.error, online ? "Confirmation expired. Previous settings restored." : "No 5 GHz connection. Check the network and password.");
        state.stage = 0;
        memset(&candidate, 0, sizeof(candidate));
        restoring = true;
        mode_retry = 0;
        mode_delay = 1;
    } else if (online) {
        offline = 0;
        backoff = 1;
        reopen = false;
        if (state.ap && now >= mode_retry) {
            if (esp_wifi_set_mode(WIFI_MODE_STA)) { defer_mode(now); return; }
            pd_net_dns_stop();
            state.ap = false;
            if (esp_wifi_set_band_mode(WIFI_BAND_MODE_5G_ONLY)) {
                restoring = true;
                defer_mode(now);
            } else { mode_retry = 0; mode_delay = 1; }
        }
    } else {
        if ((reopen || (state.configured && offline && now - offline >= 60000000)) && !state.ap && now >= mode_retry) {
            if (setup_ap()) defer_mode(now);
            else { reopen = false; mode_retry = 0; mode_delay = 1; }
        }
        if (!state.configured) return;
        if (!offline) {
            offline = now;
            retry_at = now + 1000000;
        }
        if (now >= retry_at) {
            esp_wifi_connect();
            retry_at = now + backoff * 1000000LL;
            backoff = backoff < 16 ? backoff * 2 : 30;
        }
    }
}

// Keep HTTP and event handlers free of retry loops.
static void manage(void *arg)
{
    for (;;) {
        xSemaphoreTake(lock, portMAX_DELAY);
        tick(esp_timer_get_time());
        xSemaphoreGive(lock);
        progress_bus.events[NETWORK_TICK]++;
        web_probe();
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

// A blocked scan must not delay the rollback deadline or trip the watchdog.
bool network_healthy(void)
{
    // The C5 identity is immutable after startup. A staged network has no verified lease.
    return network_lease() != 0 && state.c5[0];
}

// Return a coherent snapshot from the network manager.
network_t network_status(void)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    // Keep the radio lock only for the copy.
    network_t copy = state;
    copy.disconnects = disconnects;
    copy.reason = disconnect_reason;
    copy.generation = generation;
    xSemaphoreGive(lock);
    return copy;
}

// Reserve a proposal until the HTTP response has been sent.
esp_err_t network_stage(const settings_t *cfg, uint32_t *id)
{
    if (storage) return ESP_FAIL;
    if (!settings_valid(cfg)) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(lock, portMAX_DELAY);
    if (state.stage || restoring) {
        xSemaphoreGive(lock);
        return ESP_ERR_INVALID_STATE;
    }
    verified = 0;
    generation++;
    reopen = false;
    mode_retry = 0;
    mode_delay = 1;
    candidate = *cfg;
    state.error[0] = 0;
    state.ip[0] = 0;
    switch_at = INT64_MAX;
    *id = state.stage = esp_random() | 1;
    xSemaphoreGive(lock);
    return ESP_OK;
}

// Allow the response to leave the radio before changing networks.
void network_join(void)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    switch_at = esp_timer_get_time() + 750000;
    expires = switch_at + 180000000;
    xSemaphoreGive(lock);
}

// Only persist a live proposal reached through its new station address.
esp_err_t network_confirm(uint32_t id, const char *local)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    // A stale browser must not save a different pending network.
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (id && id == state.stage && !switch_at && refresh() && !strcmp(local, state.ip) && esp_timer_get_time() < expires) {
        err = settings_save(&candidate);
        if (!err) {
            saved = candidate;
            state.configured = true;
            state.stage = 0;
            memset(&candidate, 0, sizeof(candidate));
        }
    }
    xSemaphoreGive(lock);
    return err;
}

// Keep scans and radio changes mutually exclusive.
esp_err_t network_scan(wifi_ap_record_t *records, uint16_t *count)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    // Request a bounded result set from the coprocessor.
    esp_err_t err = state.stage ? ESP_ERR_INVALID_STATE : esp_wifi_scan_start(NULL, true);
    if (!err) err = esp_wifi_scan_get_ap_records(count, records);
    xSemaphoreGive(lock);
    return err;
}

// Bring up the hosted C5 before advertising the management service.
esp_err_t network_start(void)
{
    lock = xSemaphoreCreateMutex();
    if (!lock) return ESP_ERR_NO_MEM;
    storage = settings_load(&saved);
    if (storage) snprintf(state.error, sizeof(state.error), "Storage: %s. Settings are read-only.", esp_err_to_name(storage));
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    sta = esp_netif_create_default_wifi_sta();
    ap = esp_netif_create_default_wifi_ap();
    if (!sta || !ap) return ESP_ERR_NO_MEM;
    // Panda setup subnet and DHCP gateway.
    esp_netif_ip_info_t info = {0};
    IP4_ADDR(&info.ip, 192,168,254,1);
    info.gw = info.ip;
    IP4_ADDR(&info.netmask, 255,255,255,0);
    ESP_ERROR_CHECK(esp_netif_dhcps_stop(ap));
    ESP_ERROR_CHECK(esp_netif_set_ip_info(ap, &info));
    // Panda's DHCP option 6 offer flag (OFFER_DNS in lwIP).
    uint8_t offer = 0x02;
    // Send setup clients to the local captive DNS responder.
    esp_netif_dns_info_t dns = {.ip = {.type = ESP_IPADDR_TYPE_V4, .u_addr.ip4 = info.ip}};
    ESP_ERROR_CHECK(esp_netif_dhcps_option(ap, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER, &offer, sizeof(offer)));
    ESP_ERROR_CHECK(esp_netif_set_dns_info(ap, ESP_NETIF_DNS_MAIN, &dns));
    ESP_ERROR_CHECK(esp_netif_dhcps_start(ap));
    // Keep the C5 credential store disabled.
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    init.nvs_enable = false;
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    // Use the hosted station MAC, not a synthetic P4 address.
    uint8_t mac[6];
    ESP_ERROR_CHECK(esp_wifi_get_mac(WIFI_IF_STA, mac));
    snprintf(state.hotspot, sizeof(state.hotspot), "ADSB-P4-%02X%02X", mac[4], mac[5]);
    strcpy((char *)hotspot.ap.ssid, state.hotspot);
    if (!*saved.hostname) snprintf(saved.hostname, sizeof(saved.hostname), "adsb-p4-%02x%02x", mac[4], mac[5]);
    // Report the peer version, not the build dependency version.
    esp_hosted_coprocessor_fwver_t ver;
    if (!esp_hosted_get_coprocessor_fwversion(&ver))
        snprintf(state.c5, sizeof(state.c5), "%lu.%lu.%lu", (unsigned long)ver.major1, (unsigned long)ver.minor1, (unsigned long)ver.patch1);
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, event, NULL));
    ESP_ERROR_CHECK(mdns_init());
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(connect_to(&saved));
    if (!state.configured) ESP_ERROR_CHECK(setup_ap());
    return xTaskCreate(manage, "network", 6144, NULL, 4, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
