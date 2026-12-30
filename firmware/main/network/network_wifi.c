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
// Band policy names published as stable literals in snapshots.
enum { BAND_AUTO, BAND_PREFER_5, BAND_PREFER_24, BAND_ONLY_5, BAND_ONLY_24, BAND_MODES };
static const char *const band_names[BAND_MODES] = {"auto", "prefer_5", "prefer_24", "only_5", "only_24"}; // Policy names by mode index.
// Saved policy and the policy of an active band-only stage.
static int saved_band = BAND_AUTO, candidate_band = BAND_AUTO; // Indexes into band_names.
// True only while the active stage changes the band and reuses saved credentials.
static bool band_stage; // Selects candidate_band while a band-only stage is pending.
// Preferred-band attempts allow either band after 15 seconds offline.
#define BAND_PREFER_US 15000000LL // Preferred-band phase duration in microseconds.
static bool prefer_either, prefer_restart; // Second-phase state and pending fallback restart.
static int64_t prefer_until; // Monotonic deadline for the preferred-only phase.

// Schedule the next failed mode change without aborting the receiver.
static void defer_mode(int64_t now)
{
    mode_retry = now + mode_delay * 1000000LL;
    mode_delay = mode_delay < 16 ? mode_delay * 2 : 30;
}

#if CONFIG_SLAVE_SOC_WIFI_SUPPORT_5G
// Find a policy literal accepted by the settings API.
static int band_index(const char *name)
{
    if (!name) return -1;
    for (int i = 0; i < BAND_MODES; i++)
        if (!strcmp(name, band_names[i])) return i;
    return -1;
}
#endif

// Use the staged band policy only during a band-only proposal.
static int active_band(void)
{
    // Keep the setup radio unrestricted until a station has credentials to try.
    if (!network_state.stage && !network_saved.wifi_ssid[0]) return BAND_AUTO;
    return band_stage ? candidate_band : saved_band;
}

// Prefer policies start on one band and later allow either.
static bool band_prefers(int policy)
{
    return policy == BAND_PREFER_5 || policy == BAND_PREFER_24;
}

// Check a channel against the active policy and preference phase.
static bool band_allowed(int policy, bool either, int channel)
{
    switch (policy) {
        case BAND_ONLY_5: return channel > 14;
        case BAND_ONLY_24: return channel > 0 && channel <= 14;
        case BAND_PREFER_5: return either || channel > 14;
        case BAND_PREFER_24: return either || (channel > 0 && channel <= 14);
        default: return true;
    }
}

// Limit a scan request to an exclusive policy band even when the AP needs AUTO.
static void restrict_scan(wifi_scan_config_t *scan, int policy)
{
    if (policy == BAND_ONLY_5) {
        // Bypass 2.4 GHz and scan all 5 GHz channel bits.
        scan->channel_bitmap.ghz_2_channels = 1;
        scan->channel_bitmap.ghz_5_channels = 0x1FFFFFFE;
    } else if (policy == BAND_ONLY_24) {
        // Scan all 2.4 GHz channel bits and bypass 5 GHz.
        scan->channel_bitmap.ghz_2_channels = 0x7FFE;
        scan->channel_bitmap.ghz_5_channels = 1;
    }
}

// Request a native band mode without letting policy failures stop the station.
static void apply_band_mode(int policy, bool either)
{
#if CONFIG_SLAVE_SOC_WIFI_SUPPORT_5G
    // Select the native band restriction for the active policy phase.
    wifi_band_mode_t mode = WIFI_BAND_MODE_AUTO;
    if (policy == BAND_ONLY_5 || (policy == BAND_PREFER_5 && !either)) mode = WIFI_BAND_MODE_5G_ONLY;
    else if (policy == BAND_ONLY_24 || (policy == BAND_PREFER_24 && !either)) mode = WIFI_BAND_MODE_2G_ONLY;
    const esp_err_t err = esp_wifi_set_band_mode(mode);
    if (err) ESP_LOGW("net", "Band mode request failed: %s", esp_err_to_name(err));
#else
    (void)policy;
    (void)either;
#endif
}

// Load the optional band key. Invalid or missing policy falls back to automatic.
void network_wifi_load_band(void)
{
    network_state.wifi_band_pending = NULL;
#if CONFIG_SLAVE_SOC_WIFI_SUPPORT_5G
    // Keep automatic as the default when the separate key is absent or unreadable.
    char name[16] = "auto";
    const esp_err_t err = settings_load_band(name, sizeof(name));
    if (err) {
        ESP_LOGW("net", "Saved band unavailable: %s", esp_err_to_name(err));
        saved_band = BAND_AUTO;
    } else {
        const int index = band_index(name);
        if (index < 0) ESP_LOGW("net", "Unknown saved band. Using automatic.");
        saved_band = index < 0 ? BAND_AUTO : index;
    }
    network_state.wifi_band = band_names[saved_band];
#else
    saved_band = BAND_AUTO;
    network_state.wifi_band = NULL;
#endif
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
#if CONFIG_SLAVE_SOC_WIFI_SUPPORT_5G
    // An exclusive 5 GHz station cannot host the 2.4 GHz setup AP. Abort any pending join and restore AUTO first.
    const bool relax = !network_state.setup_override && active_band() == BAND_ONLY_5;
    if (relax) {
        esp_wifi_disconnect();
        apply_band_mode(BAND_AUTO, true);
    }
#endif
    // Request channel 1. APSTA may follow the station to another channel.
    hotspot.ap.channel = 1;
    // Physical setup starts only the hotspot. Normal fallback shares the running station.
    esp_err_t err = esp_wifi_set_mode(network_state.setup_override ? WIFI_MODE_AP : WIFI_MODE_APSTA);
    if (!err) err = esp_wifi_set_config(WIFI_IF_AP, &hotspot);
    if (!err && network_state.setup_override) err = esp_wifi_start();
    if (!err) {
        network_state.ap = true;
        if (!pd_net_dns_start(ap)) ESP_LOGW("net", "Use http://192.168.254.1 for setup");
    }
#if CONFIG_SLAVE_SOC_WIFI_SUPPORT_5G
    // Keep the saved restriction if the AP cannot start after relaxing the band.
    if (err && relax) apply_band_mode(BAND_ONLY_5, false);
#endif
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
static esp_err_t connect_to(const settings_t *cfg, bool restart, bool fallback)
{
    // Capture the policy and preferred-band phase before starting the radio.
    const int64_t began = esp_timer_get_time();
    const int policy = active_band();
    if (band_prefers(policy)) {
        prefer_either = fallback;
        prefer_until = fallback ? 0 : began + BAND_PREFER_US;
    } else {
        prefer_either = false;
        prefer_until = 0;
    }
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
    // The native adjustment is unsigned; only automatic and prefer-5 keep the 5 GHz bias.
    profile.sta.threshold.rssi_5g_adjustment =
        (policy == BAND_AUTO || policy == BAND_PREFER_5) ? BAND_BIAS_DB : 0;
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
    // Band policy failures do not block the station start or boot.
    if (!err) apply_band_mode(policy, prefer_either);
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
    // Reject a wrong-band association before publishing or confirming its lease.
    else if (!band_allowed(active_band(), prefer_either, link.primary)) check = WRONG_SSID;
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
    // Use the station policy's band bias, but never relax the raw gain requirement.
    const int policy = active_band();
    // Only automatic and prefer-5 keep the native 5 GHz tie bonus.
    const int bias = (policy == BAND_AUTO || policy == BAND_PREFER_5) ? BAND_BIAS_DB : 0;
    int best = -128;
    for (unsigned i = 0; i < count; i++) {
        // Only compare compatible radios from this network and the active band policy.
        const wifi_ap_record_t *ap_record = &records[i];
        if (strcmp((char *)ap_record->ssid, network_state.ssid) || ap_record->authmode != link_auth ||
            !memcmp(ap_record->bssid, link_bssid, sizeof(link_bssid)) || ap_record->rssi >= 0) continue;
        if (!band_allowed(policy, prefer_either, ap_record->primary)) continue;
        // A 5 GHz radio wins a tie at the configured band margin.
        const int score = ap_record->rssi + (ap_record->primary > 14 ? bias : 0);
        if (score < best || (score == best && ap_record->primary <= 14)) continue;
        best = score;
        network_state.roam_rssi = ap_record->rssi;
        snprintf(network_state.roam_candidate, sizeof(network_state.roam_candidate), MACSTR, MAC2STR(ap_record->bssid));
    }
    free(records);
    return *network_state.roam_candidate && network_state.roam_rssi >= -70 &&
        network_state.roam_rssi >= baseline + 10 && best > baseline + (network_state.channel > 14 ? bias : 0);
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
    restrict_scan(&scan, active_band());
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
void network_wifi_tick(int64_t now)
{
    if (restoring) {
        if (now < mode_retry) return;
        if (connect_to(&network_saved, true, false)) { defer_mode(now); return; }
        restoring = false;
        // A 2.4 GHz hotspot would cancel the restored 5 GHz join. Give it the normal minute first.
        reopen = active_band() != BAND_ONLY_5;
        mode_retry = 0;
        mode_delay = 1;
    }
    if (prefer_restart) {
        // Let an expired stage roll back instead of retrying its fallback forever.
        if (network_state.stage && (now >= expires || now - started >= 30000000)) {
            prefer_restart = false;
        } else {
            if (now < mode_retry) return;
            // Keep the original outage and stage deadlines during fallback retries.
            const int64_t outage = offline, began = started;
            const settings_t *cfg = network_state.stage ? &candidate : &network_saved;
            const esp_err_t err = connect_to(cfg, true, true);
            offline = outage;
            started = began;
            if (err) { defer_mode(now); return; }
            prefer_restart = false;
            mode_retry = 0;
            mode_delay = 1;
            return;
        }
    }
    if (network_state.stage && switch_at) {
        if (now < switch_at) return;
        switch_at = 0;
        if (connect_to(&candidate, true, false) == ESP_OK) return;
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
    // Record the start of an outage and begin a fresh preferred-band attempt on reconnect.
    const int policy = active_band();
    if (!online && !offline) {
        if (!network_state.stage && !network_state.roaming && band_prefers(policy)) {
            prefer_either = false;
            prefer_until = now + BAND_PREFER_US;
            apply_band_mode(policy, false);
        }
        offline = now;
        // Rejoin on the first tick after an intentional disconnect.
        retry_at = network_state.roaming ? now : now + 1000000;
    }
    // End a preferred-band attempt after 15 seconds offline so either band can connect.
    if (!online && !network_state.roaming && band_prefers(policy) && !prefer_either && now >= prefer_until &&
        (!network_state.stage || now - started < 30000000)) {
        // Keep the original outage and stage deadlines across the restart.
        const int64_t outage = offline, began = started;
        prefer_either = true;
        if (connect_to(network_state.stage ? &candidate : &network_saved, true, true)) {
            prefer_restart = true;
            defer_mode(now);
        } else {
            mode_retry = 0;
            mode_delay = 1;
        }
        offline = outage;
        started = began;
        return;
    }
    if (network_state.stage) {
        if (now < expires && (online || now - started < 30000000)) return;
        strcpy(network_state.error, online ? "Confirmation expired. Previous settings restored." : "No connection. Check the network and password.");
        network_state.stage = 0;
        network_state.wifi_band_pending = NULL;
        band_stage = false;
        prefer_restart = false;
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
            // Reapply the saved band policy after closing the setup AP.
            apply_band_mode(active_band(), prefer_either);
            mode_retry = 0;
            mode_delay = 1;
        }
    } else {
        if ((!network_state.configured || reopen || (offline && now - offline >= 60000000)) &&
            !network_state.ap && now >= mode_retry) {
            if (setup_ap()) defer_mode(now);
            else {
                reopen = false;
                mode_retry = 0;
                mode_delay = 1;
                // Allow three minutes for setup before retrying the incompatible station band.
                if (policy == BAND_ONLY_5) retry_at = now + 180000000;
            }
        }
        if (!network_state.configured) return;
        // A 2.4 GHz hotspot restored from only-5 mode must not let the station join the wrong band.
        if (network_state.ap && policy == BAND_ONLY_5) {
            if (now >= retry_at) restoring = true;
            return;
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
    prefer_restart = false;
    band_stage = false;
    candidate_band = saved_band;
    network_state.wifi_band_pending = NULL;
    candidate = *cfg;
    network_state.error[0] = 0;
    network_state.ip[0] = 0;
    switch_at = INT64_MAX;
    *id = network_state.stage = esp_random() | 1;
    xSemaphoreGive(network_lock);
    return ESP_OK;
}

// Stage only the band policy and reuse the saved credentials under the lock.
esp_err_t network_stage_band(const char *band, uint32_t *id)
{
#if CONFIG_SLAVE_SOC_WIFI_SUPPORT_5G
    // Accept only the five documented policy names.
    const int index = band_index(band);
    if (index < 0) return ESP_ERR_INVALID_ARG;
    if (network_storage) return ESP_FAIL;
    xSemaphoreTake(network_lock, portMAX_DELAY);
    // A band-only proposal needs an existing saved station identity.
    if (!network_saved.wifi_ssid[0] || !settings_valid(&network_saved)) {
        xSemaphoreGive(network_lock);
        return ESP_ERR_INVALID_STATE;
    }
    if (network_state.stage || restoring || network_state.roaming) {
        xSemaphoreGive(network_lock);
        return ESP_ERR_INVALID_STATE;
    }
    network_verified = 0;
    network_generation++;
    reopen = false;
    mode_retry = 0;
    mode_delay = 1;
    prefer_restart = false;
    candidate_band = index;
    band_stage = true;
    candidate = network_saved;
    network_state.wifi_band_pending = band_names[candidate_band];
    network_state.error[0] = 0;
    network_state.ip[0] = 0;
    switch_at = INT64_MAX;
    *id = network_state.stage = esp_random() | 1;
    xSemaphoreGive(network_lock);
    return ESP_OK;
#else
    (void)band;
    (void)id;
    return ESP_ERR_NOT_SUPPORTED;
#endif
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
        if (band_stage) {
            // Persist only the separate band key; the credential blob stays unchanged.
            err = settings_save_band(band_names[candidate_band]);
            if (!err) {
                saved_band = candidate_band;
                network_state.wifi_band = band_names[saved_band];
                network_state.stage = 0;
                network_state.wifi_band_pending = NULL;
                band_stage = false;
                prefer_restart = false;
                memset(&candidate, 0, sizeof(candidate));
            }
        } else {
            err = settings_save(&candidate);
            if (!err) {
                network_saved = candidate;
                network_state.configured = true;
                // Publish the persisted hostname with the confirmed record.
                strcpy(network_state.saved_hostname, candidate.hostname);
                network_state.stage = 0;
                network_state.wifi_band_pending = NULL;
                memset(&candidate, 0, sizeof(candidate));
            }
        }
    }
    xSemaphoreGive(network_lock);
    return err;
}

// Save one inactive station setting without replacing the active interface identity.
esp_err_t network_save_wifi(const settings_t *credentials, const char *band, const char *local, unsigned generation)
{
    if (network_storage) return ESP_FAIL;
    xSemaphoreTake(network_lock, portMAX_DELAY);
    // Only Ethernet and physical setup permit an untested save.
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if ((!strcmp(network_state.transport, "ethernet") || network_state.setup_override) && network_can_save(local, generation)) {
        err = ESP_ERR_INVALID_ARG;
        if (credentials && *credentials->wifi_ssid) {
            // Retain both names, including a hostname saved for the next boot.
            settings_t cfg = network_saved;
            memcpy(cfg.wifi_ssid, credentials->wifi_ssid, sizeof(cfg.wifi_ssid));
            memcpy(cfg.wifi_password, credentials->wifi_password, sizeof(cfg.wifi_password));
            if (settings_valid(&cfg)) {
                err = settings_save(&cfg) ? ESP_FAIL : ESP_OK;
                if (!err) {
                    network_saved = cfg;
                    strcpy(network_state.ssid, cfg.wifi_ssid);
                    network_state.configured = true;
                }
            }
        } else if (band) {
#if CONFIG_SLAVE_SOC_WIFI_SUPPORT_5G
            // The band has its own transaction and never needs a password.
            const int index = band_index(band);
            if (index >= 0) {
                err = settings_save_band(band) ? ESP_FAIL : ESP_OK;
                if (!err) {
                    saved_band = index;
                    network_state.wifi_band = band_names[index];
                }
            }
#else
            err = ESP_ERR_NOT_SUPPORTED;
#endif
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
    // Filter setup scans by the saved policy even before the first station join.
    const int policy = saved_band;
    // Use a native channel bitmap for exclusive modes while the AP shares the radio.
    wifi_scan_config_t config = {0};
    restrict_scan(&config, policy);
    // A manual scan in a prefer mode discovers both bands.
    const bool temporary_auto = !err && band_prefers(active_band()) && !prefer_either;
    if (temporary_auto) apply_band_mode(policy, true);
    // Filter exclusive results as a final guard beside the native request.
    const bool filtered = policy == BAND_ONLY_5 || policy == BAND_ONLY_24;
    if (!err) err = esp_wifi_scan_start(filtered ? &config : NULL, true);
    if (!err) err = esp_wifi_scan_get_ap_records(count, records);
    // Keep the original preference phase on both scan success and failure.
    if (temporary_auto) apply_band_mode(policy, false);
    // Filter records as a final guard for exclusive policies during AP recovery.
    if (!err && filtered) {
        // Compact allowed records in place to keep their driver order.
        uint16_t kept = 0;
        for (uint16_t i = 0; i < *count; i++)
            if (band_allowed(policy, true, records[i].primary)) records[kept++] = records[i];
        *count = kept;
    }
    xSemaphoreGive(network_lock);
    return err;
}

// Bring up the hosted radio before advertising the management service.
esp_err_t network_wifi_start(void)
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
    // Report the peer version, not the build dependency version.
    esp_hosted_coprocessor_fwver_t ver;
    if (!esp_hosted_get_coprocessor_fwversion(&ver))
        snprintf(network_state.c5, sizeof(network_state.c5), "%lu.%lu.%lu", (unsigned long)ver.major1, (unsigned long)ver.minor1, (unsigned long)ver.patch1);
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, event, NULL));
    if (network_state.setup_override) {
        network_identify(&network_saved);
        return setup_ap();
    }
    // Configure the saved profile before the only station start on this boot.
    ESP_ERROR_CHECK(connect_to(&network_saved, false, false));
    if (!network_state.configured) ESP_ERROR_CHECK(setup_ap());
    return ESP_OK;
}
