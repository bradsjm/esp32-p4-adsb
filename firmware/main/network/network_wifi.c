#include "network_wifi.h"
#include "network_internal.h"
#include "esp_hosted.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "esp_log.h"
#include "mdns.h"
#include "lwip/ip4_addr.h"
#include <string.h>

// Interfaces persist across station restarts.
static esp_netif_t *sta, *ap;
// The record proposed by network_stage until confirmation or expiry.
static settings_t candidate;
// Monotonic deadlines in microseconds.
static int64_t switch_at, expires, started, offline, retry_at;
#if CONFIG_SLAVE_SOC_WIFI_SUPPORT_5G
// Prefer 5 GHz at boot until a sustained outage or an explicit network change or scan.
static bool prefer_5g;
#endif
// Track association without a synchronous C5 query while waiting for DHCP.
static atomic_bool associated;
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
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) associated = true;
    if (base == WIFI_EVENT && (id == WIFI_EVENT_STA_DISCONNECTED || id == WIFI_EVENT_STA_STOP))
        associated = false;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        network_disconnect_reason = data ? ((wifi_event_sta_disconnected_t *)data)->reason : 0;
        network_disconnects++;
    }
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) network_lease_acquired();
    if ((base == IP_EVENT && id == IP_EVENT_STA_LOST_IP) ||
        (base == WIFI_EVENT && (id == WIFI_EVENT_STA_DISCONNECTED || id == WIFI_EVENT_STA_STOP)))
        network_lease_lost();
}

// Restore setup access on the startup channel. Association may move the shared radio later.
static esp_err_t setup_ap(void)
{
    if (network_state.ap) return ESP_OK;
    // Request channel 1. APSTA may follow the station to another channel.
    hotspot.ap.channel = 1;
    // Setup and fallback both enter APSTA after automatic band selection.
    esp_err_t err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (!err) err = esp_wifi_set_config(WIFI_IF_AP, &hotspot);
    if (!err) {
        network_state.ap = true;
        if (!pd_net_dns_start(ap)) ESP_LOGW("net", "Use http://192.168.254.1 for setup");
    }
    return err;
}

// Start a new radio session so an old association cannot confirm a proposal.
static esp_err_t connect_to(const settings_t *cfg)
{
    pd_net_dns_stop();
    network_state.ap = false;
    network_identify(cfg);
    // Set the station profile while WiFi is stopped.
    wifi_config_t profile = {0};
    memcpy(profile.sta.ssid, cfg->wifi_ssid, strlen(cfg->wifi_ssid));
    strcpy((char *)profile.sta.password, cfg->wifi_password);
    profile.sta.threshold.authmode = *cfg->wifi_password ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
    // Stop first to release any previous lease and reset retry state.
    esp_err_t err = esp_wifi_stop();
    if (err == ESP_ERR_WIFI_NOT_STARTED) err = ESP_OK;
    network_leased = false;
    if (!err) err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (!err && *cfg->wifi_ssid) err = esp_wifi_set_config(WIFI_IF_STA, &profile);
    if (!err) err = esp_netif_set_hostname(sta, cfg->hostname);
    if (!err) err = mdns_hostname_set(cfg->hostname);
    if (!err) err = esp_wifi_start();
#if CONFIG_SLAVE_SOC_WIFI_SUPPORT_5G
    // Proposals and recovery must also work on networks that only offer 2.4 GHz.
    if (!err) err = esp_wifi_set_band_mode(prefer_5g ? WIFI_BAND_MODE_5G_ONLY : WIFI_BAND_MODE_AUTO);
#endif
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
    // Sample the generation so a racing loss cannot publish an old address.
    const unsigned token = network_generation;
    network_state.link = associated;
    if (!network_leased || esp_netif_get_ip_info(sta, &address) || !address.ip.addr ||
        esp_wifi_sta_get_ap_info(&link) || strcmp((char *)link.ssid, network_state.ssid) ||
        network_generation != token) {
        network_state.channel = 0;
        network_state.ip[0] = 0;
        return false;
    }
    snprintf(network_state.ip, sizeof(network_state.ip), IPSTR, IP2STR(&address.ip));
    network_state.channel = link.primary;
    network_state.rssi = link.rssi;
    return true;
}

// Run the staged join once, then either keep it for confirmation or restore settings.
void network_backend_tick(int64_t now)
{
    if (restoring) {
        if (now < mode_retry) return;
        if (connect_to(&network_saved)) { defer_mode(now); return; }
        restoring = false;
        reopen = true;
        mode_retry = 0;
        mode_delay = 1;
    }
    if (network_state.stage && switch_at) {
        if (now < switch_at) return;
        switch_at = 0;
#if CONFIG_SLAVE_SOC_WIFI_SUPPORT_5G
        prefer_5g = false;
#endif
        if (connect_to(&candidate) == ESP_OK) return;
        expires = now;
    }
    // Publish only the station generation examined by refresh.
    const unsigned token = network_generation;
    // Staged credentials are not a confirmed route.
    bool online = refresh();
    if (!online && network_verified == token) network_generation++;
    network_verified = online && !network_state.stage ? token : 0;
    network_published = online ? token : 0;
    if (network_state.stage) {
        if (now < expires && (online || now - started < 30000000)) return;
        strcpy(network_state.error, online ? "Confirmation expired. Previous settings restored." : "No connection. Check the network and password.");
        network_state.stage = 0;
        memset(&candidate, 0, sizeof(candidate));
        restoring = true;
        mode_retry = 0;
        mode_delay = 1;
    } else if (online) {
        offline = 0;
        backoff = 1;
        reopen = false;
        if (network_state.ap && now >= mode_retry) {
            if (esp_wifi_set_mode(WIFI_MODE_STA)) { defer_mode(now); return; }
            pd_net_dns_stop();
            network_state.ap = false;
            // The automatic band selection from connect_to() stays in effect.
            mode_retry = 0;
            mode_delay = 1;
        }
    } else {
#if CONFIG_SLAVE_SOC_WIFI_SUPPORT_5G
        if (prefer_5g && offline && now - offline >= 15000000) {
            // Restart the station to retire any pending join. Keep the original hotspot deadline.
            const int64_t outage = offline;
            prefer_5g = false;
            if (connect_to(&network_saved)) {
                restoring = true;
                defer_mode(now);
            }
            offline = outage;
            return;
        }
#endif
        if ((reopen || (network_state.configured && offline && now - offline >= 60000000)) && !network_state.ap && now >= mode_retry) {
            if (setup_ap()) defer_mode(now);
            else { reopen = false; mode_retry = 0; mode_delay = 1; }
        }
        if (!network_state.configured) return;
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

// Reserve a proposal until the HTTP response has been sent.
esp_err_t network_stage(const settings_t *cfg, uint32_t *id)
{
    if (network_storage) return ESP_FAIL;
    // A Wi-Fi proposal always names a network. Identity-only records only load.
    if (!cfg->wifi_ssid[0] || !settings_valid(cfg)) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(network_lock, portMAX_DELAY);
    if (network_state.stage || restoring) {
        xSemaphoreGive(network_lock);
        return ESP_ERR_INVALID_STATE;
    }
    network_verified = 0;
    network_generation++;
    reopen = false;
    mode_retry = 0;
    mode_delay = 1;
    candidate = *cfg;
    network_state.error[0] = 0;
    network_state.ip[0] = 0;
    switch_at = INT64_MAX;
    *id = network_state.stage = esp_random() | 1;
    xSemaphoreGive(network_lock);
    return ESP_OK;
}

// Allow the response to leave the radio before changing networks.
void network_join(void)
{
    xSemaphoreTake(network_lock, portMAX_DELAY);
    switch_at = esp_timer_get_time() + 750000;
    expires = switch_at + 180000000;
    xSemaphoreGive(network_lock);
}

// Only persist a live proposal reached through its new station address.
esp_err_t network_confirm(uint32_t id, const char *local)
{
    xSemaphoreTake(network_lock, portMAX_DELAY);
    // A stale browser must not save a different pending network.
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (id && id == network_state.stage && !switch_at && refresh() && !strcmp(local, network_state.ip) && esp_timer_get_time() < expires) {
        err = settings_save(&candidate);
        if (!err) {
            network_saved = candidate;
            network_state.configured = true;
            // Publish the persisted hostname with the confirmed record.
            strcpy(network_state.saved_hostname, candidate.hostname);
            network_state.stage = 0;
            memset(&candidate, 0, sizeof(candidate));
        }
    }
    xSemaphoreGive(network_lock);
    return err;
}

// Keep scans and radio changes mutually exclusive.
esp_err_t network_scan(wifi_ap_record_t *records, uint16_t *count)
{
    xSemaphoreTake(network_lock, portMAX_DELAY);
    // A staged connection owns the radio until confirmation or expiry.
    esp_err_t err = network_state.stage ? ESP_ERR_INVALID_STATE : ESP_OK;
#if CONFIG_SLAVE_SOC_WIFI_SUPPORT_5G
    // End the startup preference so the picker can discover networks on both bands.
    if (!err && prefer_5g) {
        err = esp_wifi_set_band_mode(WIFI_BAND_MODE_AUTO);
        if (!err) prefer_5g = false;
    }
#endif
    if (!err) err = esp_wifi_scan_start(NULL, true);
    if (!err) err = esp_wifi_scan_get_ap_records(count, records);
    xSemaphoreGive(network_lock);
    return err;
}

// Bring up the hosted radio before advertising the management service.
esp_err_t network_backend_start(void)
{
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
    // Keep the coprocessor credential store disabled.
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    init.nvs_enable = false;
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    // Use the hosted station MAC, not a synthetic P4 address.
    uint8_t mac[6];
    ESP_ERROR_CHECK(esp_wifi_get_mac(WIFI_IF_STA, mac));
    snprintf(network_state.mac, sizeof(network_state.mac), MACSTR, MAC2STR(mac));
    snprintf(network_state.hotspot, sizeof(network_state.hotspot), "ADSB-P4-%02X%02X", mac[4], mac[5]);
    strcpy((char *)hotspot.ap.ssid, network_state.hotspot);
    if (!*network_saved.hostname) snprintf(network_saved.hostname, sizeof(network_saved.hostname), "adsb-p4-%02x%02x", mac[4], mac[5]);
    strcpy(network_state.transport, "wifi");
#ifdef CONFIG_ESP_HOSTED_IDF_SLAVE_TARGET
    strcpy(network_state.coprocessor_target, CONFIG_ESP_HOSTED_IDF_SLAVE_TARGET);
#endif
    // Report the peer version, not the build dependency version.
    esp_hosted_coprocessor_fwver_t ver;
    if (!esp_hosted_get_coprocessor_fwversion(&ver))
        snprintf(network_state.c5, sizeof(network_state.c5), "%lu.%lu.%lu", (unsigned long)ver.major1, (unsigned long)ver.minor1, (unsigned long)ver.patch1);
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, event, NULL));
    ESP_ERROR_CHECK(esp_wifi_start());
#if CONFIG_SLAVE_SOC_WIFI_SUPPORT_5G
    // First-time setup must see both bands immediately.
    prefer_5g = network_saved.wifi_ssid[0] != 0;
    // A synchronous failure must not prevent the normal dual-band startup attempt.
    if (prefer_5g && connect_to(&network_saved) == ESP_OK) return ESP_OK;
    prefer_5g = false;
#endif
    ESP_ERROR_CHECK(connect_to(&network_saved));
    if (!network_state.configured) ESP_ERROR_CHECK(setup_ap());
    return ESP_OK;
}
