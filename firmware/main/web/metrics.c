#include "metrics.h"
#include "web.h"
#include "acquisition.h"
#include "decoder.h"
#include "feed.h"
#include "health.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

// Batch complete metric families without allocating a full response.
typedef struct {
    // Send each batch on the original request.
    httpd_req_t *req;
    // Track the bytes ready to send.
    size_t used;
    // Keep the batch on the HTTP task's stack.
    char data[1024];
} batch_t;

// Check format arguments even when a metric uses a platform-specific integer width.
static bool append(batch_t *batch, const char *format, ...) __attribute__((format(printf, 2, 3)));

// Reserve room for the longest family and abort the scrape on truncation or socket failure.
static bool append(batch_t *batch, const char *format, ...)
{
    if (sizeof(batch->data) - batch->used < 384) {
        if (httpd_resp_send_chunk(batch->req, batch->data, batch->used) != ESP_OK) return false;
        batch->used = 0;
    }
    // Limit formatting to the remaining space in this batch.
    const size_t room = sizeof(batch->data) - batch->used;
    // Format the metadata and samples together.
    va_list args;
    va_start(args, format);
    // Reject negative results and the required length of an oversized family.
    const int n = vsnprintf(batch->data + batch->used, room, format, args);
    va_end(args);
    if (n < 0 || (size_t)n >= room) return false;
    batch->used += n;
    return true;
}

// Keep the metadata and sample names identical and stop at the first failed write.
#define METRIC(name, type, help, sample, ...) do { \
    if (!append(&batch, "# HELP adsb_" #name " " help "\n# TYPE adsb_" #name " " #type "\nadsb_" #name sample "\n", __VA_ARGS__)) \
        return ESP_FAIL; \
} while (0)
// Preserve all integer counter bits, including the decoder's 64-bit totals.
#define COUNTER(name, help, value) METRIC(name, counter, help, " %" PRIu64, (uint64_t)(value))
// Use integer gauges for flags, counts and signed radio readings.
#define GAUGE(name, help, value) METRIC(name, gauge, help, " %" PRId64, (int64_t)(value))

// Snapshot each owner before sending any chunks. No worker lock spans a socket write.
esp_err_t metrics_send(httpd_req_t *req, const network_t *net)
{
    // Use the supervisor decision, not the OTA confirmation gate.
    const health_state_t health = health_snapshot();
    // Capture radio configuration and transfer faults together.
    const acquisition_t rx = acquisition_snapshot();
    // Sample before the first socket write and omit failed readings.
    float celsius;
    // Preserve a valid zero temperature.
    const bool temperature_available = die_temperature(&celsius);
    // Read full-width decoder counters under their owner's lock.
    const decoder_stats_t dsp = decoder_snapshot();
    // Match the live forwarding setting and loss boundaries used by history.
    const feed_stats_t feed = feed_snapshot();
    // A session is valid only while its network lease is current.
    const bool connected = feed_session() != 0;
    // Keep the verified network assessment independent of the link flag.
    const bool healthy = network_healthy();
    // Escape the only variable label using Prometheus text format rules.
    const esp_app_desc_t *app = esp_app_get_description();
    // Allow two bytes per input byte plus the terminator.
    char version[2 * sizeof(app->version) + 1];
    // Advance past each escaped label character.
    char *out = version;
    for (size_t i = 0; i < sizeof(app->version) && app->version[i]; ++i) {
        // Newlines use a literal backslash followed by n.
        const char c = app->version[i];
        if (c == '\\' || c == '"' || c == '\n') *out++ = '\\';
        *out++ = c == '\n' ? 'n' : c;
    }
    *out = 0;

    if (httpd_resp_set_type(req, "text/plain; version=0.0.4; charset=utf-8") != ESP_OK ||
        httpd_resp_set_hdr(req, "Cache-Control", "no-store") != ESP_OK) return ESP_FAIL;
    // Each request starts with an empty output buffer.
    batch_t batch = {.req = req};
    GAUGE(uptime_seconds, "Seconds since startup.", esp_timer_get_time() / 1000000);
    GAUGE(health_ready, "Whether supervised services are healthy.", health.ready);
    // Always expose the same five series, including inactive states.
    static const char *const states[] = {"starting", "waiting", "running", "degraded", "recovering"};
    // Share the state interpretation with the management interface.
    const char *condition = health_condition(&health);
    if (!append(&batch, "# HELP adsb_health_state Current receiver state.\n# TYPE adsb_health_state gauge\n")) return ESP_FAIL;
    for (size_t i = 0; i < sizeof(states) / sizeof(*states); ++i)
        if (!append(&batch, "adsb_health_state{state=\"%s\"} %d\n", states[i], !strcmp(condition, states[i]))) return ESP_FAIL;
    if (temperature_available)
        METRIC(die_temperature_celsius, gauge, "ESP32-P4 die temperature in Celsius.", " %.1f", celsius);
    GAUGE(heap_free_bytes, "Free internal heap.", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    GAUGE(heap_minimum_free_bytes, "Minimum free internal heap since boot.", heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    GAUGE(heap_largest_block_bytes, "Largest free internal block.", heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    GAUGE(psram_free_bytes, "Free external RAM.", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    GAUGE(restart_streak, "Consecutive boot failures.", health.failure_streak);
    METRIC(build_info, gauge, "Running firmware version.", "{version=\"%s\"} 1", version);

    GAUGE(radio_present, "Whether a supported radio is attached.", health.radio == ATTACHED);
    if (rx.present)
        METRIC(radio_usb_max_power_amperes, gauge, "Maximum USB bus current declared by the radio, not measured draw.",
               " %.3f", rx.usb_max_power_ma / 1000.0);
    if (rx.measured_sps) GAUGE(radio_sample_rate_hertz, "Measured sample rate.", rx.measured_sps);
    // Tuner AGC is a control code, not a measured gain of 59 dB.
    if (rx.gain_known && rx.gain_tenth_db != GAIN_AGC)
        METRIC(radio_gain_db, gauge, "Confirmed tuner gain in dB.", " %u.%u", (unsigned)rx.gain_tenth_db / 10, (unsigned)rx.gain_tenth_db % 10);
    GAUGE(radio_automatic_gain, "Whether automatic gain is enabled.", rx.automatic_enabled);
    COUNTER(radio_streams_total, "Sample streams started.", rx.streams);
    COUNTER(radio_disconnects_total, "Radio disconnections.", rx.disconnects);
    COUNTER(radio_retries_total, "Acquisition retries.", rx.retries);
    COUNTER(radio_gaps_total, "Sample discontinuities.", rx.gaps);
    COUNTER(radio_usb_errors_total, "USB transfer errors.", rx.usb_errors);
    COUNTER(radio_overruns_total, "Acquisition overruns.", rx.overruns);
    COUNTER(radio_gain_changes_total, "Successful gain changes.", rx.changes);
    COUNTER(radio_gain_failures_total, "Failed gain transitions.", rx.faults);

    GAUGE(decoder_available, "Whether the decoder worker is available.", dsp.available);
    GAUGE(decoder_active, "Whether the decoder is active.", dsp.active);
    COUNTER(decoder_blocks_total, "Processed sample blocks.", dsp.blocks);
    COUNTER(decoder_dropped_blocks_total, "Blocks dropped by a full queue.", dsp.dropped);
    GAUGE(decoder_queue_peak, "Peak decoder backlog in blocks.", dsp.queue_peak);
    if (dsp.mean_us) METRIC(decoder_processing_mean_seconds, gauge, "Mean block processing time.", " %ue-6", dsp.mean_us);
    if (dsp.peak_us) METRIC(decoder_processing_peak_seconds, gauge, "Peak block processing time.", " %ue-6", dsp.peak_us);
    COUNTER(messages_total, "Validated Mode S messages.", dsp.frames);
    COUNTER(broadcast_messages_total, "DF17 and DF18 messages.", dsp.df17_18);

    GAUGE(beast_enabled, "Whether Beast forwarding is enabled.", feed.enabled);
    GAUGE(beast_connected, "Whether a Beast TCP session is open.", connected);
    COUNTER(beast_connections_total, "Completed Beast connections.", feed.connections);
    COUNTER(beast_records_sent_total, "Complete records accepted by the socket.", feed.sent);
    COUNTER(beast_records_lost_total, "Records lost before completing a send.", feed.lost);
    GAUGE(network_link, "Whether the network link is up.", net->link);
    GAUGE(network_healthy, "Whether the network is ready.", healthy);
    if (net->channel) {
        GAUGE(wifi_rssi_dbm, "Wi-Fi signal strength in dBm.", net->rssi);
        GAUGE(wifi_channel, "Current Wi-Fi channel.", net->channel);
    }
    if (httpd_resp_send_chunk(req, batch.data, batch.used) != ESP_OK) return ESP_FAIL;
    return httpd_resp_send_chunk(req, NULL, 0);
}
