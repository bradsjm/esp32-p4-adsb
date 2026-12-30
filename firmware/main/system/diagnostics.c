#include "ota.h"
#include "health.h"
#include "history.h"
#include "crash.h"
#include "feed.h"
#include "acquisition.h"
#include "decoder.h"
#include "network.h"
#if CONFIG_ESP_HOSTED_ENABLED
#include "wifi_health.h"
#endif
#include "esp_app_desc.h"
#include "esp_ota_ops.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_mac.h"
#include <math.h>
#include <string.h>
#if ADSB_HAS_ETH
#include "lwip/sockets.h"
#endif

// Preserve bit order for both totals and the broadcast subset.
static bool option_window(cJSON *parent, const char *name, const decoder_window_t *window)
{
    // Fail the response instead of sending a truncated counter vector.
    cJSON *doc = cJSON_AddObjectToObject(parent, name);
    if (!doc) return false;
    // Each credit includes its optional broadcast classification.
    cJSON *counts = cJSON_AddArrayToObject(doc, "counts");
    // Keep the broadcast-only counts separate for percentages.
    cJSON *es = cJSON_AddArrayToObject(doc, "es_counts");
    if (!counts || !es) return false;
    for (unsigned i = 0; i < MODES_OPTION_COUNT; i++) {
        if (!cJSON_AddItemToArray(counts, cJSON_CreateNumber(window->counts[i])) ||
            !cJSON_AddItemToArray(es, cJSON_CreateNumber(window->es_counts[i]))) return false;
    }
    return cJSON_AddNumberToObject(doc, "stock_es", window->stock_es) &&
           cJSON_AddNumberToObject(doc, "extra_es", window->extra_es) &&
           cJSON_AddNumberToObject(doc, "experimental_es", window->experimental_es);
}

// Serialize the profile and counters from the same snapshot used for timing.
static bool report_options(cJSON *decoder, const decoder_options_t *data)
{
    // Omit the full report on allocation failure.
    cJSON *doc = cJSON_AddObjectToObject(decoder, "options");
    return doc && cJSON_AddNumberToObject(doc, "requested", data->requested) &&
           cJSON_AddNumberToObject(doc, "active", data->active) &&
           (data->saved < 0 ? cJSON_AddNullToObject(doc, "saved") : cJSON_AddNumberToObject(doc, "saved", data->saved)) &&
           cJSON_AddNumberToObject(doc, "generation", data->generation) &&
           cJSON_AddNumberToObject(doc, "elapsed_s", data->elapsed_s) &&
           option_window(doc, "m15", &data->m15) && option_window(doc, "h1", &data->h1) &&
           option_window(doc, "session", &data->session);
}

// Compare builds by ELF identity even when version labels are equal.
void running_digest(char hex[65])
{
    // SHA-256 bytes from the running application descriptor.
    const uint8_t *sha = esp_app_get_description()->app_elf_sha256;
    // Encode each byte as two lowercase digits.
    for (int i = 0; i < 32; i++) sprintf(hex + 2*i, "%02x", sha[i]);
}

// Report unavailable text as null instead of a misleading default.
static void optional(cJSON *doc, const char *key, const char *value)
{
    if (value && *value) cJSON_AddStringToObject(doc, key, value);
    else cJSON_AddNullToObject(doc, key);
}

// Use the same signal labels for advice and automatic changes.
static const char *const gain_reasons[] = {"hold", "quiet", "noisy", "loud", "severe"};

#if ADSB_HAS_ETH
// Keep absent address fields empty so a saved DHCP choice has no stale values.
static void ipv4(cJSON *doc, const char *name, uint32_t address)
{
    // One canonical IPv4 string, copied by cJSON.
    char value[16] = {0};
    if (address) inet_ntop(AF_INET, &address, value, sizeof(value));
    cJSON_AddStringToObject(doc, name, value);
}
#endif

// Report traffic while gain-specific measurements settle.
static void report_traffic(cJSON *decoder, const reception_t *r)
{
    if (!r->blocks) return;
    // Use decoded sample time rather than counting discarded settling blocks.
    const double seconds = (double)r->blocks * (BLOCK_BYTES / 2) / RX_SPS;
    // Keep these rates independent of the current gain's strength histogram.
    cJSON *obj = cJSON_AddObjectToObject(decoder, "traffic");
    if (!obj) return;
    cJSON_AddNumberToObject(obj, "seconds", seconds);
    cJSON_AddNumberToObject(obj, "messages_s", r->messages / seconds);
    cJSON_AddNumberToObject(obj, "positions_s", r->positions / seconds);
    if (r->complete) {
        if (r->overflow) cJSON_AddNullToObject(obj, "aircraft_minute");
        else cJSON_AddNumberToObject(obj, "aircraft_minute", r->aircraft);
    }
}

// Present recommendations separately from the actual hardware gain.
static void report_shadow(cJSON *decoder, const decoder_stats_t *dsp, bool known)
{
    // Suppress stale estimates during acquisition changes or incomplete windows.
    const shadow_t *s = &dsp->shadow;
    if (!known || !s->intervals) {
        cJSON_AddNullToObject(decoder, "shadow");
        return;
    }
    // Allocate only on the HTTP task, outside the decoder lock.
    cJSON *obj = cJSON_AddObjectToObject(decoder, "shadow");
    if (!obj) return;
    cJSON_AddNumberToObject(obj, "recommended_tenth_db", s->target);
    cJSON_AddStringToObject(obj, "reason", gain_reasons[s->reason]);
    cJSON_AddNumberToObject(obj, "intervals", s->intervals);
    cJSON_AddNumberToObject(obj, "clipped_total", s->clipped_total);
    cJSON_AddNumberToObject(obj, "positions_total", s->positions_total);
    cJSON_AddNumberToObject(obj, "up", s->up);
    cJSON_AddNumberToObject(obj, "down", s->down);
    cJSON_AddNumberToObject(obj, "noise_dbfs", 20 * log10(s->counts.median / 65535.0));
    cJSON_AddNumberToObject(obj, "clip_ppm", s->counts.clipped * 1e6 / GAIN_SAMPLES);
    cJSON_AddNumberToObject(obj, "loud_windows", s->counts.loud);
    // Publish the counts that gain control compares, so clients need no second estimate.
    cJSON_AddNumberToObject(obj, "noise_low", s->counts.low);
    cJSON_AddNumberToObject(obj, "noise_below_high", s->counts.below_high);
    cJSON_AddNumberToObject(obj, "noise_samples", GAIN_SAMPLES);
    // The rolling window starts with one interval and grows to twenty.
    const traffic_t *t = &s->traffic;
    // Derive duration from whole transfers rather than rounding to half seconds.
    const double seconds = (double)t->blocks * (BLOCK_BYTES / 2) / RX_SPS;
    cJSON_AddNumberToObject(obj, "seconds", seconds);
    cJSON_AddNumberToObject(obj, "weak", t->weak);
    cJSON_AddNumberToObject(obj, "medium", t->medium);
    cJSON_AddNumberToObject(obj, "strong", t->strong);
    cJSON_AddNumberToObject(obj, "messages_s", (t->weak + t->medium + t->strong) / seconds);
    cJSON_AddNumberToObject(obj, "positions_s", t->positions / seconds);
    if (s->intervals >= RECEPTION_INTERVALS)
        cJSON_AddNumberToObject(obj, "low_margin_minute", s->low_margin_minute);
    if (dsp->reception.complete && !dsp->reception.overflow)
        cJSON_AddNumberToObject(obj, "aircraft_minute", dsp->reception.aircraft);
    if (dsp->mean_us) cJSON_AddNumberToObject(obj, "meter_us", dsp->shadow_us);
    else cJSON_AddNullToObject(obj, "meter_us");
}

// The network manager owns credentials and provides only a public copy.
cJSON *diagnostics(void)
{
    // Always include current handover state after browser origin changes.
    network_t net = network_status();
    // One JSON object per request.
    cJSON *doc = cJSON_CreateObject();
    if (!doc) return NULL;
    cJSON_AddStringToObject(doc, "name", net.name);
    cJSON_AddStringToObject(doc, "hostname", net.hostname);
    cJSON_AddStringToObject(doc, "saved_hostname", net.saved_hostname);
    cJSON_AddStringToObject(doc, "transport", net.transport);
    cJSON_AddBoolToObject(doc, "link", net.link);
    cJSON_AddBoolToObject(doc, "setup_override", net.setup_override);
#if ADSB_HAS_ETH
    // Report next-boot addressing separately from the verified live address.
    cJSON *ethernet = cJSON_AddObjectToObject(doc, "ethernet");
    if (ethernet) {
        cJSON_AddBoolToObject(ethernet, "dhcp", !net.ethernet_saved.ip);
        ipv4(ethernet, "ip", net.ethernet_saved.ip);
        ipv4(ethernet, "netmask", net.ethernet_saved.netmask);
        ipv4(ethernet, "gateway", net.ethernet_saved.gateway);
        cJSON_AddBoolToObject(ethernet, "pending", net.ethernet_pending);
        cJSON_AddBoolToObject(ethernet, "active_fixed", net.ethernet_fixed);
        optional(ethernet, "error", net.ethernet_error);
    }
#endif
    cJSON_AddStringToObject(doc, "ssid", net.ssid);
    cJSON_AddStringToObject(doc, "hotspot", net.hotspot);
    cJSON_AddBoolToObject(doc, "ap", net.ap);
    cJSON_AddBoolToObject(doc, "configured", net.configured);
    cJSON_AddNumberToObject(doc, "stage", net.stage);
    optional(doc, "ip", net.ip);
    optional(doc, "error", net.error);
    // The radio target exists only on Wi-Fi builds.
    optional(doc, "coprocessor_target", net.coprocessor_target);
    optional(doc, "coprocessor_version", net.c5);
#if CONFIG_ESP_HOSTED_ENABLED
    // Only advertise a band selector when the radio supports both bands.
    if (net.wifi_band) cJSON_AddStringToObject(doc, "wifi_band", net.wifi_band);
    if (net.wifi_band_pending) cJSON_AddStringToObject(doc, "wifi_band_pending", net.wifi_band_pending);
    if (!strcmp(net.transport, "wifi") && !net.setup_override) wifi_health_report(doc, &net);
#endif
    if (net.ps_effective) {
        // Return the station-start snapshot without querying the radio on each HTTP request.
        cJSON *ps = cJSON_AddObjectToObject(doc, "wifi_power_save");
        if (ps) {
            cJSON_AddStringToObject(ps, "requested", "none");
            optional(ps, "before", net.ps_before);
            optional(ps, "effective", net.ps_effective);
            cJSON_AddNumberToObject(ps, "before_error", net.ps_before_error);
            cJSON_AddNumberToObject(ps, "set_error", net.ps_set_error);
            cJSON_AddNumberToObject(ps, "read_error", net.ps_read_error);
        }
    }
    cJSON_AddNumberToObject(doc, "station_disconnects", net.disconnects);
    cJSON_AddNumberToObject(doc, "station_last_reason", net.reason);
    cJSON_AddNumberToObject(doc, "lease_generation", net.generation);
    optional(doc, "bssid", net.bssid);
    optional(doc, "band", !net.channel ? "" : net.channel > 14 ? "5 GHz" : "2.4 GHz");
    if (net.channel) {
        cJSON_AddNumberToObject(doc, "channel", net.channel);
        cJSON_AddNumberToObject(doc, "rssi", net.rssi);
    } else {
        cJSON_AddNullToObject(doc, "channel");
        cJSON_AddNullToObject(doc, "rssi");
    }
    if (net.smooth_rssi) cJSON_AddNumberToObject(doc, "rssi_smoothed", net.smooth_rssi);
    else cJSON_AddNullToObject(doc, "rssi_smoothed");
    // Separate automatic handovers from ordinary disconnects and manual scans.
    cJSON *roam = !strcmp(net.transport, "wifi") && !net.setup_override ? cJSON_AddObjectToObject(doc, "roaming") : NULL;
    if (roam) {
        cJSON_AddBoolToObject(roam, "active", net.roaming);
        cJSON_AddNumberToObject(roam, "scans", net.roam_scans);
        cJSON_AddNumberToObject(roam, "successes", net.roam_successes);
        cJSON_AddNumberToObject(roam, "failures", net.roam_failures);
        if (net.roam_scans) cJSON_AddNumberToObject(roam, "last_scan_uptime_s", net.roam_scan_s);
        optional(roam, "candidate_bssid", net.roam_candidate);
        if (*net.roam_candidate) cJSON_AddNumberToObject(roam, "candidate_rssi", net.roam_rssi);
        optional(roam, "previous_bssid", net.roam_from);
        if (*net.roam_from) cJSON_AddStringToObject(roam, "reason", net.roam_critical ? "critical" : "weak");
    }
    cJSON_AddBoolToObject(doc, "metrics_enabled", metrics_enabled());
    feed_report(doc);
    // Expose boot preferences even when only settings were requested.
    const acquisition_t rx = acquisition_snapshot();
    if (rx.saved.gain) {
        // Keep requested startup settings independent of tuner availability.
        cJSON *gain = cJSON_AddObjectToObject(doc, "saved_gain");
        if (gain) {
            cJSON_AddNumberToObject(gain, "gain_tenth_db", rx.saved.gain);
            cJSON_AddBoolToObject(gain, "shadow_enabled", rx.saved.shadow);
            cJSON_AddBoolToObject(gain, "automatic_enabled", rx.saved.automatic);
        }
    } else cJSON_AddNullToObject(doc, "saved_gain");
    // Report the silicon temperature, not the ambient air temperature.
    float celsius;
    if (die_temperature(&celsius)) cJSON_AddNumberToObject(doc, "die_temperature_c", celsius);
    else cJSON_AddNullToObject(doc, "die_temperature_c");
    cJSON_AddNumberToObject(doc, "uptime_s", esp_timer_get_time()/1000000);
    cJSON_AddNumberToObject(doc, "heap_free", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(doc, "heap_min", heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(doc, "heap_largest", heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(doc, "psram_free", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    cJSON_AddNumberToObject(doc, "psram_total", heap_caps_get_total_size(MALLOC_CAP_SPIRAM));
    // Include live receiver data on all three diagnostics endpoints.
    cJSON *receiver = cJSON_AddObjectToObject(doc, "receiver");
    if (!receiver) {
        cJSON_Delete(doc);
        return NULL;
    }
    cJSON_AddStringToObject(receiver, "state", rx.state);
    cJSON_AddBoolToObject(receiver, "present", rx.present);
    if (rx.present) cJSON_AddNumberToObject(receiver, "usb_max_power_ma", rx.usb_max_power_ma);
    else cJSON_AddNullToObject(receiver, "usb_max_power_ma");
    optional(receiver, "profile", rx.profile ? rx.profile : "");
    cJSON_AddNumberToObject(receiver, "frequency_hz", RX_HZ);
    cJSON_AddNumberToObject(receiver, "target_sps", RX_SPS);
    // Publish an empty list until the attached tuner reports its gain steps.
    int gains[32];
    // Copy under the admission lock before allocating the JSON array.
    const unsigned gains_count = acquisition_gains(gains, sizeof(gains) / sizeof(gains[0]));
    if (!cJSON_AddItemToObjectCS(receiver, "gains_tenth_db", cJSON_CreateIntArray(gains, gains_count))) {
        cJSON_Delete(doc);
        return NULL;
    }
    cJSON_AddNumberToObject(receiver, "requested_tenth_db", rx.requested_tenth_db);
    cJSON_AddBoolToObject(receiver, "shadow_enabled", rx.shadow_enabled);
    cJSON_AddBoolToObject(receiver, "automatic_enabled", rx.automatic_enabled);
    cJSON_AddBoolToObject(receiver, "automatic_available", rx.automatic_available);
    if (rx.automatic_enabled) {
        // Report the target separately from the confirmed tuner reading.
        cJSON *mode = cJSON_AddObjectToObject(receiver, "automatic");
        if (mode) {
            cJSON_AddStringToObject(mode, "last_reason", gain_reasons[rx.automatic.reason]);
            cJSON_AddNumberToObject(mode, "target_tenth_db", rx.automatic.target);
            cJSON_AddNumberToObject(mode, "increases", rx.automatic.increases);
            cJSON_AddNumberToObject(mode, "decreases", rx.automatic.decreases);
            cJSON_AddNumberToObject(mode, "last_pause_ms", rx.automatic.last_pause_ms);
        }
    }
    if (rx.gain_known) cJSON_AddNumberToObject(receiver, "gain_tenth_db", rx.gain_tenth_db);
    else cJSON_AddNullToObject(receiver, "gain_tenth_db");
    cJSON_AddNumberToObject(receiver, "measured_sps", rx.measured_sps);
    cJSON_AddNumberToObject(receiver, "streams", rx.streams);
    cJSON_AddNumberToObject(receiver, "gain_changes", rx.changes);
    cJSON_AddNumberToObject(receiver, "excluded_blocks", rx.excluded);
    cJSON_AddNumberToObject(receiver, "gain_faults", rx.faults);
    cJSON_AddNumberToObject(receiver, "last_gain_ms", rx.automatic.last_pause_ms);
    cJSON_AddNumberToObject(receiver, "disconnects", rx.disconnects);
    cJSON_AddNumberToObject(receiver, "retries", rx.retries);
    cJSON_AddNumberToObject(receiver, "gaps", rx.gaps);
    cJSON_AddNumberToObject(receiver, "short_blocks", rx.short_blocks);
    cJSON_AddNumberToObject(receiver, "invalid_blocks", rx.invalid_blocks);
    cJSON_AddNumberToObject(receiver, "usb_errors", rx.usb_errors);
    cJSON_AddNumberToObject(receiver, "overruns", rx.overruns);
    if (rx.gain_error) cJSON_AddNumberToObject(receiver, "gain_error", rx.gain_error);
    else cJSON_AddNullToObject(receiver, "gain_error");
    if (rx.last_error) cJSON_AddNumberToObject(receiver, "last_error", rx.last_error);
    else cJSON_AddNullToObject(receiver, "last_error");
    // Report worker availability independently of receiver attachment.
    decoder_stats_t dsp = decoder_snapshot();
    // Only the HTTP task reads these windows. Keep them off its stack.
    static decoder_options_t options;
    decoder_options_snapshot(&options, esp_timer_get_time());
    // A profile change between snapshots invalidates both block and meter times.
    if (dsp.generation != options.generation) dsp.mean_us = 0;
    // Keep decoding counters separate from USB transfer and loss counters.
    cJSON *decoder = cJSON_AddObjectToObject(receiver, "decoder");
    if (!decoder) {
        cJSON_Delete(doc);
        return NULL;
    }
    cJSON_AddBoolToObject(decoder, "available", dsp.available);
    cJSON_AddBoolToObject(decoder, "active", dsp.active);
    cJSON_AddNumberToObject(decoder, "blocks", dsp.blocks);
    cJSON_AddNumberToObject(decoder, "dropped", dsp.dropped);
    cJSON_AddNumberToObject(decoder, "queue_peak", dsp.queue_peak);
    cJSON_AddNumberToObject(decoder, "frames", dsp.frames);
    cJSON_AddNumberToObject(decoder, "df17_18", dsp.df17_18);
    if (dsp.mean_us) cJSON_AddNumberToObject(decoder, "mean_us", dsp.mean_us);
    else cJSON_AddNullToObject(decoder, "mean_us");
    cJSON_AddNumberToObject(decoder, "peak_us", dsp.peak_us);
    report_traffic(decoder, &dsp.reception);
    report_shadow(decoder, &dsp, rx.gain_known);
    if (!report_options(decoder, &options)) {
        cJSON_Delete(doc);
        return NULL;
    }
    // Keep the boot identity available even before the first supervisor tick.
    const health_state_t health = health_snapshot();
    cJSON_AddNumberToObject(doc, "boot_id", health.boot_id);
    history_report(doc);
    // Publish only measured event ages, never estimates based on aircraft activity.
    cJSON *report = cJSON_AddObjectToObject(doc, "health");
    if (report) {
        // Match service_t and leave the no-fault entry empty for optional().
        static const char *const reasons[] = {"", "acquisition", "decoder", "sender", "network", "http", "usb_disabled", "unsupported", "manual"};
        cJSON_AddStringToObject(report, "state", boot_recovery() ? "recovery" : health_condition(&health));
        optional(report, "reason", reasons[health.reason]);
        optional(report, "last_restart_reason", reasons[health.last_restart_reason]);
        cJSON_AddNumberToObject(report, "failure_streak", health.failure_streak);
        cJSON_AddNumberToObject(report, "automatic_restarts", health.automatic_restarts);
        // Associate each wire field with the event that advances it.
        static const char *const ages[EVENTS] = {[SAMPLE]="sample_age_s", [DECODED]="decode_age_s", [SENT_RECORD]="send_age_s"};
        // Use the same wrapping time base as the supervisor.
        const uint32_t now = esp_timer_get_time()/1000;
        // An unseen event has no age.
        for (unsigned i = 0; i < EVENTS; ++i) {
            if (!ages[i]) continue;
            if (health.seen[i]) cJSON_AddNumberToObject(report, ages[i], (now - health.observed[i])/1000);
            else cJSON_AddNullToObject(report, ages[i]);
        }
    }
    // Gather static details only for explicit information requests.
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    cJSON_AddNumberToObject(doc, "revision", chip.revision);
    cJSON_AddNumberToObject(doc, "cpu_mhz", CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ);
    cJSON_AddNumberToObject(doc, "reset_reason", esp_reset_reason());
    crash_report(doc);
    // Physical flash size in bytes.
    uint32_t bytes;
    if (!esp_flash_get_size(NULL, &bytes)) cJSON_AddNumberToObject(doc, "flash", bytes);
    else cJSON_AddNullToObject(doc, "flash");
    // The selected backend owns the interface address in the snapshot.
    optional(doc, "mac", net.mac);
    // Keep descriptors bounded to the selected slot.
    const esp_app_desc_t *app = esp_app_get_description();
    // Application identity for reconnecting clients.
    char hex[65];
    running_digest(hex);
    cJSON_AddStringToObject(doc, "elf_sha256", hex);
    cJSON_AddStringToObject(doc, "version", app->version);
    cJSON_AddStringToObject(doc, "build", app->date);
    cJSON_AddStringToObject(doc, "idf", app->idf_ver);
    // Determine the bootloader's view of the running application.
    const esp_partition_t *running = esp_ota_get_running_partition();
    // Do not infer a successful boot from a readable descriptor.
    esp_ota_img_states_t status = ESP_OTA_IMG_UNDEFINED;
    esp_ota_get_state_partition(running, &status);
    cJSON_AddStringToObject(doc, "running", running->label);
    cJSON_AddBoolToObject(doc, "trial", status == ESP_OTA_IMG_PENDING_VERIFY);
    cJSON_AddBoolToObject(doc, "valid", status == ESP_OTA_IMG_VALID);
    cJSON_AddBoolToObject(doc, "ready", boot_ready());
    cJSON_AddBoolToObject(doc, "recovery", boot_recovery());
    // Only show the other slot if its metadata still marks it valid.
    const esp_partition_t *other = esp_ota_get_next_update_partition(NULL);
    // Read the inactive version without changing boot selection.
    esp_app_desc_t previous;
    if (other && !esp_ota_get_state_partition(other, &status) && status == ESP_OTA_IMG_VALID &&
        !esp_ota_get_partition_description(other, &previous) && ota_same_project(previous.project_name)) {
        cJSON_AddStringToObject(doc, "previous", previous.version);
        // Equal versions differ only by build date.
        optional(doc, "previous_build", previous.date);
    } else {
        cJSON_AddNullToObject(doc, "previous");
        cJSON_AddNullToObject(doc, "previous_build");
    }
    return doc;
}
