// Only explicit rollback may invalidate a slot; idle setup must remain reachable.
// Query strings previously selected rollback, and band retries stranded setup.
// The firmware build and driver tests do not execute these application handlers.
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

typedef int esp_err_t;
#define ESP_OK 0
typedef struct { char wifi_ssid[33]; } settings_t;
static settings_t network_saved, candidate;
static struct {
    bool configured, roaming, ap;
    unsigned stage, generation;
    char error[128], ip[16];
    const char *wifi_band_pending;
    int smooth_rssi;
} network_state;
static int saved_band, candidate_band;
static unsigned network_generation, network_verified, network_published, mode_delay = 1, backoff;
static bool restoring, reopen, prefer_restart, prefer_either, band_stage, fail_ap;
static int64_t mode_retry, offline, started, switch_at, expires, prefer_until, retry_at;
static int restarts;
static int connect_to(const settings_t *cfg, bool restart, bool fallback) {
    restarts++;
    network_state.ap = false;
    network_state.configured = network_saved.wifi_ssid[0] != 0;
    prefer_either = fallback;
    return 0;
}
static int setup_ap(void) { network_state.ap = !fail_ap; return fail_ap; }
#define refresh() false
#define roam(...) ((void)0)
#define apply_band_mode(...) ((void)0)
#define esp_wifi_set_mode(...) 0
#define pd_net_dns_stop() ((void)0)
#define join_station() ((void)0)
// Simulate a driver returning both bands even after a restricted scan.
typedef struct { struct { unsigned ghz_2_channels, ghz_5_channels; } channel_bitmap; } wifi_scan_config_t;
typedef struct { int primary; } wifi_ap_record_t;
#define ESP_ERR_INVALID_STATE 1
#define xSemaphoreTake(...) ((void)0)
#define xSemaphoreGive(...) ((void)0)
static int esp_wifi_scan_start(const wifi_scan_config_t *config, bool block) {
    assert(config && config->channel_bitmap.ghz_2_channels == 1);
    assert(config->channel_bitmap.ghz_5_channels == 0x1FFFFFFE);
    return 0;
}
static int esp_wifi_scan_get_ap_records(uint16_t *count, wifi_ap_record_t *records) {
    assert(*count == 2);
    records[0].primary = 6;
    records[1].primary = 36;
    return 0;
}
#include "wifi.inc"

// All update prerequisites pass. Count reservations and actual slot invalidations.
typedef struct { const char *uri; size_t content_len; } httpd_req_t;
typedef struct { char ip[16]; unsigned generation; bool configured, stage; } network_t;
typedef int esp_partition_t, esp_ota_img_states_t;
typedef struct { char project_name[32]; } esp_app_desc_t;
static int slots[2], reservations, invalidations;
#define network_status() ((network_t){.configured = true, .ip = "192.168.1.1"})
#define reject(req, status, reason) (status)
#define running_digest(buf) memset(buf, 0, sizeof(buf))
#define local_address(req, buf) strcpy(buf, "192.168.1.1")
#define receive(req, buf, n) (memset(buf, 0, n) != NULL)
#define boot_ready() true
#define boot_confirm() 0
#define httpd_resp_set_type(...) ((void)0)
#define httpd_resp_sendstr(...) 201
#define esp_ota_get_running_partition() (&slots[0])
#define esp_ota_get_boot_partition() (&slots[0])
#define esp_ota_get_next_update_partition(...) (&slots[1])
#define boot_locked() false
#define ESP_OTA_IMG_VALID 1
#define esp_ota_get_state_partition(p, state) (*(state) = ESP_OTA_IMG_VALID, 0)
#define esp_ota_get_partition_description(p, desc) (memset(desc, 0, sizeof(*desc)), 0)
#define ota_same_project(...) true
#define esp_ota_check_rollback_is_possible() true
#define reserve_update(...) (++reservations != 0)
#define upload(...) 202
#define acquisition_pause() true
#define boot_update_cancel() ((void)0)
#define esp_ota_mark_app_invalid_rollback() (++invalidations, 0)
#define cancel_update(req, status, reason) (status)
#define restart(req) 203
#include "ota.inc"

int main(void) {
    for (int band = 0; band < BAND_MODES; band++) {
        saved_band = band;
        network_state.ap = true;
        network_wifi_tick(16000000);
        assert(network_state.ap && !restarts && active_band() == BAND_AUTO);
    }
    saved_band = BAND_ONLY_5;
    uint16_t count = 2;
    wifi_ap_record_t records[2];
    assert(network_scan(records, &count) == ESP_OK);
    assert(count == 1 && records[0].primary == 36);
    saved_band = BAND_PREFER_5;
    network_state.stage = 1;
    expires = 180000000;
    network_wifi_tick(16000001);
    assert(restarts == 1 && prefer_either && !network_state.ap);
    // Simulate a failed first join and a transient error reopening setup.
    saved_band = BAND_ONLY_5;
    prefer_either = false;
    network_state.stage = 2;
    started = 1000000;
    network_wifi_tick(31000000);
    assert(restoring && !network_state.stage);
    fail_ap = true;
    network_wifi_tick(32000000);
    fail_ap = false;
    network_wifi_tick(32999999);
    assert(!network_state.ap);
    network_wifi_tick(33000000);
    assert(network_state.ap);
    network_state.ap = false;
    network_state.configured = true;
    strcpy(network_saved.wifi_ssid, "home");
    offline = 34000000;
    network_wifi_tick(93999999);
    assert(!network_state.ap);
    network_wifi_tick(94000000);
    assert(network_state.ap);

    const char *bad[] = {"/ota?q", "/api/ota/confirm?q", "/api/ota/rollback?q", "/unknown"};
    for (unsigned i = 0; i < sizeof(bad)/sizeof(*bad); ++i) {
        assert(ota_request(&(httpd_req_t){bad[i], 64}) == 400);
        assert(!reservations && !invalidations);
    }
    assert(ota_request(&(httpd_req_t){"/api/ota/confirm", 64}) == 201);
    assert(ota_request(&(httpd_req_t){"/ota", 1024}) == 202);
    assert(!invalidations);
    assert(ota_request(&(httpd_req_t){"/api/ota/rollback", 0}) == 203);
    assert(invalidations == 1);
}
