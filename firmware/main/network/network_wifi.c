#include "network_wifi.h"
#include "network_internal.h"
#include "esp_hosted.h"
#include "ota.h"
#include "startup.h"
#include <stdlib.h>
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
// Prefer 5 GHz when its signal is within this many dB of 2.4 GHz.
#define BAND_BIAS_DB 10
// Track association without a synchronous C5 query while waiting for DHCP.
static atomic_bool associated;
// Signal scan completion without taking the network manager lock.
static atomic_int scan_result;
// Compare scan records with the latest verified station association.
static uint8_t link_bssid[6];
// Do not initiate a handover across different security modes.
static wifi_auth_mode_t link_auth;
// Remember which sustained signal threshold triggered a handover.
static bool critical_link;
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
    if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE)
        scan_result = data && !((wifi_event_sta_scan_done_t *)data)->status ? 1 : -1;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) startup_note(START_STA, 0, NULL);
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_STOP) startup_note(STOP_STA, 0, NULL);
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        associated = true;
        // Capture the AP before DHCP or verification can fail.
        const wifi_event_sta_connected_t *link = data;
        if (link) startup_note(ASSOCIATED, link->channel, link->bssid);
    }
    if (base == WIFI_EVENT && (id == WIFI_EVENT_STA_DISCONNECTED || id == WIFI_EVENT_STA_STOP))
        associated = false;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        network_disconnect_reason = data ? ((wifi_event_sta_disconnected_t *)data)->reason : 0;
        network_disconnects++;
    }
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        network_lease_acquired();
        // Record delivery to the host independently of lease validation.
        const ip_event_got_ip_t *ip = data;
        if (ip) startup_note(GOT_ADDRESS, ip->ip_info.ip.addr, NULL);
    }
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

// Capture the Hosted return code without changing the normal retry schedule.
static esp_err_t join_station(void)
{
    // A successful request does not imply a station event or an address.
    const esp_err_t err = esp_wifi_connect();
    startup_note(JOIN_REQUEST, err, NULL);
    return err;
}

// Read the modem setting from the coprocessor rather than inferring it from the request.
static const char *modem_mode(esp_err_t *error)
{
    // Ignore the returned value on a failed RPC.
    wifi_ps_type_t mode;
    *error = esp_wifi_get_ps(&mode);
    if (*error) return "";
    switch (mode) {
        case WIFI_PS_NONE: return "none";
        case WIFI_PS_MIN_MODEM: return "min_modem";
        case WIFI_PS_MAX_MODEM: return "max_modem";
        default: return "unknown";
    }
}

// Start a new radio session so an old association cannot confirm a proposal.
static esp_err_t connect_to(const settings_t *cfg, bool restart)
{
    pd_net_dns_stop();
    network_state.ap = false;
    network_identify(cfg);
    // Set the station profile while WiFi is stopped.
    wifi_config_t profile = {0};
    memcpy(profile.sta.ssid, cfg->wifi_ssid, strlen(cfg->wifi_ssid));
    strcpy((char *)profile.sta.password, cfg->wifi_password);
    profile.sta.threshold.authmode = *cfg->wifi_password ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
    // Leave BSSID and channel unset so every join ranks the full SSID.
    profile.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    profile.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
#if CONFIG_SLAVE_SOC_WIFI_SUPPORT_5G
    profile.sta.threshold.rssi_5g_adjustment = BAND_BIAS_DB;
#endif
    // Only handovers have a previous session. A late Hosted stop can mask the next start.
    esp_err_t err = restart ? esp_wifi_stop() : ESP_OK;
    if (err == ESP_ERR_WIFI_NOT_STARTED) err = ESP_OK;
    network_leased = false;
    if (!err) err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (!err && *cfg->wifi_ssid) err = esp_wifi_set_config(WIFI_IF_STA, &profile);
    if (!err) err = esp_netif_set_hostname(sta, cfg->hostname);
    if (!err) err = mdns_hostname_set(cfg->hostname);
    if (!err) err = esp_wifi_start();
#if CONFIG_SLAVE_SOC_WIFI_SUPPORT_5G
    if (!err) err = esp_wifi_set_band_mode(WIFI_BAND_MODE_AUTO);
#endif
    // Keep power policy failures separate from association and recovery.
    network_state.ps_before = network_state.ps_effective = NULL;
    if (!err) {
        network_state.ps_before = modem_mode(&network_state.ps_before_error);
        network_state.ps_set_error = esp_wifi_set_ps(WIFI_PS_NONE);
        network_state.ps_effective = modem_mode(&network_state.ps_read_error);
    }
    if (!err && *cfg->wifi_ssid) err = join_station();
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
    // Keep the original short-circuit order so diagnostics issue no additional RPCs.
    esp_err_t err = ESP_OK;
    // Distinguish a missing DHCP event from a rejected lease.
    startup_check_t check = LEASE_OK;
    if (!network_leased) check = WAIT_LEASE;
    else if ((err = esp_netif_get_ip_info(sta, &address))) check = READ_ADDRESS;
    else if (!address.ip.addr) check = NO_ADDRESS;
    else if ((err = esp_wifi_sta_get_ap_info(&link))) check = READ_AP;
    else if (strcmp((char *)link.ssid, network_state.ssid)) check = WRONG_SSID;
    else if (network_generation != token) check = LEASE_CHANGED;
    startup_check(check, err);
    if (check != LEASE_OK) {
        network_state.channel = 0;
        network_state.ip[0] = 0;
        return false;
    }
    snprintf(network_state.ip, sizeof(network_state.ip), IPSTR, IP2STR(&address.ip));
    memcpy(link_bssid, link.bssid, sizeof(link_bssid));
    link_auth = link.authmode;
    snprintf(network_state.bssid, sizeof(network_state.bssid), MACSTR, MAC2STR(link.bssid));
    network_state.channel = link.primary;
    network_state.rssi = link.rssi;
    return true;
}

// Require sustained weakness on one verified lease, not just an isolated low sample.
static bool weak_link(int64_t now, unsigned token)
{
    // Restart the exponential average and both timers after a link change or sampling gap.
    static unsigned sampled;
    // Track uninterrupted evidence independently for each threshold.
    static int64_t last, weak, critical;
    // Keep fractional dBm between samples to avoid integer rounding stalls.
    static float average;
    if (sampled != token || now - last > 2000000) {
        sampled = token;
        average = network_state.rssi;
        weak = critical = 0;
    }
    last = now;
    average += (network_state.rssi - average) / 4;
    network_state.smooth_rssi = (int)(average - 0.5f);
    if (average >= -75 || network_state.rssi >= -75) weak = 0;
    else if (!weak) weak = now;
    if (average >= -82 || network_state.rssi >= -82) critical = 0;
    else if (!critical) critical = now;
    critical_link = critical && now - critical >= 5000000;
    return critical_link || (weak && now - weak >= 15000000);
}

// Compare actual signal improvement before applying the driver's band preference.
static bool better_ap(void)
{
    // Bound the response and keep radio records off the manager stack.
    uint16_t count = 24;
    // The driver returns the strongest records first.
    wifi_ap_record_t *records = calloc(count, sizeof(*records));
    if (!records || esp_wifi_scan_get_ap_records(&count, records)) {
        esp_wifi_clear_ap_list();
        free(records);
        return false;
    }
    // Require improvement over both the latest sample and the filtered baseline.
    const int baseline = network_state.rssi > network_state.smooth_rssi ? network_state.rssi : network_state.smooth_rssi;
    // Use the same 5 GHz tie break as the station, but never relax the raw gain requirement.
    int best = -128;
    for (unsigned i = 0; i < count; i++) {
        // Only compare compatible radios from this network.
        const wifi_ap_record_t *ap_record = &records[i];
        if (strcmp((char *)ap_record->ssid, network_state.ssid) || ap_record->authmode != link_auth ||
            !memcmp(ap_record->bssid, link_bssid, sizeof(link_bssid)) || ap_record->rssi >= 0) continue;
        // A 5 GHz radio wins a tie at the configured band margin.
        const int score = ap_record->rssi + (ap_record->primary > 14 ? BAND_BIAS_DB : 0);
        if (score < best || (score == best && ap_record->primary <= 14)) continue;
        best = score;
        network_state.roam_rssi = ap_record->rssi;
        snprintf(network_state.roam_candidate, sizeof(network_state.roam_candidate), MACSTR, MAC2STR(ap_record->bssid));
    }
    free(records);
    return *network_state.roam_candidate && network_state.roam_rssi >= -70 &&
        network_state.roam_rssi >= baseline + 10 && best > baseline + (network_state.channel > 14 ? BAND_BIAS_DB : 0);
}

// Serialize discovery with manual scans, setup and OTA. Never wait for scan completion here.
static void roam(int64_t now, unsigned token, bool online)
{
    // The triggering generation owns scan results until a disconnect or timeout.
    static unsigned source;
    // Keep the trigger that started discovery even if the signal changes during the scan.
    static bool scan_critical;
    // Separate scan and handover deadlines from the next permitted attempt.
    static int64_t scan_until, join_until, next_scan;
    // Publish a filtered signal only when this tick samples the current lease.
    network_state.smooth_rssi = 0;
    // An unrestricted native join succeeds only on a verified change of radio.
    if (join_until) {
        if (online && token != source) {
            if (strcmp(network_state.bssid, network_state.roam_from)) {
                network_state.roam_successes++;
                next_scan = now + 300000000;
            } else network_state.roam_failures++;
        } else if (now >= join_until) network_state.roam_failures++;
        else return;
        join_until = 0;
        network_state.roaming = false;
    }
    // A recovered signal or a changed lease invalidates a pending decision.
    const bool eligible = online && !network_state.ap && !boot_locked() && !boot_recovery() &&
        weak_link(now, token) && network_lease() == token;
    if (scan_until) {
        // The event callback only publishes completion; the manager owns the scan list.
        const int result = scan_result;
        if (!result && eligible && token == source && now < scan_until) return;
        scan_until = 0;
        network_state.roaming = false;
        next_scan = now + 120000000;
        if (result != 1 || !eligible || token != source) {
            if (!result) esp_wifi_scan_stop();
            esp_wifi_clear_ap_list();
            return;
        }
        if (!better_ap() || network_lease() != source || boot_locked()) return;
        strcpy(network_state.roam_from, network_state.bssid);
        network_state.roam_critical = scan_critical;
        // Leave the profile unrestricted so a vanished candidate cannot strand the station.
        if (esp_wifi_disconnect()) { network_state.roam_failures++; return; }
        network_state.roaming = true;
        join_until = now + 30000000;
        return;
    }
    if (!eligible || now < next_scan) return;
    // Request only the saved SSID and allow the driver to return to the home channel.
    wifi_scan_config_t scan = {.ssid = (uint8_t *)network_state.ssid, .show_hidden = true};
    network_state.roam_candidate[0] = 0;
    network_state.roam_scan_s = now / 1000000;
    network_state.roam_scans++;
    scan_result = 0;
    source = token;
    scan_critical = critical_link;
    if (esp_wifi_scan_start(&scan, false)) { next_scan = now + 120000000; return; }
    scan_until = now + 15000000;
    network_state.roaming = true;
}

// Run the staged join once, then either keep it for confirmation or restore settings.
void network_backend_tick(int64_t now)
{
    if (restoring) {
        if (now < mode_retry) return;
        if (connect_to(&network_saved, true)) { defer_mode(now); return; }
        restoring = false;
        reopen = true;
        mode_retry = 0;
        mode_delay = 1;
    }
    if (network_state.stage && switch_at) {
        if (now < switch_at) return;
        switch_at = 0;
        if (connect_to(&candidate, true) == ESP_OK) return;
        expires = now;
    }
    // Publish only the station generation examined by refresh.
    const unsigned token = network_generation;
    // Staged credentials are not a confirmed route.
    bool online = refresh();
    if (!online && network_verified == token) network_generation++;
    network_verified = online && !network_state.stage ? token : 0;
    network_published = online ? token : 0;
    if (!network_state.stage) roam(now, token, online);
    else network_state.smooth_rssi = 0;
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
        if ((reopen || (network_state.configured && offline && now - offline >= 60000000)) && !network_state.ap && now >= mode_retry) {
            if (setup_ap()) defer_mode(now);
            else { reopen = false; mode_retry = 0; mode_delay = 1; }
        }
        if (!network_state.configured) return;
        if (!offline) {
            offline = now;
            // Rejoin on the first tick after an intentional disconnect.
            retry_at = network_state.roaming ? now : now + 1000000;
        }
        if (now >= retry_at) {
            join_station();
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
    if (network_state.stage || restoring || network_state.roaming) {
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
    esp_err_t err = network_state.stage || network_state.roaming ? ESP_ERR_INVALID_STATE : ESP_OK;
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
    // Configure the saved profile before the only station start on this boot.
    ESP_ERROR_CHECK(connect_to(&network_saved, false));
    if (!network_state.configured) ESP_ERROR_CHECK(setup_ap());
    return ESP_OK;
}
